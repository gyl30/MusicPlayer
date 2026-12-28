mod analysis;
mod av;
mod catalog;
mod cover;
mod engine;
mod folders;
mod library;
mod lyrics;
mod media;
mod model;
mod playback;
mod queue;
mod scan;
mod tag_text;
pub use catalog::match_ranges;
pub use media::AUDIO_EXTENSIONS;
pub use model::*;

use anyhow::{Context, Result};
use crossbeam_channel::{Sender, unbounded};
use directories::ProjectDirs;
use engine::appearance::SystemTheme;
use std::{
    path::{Path, PathBuf},
    sync::{Arc, RwLock},
    thread::{self, JoinHandle},
};

#[derive(Clone)]
pub struct Player(Arc<Client>);

struct Client {
    commands: Option<Sender<Command>>,
    _system_theme: Option<SystemTheme>,
    snapshot: Arc<RwLock<Snapshot>>,
    updates: async_channel::Receiver<()>,
    worker: Option<JoinHandle<()>>,
}

impl Drop for Client {
    fn drop(&mut self) {
        // 先关闭命令通道，再等待核心保存进度并释放设备。
        self.commands.take();
        if let Some(worker) = self.worker.take()
            && worker.join().is_err()
        {
            eprintln!("播放线程异常退出");
        }
    }
}

impl Player {
    pub fn data_dir() -> Result<PathBuf> {
        std::env::var_os("MUSICPLAYER_DATA_DIR")
            .map(PathBuf::from)
            .or_else(|| {
                ProjectDirs::from("", "", "MusicPlayerRust").map(|p| p.data_local_dir().to_owned())
            })
            .context("无法定位数据目录")
    }

    pub fn new() -> Result<Self> {
        let dir = Self::data_dir()?;
        let mut args = std::env::args_os();
        let executable = PathBuf::from(args.next().unwrap_or_default());
        let ui = executable
            .file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("default");
        let player = Self::start(&dir, ui, Some(SystemTheme::watch()))?;
        let paths: Vec<_> = args.map(PathBuf::from).collect();
        if !paths.is_empty() {
            player.send(Command::Import(paths));
        }
        Ok(player)
    }

    pub fn open(dir: &Path, ui: &str) -> Result<Self> {
        Self::start(dir, ui, None)
    }

    fn start(dir: &Path, ui: &str, system_theme: Option<SystemTheme>) -> Result<Self> {
        let (commands, rx) = unbounded();
        let mut engine = engine::Engine::new(library::Library::open(dir)?, ui.to_owned())?;
        let changes = system_theme
            .as_ref()
            .map_or_else(crossbeam_channel::never, |monitor| {
                monitor.initialize(&mut engine);
                monitor.changes.clone()
            });
        let snapshot = Arc::new(RwLock::new(engine.state.clone()));
        let output = snapshot.clone();
        let (notify, updates) = async_channel::bounded(1);
        let worker = thread::Builder::new()
            .name("music-player".into())
            .spawn(move || engine.run(rx, changes, output, notify))?;
        Ok(Self(Arc::new(Client {
            commands: Some(commands),
            _system_theme: system_theme,
            snapshot,
            updates,
            worker: Some(worker),
        })))
    }

    pub fn send(&self, command: Command) {
        if let Some(sender) = &self.0.commands
            && sender.send(command).is_err()
        {
            self.0.snapshot.write().unwrap().status = "播放线程已停止".into();
        }
    }

    /// 单个界面消费通知后读取最新快照。慢帧只保留一个待处理的刷新请求。
    pub fn updates(&self) -> async_channel::Receiver<()> {
        self.0.updates.clone()
    }

    pub fn snapshot(&self) -> Snapshot {
        self.0.snapshot.read().unwrap().clone()
    }
}
