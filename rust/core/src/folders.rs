//! 目录快照只描述磁盘。曲库中主动移除的歌曲只要仍在原处，就不会再次导入。
use crate::{TrackId, media};
use anyhow::Result;
use crossbeam_channel::{Receiver, Sender, bounded};
use notify::{Event, EventKind, RecommendedWatcher, RecursiveMode, Watcher, event::ModifyKind};
use serde::{Deserialize, Serialize};
use std::{
    collections::{BTreeMap, HashMap, HashSet},
    fs,
    path::{Path, PathBuf},
    sync::{Arc, Mutex},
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

#[derive(Default)]
enum Pending {
    #[default]
    Idle,
    File(PathBuf),
    Full,
}

impl Pending {
    fn record(&mut self, event: notify::Result<Event>) {
        if let Ok(event) = event
            && !event.need_rescan()
            && matches!(
                event.kind,
                EventKind::Modify(ModifyKind::Data(_) | ModifyKind::Metadata(_))
            )
            && let [path] = event.paths.as_slice()
            && (matches!(self, Self::Idle) || matches!(self, Self::File(p) if p == path))
        {
            *self = Self::File(path.clone());
        } else {
            *self = Self::Full;
        }
    }
}

#[derive(Default)]
pub(crate) struct MonitoredPaths {
    text: String,
    ends: Vec<(usize, TrackId)>,
}

impl MonitoredPaths {
    pub fn push(&mut self, path: &str, id: TrackId) {
        self.text.push_str(path);
        self.ends.push((self.text.len(), id));
    }

    pub fn iter(&self) -> impl ExactSizeIterator<Item = (&Path, TrackId)> {
        let mut start = 0;
        self.ends.iter().map(move |&(end, id)| {
            let path = Path::new(&self.text[start..end]);
            start = end;
            (path, id)
        })
    }
}

enum Scope {
    File(PathBuf, Option<TrackId>, HashSet<TrackId>),
    Full(MonitoredPaths),
}

struct Request {
    scope: Scope,
    before: String,
    roots: HashSet<PathBuf>,
    manual: bool,
}

#[derive(Default)]
pub(crate) struct Changes {
    pub before: String,
    pub after: String,
    pub added: Vec<PathBuf>,
    pub removed: Vec<PathBuf>,
    pub renamed: Vec<(PathBuf, PathBuf)>,
    pub modified: Vec<PathBuf>,
    pub unavailable: HashSet<TrackId>,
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

fn update_file(folders: &mut BTreeMap<PathBuf, Folder>, path: &Path) -> Option<bool> {
    let dir = path.parent()?;
    let folder = folders.get_mut(dir)?;
    let previous = folder.files.get_mut(path)?;
    let meta = path.symlink_metadata().ok()?;
    let parent = dir.symlink_metadata().ok()?;
    if !meta.is_file() || !parent.is_dir() || identity(&parent) != folder.identity {
        return None;
    }
    let current = stamp(&meta).ok()?;
    let changed = *previous != current;
    *previous = current;
    Some(changed)
}

fn compare(req: Request, mut watch: impl FnMut(&Path)) -> Result<Option<Changes>> {
    let mut folders: BTreeMap<PathBuf, Folder> = serde_json::from_str(&req.before)?;
    let mut diff = Changes {
        before: req.before,
        manual: req.manual,
        ..Default::default()
    };
    // 新路径、失效文件和目录身份变化都需要回到全量比较，避免拆散跨目录移动。
    let paths = match req.scope {
        Scope::Full(paths) => paths,
        Scope::File(path, id, mut unavailable) => {
            let Some(changed) = update_file(&mut folders, &path) else {
                return Ok(None);
            };
            if let Some(id) = id {
                unavailable.remove(&id);
                if changed {
                    diff.modified.push(path);
                }
            }
            diff.unavailable = unavailable;
            diff.after = if changed {
                serde_json::to_string(&folders)?
            } else {
                diff.before.clone()
            };
            return Ok(Some(diff));
        }
    };
    let mut songs: HashMap<_, _> = paths.iter().collect();
    let mut pending: Vec<_> = songs
        .keys()
        .filter_map(|p| p.parent())
        .collect::<HashSet<_>>()
        .into_iter()
        .map(Path::to_owned)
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
                if !songs.contains_key(p.as_path()) {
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
                    songs.remove(p.as_path());
                    gone.entry(previous.clone()).or_default().push(p.clone());
                }
            }
        }
        // 只选了单个文件时，首次不导入其余同目录文件。
        for (p, stamp) in &now.files {
            let known = songs.remove(p.as_path()).is_some();
            if old.is_some_and(|s| s.files.contains_key(p)) {
                continue;
            }
            if known {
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
    diff.unavailable = songs
        .into_iter()
        .filter_map(|(p, id)| (!p.is_file()).then_some(id))
        .collect();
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
    Ok(Some(diff))
}

fn watcher(changed: Sender<()>, pending: Arc<Mutex<Pending>>) -> Option<RecommendedWatcher> {
    notify::recommended_watcher(move |event: notify::Result<Event>| {
        if let Ok(event) = &event
            && !event.need_rescan()
            && (matches!(event.kind, EventKind::Access(_))
                || !event
                    .paths
                    .iter()
                    .any(|p| media::supported(p) || p.is_dir()))
        {
            return;
        }
        pending.lock().unwrap().record(event);
        let _ = changed.try_send(());
    })
    .ok()
}

pub(crate) struct Monitor {
    pending: Arc<Mutex<Pending>>,
    pub changed: Receiver<()>,
    pub results: Receiver<Result<Option<Changes>>>,
    requests: Option<Sender<Request>>,
    worker: Option<thread::JoinHandle<()>>,
    pub unavailable: HashSet<TrackId>,
    pub due: Receiver<std::time::Instant>,
    pub roots: HashSet<PathBuf>,
    pub manual: bool,
    pub busy: bool,
}

impl Monitor {
    pub fn new() -> Result<Self> {
        let pending = Arc::new(Mutex::new(Pending::Full));
        let updates = pending.clone();
        let (tx, changed) = bounded(1);
        let (requests, rx) = bounded::<Request>(1);
        let (output, results) = bounded(1);
        let worker = thread::Builder::new()
            .name("music-folders".into())
            .spawn(move || {
                let mut watcher = watcher(tx.clone(), updates);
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
            pending,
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
        *self.pending.lock().unwrap() = Pending::Full;
        self.manual |= manual;
        self.schedule_change();
    }

    pub fn after_import(&mut self) {
        *self.pending.lock().unwrap() = Pending::Full;
        self.due = crossbeam_channel::after(Duration::ZERO);
    }

    pub fn schedule_change(&mut self) {
        self.due = crossbeam_channel::after(if self.manual && !self.busy {
            Duration::ZERO
        } else {
            Duration::from_millis(350)
        });
    }

    pub fn scan(&mut self, db: &crate::library::Library) -> Result<()> {
        let before = db.folder_state()?;
        let pending = std::mem::take(&mut *self.pending.lock().unwrap());
        let scope = match pending {
            Pending::File(path) => db
                .monitored_id(&path)
                .map(|id| Scope::File(path, id, self.unavailable.clone())),
            Pending::Full => db.monitored_paths().map(Scope::Full),
            Pending::Idle => return Ok(()),
        }
        .inspect_err(|_| self.schedule(false))?;
        self.requests
            .as_ref()
            .expect("monitor is active")
            .try_send(Request {
                scope,
                before,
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

    fn full(tracks: impl IntoIterator<Item = (PathBuf, TrackId)>) -> Scope {
        let mut paths = MonitoredPaths::default();
        for (path, id) in tracks {
            paths.push(path.to_str().unwrap(), id);
        }
        Scope::Full(paths)
    }

    #[test]
    fn modified_file_matches_full_scan_without_reading_other_albums() {
        let tmp = tempfile::tempdir().unwrap();
        let paths = (0..32)
            .map(|i| {
                let dir = tmp.path().join(i.to_string());
                fs::create_dir(&dir).unwrap();
                let song = dir.join("song.wav");
                fs::write(&song, []).unwrap();
                song
            })
            .collect::<Vec<_>>();
        let request = |before| Request {
            before,
            scope: full(paths.iter().cloned().zip(1..)),
            roots: HashSet::new(),
            manual: false,
        };
        let mut before = compare(request("{}".into()), |_| {})
            .unwrap()
            .unwrap()
            .after;
        for n in 1..=5 {
            fs::write(&paths[0], vec![0; n]).unwrap();
            let mut all = 0;
            let full = compare(request(before.clone()), |_| all += 1)
                .unwrap()
                .unwrap();
            let mut reads = 0;
            let mut notified = request(before);
            notified.scope = Scope::File(paths[0].clone(), Some(1), HashSet::new());
            let update = compare(notified, |_| reads += 1).unwrap().unwrap();
            assert_eq!(full.modified, [paths[0].clone()]);
            assert_eq!(update.modified, full.modified);
            assert_eq!(update.after, full.after);
            assert_eq!(update.unavailable, full.unavailable);
            assert_eq!(all, paths.len());
            assert_eq!(reads, 0);
            before = update.after;
        }
    }

    #[test]
    fn restoring_one_album_keeps_the_other_song_with_the_same_name_offline() {
        let tmp = tempfile::tempdir().unwrap();
        let a = tmp.path().join("甲");
        let b = tmp.path().join("乙");
        for album in [&a, &b] {
            fs::create_dir(album).unwrap();
            fs::write(album.join("song.wav"), []).unwrap();
        }
        let song = a.join("song.wav");
        let scan = |before, update| {
            compare(
                Request {
                    before,
                    scope: match update {
                        None => full([(song.clone(), 7), (b.join("song.wav"), 27)]),
                        Some(ids) => Scope::File(song.clone(), Some(7), ids),
                    },
                    roots: HashSet::new(),
                    manual: false,
                },
                |_| {},
            )
            .unwrap()
            .unwrap()
        };
        let first = scan("{}".to_owned(), None);
        let away = tmp.path().join("offline");
        fs::rename(&a, &away).unwrap();
        fs::rename(&b, tmp.path().join("other")).unwrap();
        let offline = scan(first.after, None);
        assert_eq!(offline.unavailable, HashSet::from([7, 27]));
        fs::rename(away, &a).unwrap();
        let restored = scan(offline.after, Some(offline.unavailable));
        assert_eq!(restored.unavailable, HashSet::from([27]));
        assert!(!restored.changed());
    }

    #[test]
    fn full_scan_requests_survive_later_write_notifications() {
        use notify::event::{DataChange, Flag, RenameMode};
        let write = Event::new(EventKind::Modify(ModifyKind::Data(DataChange::Any)))
            .add_path("a.wav".into());
        let mut pending = Pending::Idle;
        for _ in 0..2 {
            pending.record(Ok(write.clone()));
        }
        assert!(matches!(pending, Pending::File(_)));
        for event in [
            write.clone().set_flag(Flag::Rescan),
            Event::new(EventKind::Modify(ModifyKind::Name(RenameMode::Both))),
            Event::new(write.kind).add_path("b.wav".into()),
        ] {
            let mut pending = Pending::File("a.wav".into());
            pending.record(Ok(event));
            pending.record(Ok(write.clone()));
            assert!(matches!(pending, Pending::Full));
        }
    }

    #[test]
    fn moving_a_file_after_a_write_still_matches_across_directories() {
        let tmp = tempfile::tempdir().unwrap();
        let album = tmp.path().join("album");
        fs::create_dir(&album).unwrap();
        let path = tmp.path().join("song.wav");
        let target = album.join("song.wav");
        fs::write(&path, []).unwrap();
        let scan = |before, update| {
            compare(
                Request {
                    before,
                    scope: if update {
                        Scope::File(path.clone(), Some(1), HashSet::new())
                    } else {
                        full([(path.clone(), 1)])
                    },
                    roots: HashSet::from([tmp.path().to_owned()]),
                    manual: false,
                },
                |_| {},
            )
            .unwrap()
        };
        let first = scan("{}".to_owned(), false).unwrap();
        fs::rename(&path, &target).unwrap();
        assert!(scan(first.after.clone(), true).is_none());
        let second = scan(first.after, false).unwrap();
        assert_eq!(second.renamed, [(path, target)]);
        assert!(second.added.is_empty() && second.removed.is_empty());
    }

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
                    scope: full([(track.clone(), 7)]),
                    roots: HashSet::new(),
                    manual: false,
                },
                |_| {},
            )
            .unwrap()
            .unwrap()
        };
        let first = scan("{}".into());
        assert_eq!(first.unavailable, HashSet::from([7]));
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
