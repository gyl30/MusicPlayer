mod analysis;
pub(crate) mod appearance;
mod transport;
use crate::{
    library::Library,
    playback::Output,
    queue::{Advance, Order},
    scan::{Batch, Request, ScanKind, Scanner},
    *,
};
use anyhow::ensure;
use crossbeam_channel::{Receiver, select, tick};
use serde::{Deserialize, Serialize};
use std::time::{Duration, Instant};
use transport::{Preload, Start};

const UNDO_WINDOW: Duration = Duration::from_secs(8);

#[derive(Default, Serialize, Deserialize)]
struct Session {
    #[serde(default = "default_size")]
    window_size: (u32, u32, bool),
    #[serde(default)]
    unmuted: u8,
    playlist: Option<PlaylistId>,
    current: Option<TrackId>,
    position_ms: u64,
    #[serde(default)]
    duration_ms: u64,
    volume: u8,
    #[serde(default)]
    normalization: Normalization,
    mode: Mode,
    theme: Theme,
    #[serde(default)]
    light_theme: Theme,
    #[serde(default)]
    system_dark: bool,
    grouping: Grouping,
    queue: Option<PlaylistId>,
}

fn default_size() -> (u32, u32, bool) {
    (540, 740, false)
}

fn window_size((w, h, maximized): (u32, u32, bool)) -> (u32, u32, bool) {
    (w.clamp(340, 16384), h.clamp(400, 16384), maximized)
}

#[derive(Clone, Copy)]
struct PendingRemoval {
    list: Option<PlaylistId>,
    until: Instant,
}

pub struct Engine {
    pub state: Snapshot,
    db: Library,
    cleanup: Option<library::CleanupPlan>,
    cleanup_id: u64,
    removal: Option<PendingRemoval>,
    catalog: catalog::Catalog,
    covers: media::CoverCache,
    version: i64,
    ui: String,
    unmuted: u8,
    light_theme: Theme,
    system_dark: bool,
    order: Order,
    preload: Preload,
    seeking: bool,
    retries: usize,
    retry: Receiver<std::time::Instant>,
    dismiss: Receiver<std::time::Instant>,
    analysis: crate::analysis::Job,
    want_review: bool,
    analysis_failed: usize,
    original_grouping: Grouping,
    scanner: Scanner,
    folders: folders::Monitor,
    pending: usize,
    imported: usize,
    duplicates: usize,
    failed: usize,
}

impl Engine {
    pub fn new(db: Library, ui: String) -> Result<Self> {
        let saved = match db.load(&ui)? {
            Some(session) => serde_json::from_str(&session)?,
            None => Session {
                volume: 80,
                playlist: db.playlists()?.first().map(|p| p.id),
                window_size: default_size(),
                ..Default::default()
            },
        };
        let current = match saved.current {
            Some(id) => db.get(id)?,
            None => None,
        };
        // 实际解码时长可能比曲库扫描值更准确，也可能是唯一可用的时长。
        let duration_ms = current.as_ref().map_or(0, |t| match saved.duration_ms {
            0 => t.duration_ms,
            ms => ms,
        });
        let state = Snapshot {
            window_size: window_size(saved.window_size),
            playlist: saved.playlist,
            grouping: saved.grouping,
            playing_list: match &current {
                Some(track) => db.containing_list(track.id, None)?.or(saved.queue),
                None => None,
            },
            current,
            duration_ms,
            position_ms: saved.position_ms.min(duration_ms),
            volume: saved.volume.min(100),
            normalization: saved.normalization,
            mode: saved.mode,
            theme: saved.theme,
            ..Snapshot::default()
        };

        let mut engine = Self {
            version: db.version()?,
            db,
            cleanup: None,
            cleanup_id: 0,
            removal: None,
            catalog: catalog::Catalog::default(),
            covers: media::CoverCache::default(),
            ui,
            state,
            light_theme: match (saved.theme, saved.light_theme) {
                (Theme::Dark, Theme::Dark) => Theme::Light,
                (Theme::Dark, previous) => previous,
                (light, _) => light,
            },
            system_dark: saved.system_dark,
            unmuted: match (saved.volume, saved.unmuted) {
                (0, 0) => 80,
                (0, v) | (v, _) => v.min(100),
            },

            order: Order::default(),
            preload: Preload::default(),
            seeking: false,
            retries: 0,
            retry: crossbeam_channel::never(),
            dismiss: crossbeam_channel::never(),
            analysis: Default::default(),
            want_review: false,
            analysis_failed: 0,
            original_grouping: Grouping::None,
            scanner: Scanner::spawn()?,
            folders: folders::Monitor::new()?,
            pending: 0,
            imported: 0,
            duplicates: 0,
            failed: 0,
        };
        engine.reload(&mut Output::default())?;
        if engine.state.current.is_some() {
            engine.reset_order()?;
        }
        let pending = engine.db.pending_paths()?;
        if !pending.is_empty() {
            engine.enqueue(pending, ScanKind::Recover)?;
        }
        if engine.state.normalization != Normalization::Off && engine.db.has_tracks()? {
            engine.analyze(false)?;
        }
        Ok(engine)
    }

    fn save(&self) -> Result<()> {
        let s = &self.state;
        let session = Session {
            window_size: s.window_size,
            unmuted: self.unmuted,
            playlist: s.playlist,
            current: s.current.as_ref().map(|t| t.id),
            position_ms: s.position_ms,
            duration_ms: s.duration_ms,
            volume: s.volume,
            normalization: s.normalization,
            mode: s.mode,
            theme: s.theme,
            light_theme: self.light_theme,
            system_dark: self.system_dark,
            grouping: if s.review {
                self.original_grouping
            } else {
                s.grouping
            },
            // 移出歌单后本轮仍沿用原来的相邻曲目，重启则从音乐库恢复。
            queue: match (s.playing_list, &s.current) {
                (Some(list), Some(track)) if !self.db.contains(list, track.id)? => None,
                (list, _) => list,
            },
        };
        self.db.save(&self.ui, &serde_json::to_string(&session)?)
    }

    fn refresh_tracks_and_order(&mut self) -> Result<()> {
        self.catalog.refresh(&self.db, &self.state.playlists)?;
        self.update_order_and_display()
    }

    fn refresh_playlists(&mut self, changed: &[PlaylistId], audio: &mut Output) -> Result<()> {
        if self.maintain(audio)? {
            return Ok(());
        }
        self.catalog.refresh_playlists(&self.db, changed)?;
        self.update_order_and_display()
    }

    fn refresh_removal(&mut self, list: Option<PlaylistId>, audio: &mut Output) -> Result<()> {
        if let Some(id) = list {
            self.sync_current(audio)?;
            self.refresh_playlists(&[id], audio)
        } else {
            self.reload(audio)
        }
    }

    fn update_order_and_display(&mut self) -> Result<()> {
        self.preload.refresh = true;
        let s = &mut self.state;
        if let (Some(list), Some(track)) = (s.playing_list, &s.current) {
            if s.playback != Playback::Stopped
                && let Some(target) = self.db.containing_list(track.id, Some(list))?
            {
                s.playing_list = Some(target);
            }
            self.order.update(
                self.catalog.queue(&self.db, s.playing_list, s.grouping)?,
                track.id,
                false,
            );
        }
        self.catalog.display(&self.db, &mut self.state)
    }

    fn reload(&mut self, audio: &mut Output) -> Result<()> {
        self.state.playlists = Arc::new(self.db.playlists()?);
        let deleted = |id| !self.state.playlists.iter().any(|p| p.id == id);
        if self.state.playlist.is_some_and(deleted) {
            self.state.playlist = None;
        }
        if self.state.playing_list.is_some_and(deleted) {
            self.stop(audio);
        }
        self.sync_current(audio)?;
        self.refresh_tracks_and_order()
    }

    fn set_status(&mut self, text: String) {
        self.dismiss = if text.is_empty() || self.state.scanning {
            crossbeam_channel::never()
        } else {
            crossbeam_channel::after(Duration::from_secs(4))
        };
        self.state.status = text;
    }

    pub fn run(
        mut self,
        rx: Receiver<Command>,
        mut theme_changes: Receiver<bool>,
        output: Arc<RwLock<Snapshot>>,
        notify: async_channel::Sender<()>,
    ) {
        let mut audio = Output::default();
        let mut lyrics = lyrics::Follow::default();
        self.load_artwork();
        let audio_tick = tick(Duration::from_millis(100));
        let idle = crossbeam_channel::never();
        let maintenance = tick(Duration::from_secs(1));
        let fallback = tick(Duration::from_secs(30));
        let saves = tick(Duration::from_secs(5));
        let mut publish = true;
        loop {
            if publish {
                lyrics.update(&mut self.state);
                let mut snapshot = self.state.clone();
                if let Some((done, total)) = snapshot.analysis_progress {
                    snapshot.analysis_hint = if done == total && self.want_review {
                        "正在比对指纹…".into()
                    } else {
                        format!("分析 {done}/{total}")
                    };
                }
                *output.write().unwrap() = snapshot;
                let _ = notify.try_send(());
            }
            if self.preload.refresh {
                self.prepare_next(&mut audio);
            }
            let monitor = if audio.active() { &audio_tick } else { &idle };
            let result = select! {
                recv(rx) -> msg => match msg {
                    Ok(command) => {
                        self.dispatch(command, &rx, &mut audio);
                        Ok(true)
                    }
                    Err(_) => break,
                },
                recv(theme_changes) -> event => match event {
                    Ok(dark) => {
                        let previous = self.state.theme;
                        self.system_theme_changed(dark);
                        Ok(self.state.theme != previous)
                    }
                    Err(_) => {
                        theme_changes = crossbeam_channel::never();
                        Ok(false)
                    }
                },
                recv(self.analysis.events) -> msg => match msg {
                    Ok(event) => self.analysis_event(event, &mut audio).map(|()| true),
                    Err(_) => {
                        self.analysis.stop();
                        self.state.analysis_progress = None;
                        Err(anyhow::anyhow!("分析线程已停止"))
                    }
                },
                recv(self.folders.changed) -> _ => {
                    self.folders.schedule_change();
                    Ok(false)
                },
                recv(fallback) -> _ => {
                    self.folders.schedule(false);
                    Ok(false)
                },
                recv(self.folders.due) -> _ => self.scan_folders().map(|()| false),
                recv(self.folders.results) -> msg => {
                    self.folders.busy = false;
                    match msg {
                        Ok(Ok(Some(changes))) => self.sync_folders(changes, &mut audio),
                        Ok(Ok(None)) => {
                            self.folders.schedule(false);
                            Ok(false)
                        }
                        Ok(Err(error)) => Err(error),
                        Err(_) => break,
                    }
                },
                recv(self.scanner.batches) -> batch => match batch {
                    Ok(batch) => self.receive(batch).map(|()| true),
                    Err(_) => {
                        self.scanner.batches = crossbeam_channel::never();
                        self.state.scanning = false;
                        Err(anyhow::anyhow!("导入线程已停止"))
                    }
                },
                recv(self.retry) -> _ => {
                    self.retry = crossbeam_channel::never();
                    self.advance(Advance::Next, &mut audio).map(|()| true)
                },
                recv(self.dismiss) -> _ => {
                    self.set_status(String::new());
                    Ok(true)
                },
                recv(audio.ended()) -> _ => self.finished(&mut audio).map(|()| true),
                recv(monitor) -> _ => self.progress(&mut audio)
                    .map(|()| self.state.playback != Playback::Paused),
                recv(maintenance) -> _ => self.maintain(&mut audio),
                recv(saves) -> _ => self.save().map(|()| false),
            };
            publish = match result {
                Ok(changed) => changed,
                Err(e) => {
                    self.set_status(format!("{e:#}"));
                    true
                }
            };
        }
        if let Err(e) = self.save() {
            eprintln!("保存播放进度失败 {e}");
        }
    }

    fn scan_folders(&mut self) -> Result<()> {
        self.folders.due = crossbeam_channel::never();
        if self.folders.busy || self.state.scanning {
            self.folders.due = crossbeam_channel::after(Duration::from_millis(350));
            return Ok(());
        }
        self.folders.scan(&self.db)
    }

    fn sync_folders(&mut self, changes: folders::Changes, audio: &mut Output) -> Result<bool> {
        if !self.db.apply_folders(&changes)? {
            self.folders.schedule(changes.manual);
            return Ok(false);
        }
        let changed = changes.changed();
        let refresh = changed || changes.manual || self.folders.unavailable != changes.unavailable;
        if refresh {
            if changed {
                self.invalidate_analysis()?;
            }
            if changed || changes.manual {
                self.reload(audio)?;
            } else if !self.maintain(audio)? {
                self.preload.refresh = true;
                self.catalog.invalidate_library();
                if self.state.playlist.is_none() {
                    self.catalog.display(&self.db, &mut self.state)?;
                }
            }
            self.folders.unavailable = changes.unavailable;
            let paths = self.db.pending_paths()?;
            if !paths.is_empty() {
                self.enqueue(paths, ScanKind::Recover)?;
            }
        }
        if changes.manual {
            let mut message = format!(
                "已刷新音乐库，新增 {} 首，移除 {} 首，重命名 {} 首",
                changes.added.len(),
                changes.removed.len(),
                changes.renamed.len()
            );
            if !self.folders.unavailable.is_empty() {
                message += &format!("，另有 {} 首暂不可用", self.folders.unavailable.len());
            }
            self.set_status(message);
        }
        Ok(refresh)
    }

    fn maintain(&mut self, audio: &mut Output) -> Result<bool> {
        if self
            .removal
            .is_some_and(|removal| Instant::now() >= removal.until)
        {
            self.db.forget_removal()?;
            self.removal = None;
        }
        let version = self.db.version()?;
        if self.version == version {
            return Ok(false);
        }
        self.reload(audio)?;
        self.version = version;
        Ok(true)
    }

    fn sync_current(&mut self, audio: &mut Output) -> Result<()> {
        if let Some(current) = &self.state.current {
            if let Some(track) = self.db.get(current.id)? {
                let album_changed = track.album != current.album || track.path != current.path;
                self.state.current = Some(track);
                if album_changed {
                    self.load_artwork();
                }
            } else if self.state.playback == Playback::Stopped {
                self.stop(audio);
            }
        }
        if self.state.playback == Playback::Stopped
            && self.retries == 0
            && let (Some(list), Some(track)) = (self.state.playing_list, &self.state.current)
        {
            self.state.playing_list = self.db.containing_list(track.id, Some(list))?;
            if self.state.playing_list.is_none() {
                self.stop(audio);
            }
        }
        Ok(())
    }

    fn load_artwork(&mut self) {
        if let Some(track) = &self.state.current {
            let art = media::artwork(Path::new(&track.path), &mut self.covers);
            self.state.lyrics = Arc::new(art.lines);
            self.state.cover = Some(art.cover);
            self.state.album_label = [track.album.as_str(), art.date.as_str()]
                .into_iter()
                .filter(|s| !s.is_empty())
                .collect::<Vec<_>>()
                .join(" · ");
        }
    }

    fn open(&mut self, playlist: Option<PlaylistId>, audio: &mut Output) -> Result<()> {
        if self.state.review {
            self.review(false)?;
        }
        let s = &mut self.state;
        ensure!(
            playlist.is_none_or(|id| s.playlists.iter().any(|p| p.id == id)),
            "找不到歌单"
        );
        if playlist.is_none() && s.playlist.is_some() {
            self.catalog.invalidate_library();
        }
        s.playlist = playlist;
        self.catalog.display(&self.db, s)?;
        self.maintain(audio).map(|_| ())
    }

    fn enqueue(&mut self, paths: Vec<PathBuf>, kind: ScanKind) -> Result<()> {
        ensure!(!paths.is_empty(), "没有可导入的文件");
        let retry = if matches!(kind, ScanKind::Import(_)) {
            self.db.pending_paths()?
        } else {
            Vec::new()
        };
        if matches!(kind, ScanKind::Import(_)) {
            for root in paths.iter().filter(|p| p.is_dir()) {
                if let Ok(dir) = root.canonicalize() {
                    self.folders.roots.insert(dir);
                }
            }
        }
        self.scanner.enqueue(Request { paths, retry, kind })?;
        if kind == ScanKind::Recover {
            return Ok(());
        }
        if self.pending == 0 {
            self.imported = 0;
            self.duplicates = 0;
            self.failed = 0;
        }
        self.pending += 1;
        self.state.scanning = true;
        self.set_status("正在读取音乐文件…".into());
        Ok(())
    }

    fn rescan(&mut self, tracks: &[Track]) -> Result<()> {
        self.db.rescan(tracks)?;
        if let Some(current) = &self.state.current
            && tracks.iter().any(|t| t.path == current.path)
            && let Some(track) = self.db.get(current.id)?
        {
            self.state.current = Some(track);
            self.load_artwork();
        }
        Ok(())
    }

    fn receive(&mut self, batch: Batch) -> Result<()> {
        if batch.kind == ScanKind::Recover {
            if !batch.tracks.is_empty() {
                self.rescan(&batch.tracks)?;
                self.refresh_tracks_and_order()?;
            }
            return Ok(());
        }
        if batch.finished {
            self.pending -= 1;
            if matches!(batch.kind, ScanKind::Import(_)) {
                self.folders.after_import();
            }
        }
        self.state.scanning = self.pending > 0;
        self.failed += batch.failed;
        self.duplicates += batch.duplicates;
        if !batch.tracks.is_empty() {
            if let ScanKind::Import(list) = batch.kind {
                let duplicates = self.db.import(list, &batch.tracks)?;
                self.imported += batch.tracks.len() - duplicates;
                self.duplicates += duplicates;
            } else {
                self.rescan(&batch.tracks)?;
                self.imported += batch.tracks.len();
            }
            self.refresh_tracks_and_order()?;
        }
        self.set_status(
            if self.duplicates > 0 && !self.state.scanning && self.failed == 0 {
                if self.imported == 0 {
                    "选择的歌曲已存在于当前歌单。".into()
                } else {
                    format!(
                        "已添加 {} 首歌曲，跳过 {} 首已存在的歌曲。",
                        self.imported, self.duplicates
                    )
                }
            } else if self.imported == 0 && self.failed == 0 {
                "未找到支持的音频文件".into()
            } else if self.failed == 0 && !self.state.scanning {
                String::new()
            } else {
                format!("已处理 {} 首，失败 {} 首", self.imported, self.failed)
            },
        );
        if batch.finished
            && self.pending == 0
            && self.state.normalization != Normalization::Off
            && self.db.has_tracks()?
        {
            self.analyze(self.want_review && self.state.analysis_progress.is_some())?;
        }
        Ok(())
    }

    fn dispatch(&mut self, first: Command, rx: &Receiver<Command>, audio: &mut Output) {
        use Command::*;
        let mut pending = std::iter::once(first)
            .chain(rx.try_iter().take(63))
            .peekable();
        while let Some(command) = pending.next() {
            let result = match (&command, pending.peek()) {
                (Seek(_), Some(Seek(_))) | (Play(_), Some(Play(_))) => continue,
                (PlayIn(a, _), Some(PlayIn(b, _))) if a == b => continue,
                (Next | Previous, Some(Next | Previous)) if self.state.current.is_some() => {
                    let current = self.state.current.as_ref().unwrap().id;
                    let direction = |cmd: Command| {
                        if matches!(cmd, Next) {
                            Advance::Next
                        } else {
                            Advance::Previous
                        }
                    };
                    let steps = std::iter::from_fn(|| {
                        pending
                            .next_if(|c| matches!(c, Next | Previous))
                            .map(direction)
                    });
                    let result = self.follow_steps(current, direction(command), steps, audio);
                    self.state.manual_step = self.state.current.is_some();
                    result
                }
                _ => self.apply(command, audio),
            };
            if let Err(err) = result {
                self.set_status(format!("{err:#}"));
            }
        }
    }

    fn apply(&mut self, command: Command, audio: &mut Output) -> Result<()> {
        use Command::*;
        let s = &mut self.state;
        match command {
            Normalize(mode) => {
                s.normalization = mode;
                if mode == Normalization::Off && !self.want_review && s.analysis_progress.is_some()
                {
                    self.analysis.stop();
                    s.analysis_progress = None;
                }
                if mode != Normalization::Off
                    && s.analysis_progress.is_none()
                    && s.duplicate_groups == 0
                    && self.db.has_tracks()?
                {
                    self.analyze(false)?;
                }
                self.update_gain(audio);
                self.save()?;
            }
            Analyze => self.analyze(true)?,
            CancelAnalysis => {
                self.analysis.stop();
                s.analysis_progress = None;
                self.set_status("分析已取消，已完成的结果已缓存".into());
            }
            Review(on) => self.review(on)?,
            Merge { keep, remove } => self.merge(keep, remove, audio)?,
            Import(paths) => self.enqueue(paths, ScanKind::Import(self.state.playlist))?,
            ImportTo(playlist, paths) => {
                if playlist != s.playlist {
                    self.open(playlist, audio)?;
                    ensure!(self.state.playlist == playlist, "目标歌单已删除");
                }
                self.enqueue(paths, ScanKind::Import(self.state.playlist))?;
            }
            RefreshFolders => self.folders.schedule(true),
            RescanLibrary => self.enqueue(self.db.paths()?, ScanKind::Refresh)?,
            Rescan(ids) => {
                let mut paths = Vec::new();
                for id in ids {
                    if let Some(t) = self.db.get(id)? {
                        paths.push(PathBuf::from(t.path));
                    }
                }
                self.enqueue(paths, ScanKind::Refresh)?;
            }
            WindowSize(w, h, maximized) => s.window_size = window_size((w, h, maximized)),
            SetTheme(theme) => self.choose_theme(theme),
            PlayIn(list, id) => {
                ensure!(self.db.contains(list, id)?, "歌单中没有这首歌");
                if s.playlist != Some(list) {
                    s.playlist = Some(list);
                    self.catalog.display(&self.db, s)?;
                }
                self.state.playing_list = Some(list);
                self.reset_order()?;
                self.start(Start::PlayAt(id, 0), audio)?;
            }
            Play(id) => {
                s.playing_list = match s.playlist {
                    Some(list) => Some(list),
                    None => self.db.containing_list(id, None)?,
                };
                self.reset_order()?;
                self.start(Start::PlayAt(id, 0), audio)?;
            }
            Toggle => match s.playback {
                Playback::Stopped => {
                    if let Some(t) = &s.current {
                        let (id, ms) = (t.id, s.position_ms);
                        self.start(Start::PlayAt(id, ms), audio)?;
                    } else {
                        self.play_first(audio)?;
                    }
                }
                Playback::Playing => {
                    audio.pause(true);
                    s.playback = Playback::Paused;
                    self.save()?;
                }
                Playback::Paused => self.resume(audio)?,
            },
            Stop => self.stop(audio),
            Next | Previous => {
                self.advance(
                    if matches!(command, Next) {
                        Advance::Next
                    } else {
                        Advance::Previous
                    },
                    audio,
                )?;
                self.state.manual_step = self.state.current.is_some();
            }
            BeginSeek => self.seeking = s.playback != Playback::Stopped,
            CommitSeek(fraction) => {
                if std::mem::take(&mut self.seeking) && fraction.is_finite() {
                    let ms = (fraction.clamp(0., 1.) * s.duration_ms as f64).round() as u64;
                    return self.apply(Seek(ms), audio);
                }
            }
            Seek(ms) => {
                if s.playback != Playback::Stopped {
                    let ms = ms.min(s.duration_ms);
                    audio.seek(ms);
                    s.position_ms = ms;
                    self.save()?;
                }
            }
            PreviewVolume(_) | Volume(_) | Mute => {
                s.volume = match command {
                    PreviewVolume(v) | Volume(v) => v.min(100),
                    _ if s.volume > 0 => 0,
                    _ => self.unmuted,
                };
                // 拖动途中的音量只用于试听，松手后才更新取消静音时恢复的值。
                if s.volume > 0 && !matches!(command, PreviewVolume(_)) {
                    self.unmuted = s.volume;
                }
                audio.volume(s.volume);
            }
            SetMode(_) | CycleMode => {
                self.preload.refresh = true;
                s.mode = match command {
                    SetMode(mode) => mode,
                    _ => match s.mode {
                        Mode::ListLoop => Mode::SingleLoop,
                        Mode::SingleLoop => Mode::Shuffle,
                        Mode::Shuffle => Mode::Sequential,
                        Mode::Sequential => Mode::ListLoop,
                    },
                };
                if s.playing_list.is_some() {
                    self.order.reset_shuffle();
                } else if s.current.is_some() {
                    self.reset_order()?;
                }
            }
            CycleTheme => {
                let next = match s.theme {
                    Theme::Light => Theme::Dark,
                    Theme::Dark => Theme::Xp,
                    Theme::Xp => Theme::Mac,
                    Theme::Mac => Theme::Light,
                };
                self.choose_theme(next);
            }
            PrepareSearch => self.catalog.prepare_search(s.playlist),
            Search(query) => {
                let trimmed = query.trim();
                if trimmed == s.query {
                    return Ok(());
                }
                s.query = trimmed.to_owned();
                self.catalog.display(&self.db, s)?;
            }
            LocateCurrent => {
                let Some(track) = &s.current else {
                    return Ok(());
                };
                let target = match s.playing_list {
                    Some(list) if self.db.contains(list, track.id)? => Some(list),
                    _ if self.db.get(track.id)?.is_some() => None,
                    _ => {
                        self.set_status("当前歌曲已从音乐库移除".into());
                        return Ok(());
                    }
                };
                s.query.clear();
                self.open(target, audio)?;
                self.state.locate_request = self.state.locate_request.wrapping_add(1);
            }
            Open(playlist) => self.open(playlist, audio)?,
            Group(grouping) => {
                s.grouping = grouping;
                self.catalog.display(&self.db, s)?;
            }
            Create(name) => {
                s.playlist = Some(self.db.create(&name)?);
                self.reload(audio)?;
            }
            Rename(id, name) => {
                self.db.rename(id, &name)?;
                self.reload(audio)?;
            }
            Delete(id) => {
                if s.playing_list == Some(id) {
                    self.preload.revoke_if(audio, |_| true);
                }
                self.db.delete(id)?;
                self.reload(audio)?;
            }
            AddTo(to, ids) => {
                if ids.is_empty() {
                    return Ok(());
                }
                let (transfer, added) = self.db.append(to, ids)?;
                s.transfer = s.playlist.map(|_| Arc::new(transfer));
                if added > 0 {
                    self.refresh_playlists(&[to], audio)?;
                } else if s.playlist.is_none() {
                    self.set_status("所选歌曲都已在该歌单中。".into());
                }
            }
            MoveTo {
                from,
                to,
                ids,
                before,
            } => {
                let moving_current = Some(from) == s.playing_list
                    && s.current.as_ref().is_some_and(|t| ids.contains(&t.id));
                if s.playing_list == Some(from) {
                    self.preload
                        .revoke_if(audio, |id| moving_current || ids.contains(&id));
                }
                let transfer = self.db.move_tracks(from, to, ids, before)?;
                s.transfer = Some(Arc::new(transfer));
                self.refresh_playlists(&[from, to], audio)?;
                if moving_current
                    && let Some(track) = &self.state.current
                    && self.db.contains(to, track.id)?
                {
                    self.state.manual_step = false;
                    self.state.playing_list = Some(to);
                    self.reset_order()?;
                }
            }
            Sort(list) => {
                self.db.sort(list)?;
                self.refresh_playlists(&[list], audio)?;
            }
            Remove(list, ids) => {
                ensure!(!s.review, "请通过右键菜单选择保留的版本");
                if list.is_none() || list == s.playing_list {
                    self.preload.revoke_if(audio, |id| ids.contains(&id));
                }
                let count = self.db.remove(list, &ids)?;
                if count > 0 {
                    self.removal = Some(PendingRemoval {
                        list,
                        until: Instant::now() + UNDO_WINDOW,
                    });
                    self.refresh_removal(list, audio)?;
                    self.set_status(format!(
                        "已移除 {count} 首，{} 秒内按 Ctrl+Z 撤销",
                        UNDO_WINDOW.as_secs()
                    ));
                }
            }
            UndoRemove => {
                if let Some(removal) = self.removal
                    && Instant::now() < removal.until
                {
                    self.db
                        .undo_remove()
                        .context("音乐库已更改，无法撤销移除")?;
                    self.removal = None;
                    self.refresh_removal(removal.list, audio)?;
                    self.set_status("已撤销移除".into());
                }
            }
            PreviewCleanup(scope) => {
                s.cleanup = None;
                self.cleanup = None;
                let plan = self.db.plan_cleanup(scope)?;
                self.cleanup_id += 1;
                if let Some(preview) = plan.preview(self.cleanup_id) {
                    s.cleanup = Some(preview);
                    self.cleanup = Some(plan);
                } else {
                    self.set_status(match scope {
                        CleanupScope::Playlists => "歌单中没有失效文件。".into(),
                        CleanupScope::Library => "音乐库中没有失效文件。".into(),
                    });
                }
            }
            ConfirmCleanup(id) => {
                if s.cleanup.take_if(|p| p.id == id).is_none() {
                    return Ok(());
                }
                let Some(plan) = self.cleanup.take() else {
                    return Ok(());
                };
                self.preload.revoke_if(audio, |id| plan.contains(id));
                let removed = self.db.cleanup(plan)?;
                self.set_status(format!("清理了 {removed} 条失效记录"));
                self.sync_current(audio)?;
                self.refresh_tracks_and_order()?;
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod properties;
