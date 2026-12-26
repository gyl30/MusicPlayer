//! 播放按钮的图标和无障碍名称随同一份播放快照变化。
use player_core::{Mode, Playback, Snapshot};

pub struct Control {
    pub icon: &'static str,
    pub label: &'static str,
}

pub struct Transport {
    pub mode: Control,
    pub toggle: Control,
    pub mute: Control,
}

impl From<&Snapshot> for Transport {
    fn from(s: &Snapshot) -> Self {
        let mode = Control {
            icon: match s.mode {
                Mode::ListLoop => "repeat",
                Mode::SingleLoop => "repeat-one",
                Mode::Shuffle => "shuffle",
                Mode::Sequential => "sequential",
            },
            label: s.mode.label(),
        };
        let toggle = if s.playback == Playback::Playing {
            Control {
                icon: "pause",
                label: "暂停",
            }
        } else {
            Control {
                icon: "play",
                label: "播放",
            }
        };
        let mute = if s.volume == 0 {
            Control {
                icon: "volume-muted",
                label: "取消静音",
            }
        } else {
            Control {
                icon: "volume",
                label: "静音",
            }
        };
        Self { mode, toggle, mute }
    }
}
