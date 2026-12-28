//! Qt app_frame 的封面取色。切换封面或主题时计算一次，渐变到窗口高度的 55% 结束。
use player_core::{Snapshot, Theme};
use std::time::{Duration, Instant};

pub const FADE_TIME: Duration = Duration::from_millis(300);

/// 只在封面或主题变化时取色。切歌从当前帧过渡，换主题直接使用新配色。
#[derive(Clone, Copy)]
pub struct Fade {
    theme: Theme,
    from: [u8; 3],
    to: [u8; 3],
    start: Option<Instant>,
}

impl Fade {
    pub fn new(s: &Snapshot) -> Self {
        let to = target(s);
        Self {
            theme: s.theme,
            from: to,
            to,
            start: None,
        }
    }

    pub fn update(&mut self, s: &Snapshot) {
        self.retarget(s.theme, target(s), Instant::now());
    }

    fn retarget(&mut self, theme: Theme, to: [u8; 3], now: Instant) {
        if self.theme == theme && self.to == to {
            return;
        }
        let from = self.color(now);
        self.start = (theme == self.theme && from != to).then_some(now);
        self.theme = theme;
        self.from = from;
        self.to = to;
    }

    pub fn color(&self, now: Instant) -> [u8; 3] {
        let Some(start) = self.start else {
            return self.to;
        };
        let t =
            (now.saturating_duration_since(start).as_secs_f32() / FADE_TIME.as_secs_f32()).min(1.);
        std::array::from_fn(|i| {
            let a = f32::from(self.from[i]);
            (a + (f32::from(self.to[i]) - a) * t).round() as u8
        })
    }

    pub fn running(&self, now: Instant) -> bool {
        self.start
            .is_some_and(|t| now.saturating_duration_since(t) < FADE_TIME)
    }
}

pub fn target(s: &Snapshot) -> [u8; 3] {
    cover_tint(s.theme, s.cover.as_ref().map_or(&[], |png| png.as_slice()))
}

pub fn cover_tint(theme: Theme, data: &[u8]) -> [u8; 3] {
    let (base, lightness, mix) = match theme {
        Theme::Xp => return [236, 233, 216],
        Theme::Mac => return [232, 232, 232],
        Theme::Dark => ([20, 21, 24], 0.42, 0.26),
        Theme::Light => ([251, 251, 252], 0.60, 0.17),
    };
    if data.is_empty() {
        return base;
    }
    let Ok(cover) = image::load_from_memory(data) else {
        return base;
    };
    let sample = cover
        .resize_exact(24, 24, image::imageops::FilterType::Triangle)
        .to_rgb8();
    let mut sum = [0.; 3];
    let mut total = 0.;
    for pixel in sample.pixels() {
        let rgb = pixel.0.map(|c| f32::from(c) / 255.);
        let (min, max) = bounds(rgb);
        let weight = 0.05 + max - min;
        for (s, channel) in sum.iter_mut().zip(rgb) {
            *s += channel * weight;
        }
        total += weight;
    }
    let rgb = sum.map(|s| s / total);
    let (min, max) = bounds(rgb);
    let range = (max - min).max(f32::EPSILON);
    let saturation = ((max - min) / (1. - (max + min - 1.).abs()).max(f32::EPSILON)).min(0.7);
    // 色相不变，原 RGB 三通道在色度范围内的相对位置也不变。
    let chroma = (1. - f32::abs(2. * lightness - 1.)) * saturation;
    std::array::from_fn(|i| {
        let tint = lightness + ((rgb[i] - min) / range - 0.5) * chroma;
        (f32::from(base[i]) * (1. - mix) + tint * 255. * mix).round() as u8
    })
}

fn bounds(rgb: [f32; 3]) -> (f32, f32) {
    (
        rgb.into_iter().fold(1., f32::min),
        rgb.into_iter().fold(0., f32::max),
    )
}

/// 统一采用 sRGB 色阶，避免不同渲染器自动插值或抖动改变背景颜色。
pub fn cover_gradient(theme: Theme, top: [u8; 3]) -> Option<image::RgbaImage> {
    let base = cover_tint(theme, &[]);
    if top == base {
        return None;
    }
    Some(gradient(top, base))
}

fn gradient(top: [u8; 3], base: [u8; 3]) -> image::RgbaImage {
    const LAST: u32 = 1023;
    image::RgbaImage::from_fn(1, LAST + 1, |_, y| {
        let [r, g, b] = std::array::from_fn(|i| {
            let value = u32::from(top[i]) * (LAST - y) + u32::from(base[i]) * y;
            ((value + LAST / 2) / LAST) as u8
        });
        image::Rgba([r, g, b, 255])
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn changing_tracks_mid_fade_is_continuous_but_themes_switch_immediately() {
        let mut fade = Fade::new(&Snapshot::default());
        let now = Instant::now();
        fade.retarget(Theme::Light, [231, 211, 242], now);
        let half = now + FADE_TIME / 2;
        assert_eq!(fade.color(half), [241, 231, 247]);
        fade.retarget(Theme::Light, [221, 231, 227], half);
        assert_eq!(fade.color(half), [241, 231, 247]);
        assert_eq!(fade.color(half + FADE_TIME), [221, 231, 227]);
        assert!(!fade.running(half + FADE_TIME));
        fade.retarget(Theme::Dark, [35, 28, 40], now + FADE_TIME);
        assert_eq!(fade.color(now + FADE_TIME), [35, 28, 40]);
        assert!(!fade.running(now + FADE_TIME));
    }

    #[test]
    fn gradient_preserves_srgb_endpoints_and_direction() {
        let ramp = gradient([250, 40, 188], [20, 130, 188]);
        assert_eq!(ramp.get_pixel(0, 0).0, [250, 40, 188, 255]);
        assert_eq!(ramp.get_pixel(0, ramp.height() / 2).0, [135, 85, 188, 255]);
        assert_eq!(ramp.get_pixel(0, ramp.height() - 1).0, [20, 130, 188, 255]);
        for (a, b) in ramp.pixels().zip(ramp.pixels().skip(1)) {
            assert!(a[0] >= b[0] && a[1] <= b[1] && a[2] == b[2]);
        }
    }
}
