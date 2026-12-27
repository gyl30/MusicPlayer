use player_core::{Command, Playback, Player, Snapshot};
use std::{
    path::Path,
    process, thread,
    time::{Duration, Instant},
};

fn wait(player: &Player, ready: impl Fn(&Snapshot) -> bool) -> Snapshot {
    let start = Instant::now();
    loop {
        let s = player.snapshot();
        if ready(&s) {
            return s;
        }
        assert!(
            start.elapsed() < Duration::from_secs(4),
            "等待播放超时 {:?} {}",
            s.playback,
            s.status
        );
        thread::sleep(Duration::from_millis(15));
    }
}

fn opus(path: &Path) {
    assert!(
        process::Command::new("ffmpeg")
            .args([
                "-nostdin",
                "-v",
                "error",
                "-f",
                "lavfi",
                "-i",
                "anullsrc=r=48000:cl=mono",
                "-t",
                "8",
                "-metadata",
                "title=潮汐",
                "-metadata",
                "artist=海岸",
                "-metadata",
                "album=清晨",
                "-metadata",
                "date=2024-03-16",
                "-metadata",
                "lyrics=[00:00.00]开始\n[00:04.00]下一行",
                "-c:a",
                "libopus"
            ])
            .arg(path)
            .status()
            .unwrap()
            .success()
    );
}

#[test]
#[ignore = "需要 FFmpeg 和音频输出设备"]
fn opus_in_ogg_and_webm_supports_seek_and_restart() {
    for ext in ["ogg", "webm"] {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join(format!("铃声.{ext}"));
        opus(&path);
        let player = Player::open(dir.path(), "opus").unwrap();
        player.send(Command::Import(vec![path]));
        let imported = wait(&player, |s| !s.scanning && !s.tracks.is_empty());
        let track = &imported.tracks[0];
        assert_eq!(track.title, "潮汐");
        assert_eq!(track.artist, "海岸");
        assert_eq!(track.album, "清晨");
        assert!(track.duration_ms.abs_diff(8000) < 100);
        player.send(Command::Play(track.id));
        let playing = wait(&player, |s| {
            s.playback == Playback::Playing && s.position_ms > 0
        });
        assert_eq!(playing.lyrics.len(), 2);
        assert_eq!(playing.album_label, "清晨 · 2024-03-16");
        assert_eq!(playing.current.as_ref().unwrap().album, "清晨");
        player.send(Command::Toggle);
        player.send(Command::Seek(4500));
        wait(&player, |s| {
            s.playback == Playback::Paused && s.position_ms == 4500 && s.line == Some(1)
        });
        let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
        db.execute("UPDATE tracks SET album='' WHERE id=?", [track.id])
            .unwrap();
        let updated = wait(&player, |s| {
            s.current.as_ref().is_some_and(|t| t.album.is_empty())
        });
        assert_eq!(updated.album_label, "2024-03-16");
        drop(player);
        let player = Player::open(dir.path(), "opus").unwrap();
        assert_eq!(player.snapshot().position_ms, 4500);
        player.send(Command::Toggle);
        wait(&player, |s| {
            s.playback == Playback::Playing && s.position_ms > 4600
        });
        player.send(Command::Seek(900));
        wait(&player, |s| {
            (1000..2000).contains(&s.position_ms) && s.line == Some(0)
        });
    }
}
