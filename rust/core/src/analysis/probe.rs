use super::{Measurement, Stamp};
use anyhow::{Context, Result, ensure};
use std::{
    io::Read,
    path::Path,
    process::{Command, Stdio},
    sync::atomic::{AtomicBool, Ordering},
    thread,
    time::{Duration, Instant},
};

const ARGS: &str = include_str!("../../../../analysis/ffmpeg.args");
const LIMIT: u64 = 4 * 1024 * 1024;

fn read(pipe: impl Read) -> std::io::Result<Vec<u8>> {
    let mut bytes = Vec::new();
    pipe.take(LIMIT + 1).read_to_end(&mut bytes)?;
    Ok(bytes)
}

// 两个管道同时排空。长文件或损坏文件不能阻塞退出，也不能无限积累日志。
pub(super) fn measure(path: &Path, stamp: Stamp, cancel: &AtomicBool) -> Result<Measurement> {
    let mut child = Command::new("ffmpeg")
        .args(ARGS.lines().map(|arg| {
            if arg == "{input}" {
                path
            } else {
                Path::new(arg)
            }
        }))
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let out = child.stdout.take().unwrap();
    let err = child.stderr.take().unwrap();
    let (raw, log) = thread::scope(|s| -> Result<_> {
        let fp = s.spawn(|| read(out));
        let log = s.spawn(|| read(err));
        let start = Instant::now();
        let ok = loop {
            match child.try_wait() {
                Ok(Some(status)) => break status.success(),
                Ok(None)
                    if !cancel.load(Ordering::Relaxed)
                        && start.elapsed() < Duration::from_secs(180) =>
                {
                    thread::sleep(Duration::from_millis(40))
                }
                _ => {
                    let _ = child.kill();
                    let _ = child.wait();
                    break false;
                }
            }
        };
        ensure!(ok, "FFmpeg 分析未完成");
        Ok((fp.join().unwrap()?, log.join().unwrap()?))
    })?;
    ensure!(
        raw.len() <= LIMIT as usize && log.len() <= LIMIT as usize && raw.len() % 4 == 0,
        "分析数据异常"
    );
    let log = String::from_utf8_lossy(&log);
    let value = |key: &str| -> Option<f64> {
        log.rsplit_once(key)?
            .1
            .split_whitespace()
            .next()?
            .parse::<f64>()
            .ok()
            .filter(|v| v.is_finite())
    };
    let hash = log
        .lines()
        .rev()
        .find_map(|line| line.strip_prefix("SHA256="))
        .filter(|s| s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit()))
        .context("没有音频摘要")?;
    let bitrate = log
        .lines()
        .take_while(|l| !l.contains("Stream mapping:"))
        .find(|l| l.contains("Audio:"))
        .and_then(|s| s.split_once(" kb/s"))
        .and_then(|(s, _)| s.split_whitespace().last()?.parse::<u32>().ok())
        .unwrap_or(0);
    let peak = value("Peak:").unwrap_or(-120.);
    let info = super::Info {
        loudness: value("I:").context("没有整首响度")?,
        range: value("LRA:").unwrap_or_default(),
        peak,
        high: value("mean_volume:").unwrap_or(-91.),
        bitrate,
        errors: [
            "Header missing",
            "Error submitting",
            "Invalid data",
            "invalid new backstep",
            "Error while decoding",
        ]
        .iter()
        .any(|msg| log.contains(msg)),
        hash: hash.into(),
    };
    ensure!(Stamp::get(path) == Some(stamp), "分析期间文件已更改");
    Ok(Measurement { stamp, info, raw })
}
