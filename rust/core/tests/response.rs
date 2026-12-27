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
