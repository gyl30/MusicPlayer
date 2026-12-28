//! 后台音乐分析。工作线程只访问音频，数据库和播放状态始终由引擎线程管理。
mod matching;
mod probe;

use crate::{Normalization, Track, TrackId};
use crossbeam_channel::{Receiver, Sender, bounded};
use serde::{Deserialize, Serialize};
use std::{
    collections::HashMap,
    path::Path,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
    thread,
    time::UNIX_EPOCH,
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Stamp {
    pub bytes: i64,
    pub modified: i64,
}
impl Stamp {
    pub fn get(path: &Path) -> Option<Self> {
        let meta = path.metadata().ok()?;
        if !meta.is_file() {
            return None;
        }
        Some(Self {
            bytes: meta.len().try_into().ok()?,
            modified: meta
                .modified()
                .ok()?
                .duration_since(UNIX_EPOCH)
                .ok()?
                .as_nanos()
                .try_into()
                .ok()?,
        })
    }
}
#[derive(Debug, Serialize, Deserialize)]
pub(crate) struct Info {
    pub loudness: f64,
    pub peak: f64,
    pub range: f64,
    pub high: f64,
    pub bitrate: u32,
    pub errors: bool,
    pub hash: String,
}
#[derive(Debug)]
pub(crate) struct Measurement {
    pub stamp: Stamp,
    pub info: Info,
    pub raw: Vec<u8>,
}
pub(crate) type Cache = HashMap<TrackId, Arc<Measurement>>;

impl Info {
    pub fn label(&self) -> String {
        let rate = if self.bitrate > 0 {
            format!("{}k", self.bitrate)
        } else {
            "未知码率".into()
        };
        format!(
            "{:.1} LUFS · {rate} · 范围 {:.1} LU · 峰值 {:.1} dBFS · 高频 {:.0} dBFS{}{}",
            self.loudness,
            self.range,
            self.peak,
            self.high,
            if self.errors { " · 解码提示" } else { "" },
            if self.peak > 0. {
                " · 峰值超限"
            } else {
                ""
            }
        )
    }

    pub fn quality(&self) -> Vec<String> {
        let mut lines = vec![
            format!("响度 {} LUFS · 范围 {} LU", self.loudness, self.range),
            format!("峰值 {} dBFS · 高频 {} dBFS", self.peak, self.high),
        ];
        if self.bitrate > 0 {
            lines.push(format!("{} kbps", self.bitrate));
        }
        if self.peak > 0. {
            lines.push("峰值超限".into());
        }
        if self.errors {
            lines.push("解码有提示，请检查首尾".into());
        }
        lines
    }
}

pub(crate) fn gain(mode: Normalization, current: &Track, tracks: &[Track], cache: &Cache) -> f32 {
    if mode == Normalization::Off {
        return 1.;
    }
    let Some(m) = cache.get(&current.id) else {
        return 1.;
    };
    if Stamp::get(Path::new(&current.path)) != Some(m.stamp) || m.info.peak <= -70. {
        return 1.;
    }
    let mut loudness = m.info.loudness;
    let mut peak = m.info.peak;
    if mode == Normalization::Album && !current.album.trim().is_empty() {
        let folder = Path::new(&current.path).parent();
        let (mut energy, mut weight) = (0., 0.);
        for t in tracks
            .iter()
            .filter(|t| t.album == current.album && Path::new(&t.path).parent() == folder)
        {
            if let Some(other) = cache.get(&t.id)
                && other.info.peak > -70.
            {
                let duration = t.duration_ms.max(1) as f64;
                energy += duration * 10f64.powf(other.info.loudness / 10.);
                weight += duration;
                peak = peak.max(other.info.peak);
            }
        }
        if weight > 0. {
            loudness = 10. * (energy / weight).log10()
        }
    }
    factor(loudness, peak)
}
fn factor(loudness: f64, peak: f64) -> f32 {
    let db = (-18. - loudness).min(-1. - peak).min(10.);
    10f64.powf(db / 20.) as f32
}

pub(crate) enum Event {
    Cached(std::collections::HashSet<TrackId>),
    Item(TrackId, Option<Arc<Measurement>>),
    Done(Vec<Vec<TrackId>>),
    Missing,
}

pub(crate) struct Job {
    pub events: Receiver<Event>,
    pub tracks: Arc<Vec<Track>>,
    pub cache: Cache,
    pub groups: Vec<Vec<TrackId>>,
    cancel: Arc<AtomicBool>,
    worker: Option<thread::JoinHandle<()>>,
}

impl Default for Job {
    fn default() -> Self {
        Self {
            events: crossbeam_channel::never(),
            tracks: Default::default(),
            cache: Default::default(),
            groups: vec![],
            cancel: Default::default(),
            worker: None,
        }
    }
}

impl Drop for Job {
    fn drop(&mut self) {
        self.stop()
    }
}
impl Job {
    pub fn stop(&mut self) {
        self.cancel.store(true, Ordering::Relaxed);
        self.events = crossbeam_channel::never();
        if let Some(handle) = self.worker.take() {
            let _ = handle.join();
        }
    }
    pub fn run(&mut self, tracks: Vec<Track>, cache: Cache, review: bool) -> anyhow::Result<()> {
        self.stop();
        self.groups.clear();
        self.tracks = Arc::new(tracks);
        self.cache = cache;
        let (send, rx) = bounded(16);
        self.cancel = Arc::default();
        let (cancel, tracks, known) =
            (self.cancel.clone(), self.tracks.clone(), self.cache.clone());
        self.worker = Some(thread::Builder::new().name("music-analysis".into()).spawn(
            move || {
                analyze(tracks, known, send, &cancel, review);
            },
        )?);
        self.events = rx;
        Ok(())
    }
}

fn analyze(
    tracks: Arc<Vec<Track>>,
    mut known: Cache,
    tx: Sender<Event>,
    cancel: &AtomicBool,
    review: bool,
) {
    let mut missing = Vec::new();
    for t in tracks.iter() {
        if cancel.load(Ordering::Relaxed) {
            return;
        }
        let stamp = Stamp::get(Path::new(&t.path));
        if stamp.is_none() || known.get(&t.id).is_none_or(|m| Some(m.stamp) != stamp) {
            known.remove(&t.id);
            missing.push((t, stamp));
        }
    }
    if tx
        .send(Event::Cached(known.keys().copied().collect()))
        .is_err()
    {
        return;
    }
    if !missing.is_empty()
        && std::process::Command::new("ffmpeg")
            .arg("-version")
            .output()
            .is_err()
    {
        let _ = tx.send(Event::Missing);
        return;
    }
    let (results, receive) = bounded(4);
    let index = std::sync::atomic::AtomicUsize::new(0);
    thread::scope(|scope| {
        let jobs = &missing;
        let index = &index;
        for _ in 0..3 {
            let results = results.clone();
            scope.spawn(move || {
                while !cancel.load(Ordering::Relaxed) {
                    let Some(&(t, stamp)) = jobs.get(index.fetch_add(1, Ordering::Relaxed)) else {
                        break;
                    };
                    let item = stamp
                        .and_then(|s| probe::measure(Path::new(&t.path), s, cancel).ok())
                        .map(Arc::new);
                    if results.send((t.id, item)).is_err() {
                        break;
                    }
                }
            });
        }
        drop(results);
        for (id, item) in receive {
            if let Some(m) = &item {
                known.insert(id, m.clone());
            }
            if tx.send(Event::Item(id, item)).is_err() {
                break;
            }
        }
    });
    let groups = if review {
        matching::groups(&known, cancel)
    } else {
        vec![]
    };
    let _ = tx.send(Event::Done(groups));
}

#[test]
fn loudness_compensation_respects_peak_and_boost_limits() {
    assert!((factor(-8., 0.) - 0.31623).abs() < 0.0001);
    assert!((factor(-30., -2.) - 1.12202).abs() < 0.0001);
    assert!(factor(-55., -45.) < 3.163);
}
