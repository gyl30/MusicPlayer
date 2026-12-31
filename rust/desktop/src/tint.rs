//! Qt app_frame 的封面取色。切换封面或主题时计算一次，渐变到窗口高度的 55% 结束。
use image::{DynamicImage, RgbaImage};
use player_core::{Snapshot, Theme};
use std::time::Duration;

pub const FADE_TIME: Duration = Duration::from_millis(300);

pub fn prepare(s: &Snapshot) -> (Option<RgbaImage>, [u8; 3]) {
    let image = s
        .cover
        .as_ref()
        .and_then(|png| image::load_from_memory_with_format(png, image::ImageFormat::Png).ok());
    let color = cover_tint(s.theme, image.as_ref());
    let pixels = image.map(|image| match s.theme {
        Theme::Mac | Theme::Xp => image.into_rgba8(),
        Theme::Light | Theme::Dark => rounded_square(image),
    });
    (pixels, color)
}

// Slint 软件渲染器的矩形裁剪不保留圆角。
fn rounded_square(image: DynamicImage) -> RgbaImage {
    let (width, height) = (image.width(), image.height());
    let side = width.min(height);
    let mut pixels = if width == height {
        image.into_rgba8()
    } else {
        image
            .crop_imm((width - side) / 2, (height - side) / 2, side, side)
            .into_rgba8()
    };
    let radius = side as f32 * 12. / 160.;
    for y in 0..radius.ceil() as u32 {
        for x in 0..radius.ceil() as u32 {
            let dx = radius - x as f32 - 0.5;
            let dy = radius - y as f32 - 0.5;
            if dx <= 0. || dy <= 0. {
                continue;
            }
            let alpha = (radius + 0.5 - dx.hypot(dy)).clamp(0., 1.);
            for i in [x, side - 1 - x] {
                for j in [y, side - 1 - y] {
                    let a = &mut pixels.get_pixel_mut(i, j).0[3];
                    *a = (f32::from(*a) * alpha).round() as u8;
                }
            }
        }
    }
    pixels
}

fn cover_tint(theme: Theme, image: Option<&DynamicImage>) -> [u8; 3] {
    let (base, lightness, mix) = match theme {
        Theme::Xp => return [236, 233, 216],
        Theme::Mac => return [232, 232, 232],
        Theme::Dark => ([20, 21, 24], 0.42, 0.26),
        Theme::Light => ([251, 251, 252], 0.60, 0.17),
    };
    let Some(cover) = image else {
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tint_uses_the_whole_cover_before_rounding_the_center_crop() {
        let blue = image::Rgba([0, 0, 255, 85]);
        let red = image::Rgba([255, 0, 0, 255]);
        let original = RgbaImage::from_fn(
            160,
            40,
            |x, _| if (60..100).contains(&x) { blue } else { red },
        );
        let mut png = std::io::Cursor::new(Vec::new());
        original
            .write_to(&mut png, image::ImageFormat::Png)
            .unwrap();
        let mut state = Snapshot {
            cover: Some(png.into_inner().into()),
            ..Default::default()
        };
        for theme in [Theme::Light, Theme::Dark] {
            state.theme = theme;
            let (pixels, [r, _, b]) = prepare(&state);
            assert!(r > b);
            let square = pixels.unwrap();
            assert_eq!(square.dimensions(), (40, 40));
            assert_eq!(square[(0, 20)], blue);
            assert_eq!(square[(39, 20)], blue);
            for corner in [(0, 0), (0, 39), (39, 0), (39, 39)] {
                assert_eq!(square[corner][3], 0);
            }
        }
        for theme in [Theme::Xp, Theme::Mac] {
            state.theme = theme;
            assert_eq!(prepare(&state).0.unwrap(), original);
        }
    }

    #[test]
    fn unreadable_cover_restores_the_page_background() {
        let state = Snapshot {
            theme: Theme::Dark,
            cover: Some(vec![0, 1, 2].into()),
            ..Default::default()
        };
        assert_eq!(prepare(&state), (None, [20, 21, 24]));
    }
}
