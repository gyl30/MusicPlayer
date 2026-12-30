//! Qt app_frame 的封面取色。切换封面或主题时计算一次，渐变到窗口高度的 55% 结束。
use player_core::{Snapshot, Theme};
use std::time::Duration;

pub const FADE_TIME: Duration = Duration::from_millis(300);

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
