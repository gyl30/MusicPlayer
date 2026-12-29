//! 使用独立的临时曲库和音频输出设备。设置 PROPTEST_RNG_SEED 可重放命令序列。
mod common;

use common::until;
use player_core::{Command, Mode, Playback, Player, PlaylistId, Snapshot, TrackId};
use proptest::{prelude::*, test_runner::RngSeed};
use std::{ops::RangeInclusive, path::Path};

const TRACKS: usize = 5;
const SECONDS: u32 = 30;
const DURATION_MS: u64 = SECONDS as u64 * 1000;

fn checkpoint(player: &Player) -> Snapshot {
    // 每批末尾切换一个无关的可见值，防止前后状态相同的操作读到旧快照。
    let marker = player.snapshot().volume ^ 1;
    player.send(Command::PreviewVolume(marker));
    until(player, |s| s.volume == marker)
}

fn open(dir: &Path) -> (Player, Snapshot) {
    let paths = (0..TRACKS)
        .map(|n| {
            let path = dir.join(format!("{n}.wav"));
            common::silence_frames(&path, 8000 * SECONDS);
            path
        })
        .collect();
    let player = Player::open(dir, "playback-state").unwrap();
    player.send(Command::Import(paths));
    let s = until(&player, |s| !s.scanning && s.tracks.len() == TRACKS);
    (player, s)
}

#[derive(Debug, Clone, Copy)]
enum Action {
    Play(usize),
    Toggle,
    Stop,
    Seek(u64),
    Mode(Mode),
    Next,
    Previous,
    MoveToEnd(usize),
    RemoveThenUndo(usize),
}

fn action() -> impl Strategy<Value = Action> {
    prop_oneof![
        (0..TRACKS).prop_map(Action::Play),
        Just(Action::Toggle),
        Just(Action::Stop),
        (0..20_000u64).prop_map(Action::Seek),
        prop::sample::select(vec![Mode::ListLoop, Mode::Sequential, Mode::SingleLoop])
            .prop_map(Action::Mode),
        Just(Action::Next),
        Just(Action::Previous),
        (0..TRACKS).prop_map(Action::MoveToEnd),
        (0..TRACKS).prop_map(Action::RemoveThenUndo),
    ]
}

struct Model {
    list: PlaylistId,
    order: Vec<TrackId>,
    current: Option<TrackId>,
    mode: Mode,
    playback: Playback,
    position: RangeInclusive<u64>,
}

impl Model {
    fn new(s: &Snapshot) -> Self {
        Self {
            list: s.playlist.unwrap(),
            order: s.tracks.iter().map(|t| t.id).collect(),
            current: None,
            mode: Mode::ListLoop,
            playback: Playback::Stopped,
            position: 0..=0,
        }
    }

    fn start(&mut self, id: TrackId) {
        self.current = Some(id);
        self.playback = Playback::Playing;
        self.position = 0..=DURATION_MS;
    }

    fn step(&mut self, forward: bool, skip: Option<TrackId>) {
        let mut order = self.order.clone();
        if !forward && self.current.is_some() {
            order.reverse();
        }
        let start = self.current.map_or(0, |current| {
            order.iter().position(|&id| id == current).unwrap() + 1
        });
        let wrap = if self.mode == Mode::ListLoop {
            &order[..start]
        } else {
            &[]
        };
        if let Some(&id) = order[start..]
            .iter()
            .chain(wrap)
            .find(|&&id| Some(id) != skip)
        {
            self.start(id);
        }
    }

    fn send(&mut self, player: &Player, action: Action) {
        let command = match action {
            Action::Play(i) => {
                self.start(self.order[i]);
                Command::Play(self.order[i])
            }
            Action::Toggle => {
                match self.playback {
                    Playback::Stopped => self.start(self.order[0]),
                    Playback::Playing => self.playback = Playback::Paused,
                    Playback::Paused => {
                        self.playback = Playback::Playing;
                        self.position = *self.position.start()..=DURATION_MS;
                    }
                }
                Command::Toggle
            }
            Action::Stop => {
                self.current = None;
                self.playback = Playback::Stopped;
                self.position = 0..=0;
                Command::Stop
            }
            Action::Seek(ms) => {
                self.position = match self.playback {
                    Playback::Stopped => 0..=0,
                    Playback::Playing => ms..=DURATION_MS,
                    Playback::Paused => ms..=ms,
                };
                Command::Seek(ms)
            }
            Action::Mode(mode) => {
                self.mode = mode;
                Command::SetMode(mode)
            }
            Action::Next | Action::Previous => {
                let forward = matches!(action, Action::Next);
                self.step(forward, None);
                if forward {
                    Command::Next
                } else {
                    Command::Previous
                }
            }
            Action::MoveToEnd(i) => {
                let id = self.order.remove(i);
                self.order.push(id);
                Command::MoveTo {
                    from: self.list,
                    to: self.list,
                    ids: vec![id],
                    before: None,
                }
            }
            Action::RemoveThenUndo(i) => {
                let id = self.order[i];
                player.send(Command::Remove(Some(self.list), vec![id]));
                self.check(player, Some(id));
                self.step(true, Some(id));
                player.send(Command::Next);
                self.check(player, Some(id));
                Command::UndoRemove
            }
        };
        player.send(command);
    }

    fn check(&mut self, player: &Player, removed: Option<TrackId>) {
        let s = checkpoint(player);
        let visible: Vec<_> = self
            .order
            .iter()
            .copied()
            .filter(|&id| Some(id) != removed)
            .collect();
        assert_eq!(s.tracks.iter().map(|t| t.id).collect::<Vec<_>>(), visible);
        assert_eq!(s.mode, self.mode);
        assert_eq!(s.playback, self.playback, "{}", s.status);
        assert_eq!(s.current.as_ref().map(|t| t.id), self.current);
        assert_eq!(s.playing_list, self.current.map(|_| self.list));
        assert_eq!(s.duration_ms, self.current.map_or(0, |_| DURATION_MS));
        assert!(
            self.position.contains(&s.position_ms),
            "实际位置 {}，预期 {:?}",
            s.position_ms,
            self.position
        );
        // 从播放切到暂停的瞬间无法预测准确位置，此后应保持不变，直到跳转或恢复。
        self.position = match self.playback {
            Playback::Playing => s.position_ms..=DURATION_MS,
            _ => s.position_ms..=s.position_ms,
        };
    }
}

fn fuzz_config() -> ProptestConfig {
    let mut config = ProptestConfig::default();
    if std::env::var_os("PROPTEST_CASES").is_none() {
        config.cases = 16;
    }
    config.failure_persistence = None;
    if config.rng_seed == RngSeed::Random {
        config.rng_seed = RngSeed::Fixed(rand::random());
    }
    eprintln!("PROPTEST_RNG_SEED={}", config.rng_seed);
    config
}

proptest! {
    #![proptest_config(fuzz_config())]
    #[test]
    #[ignore = "需要可用的音频输出设备"]
    fn playback_matches_model(batches in prop::collection::vec(prop::collection::vec(action(), 1..6), 1..12)) {
        let dir = tempfile::tempdir().unwrap();
        let (player, initial) = open(dir.path());
        let mut model = Model::new(&initial);
        for batch in batches {
            for action in batch {
                model.send(&player, action);
            }
            model.check(&player, None);
        }
    }
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn hundreds_of_switches_keep_the_final_paused_seek() {
    let dir = tempfile::tempdir().unwrap();
    let (player, initial) = open(dir.path());
    player.send(Command::Play(initial.tracks[1].id));
    const ROUNDS: usize = 173;
    for _ in 0..ROUNDS {
        player.send(Command::Previous);
        player.send(Command::Next);
        player.send(Command::Next);
    }
    player.send(Command::Toggle);
    for ms in 1200..=1500 {
        player.send(Command::Seek(ms));
    }
    let paused = checkpoint(&player);
    assert_eq!(paused.playback, Playback::Paused);
    assert_eq!(
        paused.current.as_ref().unwrap().id,
        initial.tracks[(1 + ROUNDS) % TRACKS].id
    );
    assert_eq!(paused.position_ms, 1500);
    player.send(Command::Toggle);
    let resumed = until(&player, |s| s.position_ms > 1500);
    assert_eq!(resumed.playback, Playback::Playing);
    assert_eq!(resumed.current, paused.current);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn shuffle_visits_every_track_once_per_round() {
    let dir = tempfile::tempdir().unwrap();
    let (player, initial) = open(dir.path());
    player.send(Command::SetMode(Mode::Shuffle));
    let mut previous = None;
    for _ in 0..3 {
        let mut remaining: Vec<_> = initial.tracks.iter().map(|t| t.id).collect();
        for _ in 0..TRACKS {
            player.send(Command::Next);
            let s = checkpoint(&player);
            assert_eq!(s.mode, Mode::Shuffle);
            assert_eq!(s.playback, Playback::Playing, "{}", s.status);
            let id = s.current.unwrap().id;
            assert_ne!(previous, Some(id));
            let index = remaining
                .iter()
                .position(|&t| t == id)
                .expect("本轮重复播放");
            remaining.remove(index);
            previous = Some(id);
        }
    }
}
