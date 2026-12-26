//! 尺寸均为逻辑像素。调用方先扣除已展开的歌词侧栏。
use player_core::Theme;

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
            assert!(compact(width - 1., theme));
            assert!(!compact(width, theme));
        }
    }

    #[test]
    fn empty_hint_uses_only_space_after_headers() {
        assert!(Hint::fit("空", false, 80., 100.).is_none());
        let small = Hint::fit("空", false, 34., 90.).unwrap();
        assert_eq!(small.text, SHORT_HINT);
        assert!(!small.button);
        assert!(Hint::fit("空", false, 34., 135.).unwrap().button);
        assert!(Hint::fit("没有匹配的歌曲", true, 0., 80.).unwrap().button);
    }
}
