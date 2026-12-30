//! 尺寸均为逻辑像素。调用方先扣除已展开的歌词侧栏。
use player_core::Theme;
use std::time::{Duration, Instant};

pub const RESIZE_BORDER: f32 = 8.;

/// 启动系统拖动后，窗口管理器可能接管松开事件，双击要以两次按下为准。
#[derive(Clone, Default)]
pub struct TitlePress(Option<(Instant, f32, f32)>);

impl TitlePress {
    pub fn double_click(&mut self, x: f32, y: f32) -> bool {
        let now = Instant::now();
        if let Some((last, px, py)) = self.0.take()
            && now.duration_since(last) <= Duration::from_millis(400)
            && (x - px).abs() <= 5.
            && (y - py).abs() <= 5.
        {
            return true;
        }
        self.0 = Some((now, x, y));
        false
    }
}

pub const fn margin(theme: Theme) -> f32 {
    if matches!(theme, Theme::Xp) { 13. } else { 11. }
}
