use crate::{PlaylistId, Track, media};
use crossbeam_channel::{Receiver, Sender, bounded};
use std::{
    collections::HashSet,
    path::PathBuf,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
    thread,
};
use walkdir::WalkDir;

pub struct Request {
    pub paths: Vec<PathBuf>,
    pub list: Option<PlaylistId>,
    pub refresh: bool,
}
pub struct Batch {
    pub tracks: Vec<Track>,
    pub list: Option<PlaylistId>,
    pub refresh: bool,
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
                for req in rx {
                    if stop.load(Ordering::Relaxed) || scan(req, &tx, &stop).is_err() {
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

fn scan(
    request: Request,
    tx: &Sender<Batch>,
    cancelled: &AtomicBool,
) -> Result<(), crossbeam_channel::SendError<Batch>> {
    let mut seen = HashSet::new();
    let mut batch = Batch {
        tracks: vec![],
        list: request.list,
        refresh: request.refresh,
        finished: false,
        failed: 0,
        duplicates: 0,
    };
    for path in request.paths {
        for entry in WalkDir::new(path).sort_by_file_name() {
            if cancelled.load(Ordering::Relaxed) {
                return Ok(());
            }
            let Ok(entry) = entry else {
                batch.failed += 1;
                continue;
            };
            if !entry.file_type().is_file() || !media::supported(entry.path()) {
                continue;
            }
            match media::inspect(entry.path()) {
                Ok(track) if seen.insert(track.path.clone()) => batch.tracks.push(track),
                Ok(_) if request.list.is_some() && !request.refresh => batch.duplicates += 1,
                Ok(_) => continue,
                Err(_) => batch.failed += 1,
            }
            if batch.tracks.len() == 128 {
                tx.send(batch)?;
                batch = Batch {
                    tracks: vec![],
                    list: request.list,
                    refresh: request.refresh,
                    finished: false,
                    failed: 0,
                    duplicates: 0,
                };
            }
        }
    }
    batch.finished = true;
    tx.send(batch)
}
