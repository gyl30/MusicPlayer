//! 与 default_cover.cpp 共享路径到图案的映射。MD5 仅用于选择稳定的颜色和图案。
mod samples;
use md5::{Digest, Md5};
use std::f32::consts::TAU;
use tiny_skia::{
    Color, FillRule, GradientStop, LineCap, LinearGradient, Paint, Path, PathBuilder, Pixmap,
    Point, Rect, SpreadMode, Stroke, Transform,
};

const SIDE: f32 = 480.;
const PALETTES: [[u32; 3]; 8] = [
    [0x4B3F9E, 0xC65B9B, 0xFFD3A8],
    [0x125E75, 0x36B39A, 0xE9F7C8],
    [0xC2483D, 0xF2A65A, 0xFFF0D2],
    [0x1F3C88, 0x4FA3D9, 0xDDF3FF],
    [0x2F6B46, 0xA3BE5C, 0xFBF3C4],
    [0x7A2E5D, 0xE0637A, 0xFFDCD6],
    [0x33415C, 0x8296B3, 0xF4E3C1],
    [0x8A5A2B, 0xDDB05F, 0xFFF5DC],
];

fn color(rgb: u32, alpha: u8) -> Color {
    let [_, r, g, b] = rgb.to_be_bytes();
    Color::from_rgba8(r, g, b, alpha)
}
fn paint(rgb: u32, alpha: u8) -> Paint<'static> {
    let mut paint = Paint::default();
    paint.set_color(color(rgb, alpha));
    paint
}
fn fill(image: &mut Pixmap, path: Path, paint: Paint) {
    image.fill_path(
        &path,
        &paint,
        FillRule::Winding,
        Transform::identity(),
        None,
    );
}

pub fn generate(path: &str) -> Vec<u8> {
    let hash = Md5::digest(path.as_bytes());
    let [start, end, accent] = PALETTES[hash[3] as usize % 8];
    let samples = samples::generate(u32::from_le_bytes([hash[0], hash[1], hash[2], 0]));
    let mut pairs = samples.as_chunks::<2>().0.iter();
    let mut sample = || {
        let pair = pairs.next().unwrap();
        let x = (u64::from(pair[1]) << 32) | u64::from(pair[0]);
        ((x >> 11) as f64 / (1u64 << 53) as f64) as f32
    };
    let mut image = Pixmap::new(SIDE as u32, SIDE as u32).unwrap();
    let background = Paint {
        shader: LinearGradient::new(
            Point::from_xy(0., 0.),
            Point::from_xy(SIDE, SIDE),
            vec![
                GradientStop::new(0., color(start, 255)),
                GradientStop::new(1., color(end, 255)),
            ],
            SpreadMode::Pad,
            Transform::identity(),
        )
        .unwrap(),
        ..Default::default()
    };
    image.fill_rect(
        Rect::from_xywh(0., 0., SIDE, SIDE).unwrap(),
        &background,
        Transform::identity(),
        None,
    );
    match hash[4] % 4 {
        0 => {
            // GCC 编译的 Qt 版先求值 QPointF 的第二个参数。
            let y = SIDE * (0.52 + sample() * 0.16);
            let x = SIDE * (0.52 + sample() * 0.16);
            let circle = |radius| PathBuilder::from_circle(x, y, SIDE * 0.4 * radius).unwrap();
            fill(&mut image, circle(1.), paint(0x14141C, 215));
            for ring in 0..6 {
                image.stroke_path(
                    &circle(0.48 + ring as f32 * 0.09),
                    &paint(0xffffff, 34),
                    &Stroke {
                        width: 2.,
                        ..Default::default()
                    },
                    Transform::identity(),
                    None,
                );
            }
            fill(&mut image, circle(0.34), paint(accent, 255));
            fill(&mut image, circle(0.05), paint(0x14141C, 255));
        }
        1 => {
            for layer in 0..4 {
                let base = SIDE * (0.4 + layer as f32 * 0.15);
                let height = SIDE * (0.05 + sample() * 0.06);
                let phase = sample() * TAU;
                let frequency = (0.8 + sample() * 0.8) * TAU / SIDE;
                let mut p = PathBuilder::new();
                p.move_to(0., SIDE);
                for x in (0..=480).step_by(4) {
                    p.line_to(
                        x as f32,
                        base + height * (phase + x as f32 * frequency).sin(),
                    );
                }
                p.line_to(SIDE, SIDE);
                p.close();
                fill(
                    &mut image,
                    p.finish().unwrap(),
                    paint(accent, (255. * (0.16 + layer as f32 * 0.12)).round() as u8),
                );
            }
        }
        2 => {
            let step = SIDE * 0.8 / 9.;
            let width = step * 0.56;
            for i in 0..9 {
                let half = (SIDE * (0.14 + sample() * 0.46) - width) * 0.5;
                let x = SIDE * 0.1 + (i as f32 + 0.5) * step;
                let mut p = PathBuilder::new();
                p.move_to(x, SIDE * 0.5 - half);
                p.line_to(x, SIDE * 0.5 + half);
                image.stroke_path(
                    &p.finish().unwrap(),
                    &paint(accent, 224),
                    &Stroke {
                        width,
                        line_cap: LineCap::Round,
                        ..Default::default()
                    },
                    Transform::identity(),
                    None,
                );
            }
        }
        _ => {
            let y = (samples[0] >> 31) as f32 * SIDE;
            let x = (samples[1] >> 31) as f32 * SIDE;
            sample();
            for n in (1..=5).rev() {
                let radius = SIDE * (0.21 * n as f32 + sample() * 0.05);
                fill(
                    &mut image,
                    PathBuilder::from_circle(x, y, radius).unwrap(),
                    paint(accent, 38),
                );
            }
        }
    }
    image.encode_png().unwrap()
}
