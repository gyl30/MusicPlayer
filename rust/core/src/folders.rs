//! 目录快照只描述磁盘。曲库中主动移除的歌曲只要仍在原处，就不会再次导入。
use crate::media;
use anyhow::Result;
use crossbeam_channel::{Receiver, Sender, bounded};
use notify::{Event, EventKind, RecommendedWatcher, RecursiveMode, Watcher};
use serde::{Deserialize, Serialize};
use std::{
    collections::{BTreeMap, HashMap, HashSet},
    fs,
    path::{Path, PathBuf},
    thread,
    time::Duration,
};

#[derive(Default, Serialize, Deserialize)]
struct Folder {
    recursive: bool,
    identity: String,
    files: BTreeMap<PathBuf, String>,
}

#[cfg(unix)]
fn identity(meta: &fs::Metadata) -> String {
    use std::os::unix::fs::MetadataExt;
    format!("{}:{}", meta.dev(), meta.ino())
}

#[cfg(not(unix))]
fn identity(meta: &fs::Metadata) -> String {
    meta.created()
        .map(|time| format!("{time:?}"))
        .unwrap_or_default()
}

fn stamp(meta: &fs::Metadata) -> Result<String> {
    Ok(format!(
        "{}:{}:{:?}",
        identity(meta),
        meta.len(),
        meta.modified()?
    ))
}

fn read(
    dir: &Path,
    recursive: bool,
    others: &mut Vec<fs::DirEntry>,
) -> Result<(Folder, Vec<PathBuf>)> {
    let meta = dir.symlink_metadata()?;
    anyhow::ensure!(meta.is_dir());
    let mut folder = Folder {
        recursive,
        identity: identity(&meta),
        ..Default::default()
    };
    let mut children = Vec::new();
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let hidden = entry.file_name().as_encoded_bytes().starts_with(b".");
        let path = entry.path();
        let kind = entry.file_type()?;
        if hidden || path.to_str().is_none() {
            if kind.is_file() {
                others.push(entry);
            }
        } else if recursive && kind.is_dir() {
            children.push(path);
        } else if kind.is_file() {
            if media::supported(&path) {
                folder.files.insert(path, stamp(&entry.metadata()?)?);
            } else {
                others.push(entry);
            }
        }
    }
    anyhow::ensure!(folder.identity == identity(&dir.symlink_metadata()?));
    Ok((folder, children))
}

pub(crate) struct Request {
    pub before: String,
    pub paths: Vec<PathBuf>,
    pub roots: HashSet<PathBuf>,
    pub manual: bool,
}

#[derive(Default)]
pub(crate) struct Changes {
    pub before: String,
    pub after: String,
    pub added: Vec<PathBuf>,
    pub removed: Vec<PathBuf>,
    pub renamed: Vec<(PathBuf, PathBuf)>,
    pub modified: Vec<PathBuf>,
    pub unavailable: HashSet<PathBuf>,
    parents: HashMap<PathBuf, String>,
    pub manual: bool,
}

impl Changes {
    pub fn confirmed_missing(&self, path: &Path) -> bool {
        path.symlink_metadata()
            .is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound)
            && path.parent().is_some_and(|dir| {
                dir.symlink_metadata().is_ok_and(|meta| {
                    meta.is_dir() && self.parents.get(dir) == Some(&identity(&meta))
                })
            })
    }

    pub fn changed(&self) -> bool {
        !(self.added.is_empty()
            && self.removed.is_empty()
            && self.renamed.is_empty()
            && self.modified.is_empty())
    }
}

fn compare(req: Request, mut watch: impl FnMut(&Path)) -> Result<Changes> {
    let mut folders: BTreeMap<PathBuf, Folder> = serde_json::from_str(&req.before)?;
    let mut diff = Changes {
        before: req.before,
        manual: req.manual,
        ..Default::default()
    };
    let songs: HashSet<_> = req.paths.into_iter().collect();
    diff.unavailable = songs.clone();
    let mut pending: Vec<_> = songs
        .iter()
        .filter_map(|p| p.parent().map(Path::to_owned))
        .collect();
    pending.extend(folders.keys().cloned());
    let mut recursive = req.roots;
    recursive.extend(
        folders
            .iter()
            .filter(|(_, s)| s.recursive)
            .map(|(p, _)| p.clone()),
    );
    pending.extend(recursive.iter().cloned());
    let mut seen = HashSet::new();
    let mut gone = HashMap::<String, Vec<PathBuf>>::new();
    let mut new = HashMap::<String, Vec<PathBuf>>::new();
    while let Some(dir) = pending.pop() {
        if !dir.is_absolute() || !seen.insert(dir.clone()) {
            continue;
        }
        watch(&dir);
        // 遇到不可读目录、未挂载磁盘或枚举错误，沿用上一次完整快照。
        let mut others = Vec::new();
        let Ok((now, children)) = read(&dir, recursive.contains(&dir), &mut others) else {
            continue;
        };
        let old = folders.get(&dir);
        if let Some(old) = old {
            if old.identity != now.identity {
                continue;
            }
            let mut ignored = HashSet::new();
            for (p, previous) in &old.files {
                if !songs.contains(p) {
                    continue;
                }
                if let Some(next) = now.files.get(p) {
                    if next != previous {
                        diff.modified.push(p.clone());
                    }
                } else if p
                    .symlink_metadata()
                    .is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound)
                {
                    // 文件临时隐藏或改为非音频扩展名时，保留原歌单记录。
                    for entry in others.drain(..) {
                        ignored.insert(stamp(&entry.metadata()?)?);
                    }
                    if ignored.contains(previous) {
                        continue;
                    }
                    diff.parents
                        .entry(dir.clone())
                        .or_insert_with(|| now.identity.clone());
                    diff.unavailable.remove(p);
                    gone.entry(previous.clone()).or_default().push(p.clone());
                }
            }
        }
        // 只选了单个文件时，首次不导入其余同目录文件。
        for (p, stamp) in &now.files {
            diff.unavailable.remove(p);
            if old.is_some_and(|s| s.files.contains_key(p)) {
                continue;
            }
            if songs.contains(p) {
                if old.is_some() {
                    diff.modified.push(p.clone());
                }
            } else if old.is_some() || now.recursive {
                new.entry(stamp.clone()).or_default().push(p.clone());
            }
        }
        recursive.extend(children.iter().cloned());
        pending.extend(children);
        folders.insert(dir, now);
    }
    diff.unavailable.retain(|p| !p.is_file());
    for (stamp, mut paths) in gone {
        if paths.len() == 1
            && !stamp.starts_with(':')
            && let Some(targets) = new.get_mut(&stamp)
            && targets.len() == 1
        {
            diff.renamed.push((paths.remove(0), targets.remove(0)));
        } else {
            diff.removed.extend(paths);
        }
    }
    diff.added.extend(new.into_values().flatten());
    diff.added.sort();
    diff.after = serde_json::to_string(&folders)?;
    Ok(diff)
}

fn watcher(changed: Sender<()>) -> Option<RecommendedWatcher> {
    notify::recommended_watcher(move |event: notify::Result<Event>| {
        if let Ok(event) = event {
            if matches!(event.kind, EventKind::Access(_)) {
                return;
            }
            if !event.need_rescan()
                && !event
                    .paths
                    .iter()
                    .any(|p| media::supported(p) || p.is_dir())
            {
                return;
            }
        }
        let _ = changed.try_send(());
    })
    .ok()
}

pub(crate) struct Monitor {
    pub changed: Receiver<()>,
    pub results: Receiver<Result<Changes>>,
    requests: Option<Sender<Request>>,
    worker: Option<thread::JoinHandle<()>>,
    pub unavailable: HashSet<PathBuf>,
    pub due: Receiver<std::time::Instant>,
    pub roots: HashSet<PathBuf>,
    pub manual: bool,
    pub busy: bool,
}

impl Monitor {
    pub fn new() -> Result<Self> {
        let (tx, changed) = bounded(1);
        let (requests, rx) = bounded::<Request>(1);
        let (output, results) = bounded(1);
        let worker = thread::Builder::new()
            .name("music-folders".into())
            .spawn(move || {
                let mut watcher = watcher(tx.clone());
                let mut registered = HashSet::new();
                for req in rx {
                    let result = compare(req, |dir| {
                        if !dir.is_dir() {
                            registered.remove(dir);
                            return;
                        }
                        if !registered.contains(dir)
                            && let Some(w) = &mut watcher
                            && w.watch(dir, RecursiveMode::NonRecursive).is_ok()
                        {
                            registered.insert(dir.to_owned());
                        }
                    });
                    if output.try_send(result).is_err() {
                        break;
                    }
                }
            })?;
        Ok(Self {
            changed,
            results,
            requests: Some(requests),
            worker: Some(worker),
            unavailable: HashSet::new(),
            due: crossbeam_channel::after(Duration::ZERO),
            roots: HashSet::new(),
            manual: false,
            busy: false,
        })
    }

    pub fn schedule(&mut self, manual: bool) {
        self.manual |= manual;
        self.due = crossbeam_channel::after(if self.manual && !self.busy {
            Duration::ZERO
        } else {
            Duration::from_millis(350)
        });
    }
    pub fn scan(&mut self, before: String, paths: Vec<PathBuf>) -> Result<()> {
        self.requests
            .as_ref()
            .expect("monitor is active")
            .try_send(Request {
                before,
                paths,
                roots: self.roots.clone(),
                manual: self.manual,
            })
            .map_err(|_| anyhow::anyhow!("目录监控线程不可用"))?;
        self.busy = true;
        self.manual = false;
        Ok(())
    }
}

impl Drop for Monitor {
    fn drop(&mut self) {
        self.requests.take();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_missing_song_requires_a_previous_sighting_and_the_same_directory_at_commit() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path().join("album");
        fs::create_dir(&dir).unwrap();
        let track = dir.join("song.wav");
        let scan = |before| {
            compare(
                Request {
                    before,
                    paths: vec![track.clone()],
                    roots: HashSet::new(),
                    manual: false,
                },
                |_| {},
            )
            .unwrap()
        };
        let first = scan("{}".into());
        assert!(first.unavailable.contains(&track));
        assert!(first.removed.is_empty());

        fs::write(&track, []).unwrap();
        let restored = scan(first.after);
        assert_eq!(restored.modified, std::slice::from_ref(&track));
        fs::remove_file(&track).unwrap();
        let deleted = scan(restored.after);
        assert_eq!(deleted.removed, std::slice::from_ref(&track));
        assert!(deleted.confirmed_missing(&track));

        fs::rename(&dir, temp.path().join("offline")).unwrap();
        fs::create_dir(&dir).unwrap();
        assert!(!deleted.confirmed_missing(&track));
    }
}
