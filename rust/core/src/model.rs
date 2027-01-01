use serde::{Deserialize, Serialize};
use smol_str::SmolStr;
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
pub enum Normalization {
    #[default]
    Off,
    Track,
    Album,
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

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct ReviewVersion {
    pub number: usize,
    pub quality: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct Track {
    pub id: TrackId,
    pub title: SmolStr,
    pub artist: SmolStr,
    pub album: SmolStr,
    pub path: String,
    #[serde(flatten)]
    pub details: Arc<TrackDetails>,
    pub duration_ms: u64,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct TrackDetails {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub playlist_names: Option<Box<str>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub group_total: Option<std::num::NonZeroUsize>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub review: Option<Box<ReviewVersion>>,
    pub unavailable: bool,
}

impl std::ops::Deref for Track {
    type Target = TrackDetails;

    fn deref(&self) -> &TrackDetails {
        &self.details
    }
}

impl std::ops::DerefMut for Track {
    fn deref_mut(&mut self) -> &mut TrackDetails {
        Arc::make_mut(&mut self.details)
    }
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
    /// 行内时间点，距行首的毫秒数及对应的 UTF-8 字节位置。
    #[serde(skip)]
    pub cues: Arc<[(u64, usize)]>,
    /// 正 offset 使行首早于零的部分。
    #[serde(skip)]
    pub clipped_ms: u64,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
pub enum CleanupScope {
    Playlists,
    Library,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct CleanupPreview {
    pub id: u64,
    pub message: String,
}

#[derive(Debug, Serialize)]
pub struct Transfer {
    pub destination: PlaylistId,
    pub ids: Vec<TrackId>,
}

#[derive(Debug, Clone, Default, Serialize)]
pub struct Snapshot {
    pub transfer: Option<Arc<Transfer>>,
    pub cleanup: Option<CleanupPreview>,
    /// 歌单页按查询过滤，音乐库页保留完整歌单。当前页面的搜索结果见 tracks。
    pub tree: Arc<Vec<Branch>>,
    pub window_size: (u32, u32, bool),
    pub tracks: TrackList,
    pub playlists: Arc<Vec<Playlist>>,
    pub playlist: Option<PlaylistId>,
    pub grouping: Grouping,
    pub query: String,
    pub current: Option<Track>,
    pub album_label: String,
    pub playing_list: Option<PlaylistId>,
    /// 当前曲目是否由用户主动切换。自然播放下一首时保留正在编辑的选区。
    pub manual_step: bool,
    pub locate_request: u64,
    pub playback: Playback,
    pub position_ms: u64,
    pub duration_ms: u64,
    pub volume: u8,
    pub mode: Mode,
    pub theme: Theme,
    pub lyrics: Arc<Vec<Line>>,
    pub line: Option<usize>,
    /// 已唱部分的 UTF-8 结束位置，始终落在字素边界。
    pub sung: usize,
    #[serde(skip)]
    pub cover: Option<Arc<Vec<u8>>>,
    pub status: String,
    pub scanning: bool,
    pub normalization: Normalization,
    pub analysis_progress: Option<(usize, usize)>,
    pub analysis_hint: String,
    pub duplicate_groups: usize,
    pub review: bool,
}

impl Snapshot {
    pub fn current_id(&self) -> Option<TrackId> {
        self.current.as_ref().map(|track| track.id)
    }

    /// 封面在快照间共享，播放进度更新不需要重新解码或取色。
    pub fn cover_changed(&self, previous: Option<&Self>) -> bool {
        match (previous.map(|s| &s.cover), &self.cover) {
            (Some(Some(a)), Some(b)) => !Arc::ptr_eq(a, b),
            (Some(None), None) => false,
            _ => true,
        }
    }

    pub fn new_transfer(&self, old: &Self) -> Option<&Transfer> {
        let transfer = self.transfer.as_ref()?;
        (self.playlist.is_some()
            && !old
                .transfer
                .as_ref()
                .is_some_and(|prev| Arc::ptr_eq(prev, transfer)))
        .then_some(transfer)
    }

    pub fn result_count(&self) -> usize {
        if self.playlist.is_some() {
            self.tree.iter().map(|branch| branch.tracks.len()).sum()
        } else {
            self.tracks.len()
        }
    }

    pub fn reveal_current(&self, old: &Self) -> bool {
        self.locate_request != old.locate_request
            || self.manual_step
                && self.playlist.is_some()
                && self.playing_list.is_some()
                && (self.playing_list != old.playing_list
                    || self.current.as_ref().map(|t| t.id) != old.current.as_ref().map(|t| t.id))
    }

    /// 仅用于播放区，保留原始标签供分组、排序和搜索使用。
    pub fn artist_label(&self) -> &str {
        match &self.current {
            None => "本地音乐",
            Some(track) if track.artist.trim().is_empty() => "未知歌手",
            Some(track) => &track.artist,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum Command {
    Import(Vec<PathBuf>),
    ImportTo(Option<PlaylistId>, Vec<PathBuf>),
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
    /// 与切歌命令共用同一队列，拖动的归属不受界面刷新延迟影响。
    BeginSeek,
    CommitSeek(f64),
    PreviewVolume(u8),
    Volume(u8),
    Mute,
    CycleMode,
    CycleTheme,
    PrepareSearch,
    Search(String),
    LocateCurrent,
    Open(Option<PlaylistId>),
    Group(Grouping),
    Create(String),
    Rename(PlaylistId, String),
    Delete(PlaylistId),
    Remove(Option<PlaylistId>, Vec<TrackId>),
    UndoRemove,
    AddTo(PlaylistId, Vec<TrackId>),
    MoveTo {
        from: PlaylistId,
        to: PlaylistId,
        ids: Vec<TrackId>,
        before: Option<TrackId>,
    },
    Sort(PlaylistId),
    PreviewCleanup(CleanupScope),
    ConfirmCleanup(u64),
    Rescan(Vec<TrackId>),
    RescanLibrary,
    RefreshFolders,
    Normalize(Normalization),
    Analyze,
    CancelAnalysis,
    Review(bool),
    Merge {
        keep: TrackId,
        remove: TrackId,
    },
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn library_details_do_not_leak_into_the_playlist_snapshot() {
        let song = Track {
            path: "歌.wav".into(),
            ..Default::default()
        };
        let mut library = song.clone();
        library.playlist_names = Some("通勤".into());
        library.unavailable = true;
        let original = serde_json::to_value(song).unwrap();
        let displayed = serde_json::to_value(library).unwrap();
        assert!(original.get("playlist_names").is_none());
        assert_eq!(original["unavailable"], false);
        assert_eq!(displayed["playlist_names"], "通勤");
        assert_eq!(displayed["unavailable"], true);
        assert!(displayed.get("details").is_none());
    }

    #[test]
    fn artist_fallback_preserves_the_original_tags() {
        let mut snapshot = Snapshot::default();
        assert_eq!(snapshot.artist_label(), "本地音乐");
        snapshot.current = Some(Track {
            artist: "  ".into(),
            ..Default::default()
        });
        assert_eq!(snapshot.artist_label(), "未知歌手");
        assert_eq!(snapshot.current.as_ref().unwrap().artist, "  ");
        snapshot.current.as_mut().unwrap().artist = "歌手".into();
        assert_eq!(snapshot.artist_label(), "歌手");
    }
}
