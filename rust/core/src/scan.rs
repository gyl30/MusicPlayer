use crate::{PlaylistId, Track, media};
use crossbeam_channel::{Receiver, Sender, bounded};
use std::{
    collections::{HashMap, HashSet},
    path::PathBuf,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
    thread,
    time::SystemTime,
};
use walkdir::WalkDir;

const BATCH_SIZE: usize = 128;

#[derive(Clone, Copy, PartialEq, Default)]
pub enum ScanKind {
    Import(Option<PlaylistId>),
    Refresh,
    #[default]
    Recover,
}

pub struct Request {
    pub paths: Vec<PathBuf>,
    pub retry: Vec<PathBuf>,
    pub kind: ScanKind,
}

#[derive(Default)]
pub struct Batch {
    pub tracks: Vec<Track>,
    pub kind: ScanKind,
    pub finished: bool,
    pub failed: usize,
    pub duplicates: usize,
}

pub struct Scanner {
    pub batches: Receiver<Batch>,
    requests: Option<Sender<Request>>,
    cancelled: Arc<AtomicBool>,
    worker: Option<thread::JoinHandle<()>>,
}

impl Scanner {
    pub fn spawn() -> std::io::Result<Self> {
        let (requests, rx) = bounded::<Request>(16);
        let (tx, batches) = bounded(2);
        let cancelled = Arc::new(AtomicBool::new(false));
        let stop = cancelled.clone();
        let worker = thread::Builder::new()
            .name("music-import".into())
            .spawn(move || {
                let mut failures = Failures::default();
                for req in rx {
                    if stop.load(Ordering::Relaxed) {
                        break;
                    }
                    if !req.retry.is_empty()
                        && scan(req.retry, ScanKind::Recover, &tx, &stop, &mut failures).is_err()
                    {
                        break;
                    }
                    if scan(req.paths, req.kind, &tx, &stop, &mut failures).is_err() {
                        break;
                    }
                }
            })?;
        Ok(Self {
            batches,
            requests: Some(requests),
            cancelled,
            worker: Some(worker),
        })
    }

    pub fn enqueue(&self, request: Request) -> anyhow::Result<()> {
        use crossbeam_channel::TrySendError;
        self.requests
            .as_ref()
            .unwrap()
            .try_send(request)
            .map_err(|e| match e {
                TrySendError::Full(_) => anyhow::anyhow!("导入队列已满，请稍后重试"),
                TrySendError::Disconnected(_) => anyhow::anyhow!("导入线程已停止"),
            })
    }
}

impl Drop for Scanner {
    fn drop(&mut self) {
        self.cancelled.store(true, Ordering::Relaxed);
        // 扫描线程可能在等待新请求，也可能阻塞在已满的结果队列上。
        self.requests.take();
        self.batches = crossbeam_channel::never();
        if let Some(worker) = self.worker.take()
            && worker.join().is_err()
        {
            eprintln!("扫描线程异常退出");
        }
    }
}

#[derive(Default)]
struct Failures(HashMap<String, (u64, SystemTime)>);

impl Failures {
    fn inspect(&mut self, track: &mut Track, kind: ScanKind) -> bool {
        let stamp = std::fs::metadata(&track.path)
            .ok()
            .and_then(|m| Some((m.len(), m.modified().ok()?)));
        if kind != ScanKind::Refresh && stamp.is_some() && self.0.get(&track.path) == stamp.as_ref()
        {
            return false;
        }
        if media::inspect(track).is_ok() {
            self.0.remove(&track.path);
            return true;
        }
        if let Some(stamp) = stamp {
            self.0.insert(track.path.clone(), stamp);
        }
        false
    }
}

fn scan(
    roots: Vec<PathBuf>,
    kind: ScanKind,
    tx: &Sender<Batch>,
    cancelled: &AtomicBool,
    failures: &mut Failures,
) -> Result<(), crossbeam_channel::SendError<Batch>> {
    let mut seen = HashSet::new();
    let empty_batch = || Batch {
        kind,
        ..Batch::default()
    };
    let mut batch = empty_batch();
    for root in roots {
        let paths = if matches!(kind, ScanKind::Import(_)) && root.is_dir() {
            let mut files = Vec::new();
            for entry in WalkDir::new(root).into_iter().filter_entry(|entry| {
                entry.depth() == 0 || !entry.file_name().as_encoded_bytes().starts_with(b".")
            }) {
                if cancelled.load(Ordering::Relaxed) {
                    return Ok(());
                }
                match entry {
                    Ok(entry) if entry.file_type().is_file() && media::supported(entry.path()) => {
                        files.push(entry.into_path())
                    }
                    Err(_) => batch.failed += 1,
                    _ => {}
                }
            }
            let order = crate::library::natural_order();
            files.sort_by(|a, b| {
                order
                    .compare(&a.to_string_lossy(), &b.to_string_lossy())
                    .then_with(|| a.cmp(b))
            });
            files
        } else {
            vec![root]
        };
        for path in paths {
            if cancelled.load(Ordering::Relaxed) {
                return Ok(());
            }
            if !media::supported(&path) {
                continue;
            }
            let Ok(mut track) = media::file_track(&path) else {
                batch.failed += 1;
                continue;
            };
            if kind == ScanKind::Recover && std::path::Path::new(&track.path) != path {
                continue;
            }
            if !seen.insert(track.path.clone()) {
                if matches!(kind, ScanKind::Import(Some(_))) {
                    batch.duplicates += 1;
                }
                continue;
            }
            if !failures.inspect(&mut track, kind) {
                batch.failed += 1;
                if !matches!(kind, ScanKind::Import(_)) {
                    continue;
                }
                track.unavailable = true;
            }
            batch.tracks.push(track);
            if batch.tracks.len() == BATCH_SIZE {
                tx.send(batch)?;
                batch = empty_batch();
            }
        }
    }
    batch.finished = true;
    tx.send(batch)
}
