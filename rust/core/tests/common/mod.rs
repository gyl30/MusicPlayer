use player_core::{Player, Snapshot};
use std::{
    fs,
    path::Path,
    time::{Duration, Instant},
};

pub fn silence_frames(path: &Path, frames: u32) {
    let bytes = frames * 2;
    let mut wav = b"RIFF".to_vec();
    wav.extend((bytes + 36).to_le_bytes());
    wav.extend(b"WAVEfmt ");
    wav.extend(16u32.to_le_bytes());
    wav.extend([1, 0, 1, 0]);
    wav.extend(8000u32.to_le_bytes());
    wav.extend(16000u32.to_le_bytes());
    wav.extend([2, 0, 16, 0]);
    wav.extend(b"data");
    wav.extend(bytes.to_le_bytes());
    wav.resize(bytes as usize + 44, 0);
    fs::write(path, wav).unwrap();
}

pub fn until(player: &Player, ready: impl Fn(&Snapshot) -> bool) -> Snapshot {
    let deadline = Instant::now() + Duration::from_secs(8);
    loop {
        let s = player.snapshot();
        if ready(&s) {
            return s;
        }
        assert!(
            Instant::now() < deadline,
            "等待播放状态超时，状态 {:?}，当前曲目 {:?}，位置 {} 毫秒，{}",
            s.playback,
            s.current.as_ref().map(|t| t.id),
            s.position_ms,
            s.status
        );
        std::thread::sleep(Duration::from_millis(5));
    }
}
