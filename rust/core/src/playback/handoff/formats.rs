use super::*;
use rodio::{Decoder, Source};
use std::{fs::File, process::Command, time::Duration};

const OUTPUT_RATE: usize = 48000;

fn fixture(
    dir: &Path,
    name: &str,
    codec: &str,
    rate: usize,
    channels: usize,
    frames: usize,
) -> (PathBuf, Vec<f32>) {
    let path = dir.join(name);
    let noise = format!("anoisesrc=amplitude=0.2:seed={frames}:sample_rate={rate}");
    let mut filter = format!("atrim=end_sample={frames}");
    if channels == 2 {
        filter.push_str(",pan=stereo|c0=c0|c1=-0.5*c0");
    }
    let mut encoder = Command::new("ffmpeg");
    encoder.args([
        "-nostdin", "-v", "error", "-f", "lavfi", "-i", &noise, "-af", &filter, "-c:a", codec,
    ]);
    assert!(encoder.arg(&path).status().unwrap().success(), "{name}");

    // FFmpeg 根据 MP4 的跳过样本信息去掉 AAC 编码预卷。
    let pcm: Vec<_> = if codec == "aac" {
        let output = Command::new("ffmpeg")
            .args(["-nostdin", "-v", "error", "-i"])
            .arg(&path)
            .args(["-f", "f32le", "-"])
            .output()
            .unwrap();
        assert!(output.status.success(), "{name}");
        output
            .stdout
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(f32::from_le_bytes)
            .collect()
    } else {
        let decoder = Decoder::try_from(File::open(&path).unwrap()).unwrap();
        assert_eq!(decoder.sample_rate().get() as usize, rate);
        assert_eq!(decoder.channels().get() as usize, channels);
        decoder.collect()
    };
    assert_eq!(pcm.len(), frames * channels, "{name} 单曲解码长度");
    assert!(pcm.iter().any(|v| v.abs() > 0.05));

    // 直接按时间坐标插值，独立于播放链的预读、重采样及声道转换。
    let mut reference = Vec::new();
    for frame in 0..(frames * OUTPUT_RATE).div_ceil(rate) {
        let pos = frame * rate;
        let left = pos / OUTPUT_RATE;
        let right = (left + 1).min(frames - 1);
        let t = (pos % OUTPUT_RATE) as f64 / OUTPUT_RATE as f64;
        for channel in 0..2 {
            let sample = |i| pcm[i * channels + channel % channels] as f64;
            reference.push((sample(left) * (1. - t) + sample(right) * t) as f32);
        }
    }
    (path, reference)
}

fn wait_for_preload(handoff: &Handoff) {
    let slot = handoff.slot.lock().unwrap();
    let Stage::Loading(ready) = &slot.as_ref().unwrap().stage else {
        panic!("预读尚未开始");
    };
    let start = std::time::Instant::now();
    while ready.is_empty() {
        assert!(start.elapsed() < Duration::from_secs(5), "预读超时");
        thread::sleep(Duration::from_millis(1));
    }
}

#[test]
#[ignore = "需要支持 libmp3lame、FLAC 和 AAC 的 FFmpeg"]
fn mixed_formats_match_individual_decodes_across_boundaries() {
    let dir = tempfile::tempdir().unwrap();
    let dir = dir.path();
    let tracks = [
        fixture(dir, "start.flac", "flac", 96000, 2, 6752),
        fixture(dir, "mono.mp3", "libmp3lame", 44100, 1, 5880),
        fixture(dir, "short.flac", "flac", 48000, 2, 317),
        // AAC 取整包且整毫秒，避免旧版 FFmpeg 的 MP4 时基舍入。
        fixture(dir, "stereo.m4a", "aac", 32000, 2, 8192),
        fixture(dir, "upper.MP4", "aac", 48000, 2, 3072),
        fixture(dir, "mono.m4a", "aac", 48000, 1, 6144),
        fixture(dir, "end.flac", "flac", 48000, 1, 5167),
    ];
    let format = Format {
        channels: rodio::ChannelCount::new(2).unwrap(),
        rate: rodio::SampleRate::new(OUTPUT_RATE as u32).unwrap(),
    };
    let loader = Loader::new().unwrap();
    let handoff = Arc::new(Handoff::default());
    let mut control = Control::new(0, 1.);
    let first = format
        .render(decode(&tracks[0].0).unwrap(), control.clone(), 0)
        .unwrap();
    let mut stream = handoff.chain(first).peekable();
    for (i, (path, expected)) in tracks.iter().enumerate() {
        assert!(stream.peek().is_some(), "{path:?} 未开始");
        if i > 0 {
            handoff.ended.try_recv().unwrap();
            handoff.promote(i as TrackId, path, &mut control).unwrap();
        }
        if let Some((next, _)) = tracks.get(i + 1) {
            handoff.prepare(&loader, format, (i + 1) as TrackId, next, 1.);
            wait_for_preload(&handoff);
        }
        for (n, &value) in expected.iter().enumerate() {
            let actual = stream
                .next()
                .unwrap_or_else(|| panic!("{path:?} 样本 {n} 意外结束"));
            assert!(
                (actual - value).abs() <= f32::EPSILON,
                "{path:?} 样本 {n} 期望 {value}，实际 {actual}"
            );
        }
        assert!(handoff.ended.is_empty(), "{path:?} 提前结束");
    }
    assert_eq!(stream.next(), None);
    handoff.ended.try_recv().unwrap();
    assert!(handoff.ended.is_empty());
}
