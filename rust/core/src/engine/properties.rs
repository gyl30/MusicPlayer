//! 用内存中的歌单和设置作为独立预期。每条序列都使用新的 SQLite 曲库。
use super::*;
use proptest::prelude::*;
use tempfile::tempdir;

const THEMES: [Theme; 4] = [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac];
const MODES: [Mode; 4] = [
    Mode::ListLoop,
    Mode::SingleLoop,
    Mode::Shuffle,
    Mode::Sequential,
];

#[derive(Clone, Debug)]
enum Edit {
    Open(usize),
    Add(usize, usize),
    Move(usize, usize, usize),
    Remove(usize),
    Sort,
    Search(bool),
    Theme(usize),
    CycleTheme,
    CycleMode,
    Volume(u8),
    Mute,
    Resize(u32, u32, bool),
}

fn edit() -> impl Strategy<Value = Edit> {
    prop_oneof![
        (0..3usize).prop_map(Edit::Open),
        (0..3usize, 0..10usize).prop_map(|(list, track)| Edit::Add(list, track)),
        (0..3usize, 0..10usize, 0..11usize)
            .prop_map(|(list, track, pos)| Edit::Move(list, track, pos)),
        (0..10usize).prop_map(Edit::Remove),
        Just(Edit::Sort),
        any::<bool>().prop_map(Edit::Search),
        (0..4usize).prop_map(Edit::Theme),
        Just(Edit::CycleTheme),
        Just(Edit::CycleMode),
        (0..=100u8).prop_map(Edit::Volume),
        Just(Edit::Mute),
        (340..=1600u32, 400..=1000u32, any::<bool>()).prop_map(|(w, h, m)| Edit::Resize(w, h, m)),
    ]
}

#[derive(Debug)]
struct Model {
    lists: [Vec<TrackId>; 3],
    active: usize,
    filtered: bool,
    theme: usize,
    mode: usize,
    volume: u8,
    resume: u8,
    size: (u32, u32, bool),
}

impl Model {
    fn command(&mut self, edit: Edit, playlists: &[Playlist], tracks: &[TrackId]) -> Command {
        let current = &self.lists[self.active];
        match edit {
            Edit::Open(i) => {
                self.active = i;
                Command::Open(Some(playlists[i].id))
            }
            Edit::Add(list, i) => {
                let id = tracks[i];
                if !self.lists[list].contains(&id) {
                    self.lists[list].push(id);
                }
                Command::AddTo(playlists[list].id, vec![id])
            }
            Edit::Move(to, i, pos) if !current.is_empty() => {
                let id = current[i % current.len()];
                let before = self.lists[to].get(pos).copied();
                if self.active != to || before != Some(id) {
                    self.lists[self.active].retain(|x| *x != id);
                    let dest = &mut self.lists[to];
                    if !dest.contains(&id) {
                        let index = dest
                            .iter()
                            .position(|x| Some(*x) == before)
                            .unwrap_or(dest.len());
                        dest.insert(index, id);
                    }
                }
                Command::MoveTo(playlists[to].id, vec![id], before)
            }
            Edit::Remove(i) if !current.is_empty() => {
                let at = i % current.len();
                let id = self.lists[self.active].remove(at);
                Command::Remove(vec![id])
            }
            // 空歌单没有可拖动或移除的行，改为从曲库添加一首。
            Edit::Move(_, i, _) | Edit::Remove(i) => {
                self.command(Edit::Add(self.active, i), playlists, tracks)
            }
            Edit::Sort => {
                self.lists[self.active].sort_by_key(|id| tracks.iter().position(|x| x == id));
                Command::Sort
            }
            Edit::Search(on) => {
                self.filtered = on;
                Command::Search(if on { "  BLUE  ".into() } else { String::new() })
            }
            Edit::Theme(i) => {
                self.theme = i;
                Command::SetTheme(THEMES[i])
            }
            Edit::CycleTheme => {
                self.theme = (self.theme + 1) % THEMES.len();
                Command::CycleTheme
            }
            Edit::CycleMode => {
                self.mode = (self.mode + 1) % MODES.len();
                Command::CycleMode
            }
            Edit::Volume(v) => {
                self.volume = v;
                if v != 0 {
                    self.resume = v;
                }
                Command::Volume(v)
            }
            Edit::Mute => {
                self.volume = if self.volume == 0 { self.resume } else { 0 };
                Command::Mute
            }
            Edit::Resize(w, h, m) => {
                self.size = (w, h, m);
                Command::WindowSize(w, h, m)
            }
        }
    }

    fn check(&self, s: &Snapshot, playlists: &[Playlist], tracks: &[TrackId]) {
        assert_eq!(s.playlist, Some(playlists[self.active].id));
        assert_eq!(
            (s.theme, s.mode, s.volume, s.window_size),
            (THEMES[self.theme], MODES[self.mode], self.volume, self.size)
        );
        assert_eq!(s.tree.len(), self.lists.len());
        let ids = |songs: &[Track]| songs.iter().map(|t| t.id).collect::<Vec<_>>();
        for (i, list) in self.lists.iter().enumerate() {
            let branch = &s.tree[i];
            assert_eq!((branch.id, branch.total), (playlists[i].id, list.len()));
            let visible: Vec<_> = list
                .iter()
                .copied()
                .filter(|id| !self.filtered || tracks.iter().step_by(2).any(|x| x == id))
                .collect();
            assert_eq!(ids(&branch.tracks), visible);
            if self.active == i {
                assert_eq!(ids(&s.tracks), visible);
            }
        }
    }
}

fn check_trace(actions: Vec<Edit>) {
    let dir = tempdir().unwrap();
    let mut db = Library::open(dir.path()).unwrap();
    db.create("通勤").unwrap();
    db.create("周末").unwrap();
    let playlists = db.playlists().unwrap();
    let songs = (0..10)
        .map(|i| Track {
            title: format!("曲目 {}", i + 1),
            artist: if i % 2 == 0 {
                "Blue".into()
            } else {
                "Red".into()
            },
            path: format!("{i}.wav"),
            ..Default::default()
        })
        .collect::<Vec<_>>();
    db.import(Some(playlists[0].id), &songs).unwrap();
    let tracks = db
        .tracks(Some(playlists[0].id), Grouping::None)
        .unwrap()
        .into_iter()
        .map(|t| t.id)
        .collect::<Vec<_>>();
    let mut model = Model {
        lists: [tracks.clone(), vec![], vec![]],
        active: 0,
        filtered: false,
        theme: 0,
        mode: 0,
        volume: 80,
        resume: 80,
        size: (540, 740, false),
    };
    let mut engine = Engine::new(db, "trace".into()).unwrap();
    let mut audio = Output::default();
    for action in actions {
        let command = model.command(action, &playlists, &tracks);
        engine.apply(command, &mut audio).unwrap();
        model.check(&engine.state, &playlists, &tracks);
    }
    engine.save().unwrap();
    drop(engine);
    model.filtered = false;
    let mut restored = Engine::new(Library::open(dir.path()).unwrap(), "trace".into()).unwrap();
    model.check(&restored.state, &playlists, &tracks);
    for _ in 0..2 {
        restored
            .apply(model.command(Edit::Mute, &playlists, &tracks), &mut audio)
            .unwrap();
        model.check(&restored.state, &playlists, &tracks);
    }
}

proptest! {
    // 每组都写入并重开 SQLite 文件。长测用 PROPTEST_CASES 增加组数。
    #![proptest_config(ProptestConfig::with_cases(16))]
    #[test]
    fn playlist_and_session_trace(actions in prop::collection::vec(edit(), 1..65)) {
        check_trace(actions);
    }
}
