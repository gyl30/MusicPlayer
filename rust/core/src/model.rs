use serde::{Deserialize, Serialize};
use std::{path::PathBuf, sync::Arc};

pub type TrackId = i64;
pub type PlaylistId = i64;
/// 快照共享整个列表，搜索结果只克隆命中的曲目引用。
pub type TrackList = Arc<[Arc<Track>]>;

#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize, PartialEq, Eq, Hash)]
pub enum Theme {
    #[default]
    Light,
    Dark,
    Xp,
    Mac,
}
#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize, PartialEq, Eq)]
pub enum Mode {
    #[default]
    ListLoop,
    SingleLoop,
    Shuffle,
    Sequential,
}
#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize, PartialEq, Eq)]
pub enum Grouping {
    #[default]
    None,
    Artist,
    Album,
}
#[derive(Debug, Clone, Copy, Default, Serialize, PartialEq, Eq)]
pub enum Playback {
    #[default]
    Stopped,
    Playing,
    Paused,
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct Track {
    pub id: TrackId,
    pub title: String,
    pub artist: String,
    pub album: String,
    pub path: String,
    pub duration_ms: u64,
}
impl Track {
    pub fn file_name(&self) -> &str {
        std::path::Path::new(&self.path)
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or_default()
    }
}
#[derive(Debug, Clone, Serialize)]
pub struct Branch {
    pub id: PlaylistId,
    pub name: String,
    pub total: usize,
    pub tracks: TrackList,
}
#[derive(Debug, Clone, Serialize)]
pub struct Playlist {
    pub id: PlaylistId,
    pub name: String,
}
#[derive(Debug, Clone, Serialize)]
pub struct Line {
    pub ms: u64,
    pub text: String,
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct Snapshot {
    pub tree: Arc<Vec<Branch>>,
    pub window_size: (u32, u32, bool),
    pub tracks: TrackList,
    pub playlists: Arc<Vec<Playlist>>,
    pub playlist: Option<PlaylistId>,
    pub grouping: Grouping,
    pub query: String,
    pub current: Option<Track>,
    pub playing_list: Option<PlaylistId>,
    pub playback: Playback,
    pub position_ms: u64,
    pub duration_ms: u64,
    pub volume: u8,
    pub mode: Mode,
    pub theme: Theme,
    pub lyrics: Arc<Vec<Line>>,
    pub line: Option<usize>,
    #[serde(skip)]
    pub cover: Option<Arc<Vec<u8>>>,
    pub status: String,
    pub scanning: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum Command {
    Import(Vec<PathBuf>),
    Play(TrackId),
    PlayIn(PlaylistId, TrackId),
    SetMode(Mode),
    SetTheme(Theme),
    WindowSize(u32, u32, bool),
    Toggle,
    Stop,
    Previous,
    Next,
    Seek(u64),
    Volume(u8),
    Mute,
    CycleMode,
    CycleTheme,
    Search(String),
    Open(Option<PlaylistId>),
    Group(Grouping),
    Create(String),
    Rename(PlaylistId, String),
    Delete(PlaylistId),
    Remove(Vec<TrackId>),
    AddTo(PlaylistId, Vec<TrackId>),
    MoveTo(PlaylistId, Vec<TrackId>, Option<TrackId>),
    Sort,
    Cleanup,
    Rescan(Vec<TrackId>),
    RescanLibrary,
}

pub fn clock(ms: u64) -> String {
    let s = ms / 1000;
    if s >= 3600 {
        format!("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60)
    } else {
        format!("{}:{:02}", s / 60, s % 60)
    }
}
impl Mode {
    pub fn label(self) -> &'static str {
        match self {
            Self::ListLoop => "列表循环",
            Self::SingleLoop => "单曲循环",
            Self::Shuffle => "随机播放",
            Self::Sequential => "顺序播放",
        }
    }
}
impl Theme {
    pub fn label(self) -> &'static str {
        match self {
            Self::Light => "亮色模式",
            Self::Dark => "暗色模式",
            Self::Xp => "XP 风格",
            Self::Mac => "Mac 风格",
        }
    }
}
