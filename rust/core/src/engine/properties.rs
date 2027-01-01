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
    Move(usize, usize, usize, usize),
    Remove(usize, usize),
    Sort(usize),
    PrepareSearch,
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
        (0..3usize, 0..3usize, 0..10usize, 0..11usize)
            .prop_map(|(from, to, track, pos)| Edit::Move(from, to, track, pos)),
        (0..3usize, 0..10usize).prop_map(|(list, track)| Edit::Remove(list, track)),
        (0..3usize).prop_map(Edit::Sort),
        Just(Edit::PrepareSearch),
        any::<bool>().prop_map(Edit::Search),
        (0..4usize).prop_map(Edit::Theme),
        Just(Edit::CycleTheme),
        Just(Edit::CycleMode),
        any::<u8>().prop_map(Edit::Volume),
        Just(Edit::Mute),
        (0..20000u32, 0..20000u32, any::<bool>()).prop_map(|(w, h, m)| Edit::Resize(w, h, m)),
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
            Edit::Move(from, to, i, pos) if !self.lists[from].is_empty() => {
                let current = &self.lists[from];
                let id = current[i % current.len()];
                let before = self.lists[to].get(pos).copied();
                if from != to || before != Some(id) {
                    self.lists[from].retain(|x| *x != id);
                    let dest = &mut self.lists[to];
                    if !dest.contains(&id) {
                        let index = dest
                            .iter()
                            .position(|x| Some(*x) == before)
                            .unwrap_or(dest.len());
                        dest.insert(index, id);
                    }
                }
                Command::MoveTo {
                    from: playlists[from].id,
                    to: playlists[to].id,
                    ids: vec![id],
                    before,
                }
            }
            Edit::Remove(from, i) if !self.lists[from].is_empty() => {
                let at = i % self.lists[from].len();
                let id = self.lists[from].remove(at);
                Command::Remove(Some(playlists[from].id), vec![id])
            }
            Edit::Move(from, _, i, _) | Edit::Remove(from, i) => {
                self.command(Edit::Add(from, i), playlists, tracks)
            }
            Edit::Sort(list) => {
                self.lists[list].sort_by_key(|id| tracks.iter().position(|x| x == id));
                Command::Sort(playlists[list].id)
            }
            Edit::PrepareSearch => Command::PrepareSearch,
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
                self.volume = v.min(100);
                if v != 0 {
                    self.resume = self.volume;
                }
                Command::Volume(v)
            }
            Edit::Mute => {
                self.volume = if self.volume == 0 { self.resume } else { 0 };
                Command::Mute
            }
            Edit::Resize(w, h, m) => {
                self.size = (w.clamp(340, 16384), h.clamp(400, 16384), m);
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
        let ids = |songs: &[Arc<Track>]| songs.iter().map(|t| t.id).collect::<Vec<_>>();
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
            title: format!("曲目 {}", i + 1).into(),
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

proptest! {
    #![proptest_config(ProptestConfig::with_cases(16))]
    #[test]
    fn atomic_transfer_and_last_list(n in 1usize..32, fail_at in 0usize..32) {
        let dir = tempdir().unwrap();
        let mut db = Library::open(dir.path()).unwrap();
        let from = db.playlists().unwrap()[0].id;
        let to = db.create("通勤").unwrap();
        let songs = (0..n).map(|i| Track {
            path: format!("{i}.wav"), ..Default::default()
        }).collect::<Vec<_>>();
        db.import(Some(from), &songs).unwrap();
        db.import(Some(from), &songs).unwrap();
        let ids = |db: &Library, list| db.tracks(Some(list), Grouping::None).unwrap()
            .into_iter().map(|t| t.id).collect::<Vec<_>>();
        let original = ids(&db, from);
        prop_assert_eq!(original.len(), n);
        let mut bad = original.clone();
        bad.insert(fail_at % (n + 1), -1);
        prop_assert!(db.append(to, bad.clone()).is_err());
        prop_assert!(ids(&db, to).is_empty());
        prop_assert!(db.move_tracks(from, to, bad, None).is_err());
        drop(db);
        let db = Library::open(dir.path()).unwrap();
        prop_assert_eq!(ids(&db, from), original);
        prop_assert!(ids(&db, to).is_empty());
        db.delete(to).unwrap();
        prop_assert!(db.delete(from).is_err());
        prop_assert_eq!(db.playlists().unwrap()[0].id, from);
    }

    #[test]
    fn restored_state_stays_in_range(
        volume in any::<u8>(), resume in any::<u8>(),
        pos in any::<u64>(), length in 0u64..=i64::MAX as u64,
        w in any::<u32>(), h in any::<u32>(), maximized in any::<bool>()
    ) {
        let dir = tempdir().unwrap();
        let mut db = Library::open(dir.path()).unwrap();
        db.import(None, &[Track {
            path: "song.wav".into(), duration_ms: length, ..Default::default()
        }]).unwrap();
        let id = db.tracks(None, Grouping::None).unwrap()[0].id;
        let session = Session {
            current: Some(id), position_ms: pos, volume, unmuted: resume,
            window_size: (w,h,maximized), ..Default::default()
        };
        db.save("restore", &serde_json::to_string(&session).unwrap()).unwrap();
        let mut engine = Engine::new(db,"restore".into()).unwrap();
        let s = &engine.state;
        prop_assert_eq!(s.playback, Playback::Stopped);
        prop_assert_eq!(s.position_ms, pos.min(length));
        prop_assert_eq!(s.volume, volume.min(100));
        prop_assert_eq!(window_size(s.window_size), s.window_size);
        prop_assert_eq!(s.window_size.2, maximized);
        let mut audio = Output::default();
        if volume > 0 {
            engine.apply(Command::Mute, &mut audio).unwrap();
            prop_assert_eq!(engine.state.volume, 0);
        }
        engine.apply(Command::Mute, &mut audio).unwrap();
        let expected = if volume > 0 {volume} else if resume > 0 {resume} else {80};
        prop_assert_eq!(engine.state.volume, expected.min(100));
    }
}

#[test]
fn duplicate_addition_in_library_reports_no_change_but_playlist_copy_selects_target() -> Result<()>
{
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let first = db.playlists()?[0].id;
    let second = db.create("接收")?;
    let tracks = ["1.wav", "2.wav"].map(|path| Track {
        path: path.into(),
        ..Default::default()
    });
    db.import(Some(first), &tracks)?;
    let ids: Vec<_> = db
        .tracks(Some(first), Grouping::None)?
        .iter()
        .map(|t| t.id)
        .collect();
    let mut engine = Engine::new(db, "copy".into())?;
    let mut audio = Output::default();
    engine.apply(Command::Open(None), &mut audio)?;
    engine.apply(Command::AddTo(second, vec![ids[1]]), &mut audio)?;
    engine.apply(Command::AddTo(second, ids.clone()), &mut audio)?;
    assert!(engine.state.status.is_empty());
    assert!(
        engine
            .state
            .tracks
            .iter()
            .all(|t| t.playlist_names.as_deref() == Some("默认列表、接收"))
    );
    engine.apply(Command::AddTo(second, ids.clone()), &mut audio)?;
    assert_eq!(engine.state.status, "所选歌曲都已在该歌单中。");
    assert!(engine.state.transfer.is_none());
    engine.apply(Command::Open(Some(first)), &mut audio)?;
    let old = engine.state.clone();
    engine.apply(Command::AddTo(second, ids.clone()), &mut audio)?;
    let transfer = engine.state.new_transfer(&old).unwrap();
    assert_eq!(transfer.destination, second);
    assert_eq!(transfer.ids, ids);
    let order: Vec<_> = engine
        .db
        .tracks(Some(second), Grouping::None)?
        .iter()
        .map(|t| t.id)
        .collect();
    assert_eq!(order, [ids[1], ids[0]]);
    Ok(())
}

#[test]
fn locate_clears_filters_and_keeps_the_playback_source_and_position() -> Result<()> {
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let list = db.playlists()?[0].id;
    db.import(
        Some(list),
        &[Track {
            path: "song.wav".into(),
            duration_ms: 5000,
            ..Default::default()
        }],
    )?;
    let track = db.tracks(None, Grouping::None)?[0].clone();
    let mut engine = Engine::new(db, "locate".into())?;
    let mut audio = Output::default();
    engine.state.current = Some(track.clone());
    engine.state.position_ms = 3100;
    for queue in [Some(list), None] {
        engine.state.playing_list = queue;
        engine.apply(Command::Open(queue.is_none().then_some(list)), &mut audio)?;
        engine.apply(Command::Search("无匹配".into()), &mut audio)?;
        assert!(engine.state.tracks.is_empty());
        let old = engine.state.clone();
        engine.apply(Command::LocateCurrent, &mut audio)?;
        let s = &engine.state;
        assert!(s.reveal_current(&old));
        assert_eq!(
            (s.playlist, s.playing_list, s.position_ms),
            (queue, queue, 3100)
        );
        assert!(s.query.is_empty());
        assert_eq!(s.tracks[0].id, track.id);
    }
    Ok(())
}

#[test]
fn restored_song_follows_remaining_membership_or_stops() -> Result<()> {
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let first = db.playlists()?[0].id;
    let second = db.create("另一歌单")?;
    db.import(
        Some(first),
        &[Track {
            path: "song.wav".into(),
            duration_ms: 5000,
            ..Default::default()
        }],
    )?;
    let id = db.tracks(None, Grouping::None)?[0].id;
    db.append(second, vec![id])?;
    let session = Session {
        current: Some(id),
        queue: Some(first),
        position_ms: 3100,
        ..Default::default()
    };
    db.save("restore", &serde_json::to_string(&session)?)?;
    let open = || Engine::new(Library::open(dir.path())?, "restore".into());
    let mut live = open()?;
    let mut audio = Output::default();
    live.apply(Command::Search("无匹配".into()), &mut audio)?;
    live.apply(Command::Remove(Some(first), vec![id]), &mut audio)?;
    for s in [&live.state, &open()?.state] {
        assert_eq!(s.playing_list, Some(second));
        assert_eq!(s.position_ms, 3100);
    }
    db.remove(Some(second), &[id])?;
    live.maintain(&mut audio)?;
    for s in [&live.state, &open()?.state] {
        assert!(s.current.is_none());
        assert!(s.playing_list.is_none());
        assert_eq!((s.position_ms, s.duration_ms), (0, 0));
    }
    assert!(db.get(id)?.is_some());
    Ok(())
}

#[test]
fn reloading_and_restoring_agree_after_another_window_deletes_a_playlist() {
    let dir = tempdir().unwrap();
    let mut db = Library::open(dir.path()).unwrap();
    let source = db.playlists().unwrap()[0].id;
    let other = db.create("保留").unwrap();
    db.import(
        Some(source),
        &[Track {
            path: "song.wav".into(),
            duration_ms: 5000,
            ..Default::default()
        }],
    )
    .unwrap();
    let id = db.tracks(None, Grouping::None).unwrap()[0].id;
    for (ui, queue, playlist) in [
        ("source", Some(source), Some(other)),
        ("library", None, Some(source)),
    ] {
        let session = Session {
            current: Some(id),
            queue,
            playlist,
            position_ms: 3100,
            ..Default::default()
        };
        db.save(ui, &serde_json::to_string(&session).unwrap())
            .unwrap();
    }
    let open = |ui: &str| Engine::new(Library::open(dir.path()).unwrap(), ui.into()).unwrap();
    let mut live = open("source");
    let mut audio = Output::default();
    db.delete(source).unwrap();
    live.apply(Command::Rename(other, "改名".into()), &mut audio)
        .unwrap();
    for s in [&live.state, &open("source").state] {
        assert_eq!(s.playlist, Some(other));
        assert!(s.playing_list.is_none());
        assert!(s.current.is_none());
        assert_eq!((s.position_ms, s.duration_ms), (0, 0));
    }
    let mut library = open("library");
    assert!(library.state.playlist.is_none());
    assert_eq!(library.state.current.as_ref().unwrap().id, id);
    assert_eq!(library.state.position_ms, 3100);
    db.remove(None, &[id]).unwrap();
    library.maintain(&mut audio).unwrap();
    for s in [&library.state, &open("library").state] {
        assert!(s.current.is_none());
        assert_eq!((s.position_ms, s.duration_ms), (0, 0));
    }
}

#[test]
fn offline_drive_only_changes_the_library_view() -> Result<()> {
    let dir = tempdir()?;
    let song = dir.path().join("断线.wav");
    let mut db = Library::open(dir.path())?;
    let list = db.playlists()?[0].id;
    db.import(
        Some(list),
        &[Track {
            path: song.to_str().unwrap().into(),
            title: "断线".into(),
            ..Track::default()
        }],
    )?;
    let mut engine = Engine::new(db, "offline".into())?;
    let mut audio = Output::default();
    engine.apply(Command::Search("断".into()), &mut audio)?;
    let tree = engine.state.tree.clone();
    let mut offline = folders::Changes::default();
    offline.unavailable.insert(engine.state.tracks[0].id);
    engine.sync_folders(offline, &mut audio)?;
    assert!(Arc::ptr_eq(&tree, &engine.state.tree));
    assert_eq!(engine.state.tracks.len(), 1);
    let id = engine.state.tracks[0].id;
    engine.apply(Command::Open(None), &mut audio)?;
    assert!(engine.state.tracks[0].unavailable);

    std::fs::write(&song, [])?;
    let mut stale = folders::Changes::default();
    stale.before.push_str("stale");
    assert!(!engine.sync_folders(stale, &mut audio)?);
    assert!(engine.state.tracks[0].unavailable);
    engine.sync_folders(folders::Changes::default(), &mut audio)?;
    assert_eq!(engine.state.tracks[0].id, id);
    assert!(!engine.state.tracks[0].unavailable);
    assert_eq!(engine.state.query, "断");
    Ok(())
}

#[test]
fn opening_library_includes_playlists_imported_by_another_window() -> Result<()> {
    let dir = tempdir()?;
    let mut reader = Engine::new(Library::open(dir.path())?, "reader".into())?;
    let mut writer = Library::open(dir.path())?;
    let list = writer.create("其他窗口")?;
    writer.import(
        Some(list),
        &[Track {
            path: "new.wav".into(),
            ..Default::default()
        }],
    )?;
    reader.apply(Command::Open(None), &mut Output::default())?;
    let view = &reader.state;
    assert_eq!(view.tracks.len(), 1);
    assert!(view.playlists.iter().any(|item| item.id == list));
    let branch = view.tree.iter().find(|branch| branch.id == list).unwrap();
    assert_eq!(branch.tracks[0].id, view.tracks[0].id);
    Ok(())
}

#[test]
fn undo_is_single_use_and_expires_without_a_playback_tick() -> Result<()> {
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let list = db.playlists()?[0].id;
    let tracks: Vec<_> = (0..3)
        .map(|i| Track {
            path: format!("{i}.wav"),
            ..Track::default()
        })
        .collect();
    db.import(Some(list), &tracks)?;
    let mut engine = Engine::new(db, "undo".into())?;
    let mut audio = Output::default();
    for id in [1, 2, 99] {
        engine.apply(Command::Remove(Some(list), vec![id]), &mut audio)?;
    }
    engine.apply(Command::UndoRemove, &mut audio)?;
    engine.apply(Command::UndoRemove, &mut audio)?;
    assert!(!engine.db.contains(list, 1)? && engine.db.contains(list, 2)?);
    engine.apply(Command::Remove(None, vec![3]), &mut audio)?;
    engine.removal.as_mut().unwrap().until = Instant::now();
    engine.apply(Command::UndoRemove, &mut audio)?;
    assert!(engine.db.get(3)?.is_none());
    engine.maintain(&mut audio)?;
    assert!(engine.removal.is_none());
    Ok(())
}

#[test]
fn filtered_playlist_edits_keep_both_branches_in_order_after_undo() -> Result<()> {
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let first = db.playlists()?[0].id;
    let second = db.create("另一歌单")?;
    let tracks = ["Blue 3", "Red", "Blue 1", "Blue 2"].map(|title| Track {
        path: format!("{title}.wav"),
        title: title.into(),
        ..Track::default()
    });
    db.import(Some(first), &tracks)?;
    let mut engine = Engine::new(db, "edit".into())?;
    let mut audio = Output::default();
    let visible =
        |s: &Snapshot, i: usize| s.tree[i].tracks.iter().map(|t| t.id).collect::<Vec<_>>();
    engine.apply(Command::Search("blue".into()), &mut audio)?;
    let ids = visible(&engine.state, 0);
    engine.apply(
        Command::MoveTo {
            from: first,
            to: second,
            ids: ids[..2].to_vec(),
            before: None,
        },
        &mut audio,
    )?;
    assert_eq!(visible(&engine.state, 0), [ids[2]]);
    assert_eq!(visible(&engine.state, 1), ids[..2]);
    engine.apply(Command::Sort(second), &mut audio)?;
    assert_eq!(visible(&engine.state, 1), [ids[1], ids[0]]);
    engine.apply(Command::Remove(Some(second), vec![ids[1]]), &mut audio)?;
    assert_eq!(visible(&engine.state, 1), [ids[0]]);
    engine.apply(Command::UndoRemove, &mut audio)?;
    assert_eq!(visible(&engine.state, 1), [ids[1], ids[0]]);
    assert_eq!(engine.state.tree[0].total, 2);
    Ok(())
}

#[test]
fn local_edit_picks_up_external_changes_before_the_next_maintenance_tick() -> Result<()> {
    let dir = tempdir()?;
    let db = Library::open(dir.path())?;
    let first = db.playlists()?[0].id;
    let mut engine = Engine::new(db, "edit".into())?;
    let mut other = Library::open(dir.path())?;
    let second = other.create("其他窗口")?;
    other.import(
        Some(second),
        &[Track {
            path: "other.wav".into(),
            ..Track::default()
        }],
    )?;
    let id = other.tracks(Some(second), Grouping::None)?[0].id;
    engine.apply(Command::AddTo(first, vec![id]), &mut Output::default())?;
    assert_eq!(engine.state.tree.len(), 2);
    assert_eq!(engine.state.tree[1].name, "其他窗口");
    for branch in engine.state.tree.iter() {
        assert_eq!(branch.tracks[0].id, id);
    }
    Ok(())
}

#[test]
#[ignore = "需要 FFmpeg 和音频输出"]
fn removing_tracks_during_handoff() -> Result<()> {
    let dir = tempdir()?;
    let mut db = Library::open(dir.path())?;
    let list = db.playlists()?[0].id;
    let wav = dir.path().join("1.wav");
    assert!(
        std::process::Command::new("ffmpeg")
            .args(["-v", "error", "-f", "lavfi", "-i", "anullsrc=d=1"])
            .arg(&wav)
            .status()?
            .success()
    );
    let tracks = [1, 2, 3].map(|i| Track {
        path: dir
            .path()
            .join(format!("{i}.wav"))
            .to_string_lossy()
            .into_owned(),
        ..Default::default()
    });
    for track in &tracks[1..] {
        std::fs::copy(&wav, &track.path)?;
    }
    db.import(Some(list), &tracks)?;
    let songs = db.tracks(Some(list), Grouping::None)?;
    let other = db.create("另一歌单")?;
    let next = &songs[1];
    db.append(other, vec![next.id])?;
    let mut engine = Engine::new(db, "handoff".into())?;
    let mut audio = Output::default();
    for (scope, remove, keep_next) in [
        (Some(other), next.id, true),
        (None, songs[2].id, true),
        (None, next.id, false),
    ] {
        engine.apply(Command::PlayIn(list, songs[0].id), &mut audio)?;
        engine.prepare_next(&mut audio);
        engine.apply(Command::Normalize(Normalization::Off), &mut audio)?;
        let lock = rusqlite::Connection::open(dir.path().join("library.sqlite3"))?;
        lock.execute_batch("BEGIN IMMEDIATE")?;
        let ended = audio.ended().clone();
        let release = std::thread::spawn(move || {
            ended.recv_timeout(Duration::from_secs(3)).unwrap();
            lock.execute_batch("ROLLBACK").unwrap();
        });
        engine.apply(Command::Remove(scope, vec![remove]), &mut audio)?;
        release.join().unwrap();
        let promoted = audio.promote(next.id, Path::new(&next.path));
        assert_eq!(promoted.is_some(), keep_next, "{scope:?} {remove}");
    }
    Ok(())
}
