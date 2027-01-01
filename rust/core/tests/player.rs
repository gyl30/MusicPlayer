mod common;

use common::until;
use player_core::{CleanupScope, Command::*, Mode, Playback, Player, Snapshot, Theme};
use std::{
    fs,
    path::Path,
    thread,
    time::{Duration, Instant},
};
use tempfile::tempdir;

fn silence(path: &Path) {
    common::silence_frames(path, 8_000 * 12);
}

#[test]
fn idle_player_only_wakes_the_view_for_changes() {
    let dir = tempdir().unwrap();
    let player = Player::open(dir.path(), "idle").unwrap();
    let updates = player.updates();
    until(&player, |_| updates.try_recv().is_ok());
    thread::sleep(Duration::from_millis(1200));
    assert!(updates.is_empty());
    player.send(Mute);
    until(&player, |s| s.volume == 0 && updates.try_recv().is_ok());
}

#[test]
fn library_and_playlists_share_tracks_across_windows() {
    let dir = tempdir().unwrap();
    let a = dir.path().join("甲.WAV");
    let b = dir.path().join("乙.wav");
    silence(&a);
    silence(&b);
    let player = Player::open(dir.path(), "one").unwrap();
    let other = Player::open(dir.path(), "two").unwrap();
    other.send(Open(None));
    player.send(Create("列表 A".into()));
    player.send(Import(vec![a.clone(), b.clone(), a.clone()]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 2);
    assert_eq!(view.tracks[0].title, "甲");
    assert_eq!(view.tracks[0].duration_ms, 12000);
    let list = view.playlist.unwrap();
    let x = view.tracks[0].id;
    let y = view.tracks[1].id;
    player.send(MoveTo {
        from: list,
        to: list,
        ids: vec![y],
        before: Some(x),
    });
    until(&player, |s| s.tracks.first().is_some_and(|t| t.id == y));
    player.send(Search("甲".into()));
    let filtered = until(&player, |s| s.tracks.len() == 1);
    assert_eq!(filtered.tracks[0].id, x);
    player.send(Remove(Some(list), vec![x]));
    until(&player, |s| s.tracks.is_empty());
    let shared = until(&other, |s| s.tracks.len() == 2);
    assert_eq!(shared.playlists.last().unwrap().name, "列表 A");
    assert!(a.exists());
    other.send(Open(Some(list)));
    until(&other, |s| s.tracks.len() == 1 && s.tracks[0].id == y);
    player.send(Delete(list));
    until(&other, |s| s.playlist.is_none() && s.tracks.len() == 2);
}

#[test]
fn deleted_import_destination_never_falls_back_to_the_active_playlist() {
    let dir = tempdir().unwrap();
    let song = dir.path().join("拖入.wav");
    silence(&song);
    let player = Player::open(dir.path(), "drop").unwrap();
    let original = player.snapshot().playlist;
    player.send(Create("即将删除".into()));
    let target = until(&player, |s| s.playlists.len() == 2).playlist.unwrap();
    player.send(Open(original));
    player.send(Delete(target));
    player.send(ImportTo(Some(target), vec![song.clone()]));
    let view = until(&player, |s| s.status == "找不到歌单");
    assert_eq!(view.playlist, original);
    assert!(view.tracks.is_empty());
    player.send(ImportTo(None, vec![song]));
    let library = until(&player, |s| s.playlist.is_none() && s.tracks.len() == 1);
    assert!(library.tree[0].tracks.is_empty());
}

#[test]
fn playlist_import_reports_skipped_duplicates() {
    let dir = tempdir().unwrap();
    let a = dir.path().join("甲.wav");
    let b = dir.path().join("乙.wav");
    silence(&a);
    silence(&b);
    let player = Player::open(dir.path(), "import").unwrap();
    player.send(Import(vec![a.clone()]));
    until(&player, |s| !s.scanning && s.tracks.len() == 1);
    player.send(Import(vec![a.clone(), b.clone(), b]));
    let mixed = until(&player, |s| !s.scanning && s.tracks.len() == 2);
    assert_eq!(mixed.status, "已添加 1 首歌曲，跳过 2 首已存在的歌曲。");
    player.send(Import(vec![a.clone()]));
    until(&player, |s| s.status == "选择的歌曲已存在于当前歌单。");
    player.send(Create("另一歌单".into()));
    player.send(Import(vec![a]));
    let added = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    assert_eq!(added.status, "");
}

#[test]
fn library_rechecks_availability_when_reopened() {
    let dir = tempdir().unwrap();
    let wav = dir.path().join("重新挂载.wav");
    silence(&wav);
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Import(vec![wav.clone()]));
    let list = until(&player, |s| !s.scanning && s.tracks.len() == 1).playlist;
    for available in [true, false, true] {
        if available {
            silence(&wav);
        } else {
            fs::remove_file(&wav).unwrap();
        }
        player.send(Open(None));
        let view = until(&player, |s| s.playlist.is_none());
        assert_eq!(view.tracks[0].unavailable, !available);
        player.send(Open(list));
        until(&player, |s| s.playlist == list);
    }
}

#[test]
fn folder_import_orders_paths_naturally_and_skips_hidden_entries() {
    let dir = tempdir().unwrap();
    for folder in ["disc 2", "disc 10", ".cache"] {
        fs::create_dir(dir.path().join(folder)).unwrap();
    }
    let expected = ["b.WAV", "disc 2/a.wav", "disc 10/a.wav", "end.wav"];
    for name in expected
        .into_iter()
        .chain([".cache/skip.wav", ".hidden.wav"])
    {
        silence(&dir.path().join(name));
    }
    let player = Player::open(dir.path(), "folders").unwrap();
    player.send(Import(vec![dir.path().into()]));
    let state = until(&player, |s| !s.scanning && !s.tracks.is_empty());
    let paths: Vec<_> = state
        .tracks
        .iter()
        .map(|t| Path::new(&t.path).strip_prefix(dir.path()).unwrap())
        .collect();
    assert_eq!(paths, expected.map(Path::new));
}

#[test]
fn pending_files_recover_in_place_on_import_and_restart() {
    let dir = tempdir().unwrap();
    let broken = dir.path().join("broken.wav");
    let missing = dir.path().join("missing.wav");
    let valid = dir.path().join("valid.wav");
    fs::write(&broken, b"not audio").unwrap();
    silence(&valid);
    let player = Player::open(dir.path(), "pending").unwrap();
    player.send(Import(vec![broken.clone(), valid.clone(), missing.clone()]));
    let state = until(&player, |s| !s.scanning && !s.tracks.is_empty());
    let summary = |s: &Snapshot| {
        s.tracks
            .iter()
            .map(|t| (t.title.clone(), t.duration_ms))
            .collect::<Vec<_>>()
    };
    assert_eq!(
        summary(&state),
        [
            ("broken".into(), 0),
            ("valid".into(), 12000),
            ("missing".into(), 0)
        ]
    );
    let ids = |s: &Snapshot| s.tracks.iter().map(|t| t.id).collect::<Vec<_>>();
    silence(&missing);
    player.send(Import(vec![valid]));
    let repaired = until(&player, |s| !s.scanning && s.tracks[2].duration_ms == 12000);
    assert_eq!(ids(&state), ids(&repaired));
    assert_eq!(repaired.tracks[0].duration_ms, 0);
    assert_eq!(repaired.status, "选择的歌曲已存在于当前歌单。");
    drop(player);
    silence(&broken);
    let player = Player::open(dir.path(), "pending").unwrap();
    let restored = until(&player, |s| !s.scanning && s.tracks[0].duration_ms == 12000);
    assert_eq!(ids(&state), ids(&restored));
}

#[test]
fn recursive_import_and_cleanup_do_not_delete_files() {
    let dir = tempdir().unwrap();
    let child = dir.path().join("嵌套");
    fs::create_dir(&child).unwrap();
    let wav = child.join("test.wav");
    silence(&wav);
    fs::write(child.join("bad.mp3"), b"bad").unwrap();
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Import(vec![dir.path().into(), wav.clone()]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 2);
    assert_eq!(view.tracks[0].duration_ms, 0);
    player.send(Remove(
        view.playlist,
        view.tracks.iter().map(|t| t.id).collect(),
    ));
    until(&player, |s| s.tracks.is_empty());
    assert!(wav.is_file());
    player.send(Import(vec![wav.clone()]));
    until(&player, |s| s.tracks.len() == 1);
    fs::remove_file(wav).unwrap();
    player.send(PreviewCleanup(CleanupScope::Library));
    let preview = until(&player, |s| s.cleanup.is_some()).cleanup.unwrap();
    player.send(ConfirmCleanup(preview.id));
    player.send(Open(None));
    let remaining = until(&player, |s| s.playlist.is_none() && s.tracks.len() == 1);
    assert_eq!(remaining.tracks[0].file_name(), "bad.mp3");
    assert!(child.join("bad.mp3").is_file());
}

#[test]
fn cleanup_counts_entries_and_keeps_the_scope_across_page_changes() {
    let dir = tempdir().unwrap();
    let song = dir.path().join("双份.wav");
    let other = dir.path().join("曲库专用.wav");
    silence(&song);
    silence(&other);
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Import(vec![song.clone()]));
    let first = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    player.send(Create("第二个歌单".into()));
    let second = until(&player, |s| s.playlists.len() == 2);
    player.send(AddTo(second.playlist.unwrap(), vec![first.tracks[0].id]));
    player.send(Open(None));
    player.send(Import(vec![other.clone()]));
    until(&player, |s| !s.scanning && s.tracks.len() == 2);
    fs::remove_file(song).unwrap();
    fs::remove_file(other).unwrap();
    player.send(Open(first.playlist));
    player.send(Search("无匹配".into()));
    player.send(PreviewCleanup(CleanupScope::Playlists));
    let preview = until(&player, |s| s.cleanup.is_some()).cleanup.unwrap();
    assert!(preview.message.contains("2 条"));
    player.send(Open(None));
    player.send(Search(String::new()));
    player.send(ConfirmCleanup(preview.id));
    let kept = until(&player, |s| s.cleanup.is_none() && s.playlist.is_none());
    assert_eq!(kept.tracks.len(), 2);
    player.send(Open(first.playlist));
    let cleared = until(&player, |s| s.playlist == first.playlist);
    assert!(cleared.tree.iter().all(|list| list.tracks.is_empty()));
    player.send(PreviewCleanup(CleanupScope::Playlists));
    until(&player, |s| {
        s.cleanup.is_none() && s.status.contains("没有失效")
    });
}

#[test]
fn cleanup_preserves_playlist_entries_added_after_preview() {
    let dir = tempdir().unwrap();
    let song = dir.path().join("失效.wav");
    silence(&song);
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Import(vec![song.clone()]));
    let first = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let track = first.tracks[0].id;
    player.send(Create("第二个歌单".into()));
    let second = until(&player, |s| s.playlists.len() == 2);
    fs::remove_file(song).unwrap();

    player.send(PreviewCleanup(CleanupScope::Playlists));
    let preview = until(&player, |s| s.cleanup.is_some()).cleanup.unwrap();
    player.send(AddTo(second.playlist.unwrap(), vec![track]));
    player.send(ConfirmCleanup(preview.id));
    let result = until(&player, |s| s.cleanup.is_none());
    assert!(result.tree[0].tracks.is_empty());
    assert_eq!(result.tree[1].tracks.len(), 1);

    player.send(PreviewCleanup(CleanupScope::Library));
    let preview = until(&player, |s| s.cleanup.is_some()).cleanup.unwrap();
    player.send(AddTo(first.playlist.unwrap(), vec![track]));
    player.send(ConfirmCleanup(preview.id));
    let result = until(&player, |s| s.cleanup.is_none());
    assert!(result.tree.iter().all(|list| list.tracks.len() == 1));
}

#[test]
fn cleanup_rechecks_files_and_rejects_stale_confirmations() {
    let dir = tempdir().unwrap();
    let a = dir.path().join("失效.wav");
    let b = dir.path().join("恢复.wav");
    let c = dir.path().join("后来失效.wav");
    for file in [&a, &b, &c] {
        silence(file);
    }
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Import(vec![a.clone(), b.clone(), c.clone()]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 3);
    fs::remove_file(&a).unwrap();
    fs::remove_file(&b).unwrap();
    player.send(PreviewCleanup(CleanupScope::Playlists));
    let old = until(&player, |s| s.cleanup.is_some()).cleanup.unwrap();
    player.send(PreviewCleanup(CleanupScope::Library));
    let next = until(&player, |s| {
        s.cleanup.as_ref().is_some_and(|p| p.id != old.id)
    })
    .cleanup
    .unwrap();
    assert!(next.message.contains("2 个"));
    player.send(ConfirmCleanup(old.id));
    player.send(Open(None));
    let untouched = until(&player, |s| s.playlist.is_none());
    assert_eq!(untouched.cleanup, Some(next.clone()));
    assert_eq!(untouched.tracks.len(), 3);
    silence(&b);
    fs::remove_file(&c).unwrap();
    player.send(ConfirmCleanup(next.id));
    let result = until(&player, |s| s.cleanup.is_none());
    assert_eq!(result.tracks.len(), 2);
    assert!(result.tracks.iter().all(|t| t.path != a.to_str().unwrap()));
    fs::remove_file(&b).unwrap();
    player.send(ConfirmCleanup(next.id));
    player.send(Open(view.playlist));
    until(&player, |s| {
        s.playlist == view.playlist && s.tracks.len() == 2
    });
}

#[test]
fn session_is_durable_and_private_to_the_ui() {
    let dir = tempdir().unwrap();
    let player = Player::open(dir.path(), "one").unwrap();
    player.send(Volume(37));
    player.send(Mute);
    until(&player, |s| s.volume == 0);
    player.send(Mute);
    player.send(CycleTheme);
    player.send(CycleMode);
    drop(player);
    let restored = Player::open(dir.path(), "one").unwrap().snapshot();
    assert_eq!(
        (restored.volume, restored.theme, restored.mode),
        (37, Theme::Dark, Mode::SingleLoop)
    );
    let other = Player::open(dir.path(), "two").unwrap().snapshot();
    assert_eq!((other.volume, other.theme), (80, Theme::Light));
}

#[test]
fn dragging_volume_to_zero_remembers_the_last_committed_level() {
    let dir = tempdir().unwrap();
    let open = || Player::open(dir.path(), "drag").unwrap();
    let player = open();
    player.send(Volume(63));
    player.send(PreviewVolume(25));
    until(&player, |s| s.volume == 25);
    player.send(PreviewVolume(3));
    player.send(Volume(0));
    until(&player, |s| s.volume == 0);
    drop(player);

    let player = open();
    player.send(Mute);
    until(&player, |s| s.volume == 63);
    player.send(PreviewVolume(10));
    player.send(Volume(42));
    player.send(Mute);
    until(&player, |s| s.volume == 0);
    player.send(Mute);
    until(&player, |s| s.volume == 42);
}

fn saved_session(dir: &Path, ui: &str) -> serde_json::Value {
    let json: String = rusqlite::Connection::open(dir.join("library.sqlite3"))
        .unwrap()
        .query_row("SELECT state FROM sessions WHERE ui=?", [ui], |r| r.get(0))
        .unwrap();
    serde_json::from_str(&json).unwrap()
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn play_pause_seek_and_restore() {
    let dir = tempdir().unwrap();
    let saved = || saved_session(dir.path(), "test");
    let plays = || {
        rusqlite::Connection::open(dir.path().join("library.sqlite3"))
            .unwrap()
            .query_row("SELECT play_count FROM tracks", [], |r| r.get::<_, i64>(0))
            .unwrap()
    };
    let wav = dir.path().join("测试 音频.wav");
    silence(&wav);
    fs::write(wav.with_extension("lrc"), "[00:00]第一行\n[00:04]第二行").unwrap();
    let player = Player::open(dir.path(), "test").unwrap();
    player.send(Import(vec![wav]));
    let view = until(&player, |s| s.tracks.len() == 1);
    player.send(Play(view.tracks[0].id));
    until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms > 0
    });
    player.send(Toggle);
    for (position, line) in [(3749, 0), (3750, 1), (3600, 0)] {
        player.send(Seek(position));
        let paused = until(&player, |s| {
            s.playback == Playback::Paused && s.position_ms == position
        });
        assert_eq!(paused.line, Some(line), "暂停跳到 {position} 毫秒");
    }
    player.send(Seek(5100));
    until(&player, |s| {
        s.playback == Playback::Paused && s.position_ms == 5100 && s.line == Some(1)
    });
    assert_eq!(saved()["position_ms"], 5100);
    let updates = player.updates();
    until(&player, |_| updates.try_recv().is_ok());
    thread::sleep(Duration::from_millis(350));
    assert!(updates.is_empty());
    drop(player);
    let player = Player::open(dir.path(), "test").unwrap();
    player.send(Seek(10100));
    player.send(Volume(42));
    let s = until(&player, |s| s.volume == 42);
    assert_eq!(s.position_ms, 5100);
    assert_eq!(s.playback, Playback::Stopped);
    assert_eq!(plays(), 1);
    player.send(Toggle);
    until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms > 5100
    });
    assert_eq!(plays(), 2);
    player.send(Play(view.tracks[0].id));
    until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms < 3000
    });
    assert_eq!(saved()["position_ms"], 0);
    player.send(Stop);
    until(&player, |s| {
        s.playback == Playback::Stopped && s.position_ms == 0
    });
    assert!(saved()["current"].is_null());
    assert_eq!(saved()["position_ms"], 0);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn restored_position_uses_playback_duration_when_library_duration_is_missing() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("test.wav");
    silence(&path);
    let open = || Player::open(dir.path(), "duration").unwrap();
    let player = open();
    player.send(Import(vec![path]));
    let track = until(&player, |s| s.tracks.len() == 1).tracks[0].id;
    drop(player);

    // 模拟标签扫描未能给出时长，但播放解码器能读取时长的文件。
    rusqlite::Connection::open(dir.path().join("library.sqlite3"))
        .unwrap()
        .execute("UPDATE tracks SET duration=0", [])
        .unwrap();
    let player = open();
    player.send(Play(track));
    until(&player, |s| {
        s.playback == Playback::Playing && s.duration_ms == 12000
    });
    player.send(Toggle);
    player.send(Seek(5100));
    until(&player, |s| {
        s.playback == Playback::Paused && s.position_ms == 5100
    });
    drop(player);

    let restored = open().snapshot();
    assert_eq!((restored.position_ms, restored.duration_ms), (5100, 12000));
}

#[test]
fn move_preserves_existing_destination_and_rolls_back_on_conflict() {
    let tmp = tempdir().unwrap();
    let song = tmp.path().join("song.wav");
    silence(&song);
    let player = Player::open(tmp.path(), "move").unwrap();
    let target = player.snapshot().playlists[0].id;
    player.send(Create("源歌单".into()));
    player.send(Import(vec![song]));
    let s = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let track = s.tracks[0].id;
    player.send(MoveTo {
        from: s.playlist.unwrap(),
        to: target,
        ids: vec![track, -1],
        before: None,
    });
    player.send(CycleTheme);
    let rolled_back = until(&player, |s| s.theme == Theme::Dark);
    assert_eq!(rolled_back.tracks[0].id, track);
    player.send(AddTo(target, vec![track]));
    player.send(MoveTo {
        from: s.playlist.unwrap(),
        to: target,
        ids: vec![track],
        before: None,
    });
    until(&player, |s| s.tracks.is_empty());
    player.send(Open(Some(target)));
    let s = until(&player, |s| s.playlist == Some(target));
    assert_eq!(s.tracks.len(), 1);
    assert_eq!(s.tracks[0].id, track);
}

#[test]
#[ignore = "需要 FFmpeg 和可用的音频输出设备"]
fn decode_local_formats() {
    let tmp = tempdir().unwrap();
    let player = Player::open(tmp.path(), "formats").unwrap();
    for (index, (ext, codec)) in [
        ("mp3", "libmp3lame"),
        ("flac", "flac"),
        ("wav", "pcm_s16le"),
        ("m4a", "aac"),
        ("mp4", "aac"),
        ("ogg", "libvorbis"),
        ("webm", "libvorbis"),
        ("aac", "aac"),
    ]
    .into_iter()
    .enumerate()
    {
        let file = tmp.path().join(format!("音频.{ext}"));
        let status = std::process::Command::new("ffmpeg")
            .args([
                "-hide_banner",
                "-loglevel",
                "error",
                "-nostdin",
                "-f",
                "lavfi",
                "-i",
                "anullsrc=r=44100:cl=stereo",
                "-t",
                "8",
                "-c:a",
                codec,
            ])
            .arg(&file)
            .status()
            .unwrap();
        assert!(status.success(), "FFmpeg 未能生成 {ext} 静音样本");
        player.send(Import(vec![file]));
        let s = until(&player, |s| !s.scanning && s.tracks.len() == index + 1);
        let id = s.tracks.iter().find(|t| t.path.ends_with(ext)).unwrap().id;
        player.send(Play(id));
        until(&player, |s| {
            s.playback == Playback::Playing
                && s.current.as_ref().is_some_and(|t| t.id == id)
                && s.position_ms > 0
        });
        player.send(Stop);
        until(&player, |s| s.playback == Playback::Stopped);
    }
}

#[test]
fn playlist_tree_search_and_persisted_window() {
    let tmp = tempdir().unwrap();
    let player = Player::open(tmp.path(), "tree").unwrap();
    let initial = player.snapshot();
    assert_eq!(initial.window_size, (540, 740, false));
    assert_eq!(initial.tree[0].name, "默认列表");
    let first = initial.playlist.unwrap();
    let dir = tmp.path().join("不匹配目录");
    fs::create_dir(&dir).unwrap();
    let file = dir.join("标题 &amp;  歌手.wav");
    silence(&file);
    player.send(Import(vec![file]));
    let view = until(&player, |s| s.tracks.len() == 1);
    assert_eq!(view.tracks[0].title, "标题 & 歌手");
    player.send(Create("另一个歌单".into()));
    let list = until(&player, |s| s.tree.len() == 2).playlist.unwrap();
    player.send(AddTo(list, vec![view.tracks[0].id]));
    player.send(Search("不匹配目录".into()));
    let view = until(&player, |s| !s.query.is_empty());
    assert!(
        view.tree
            .iter()
            .all(|b| b.total == 1 && b.tracks.is_empty())
    );
    player.send(Open(None));
    let library = until(&player, |s| s.playlist.is_none());
    assert!(library.tracks.is_empty());
    assert!(library.tree.iter().all(|b| b.tracks.len() == 1));
    player.send(Open(Some(first)));
    let filtered = until(&player, |s| s.playlist == Some(first));
    assert!(filtered.tree.iter().all(|b| b.tracks.is_empty()));
    player.send(Search("WAV".into()));
    until(&player, |s| s.tree.iter().all(|b| b.tracks.len() == 1));
    player.send(Delete(first));
    player.send(Delete(list));
    player.send(Volume(41));
    player.send(Mute);
    player.send(WindowSize(300, 750, true));
    player.send(SetMode(Mode::Sequential));
    player.send(SetTheme(Theme::Mac));
    drop(player);
    let player = Player::open(tmp.path(), "tree").unwrap();
    let state = player.snapshot();
    assert_eq!(state.window_size, (340, 750, true));
    assert_eq!(
        (state.mode, state.theme, state.volume),
        (Mode::Sequential, Theme::Mac, 0)
    );
    assert_eq!(state.tree.len(), 1);
    assert_eq!(state.tree[0].id, list);
    player.send(Mute);
    until(&player, |s| s.volume == 41);
    assert_eq!(player_core::clock(3_661_000), "1:01:01");
    assert_eq!(player_core::clock(0), "0:00");
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn playback_follows_a_move_and_clears_on_playlist_deletion() {
    let tmp = tempdir().unwrap();
    let player = Player::open(tmp.path(), "queue").unwrap();
    let files = ["1.wav", "2.wav", "3.wav"].map(|name| tmp.path().join(name));
    for f in &files {
        silence(f);
    }
    player.send(Import(files.to_vec()));
    let state = until(&player, |s| s.tracks.len() == 3);
    let src = state.playlist.unwrap();
    let (first, second, last) = (state.tracks[0].id, state.tracks[1].id, state.tracks[2].id);
    player.send(Create("目标".into()));
    let dst = until(&player, |s| s.tree.len() == 2).playlist.unwrap();
    player.send(AddTo(dst, vec![last]));
    player.send(PlayIn(src, first));
    let state = until(&player, |s| s.playback == Playback::Playing);
    assert!(state.cover.is_some());
    player.send(MoveTo {
        from: src,
        to: dst,
        ids: vec![first],
        before: None,
    });
    player.send(Next);
    until(&player, |s| {
        s.current.as_ref().is_some_and(|t| t.id == last)
    });
    player.send(Delete(dst));
    until(&player, |s| {
        s.current.is_none() && s.cover.is_none() && s.playback == Playback::Stopped
    });
    player.send(PlayIn(src, second));
    player.send(Remove(Some(src), vec![second]));
    until(&player, |s| {
        s.tracks.len() == 1 && s.playback == Playback::Playing
    });
    player.send(Next);
    until(&player, |s| {
        s.current.as_ref().is_some_and(|t| t.id == last)
    });
    player.send(SetMode(Mode::Sequential));
    player.send(Toggle);
    player.send(Next);
    let state = until(&player, |s| s.playback == Playback::Paused);
    assert_eq!(state.current.unwrap().id, last);
    player.send(Stop);
    until(&player, |s| {
        s.current.is_none() && s.duration_ms == 0 && s.cover.is_none()
    });
}

#[test]
fn failed_playback_is_bounded_and_stop_cancels_retry() {
    let tmp = tempdir().unwrap();
    let wav = tmp.path().join("missing.wav");
    silence(&wav);
    let player = Player::open(tmp.path(), "errors").unwrap();
    player.send(Import(vec![wav.clone()]));
    let id = until(&player, |s| s.tracks.len() == 1).tracks[0].id;
    // 临时改为非音频扩展名，保留失效条目供重试。永久删除由目录同步用例覆盖。
    fs::rename(&wav, wav.with_extension("away")).unwrap();
    player.send(Play(id));
    until(&player, |s| s.status.contains("无法播放"));
    player.send(Stop);
    until(&player, |s| s.current.is_none());
    thread::sleep(Duration::from_millis(350));
    assert!(player.snapshot().current.is_none());
    player.send(Play(id));
    let stopped = until(&player, |s| s.status.contains("连续 5"));
    assert!(stopped.current.is_none());
}

#[test]
fn library_rescan_includes_hidden_tracks() {
    let dir = tempdir().unwrap();
    let path = dir.path().join("original.wav");
    silence(&path);
    let player = Player::open(dir.path(), "rescan").unwrap();
    player.send(Open(None));
    player.send(Import(vec![path.clone()]));
    until(&player, |s| s.tracks.len() == 1);
    player.send(Search("hidden".into()));
    until(&player, |s| s.tracks.is_empty());
    let mut wav = fs::read(&path).unwrap();
    wav.truncate(44 + 32000);
    wav[4..8].copy_from_slice(&32036_u32.to_le_bytes());
    wav[40..44].copy_from_slice(&32000_u32.to_le_bytes());
    fs::write(path, wav).unwrap();
    player.send(RescanLibrary);
    player.send(Search(String::new()));
    until(&player, |s| {
        s.tracks.first().is_some_and(|t| t.duration_ms == 2000)
    });
}

fn playing_middle_song(path: &Path) -> (Player, Snapshot) {
    let player = Player::open(path, "neighbors").unwrap();
    let files = ["1.wav", "2.wav", "3.wav"].map(|name| path.join(name));
    for file in &files {
        silence(file);
    }
    player.send(Import(files.to_vec()));
    let state = until(&player, |s| s.tracks.len() == 3);
    player.send(Play(state.tracks[1].id));
    until(&player, |s| s.playback == Playback::Playing);
    (player, state)
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn changing_mode_preserves_removed_track_neighbors() {
    for (mode, step, index) in [
        (SetMode(Mode::Sequential), Next, 2),
        (CycleMode, Previous, 0),
    ] {
        let tmp = tempdir().unwrap();
        let (player, state) = playing_middle_song(tmp.path());
        let current = state.tracks[1].id;
        player.send(Remove(state.playlist, vec![current]));
        player.send(mode);
        player.send(step);
        let next = until(&player, |s| {
            s.current.as_ref().is_some_and(|t| t.id != current)
        });
        assert_eq!(next.current.unwrap().id, state.tracks[index].id);
    }
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn removing_after_a_reorder_uses_the_latest_neighbors() {
    let tmp = tempdir().unwrap();
    let (player, state) = playing_middle_song(tmp.path());
    let (left, current, right) = (state.tracks[0].id, state.tracks[1].id, state.tracks[2].id);
    player.send(MoveTo {
        from: state.playlist.unwrap(),
        to: state.playlist.unwrap(),
        ids: vec![left],
        before: None,
    });
    player.send(Remove(state.playlist, vec![current]));
    player.send(Next);
    let next = until(&player, |s| {
        s.current.as_ref().is_some_and(|t| t.id != current)
    });
    assert_eq!(next.current.unwrap().id, right);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn library_play_uses_first_membership_without_switching_pages() {
    let dir = tempdir().unwrap();
    let files = ["1.wav", "2.wav", "3.wav"].map(|name| dir.path().join(name));
    for file in &files {
        silence(file);
    }
    let player = Player::open(dir.path(), "library").unwrap();
    let first = player.snapshot().playlist.unwrap();
    player.send(ImportTo(None, files.to_vec()));
    let state = until(&player, |s| s.tracks.len() == 3);
    let [a, b, c] = [0, 1, 2].map(|i| state.tracks[i].id);
    player.send(AddTo(first, vec![a, c]));
    player.send(Create("另一个歌单".into()));
    let second = until(&player, |s| s.playlists.len() == 2).playlist.unwrap();
    player.send(AddTo(second, vec![a]));
    player.send(Open(None));
    player.send(Search("1".into()));
    player.send(Play(a));
    let view = until(&player, |s| s.playback == Playback::Playing);
    assert_eq!(view.playlist, None);
    assert_eq!(view.playing_list, Some(first));
    player.send(Next);
    let next = until(&player, |s| s.current.as_ref().is_some_and(|t| t.id != a));
    assert_eq!(next.current.unwrap().id, c);
    player.send(Search(String::new()));
    player.send(Play(b));
    let free = until(&player, |s| s.current.as_ref().is_some_and(|t| t.id == b));
    assert_eq!(free.playing_list, None);
    player.send(Next);
    until(&player, |s| s.current.as_ref().is_some_and(|t| t.id == c));
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn automatic_skip_keeps_the_missing_file_notice() {
    let dir = tempdir().unwrap();
    let drive = dir.path().join("音乐盘");
    fs::create_dir(&drive).unwrap();
    let files = [drive.join("missing.wav"), dir.path().join("next.wav")];
    for file in &files {
        silence(file);
    }
    let player = Player::open(dir.path(), "skip").unwrap();
    player.send(Import(files.to_vec()));
    until(&player, |s| !s.scanning && s.tracks.len() == 2);
    fs::rename(drive, dir.path().join("离线")).unwrap();
    player.send(RefreshFolders);
    let state = until(&player, |s| s.status.contains("已刷新音乐库"));
    assert_eq!(state.tracks.len(), 2);
    assert_eq!(state.tracks[0].path, files[0].to_str().unwrap());
    player.send(Play(state.tracks[0].id));
    let next = until(&player, |s| s.playback == Playback::Playing);
    assert_eq!(next.current.unwrap().id, state.tracks[1].id);
    assert_eq!(
        saved_session(dir.path(), "skip")["current"],
        state.tracks[1].id
    );
    assert!(next.status.contains("missing.wav"), "{}", next.status);
    until(&player, |s| s.status.is_empty());
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn deleting_current_library_song_keeps_playback_and_queue() {
    let dir = tempdir().unwrap();
    let files = ["1.wav", "2.wav", "3.wav"].map(|name| dir.path().join(name));
    for file in &files {
        silence(file);
    }
    let player = Player::open(dir.path(), "library").unwrap();
    player.send(ImportTo(None, files.to_vec()));
    let state = until(&player, |s| s.tracks.len() == 3);
    let current = state.tracks[1].id;
    let next = state.tracks[2].id;
    player.send(SetMode(Mode::SingleLoop));
    player.send(Play(current));
    until(&player, |s| s.position_ms > 0);
    player.send(Remove(None, vec![current]));
    let removed = until(&player, |s| s.tracks.len() == 2);
    assert_eq!(removed.playback, Playback::Playing);
    assert_eq!(removed.current.unwrap().id, current);
    player.send(Toggle);
    player.send(Seek(11700));
    until(&player, |s| s.position_ms == 11700);
    player.send(Toggle);
    let repeated = until(&player, |s| {
        s.playback == Playback::Playing && (1..3000).contains(&s.position_ms)
    });
    assert_eq!(repeated.current.unwrap().id, current);
    player.send(Next);
    let advanced = until(&player, |s| {
        s.current.as_ref().is_some_and(|t| t.id != current)
    });
    assert_eq!(advanced.current.unwrap().id, next);
    assert_eq!(advanced.tracks.len(), 2);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn removing_current_song_follows_another_membership() {
    let dir = tempdir().unwrap();
    let (player, state) = playing_middle_song(dir.path());
    let first = state.tracks[0].id;
    let current = state.tracks[1].id;
    player.send(Create("另一个歌单".into()));
    let second = until(&player, |s| s.playlists.len() == 2).playlist.unwrap();
    player.send(AddTo(second, vec![current, first]));
    player.send(Toggle);
    player.send(Remove(state.playlist, vec![current]));
    let removed = until(&player, |s| s.tree[0].total == 2);
    assert_eq!(removed.playing_list, Some(second));
    assert_eq!(removed.playback, Playback::Paused);
    player.send(Next);
    let advanced = until(&player, |s| {
        s.current.as_ref().is_some_and(|t| t.id != current)
    });
    assert_eq!(advanced.current.unwrap().id, first);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn restoring_current_song_uses_first_playlist_and_preserves_browsing() {
    let dir = tempdir().unwrap();
    let (player, state) = playing_middle_song(dir.path());
    let current = state.tracks[1].id;
    player.send(Create("另一个歌单".into()));
    let second = until(&player, |s| s.playlists.len() == 2).playlist.unwrap();
    player.send(AddTo(second, vec![current]));
    player.send(PlayIn(second, current));
    until(&player, |s| {
        s.playing_list == Some(second) && s.playback == Playback::Playing
    });
    drop(player);
    let player = Player::open(dir.path(), "neighbors").unwrap();
    let restored = player.snapshot();
    assert_eq!(restored.playlist, Some(second));
    assert_eq!(restored.playing_list, state.playlist);
    assert_eq!(restored.playback, Playback::Stopped);
    player.send(Next);
    let advanced = until(&player, |s| s.playback == Playback::Playing);
    assert_eq!(advanced.current.unwrap().id, state.tracks[2].id);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn restoring_removed_playlist_song_uses_library_queue() {
    let dir = tempdir().unwrap();
    let (player, state) = playing_middle_song(dir.path());
    let current = state.tracks[1].id;
    player.send(Toggle);
    player.send(Seek(5100));
    player.send(Remove(state.playlist, vec![current]));
    until(&player, |s| s.tracks.len() == 2 && s.position_ms == 5100);
    drop(player);

    let player = Player::open(dir.path(), "neighbors").unwrap();
    let restored = player.snapshot();
    assert_eq!(restored.current.unwrap().id, current);
    assert_eq!(restored.position_ms, 5100);
    assert_eq!(restored.playing_list, None);
    player.send(Next);
    let next = until(&player, |s| s.playback == Playback::Playing);
    assert_eq!(next.current.unwrap().id, state.tracks[2].id);
}

#[test]
fn folders_watch_renames_and_keep_manual_removals() {
    let dir = tempdir().unwrap();
    let root = dir.path().join("专辑");
    fs::create_dir(&root).unwrap();
    let old = root.join("之前.wav");
    let new = root.join("之后.wav");
    let added = root.join("新增.WAV");
    silence(&old);
    silence(&root.join("未导入.wav"));
    let player = Player::open(dir.path(), "folder-test").unwrap();
    player.send(Import(vec![old.clone()]));
    let state = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let id = state.tracks[0].id;
    let list = state.playlist;
    player.send(Open(None));
    player.send(RefreshFolders);
    until(&player, |s| {
        s.status.contains("已刷新音乐库") && s.tracks.len() == 1
    });
    common::silence_frames(&old, 16_000);
    let updated = until(&player, |s| {
        s.tracks.len() == 1 && s.tracks[0].duration_ms == 2000
    });
    assert_eq!(updated.tracks[0].id, id);
    fs::rename(&old, &new).unwrap();
    silence(&added);
    let state = until(&player, |s| {
        s.tracks.len() == 2
            && s.tracks
                .iter()
                .any(|t| t.id == id && Path::new(&t.path) == new)
    });
    let extra = state.tracks.iter().find(|t| t.id != id).unwrap().id;
    player.send(Remove(None, vec![extra]));
    until(&player, |s| s.tracks.len() == 1);
    player.send(Open(list));
    until(&player, |s| {
        s.playlist == list && s.tracks.len() == 1 && s.tracks[0].id == id
    });
    drop(player);
    fs::rename(&new, &old).unwrap();
    let player = Player::open(dir.path(), "folder-test").unwrap();
    until(&player, |s| {
        s.tracks.len() == 1 && s.tracks[0].id == id && Path::new(&s.tracks[0].path) == old
    });
    player.send(Open(None));
    until(&player, |s| s.playlist.is_none() && s.tracks.len() == 1);
    fs::remove_file(&old).unwrap();
    until(&player, |s| s.tracks.is_empty());
    player.send(Open(list));
    until(&player, |s| s.playlist == list && s.tracks.is_empty());
    assert!(added.is_file());
}

#[test]
fn folders_detect_subdirectories_and_preserve_offline_drives() {
    let dir = tempdir().unwrap();
    let root = dir.path().join("音乐");
    fs::create_dir(&root).unwrap();
    let player = Player::open(dir.path(), "folder-test").unwrap();
    player.send(ImportTo(None, vec![root.clone()]));
    player.send(RefreshFolders);
    until(&player, |s| s.status.contains("已刷新音乐库"));
    let album = root.join("album");
    fs::create_dir(&album).unwrap();
    silence(&album.join("track.wav"));
    until(&player, |s| s.tracks.len() == 1);
    drop(player);
    fs::rename(root, dir.path().join("offline")).unwrap();
    let player = Player::open(dir.path(), "folder-test").unwrap();
    player.send(RefreshFolders);
    let state = until(&player, |s| s.status.contains("已刷新音乐库"));
    assert_eq!(state.tracks.len(), 1);
    assert!(state.status.contains("1 首暂不可用"));
    assert!(state.tracks[0].unavailable);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn seek_drag_belongs_to_the_playback_at_press_even_before_the_next_snapshot() {
    let dir = tempdir().unwrap();
    let files = [dir.path().join("a.wav"), dir.path().join("b.wav")];
    silence(&files[0]);
    common::silence_frames(&files[1], 8_000 * 8);
    let player = Player::open(dir.path(), "seek-drag").unwrap();
    player.send(Import(files.to_vec()));
    let tracks = until(&player, |s| !s.scanning && s.tracks.len() == 2).tracks;
    for (i, commands, expected) in [
        (0, vec![BeginSeek, Next, Toggle, CommitSeek(0.75)], 0),
        (1, vec![Next, BeginSeek, Toggle, CommitSeek(0.75)], 6000),
    ] {
        player.send(Play(tracks[0].id));
        for command in commands {
            player.send(command);
        }
        player.send(PreviewVolume(50 + i));
        let state = until(&player, |s| s.volume == 50 + i);
        assert_eq!(state.current_id(), Some(tracks[1].id));
        assert_eq!(state.playback, Playback::Paused);
        assert!(state.position_ms.abs_diff(expected) < 300);
    }
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn rapid_navigation_keeps_every_step_and_the_last_seek() {
    let dir = tempdir().unwrap();
    let files: Vec<_> = (0..7)
        .map(|n| dir.path().join(format!("{n}.wav")))
        .collect();
    for file in &files {
        silence(file);
    }
    let player = Player::open(dir.path(), "burst").unwrap();
    player.send(Import(files));
    let tracks = until(&player, |s| !s.scanning && s.tracks.len() == 7).tracks;
    player.send(Play(tracks[0].id));
    until(&player, |s| s.playback == Playback::Playing);
    let start = Instant::now();
    for _ in 0..35 {
        player.send(Next);
    }
    for _ in 0..3 {
        player.send(Previous);
    }
    player.send(Toggle);
    for ms in (100..=4000).step_by(100) {
        player.send(Seek(ms));
    }
    player.send(PreviewVolume(61));
    loop {
        let s = player.snapshot();
        if s.volume == 61 {
            assert_eq!(s.playback, Playback::Paused);
            assert_eq!(s.current.unwrap().id, tracks[4].id);
            assert_eq!(s.position_ms, 4000);
            break;
        }
        assert!(start.elapsed() < Duration::from_secs(8), "{}", s.status);
        std::thread::yield_now();
    }
    let elapsed = start.elapsed();
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    let starts: i64 = db
        .query_row("SELECT SUM(play_count) FROM tracks", [], |r| r.get(0))
        .unwrap();
    println!(
        "连续切歌与跳转微秒 {} 播放计数 {starts}",
        elapsed.as_micros()
    );
    assert_eq!(saved_session(dir.path(), "burst")["position_ms"], 4000);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn natural_advance_rechecks_the_playlist_after_an_external_removal() {
    let tmp = tempdir().unwrap();
    let (player, state) = playing_middle_song(tmp.path());
    let db = rusqlite::Connection::open(tmp.path().join("library.sqlite3")).unwrap();
    let [first, current, removed] = [0, 1, 2].map(|i| state.tracks[i].id);
    until(&player, |s| s.position_ms > 0);
    db.execute("PRAGMA foreign_keys=ON", []).unwrap();
    db.execute("DELETE FROM tracks WHERE id=?", [removed])
        .unwrap();
    player.send(Seek(11600));
    let after = until(&player, |s| {
        s.current.as_ref().is_none_or(|t| t.id != current)
    });
    assert_eq!(after.current.unwrap().id, first);
    assert_eq!(after.playback, Playback::Playing);
    assert!(after.position_ms < 2000);
    assert_eq!(after.tracks.len(), 2);
    until(&player, |s| s.position_ms > 0);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn changing_mode_replaces_the_preloaded_track_without_counting_it() {
    let tmp = tempdir().unwrap();
    let (player, state) = playing_middle_song(tmp.path());
    let current = state.tracks[1].id;
    let db = rusqlite::Connection::open(tmp.path().join("library.sqlite3")).unwrap();
    let counts = || {
        db.prepare("SELECT play_count FROM tracks ORDER BY id")
            .unwrap()
            .query_map([], |r| r.get::<_, i64>(0))
            .unwrap()
            .collect::<rusqlite::Result<Vec<_>>>()
            .unwrap()
    };
    until(&player, |s| s.position_ms > 0);
    player.send(SetMode(Mode::SingleLoop));
    player.send(Seek(11500));
    until(&player, |s| s.position_ms >= 11500);
    let repeated = until(&player, |s| (1..2000).contains(&s.position_ms));
    assert_eq!(repeated.current.unwrap().id, current);
    assert_eq!(counts(), [0, 1, 0]);
    player.send(SetMode(Mode::Sequential));
    player.send(Seek(11500));
    until(&player, |s| {
        s.current
            .as_ref()
            .is_some_and(|t| t.id == state.tracks[2].id)
    });
    assert_eq!(counts(), [0, 1, 1]);
    player.send(Seek(11500));
    until(&player, |s| {
        s.current.is_none() && s.playback == Playback::Stopped
    });
    assert_eq!(counts(), [0, 1, 1]);
}

#[test]
#[ignore = "需要可用的音频输出设备"]
fn natural_advance_skips_empty_and_truncated_tracks_after_a_short_clip() {
    let dir = tempdir().unwrap();
    let files = ["1.wav", "2.wav", "3.wav", "4.wav"].map(|name| dir.path().join(name));
    common::silence_frames(&files[0], 32);
    for file in &files[1..] {
        silence(file);
    }
    let player = Player::open(dir.path(), "short").unwrap();
    player.send(Import(files.to_vec()));
    let s = until(&player, |s| !s.scanning && s.tracks.len() == files.len());
    fs::write(&files[1], []).unwrap();
    fs::OpenOptions::new()
        .write(true)
        .open(&files[2])
        .unwrap()
        .set_len(24)
        .unwrap();
    player.send(SetMode(Mode::Sequential));
    player.send(Play(s.tracks[0].id));
    let last = until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms > 100
    });
    assert_eq!(last.current.unwrap().id, s.tracks[3].id);
    assert_eq!(
        saved_session(dir.path(), "short")["current"],
        s.tracks[3].id
    );
}
