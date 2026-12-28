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

pub fn compact(outer_width: f32, theme: Theme) -> bool {
    outer_width - 2. * margin(theme) < 500.
}

pub const SHORT_HINT: &str = "拖入音乐，或点上方＋添加";

/// 空歌单的标题仍然可以点击。只在最后一个标题下面的空白区绘制提示。
pub struct Hint {
    pub top: f32,
    pub text: &'static str,
    pub button: bool,
}

impl Hint {
    pub fn fit(text: &'static str, searching: bool, top: f32, height: f32) -> Option<Self> {
        let free = height - top;
        if free < 24. {
            return None;
        }
        let short = !searching && free < 96.;
        Some(Self {
            top,
            text: if short { SHORT_HINT } else { text },
            button: !short && free >= 72.,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn compact_matches_qt_content_width() {
        for (theme, width) in [
            (Theme::Light, 522.),
            (Theme::Dark, 522.),
            (Theme::Mac, 522.),
            (Theme::Xp, 526.),
        ] {
            for w in 340..=16384 {
                assert_eq!(compact(w as f32, theme), (w as f32) < width);
            }
        }
    }

    #[test]
    fn empty_hint_uses_only_space_after_headers() {
        for top in [0., 34., 80., 320.] {
            for free in -20..=200 {
                for searching in [false, true] {
                    let hint = Hint::fit("空", searching, top, top + free as f32);
                    assert_eq!(hint.is_some(), free >= 24);
                    if let Some(h) = hint {
                        assert_eq!(h.top, top);
                        assert_eq!(h.text == SHORT_HINT, !searching && free < 96);
                        assert_eq!(h.button, free >= if searching { 72 } else { 96 });
                    }
                }
            }
        }
    }
}
