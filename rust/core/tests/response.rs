//! 从命令入队到前端可读取新快照。含线程调度，不含绘制或音频设备。
use player_core::{Command, Player, Snapshot};
use std::time::{Duration, Instant};

fn measure(player: &Player, cmd: Command, ready: impl Fn(&Snapshot) -> bool) -> Duration {
    assert!(!ready(&player.snapshot()));
    let start = Instant::now();
    player.send(cmd);
    loop {
        let s = player.snapshot();
        if ready(&s) {
            return start.elapsed();
        }
        assert!(start.elapsed() < Duration::from_secs(5), "{}", s.status);
        std::thread::yield_now();
    }
}

#[test]
#[ignore = "手动运行 release 响应基准"]
fn daily_response() {
    let dir = tempfile::tempdir().unwrap();
    let mut db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    drop(Player::open(dir.path(), "bench").unwrap());
    let tx = db.transaction().unwrap();
    tx.execute_batch(
        "
        INSERT INTO lists VALUES(2,'通勤');
        WITH RECURSIVE ids(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM ids WHERE i<20000)
        INSERT INTO tracks(id,path,title,artist,album,duration)
        SELECT i, '/music/'||i||'.wav', '曲目 '||i,
            'Artist '||(i%100), 'Album '||(i%300), 180000 FROM ids;
        INSERT INTO entries SELECT 1+(id-1)/10000,id,id FROM tracks;
    ",
    )
    .unwrap();
    tx.commit().unwrap();
    let player = Player::open(dir.path(), "bench").unwrap();
    const ROUNDS: i64 = 40;
    let mut samples = [Duration::ZERO; 6];
    for turn in 0..=ROUNDS {
        let id = 2 - turn % 2;
        let mode = player.snapshot().mode;
        let query = format!("ARTIST {:02}", 50 + turn);
        let times = [
            measure(&player, Command::Open(Some(id)), |s| {
                s.playlist == Some(id) && s.tracks.len() == 10000
            }),
            measure(&player, Command::Search(query.clone()), |s| {
                s.query == query && s.tracks.len() == 100
            }),
            measure(&player, Command::Search(String::new()), |s| {
                s.query.is_empty() && s.tracks.len() == 10000
            }),
            measure(&player, Command::Mute, |s| s.volume == 0),
            measure(&player, Command::Mute, |s| s.volume == 80),
            measure(&player, Command::CycleMode, |s| s.mode != mode),
        ];
        if turn == 0 {
            println!("首次微秒 {:?}", times.map(|t| t.as_secs_f64() * 1e6));
        } else {
            for (sum, t) in samples.iter_mut().zip(times) {
                *sum += t;
            }
        }
    }
    println!(
        "每轮微秒 {:?}",
        samples.map(|t| t.as_secs_f64() * 1e6 / ROUNDS as f64)
    );
}

#[test]
#[ignore = "手动运行 release 响应基准"]
fn library_search() {
    let dir = tempfile::tempdir().unwrap();
    drop(Player::open(dir.path(), "bench").unwrap());
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    db.execute_batch(
        "BEGIN;
         INSERT INTO lists VALUES(2,'通勤'),(3,'收藏'),(4,'本地');
         WITH RECURSIVE ids(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM ids WHERE i<10000)
         INSERT INTO tracks(id,path,title,artist,album,duration)
         SELECT i, 'music/'||i||'.wav', '曲目 '||i, 'Artist '||(i%100), '唱片', 180000 FROM ids;
         INSERT INTO entries SELECT lists.id,tracks.id,tracks.id FROM tracks CROSS JOIN lists;
         COMMIT;",
    )
    .unwrap();
    let player = Player::open(dir.path(), "bench").unwrap();
    measure(&player, Command::RefreshFolders, |s| {
        s.status.starts_with("已刷新音乐库")
    });
    measure(&player, Command::Open(None), |s| {
        s.playlist.is_none() && s.tracks.len() == 10000
    });
    let mut warmed = Vec::new();
    for n in 50..=90 {
        let query = format!("Artist {n}");
        let elapsed = measure(&player, Command::Search(query.clone()), |s| {
            s.query == query && s.tracks.len() == 100
        });
        let state = player.snapshot();
        assert!(state.status.is_empty() || state.status.starts_with("已刷新音乐库"));
        assert!(state.tracks.iter().all(|t| t.artist == query));
        if n == 50 {
            println!("音乐库首次搜索微秒 {}", elapsed.as_micros());
        } else {
            warmed.push(elapsed);
        }
    }
    warmed.sort_unstable();
    println!(
        "音乐库预热搜索中位微秒 {}",
        warmed[warmed.len() / 2].as_micros()
    );
}

#[test]
#[ignore = "手动运行 release 响应基准"]
fn playlist_search() {
    let dir = tempfile::tempdir().unwrap();
    drop(Player::open(dir.path(), "bench").unwrap());
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    db.execute_batch(include_str!("../../../tests/playlist_edit.sql"))
        .unwrap();
    let player = Player::open(dir.path(), "bench").unwrap();
    measure(&player, Command::RefreshFolders, |s| {
        s.status.starts_with("已刷新音乐库")
    });
    let mut samples = [("artist", Vec::new()), ("artist 9", Vec::new())];
    for turn in 0..=15 {
        for (query, times) in &mut samples {
            let elapsed = measure(&player, Command::Search((*query).into()), |s| {
                s.query == *query
            });
            let state = player.snapshot();
            assert_eq!(state.playlist, Some(1));
            assert_eq!(state.tree.len(), 40);
            for (i, branch) in state.tree.iter().enumerate() {
                assert_eq!(branch.id, i as i64 + 1);
                let start = (i as i64 % 10) * 1000;
                let expected = (start + 1..=start + 1000)
                    .filter(|id| *query == "artist" || id % 100 == 9 || id % 100 >= 90);
                assert!(
                    branch.tracks.iter().map(|t| t.id).eq(expected),
                    "{query} {i}"
                );
            }
            if turn > 0 {
                times.push(elapsed.as_micros());
            }
        }
    }
    for (query, mut times) in samples {
        times.sort_unstable();
        println!("歌单搜索 {query} 中位微秒 {}", times[times.len() / 2]);
    }
}

#[test]
#[ignore = "手动运行 release 响应基准"]
fn playlist_edit() {
    let dir = tempfile::tempdir().unwrap();
    drop(Player::open(dir.path(), "bench").unwrap());
    let db = rusqlite::Connection::open(dir.path().join("library.sqlite3")).unwrap();
    db.execute_batch(include_str!("../../../tests/playlist_edit.sql"))
        .unwrap();
    let player = Player::open(dir.path(), "bench").unwrap();
    measure(&player, Command::RefreshFolders, |s| {
        s.status.starts_with("已刷新音乐库")
    });
    let mut removed = Vec::new();
    let mut restored = Vec::new();
    for i in 0..=11 {
        let id = i * 50 + 1;
        let remove = measure(&player, Command::Remove(Some(1), vec![id]), |s| {
            s.tracks.len() == 999
        });
        let s = player.snapshot();
        assert_eq!(s.tree.len(), 40);
        assert!(s.tracks.iter().all(|t| t.id != id));
        assert_eq!(s.tree[10].tracks[id as usize - 1].id, id);
        drop(s);
        let undo = measure(&player, Command::UndoRemove, |s| s.tracks.len() == 1000);
        assert!(
            player
                .snapshot()
                .tracks
                .iter()
                .enumerate()
                .all(|(i, t)| t.id == i as i64 + 1)
        );
        if i > 0 {
            removed.push(remove.as_micros());
            restored.push(undo.as_micros());
        }
    }
    removed.sort_unstable();
    restored.sort_unstable();
    println!("移除和撤销中位微秒 {} {}", removed[5], restored[5]);
}
