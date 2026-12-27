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

/// winit 把 X11 离散滚轮的按下和释放都转成一格，滚动轴则每次只上报一次。
#[derive(Clone, Debug)]
pub enum Wheel {
    Axis,
    Buttons { pending: Option<f32> },
}

#[cfg(target_os = "linux")]
fn buttons_only() -> Option<bool> {
    use x11rb::protocol::xinput::{ConnectionExt, Device, DeviceClassData};

    let (conn, _) = x11rb::connect(None).ok()?;
    conn.xinput_xi_query_version(2, 1).ok()?.reply().ok()?;
    let devices = conn
        .xinput_xi_query_device(Device::ALL)
        .ok()?
        .reply()
        .ok()?;
    let mut buttons = false;
    for device in devices.infos.iter().filter(|device| device.enabled) {
        for class in &device.classes {
            match &class.data {
                DeviceClassData::Scroll(_) => return Some(false),
                DeviceClassData::Button(info) if info.labels.len() >= 5 => buttons = true,
                _ => {}
            }
        }
    }
    Some(buttons)
}

impl Default for Wheel {
    fn default() -> Self {
        #[cfg(target_os = "linux")]
        if std::env::var_os("DISPLAY").is_some()
            && std::env::var_os("WAYLAND_DISPLAY").is_none()
            && buttons_only() == Some(true)
        {
            return Self::Buttons { pending: None };
        }
        Self::Axis
    }
}

impl Wheel {
    pub fn accept(&mut self, delta: f32) -> bool {
        let Self::Buttons { pending } = self else {
            return true;
        };
        if pending.take() == Some(delta) {
            return false;
        }
        *pending = (delta.abs() == 1.).then_some(delta);
        true
    }
}

#[derive(Clone, Copy, Debug)]
pub enum VolumeKey {
    Up,
    Down,
    Home,
    End,
}

impl VolumeKey {
    pub fn apply(self, current: u8) -> u8 {
        match self {
            Self::Up => current.saturating_add(5).min(100),
            Self::Down => current.saturating_sub(5),
            Self::Home => 0,
            Self::End => 100,
        }
    }
}

pub fn lyrics_button(available: bool, open: bool) -> Control {
    match (available, open) {
        (false, _) => Control {
            icon: "lyrics-unavailable",
            label: "无歌词",
        },
        (true, true) => Control {
            icon: "lyrics-active",
            label: "隐藏歌词",
        },
        (true, false) => Control {
            icon: "lyrics",
            label: "显示歌词",
        },
    }
}

pub fn lyrics_tooltip(available: bool, open: bool) -> &'static str {
    match (available, open) {
        (false, false) => "当前歌曲没有歌词，点击显示歌词",
        (false, true) => "当前歌曲没有歌词，点击隐藏歌词",
        (true, _) => lyrics_button(available, open).label,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pair_x11_button_events_without_losing_continuous_scroll() {
        let mut wheel = Wheel::Buttons { pending: None };
        for delta in [1., 1., -1., -1.] {
            assert!(wheel.accept(delta));
            assert!(!wheel.accept(delta));
        }
        for delta in [0.1, 0.1, 2., 2., 1., -1.] {
            assert!(wheel.accept(delta));
        }
        let mut axis = Wheel::Axis;
        for delta in [1., 1., -1., -1., 0.5, 0.5] {
            assert!(axis.accept(delta));
        }
    }

    #[test]
    fn volume_keys_match_qt_at_the_bounds() {
        for current in 0..=100 {
            assert_eq!(VolumeKey::Up.apply(current), (current + 5).min(100));
            assert_eq!(VolumeKey::Down.apply(current), current.saturating_sub(5));
            assert_eq!(VolumeKey::Home.apply(current), 0);
            assert_eq!(VolumeKey::End.apply(current), 100);
        }
    }

    #[test]
    fn empty_lyrics_can_be_shown_and_hidden() {
        for open in [false, true] {
            let button = lyrics_button(false, open);
            assert_eq!(
                (button.icon, button.label),
                ("lyrics-unavailable", "无歌词")
            );
            let action = lyrics_button(true, open).label;
            assert!(lyrics_tooltip(false, open).ends_with(action));
        }
    }
}
