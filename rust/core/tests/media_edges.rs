mod common;

use common::{silence_frames, until};
use lofty::{
    config::WriteOptions,
    iff::wav::RiffInfoList,
    tag::{Accessor, TagExt},
};
use player_core::{Command::*, Playback, Player};
use std::{
    fs,
    io::{Seek as _, SeekFrom, Write},
};

#[test]
fn malformed_metadata_keeps_text_safe_for_display() {
    let dir = tempfile::tempdir().unwrap();
    let file = dir.path().join("备用标题.wav");
    silence_frames(&file, 8000);
    let mut tags = RiffInfoList::default();
    tags.set_title(" \0 \t".into());
    tags.set_artist("甲\0乙".into());
    tags.set_album(" A\n&amp;\t B ".into());
    tags.save_to_path(&file, WriteOptions::default()).unwrap();
    let player = Player::open(dir.path(), "tags").unwrap();
    player.send(Import(vec![file]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let song = &view.tracks[0];
    assert_eq!(
        (
            song.title.as_str(),
            song.artist.as_str(),
            song.album.as_str()
        ),
        ("备用标题", "甲 乙", "A & B")
    );
    assert_eq!(song.duration_ms, 1000);
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    let stored: String = db
        .query_row("SELECT artist FROM tracks", [], |row| row.get(0))
        .unwrap();
    assert_eq!(stored, "甲 乙");
}

#[test]
fn legacy_tags_are_displayable_without_rewriting_the_library() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("旧曲.wav");
    silence_frames(&path, 8000);
    let player = Player::open(dir.path(), "legacy").unwrap();
    player.send(Import(vec![path]));
    until(&player, |s| !s.scanning && s.tracks.len() == 1);
    drop(player);
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    db.execute(
        "UPDATE tracks SET title=?,artist=?,album=?",
        ["旧\0曲", "甲\0乙", "A\0B"],
    )
    .unwrap();
    let player = Player::open(dir.path(), "legacy").unwrap();
    let s = player.snapshot();
    let song = &s.tracks[0];
    assert_eq!(song.title, "旧 曲");
    assert_eq!(song.artist, "甲 乙");
    assert_eq!(song.album, "A B");
    let stored: String = db
        .query_row("SELECT title FROM tracks", [], |row| row.get(0))
        .unwrap();
    assert_eq!(stored, "旧\0曲");
}

#[test]
#[ignore = "需要支持稀疏文件的文件系统和音频输出设备"]
fn long_recording_seeks_past_two_gib_and_back() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("长录音.wav");
    silence_frames(&path, 0);
    let seconds = 48_u32 * 3600;
    let bytes = seconds * 16000;
    let mut wav = fs::OpenOptions::new().write(true).open(&path).unwrap();
    wav.seek(SeekFrom::Start(4)).unwrap();
    wav.write_all(&(bytes + 36).to_le_bytes()).unwrap();
    wav.seek(SeekFrom::Start(40)).unwrap();
    wav.write_all(&bytes.to_le_bytes()).unwrap();
    wav.set_len(u64::from(bytes) + 44).unwrap();
    drop(wav);

    let player = Player::open(dir.path(), "long").unwrap();
    player.send(Import(vec![path]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let duration = u64::from(seconds) * 1000;
    assert_eq!(view.tracks[0].duration_ms, duration);
    player.send(Play(view.tracks[0].id));
    let started = until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms > 0
    });
    assert_eq!(started.duration_ms, duration);
    for target in [duration - 10000, 2000] {
        player.send(Seek(target));
        until(&player, |s| {
            s.playback == Playback::Playing && (target + 1..target + 5000).contains(&s.position_ms)
        });
    }
}

#[test]
#[ignore = "需要音频输出设备"]
fn replay_after_atomic_replacement_opens_the_new_recording() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("录音.wav");
    silence_frames(&path, 8000 * 12);
    let player = Player::open(dir.path(), "replace").unwrap();
    player.send(Import(vec![path.clone()]));
    let view = until(&player, |s| !s.scanning && s.tracks.len() == 1);
    let id = view.tracks[0].id;
    player.send(Play(id));
    let before = until(&player, |s| {
        s.playback == Playback::Playing && s.position_ms > 0
    });
    assert_eq!(before.duration_ms, 12000);
    let new = dir.path().join("替换.tmp");
    silence_frames(&new, 8000 * 4);
    fs::rename(new, &path).unwrap();
    fs::write(path.with_extension("lrc"), "[00:00]前\0后<00:01>尾").unwrap();
    player.send(RescanLibrary);
    let updated = until(&player, |s| !s.scanning && s.tracks[0].duration_ms == 4000);
    assert_eq!(updated.tracks[0].id, id);
    player.send(Play(id));
    let replay = until(&player, |s| {
        s.playback == Playback::Playing && s.duration_ms == 4000 && s.position_ms > 0
    });
    assert_eq!(replay.current.unwrap().id, id);
    assert_eq!(replay.lyrics[0].text, "前 后尾");
    assert_eq!(&*replay.lyrics[0].cues, &[(1000, "前 后".len())]);
}
