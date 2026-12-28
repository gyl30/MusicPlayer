//! 配色按控件用途命名，框架只负责将 RGB 转成本地颜色。
use player_core::Theme;

#[derive(Clone, Copy)]
pub struct Palette<C> {
    pub theme: Theme,
    pub bg: C,
    pub fg: C,
    pub muted: C,
    pub active: C,
    pub accent: C,
    pub tab: C,
    pub selected: C,
    pub row_selection: C,
    pub match_background: C,
    pub border: C,
    pub lyric_text: C,
    pub lyric_background: C,
    pub top: f32,
    pub margin: f32,
    pub classic: bool,
}

impl<C> Palette<C> {
    pub fn new(theme: Theme, rgb: impl Fn(u32) -> C) -> Self {
        let (lyric_text, lyric_background) = match theme {
            Theme::Light => (0x0d5dbc, 0xe3eefc),
            Theme::Dark => (0x8cc3ff, 0x1e3348),
            Theme::Xp => (0x0b4fce, 0xdce8fb),
            Theme::Mac => (0x1450a8, 0xcfe3fa),
        };
        let [bg, fg, muted, active, accent, tab, selected, border] = match theme {
            Theme::Light => [
                0xfbfbfc, 0x1d1f23, 0x5b616b, 0x0d5dbc, 0x1478e8, 0xe3eefc, 0xcfe2fa, 0xd9dce1,
            ],
            Theme::Dark => [
                0x141518, 0xf1f2f4, 0xaeb3bb, 0x8cc3ff, 0x61acfa, 0x1e3348, 0x25425f, 0x303339,
            ],
            Theme::Xp => [
                0xece9d8, 0, 0x4d4d4d, 0xffffff, 0x109810, 0xfafafa, 0x1e4fa0, 0x0a50ce,
            ],
            Theme::Mac => [
                0xe8e8e8, 0, 0x4d4d4d, 0xffffff, 0x397ad6, 0x6f7885, 0x1c4f9e, 0x7a7a7a,
            ],
        }
        .map(&rgb);
        Self {
            theme,
            bg,
            fg,
            muted,
            active,
            accent,
            tab,
            selected,
            border,
            match_background: rgb(if theme == Theme::Dark {
                0x705410
            } else {
                0xffe89b
            }),
            row_selection: rgb(match theme {
                Theme::Light => 0xe6e8ec,
                Theme::Dark => 0x2f3238,
                Theme::Xp => 0x316ac5,
                Theme::Mac => 0x2f6fcc,
            }),
            lyric_text: rgb(lyric_text),
            lyric_background: rgb(lyric_background),
            top: match theme {
                Theme::Mac => 31.,
                Theme::Xp => 35.,
                _ => 41.,
            },
            margin: crate::layout::margin(theme),
            classic: matches!(theme, Theme::Xp | Theme::Mac),
        }
    }
}

#[derive(Clone, Copy)]
pub struct SongColors<C> {
    pub background: Option<C>,
    pub title: C,
    pub detail: C,
    pub duration: C,
}

impl<C: Copy> Palette<C> {
    pub fn song(&self, playing: bool, selected: bool) -> SongColors<C> {
        let background = match (playing, selected) {
            (true, true) => Some(self.selected),
            (true, false) => Some(self.lyric_background),
            (false, true) => Some(self.row_selection),
            (false, false) => None,
        };
        let inverse = selected && self.classic;
        let title = if inverse {
            self.active
        } else if playing {
            self.lyric_text
        } else {
            self.fg
        };
        let detail = if inverse { self.active } else { self.muted };
        SongColors {
            background,
            title,
            detail,
            duration: if playing { title } else { detail },
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn luminance(rgb: u32) -> f64 {
        let [_, r, g, b] = rgb.to_be_bytes();
        let linear = |c| {
            let v = f64::from(c) / 255.;
            if v <= 0.04045 {
                v / 12.92
            } else {
                ((v + 0.055) / 1.055).powf(2.4)
            }
        };
        0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b)
    }
    #[test]
    fn playback_and_selection_have_distinct_backgrounds() {
        for theme in [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac] {
            let p = Palette::new(theme, |v| v);
            let colors = [(false, false), (true, false), (false, true), (true, true)]
                .map(|(playing, selected)| p.song(playing, selected).background);
            assert_eq!(
                colors
                    .into_iter()
                    .collect::<std::collections::HashSet<_>>()
                    .len(),
                4
            );
        }
    }

    #[test]
    fn lyrics_and_secondary_text_contrast() {
        for theme in [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac] {
            let p = Palette::new(theme, |v| v);
            for (fg, bg) in [
                (p.lyric_text, p.lyric_background),
                (p.muted, p.bg),
                (p.fg, p.match_background),
                (p.active, p.selected),
                (p.song(false, true).detail, p.row_selection),
            ] {
                let (a, b) = (luminance(fg), luminance(bg));
                let ratio = (a.max(b) + 0.05) / (a.min(b) + 0.05);
                assert!(ratio >= 4.5, "{theme:?} {fg:06x}/{bg:06x} {ratio:.2}");
            }
        }
    }
}
