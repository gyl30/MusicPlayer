//! 直接打包 Qt 版的 SVG，专属资源和调色规则与 themed_icon.cpp 一致。
use player_core::Theme;
use resvg::{tiny_skia, usvg};
use std::{
    collections::HashMap,
    sync::{Arc, LazyLock, Mutex},
};

macro_rules! icons {
    ($dir:literal, $($name:literal),+) => {
        &[$(($name, include_str!(concat!("../../../icons/", $dir, $name, ".svg")))),+]
    };
}
type Catalog = &'static [(&'static str, &'static str)];
const BASE: Catalog = icons!(
    "",
    "add",
    "app_icon",
    "chevron-down",
    "chevron-right",
    "clear",
    "close",
    "lyrics-active",
    "lyrics-unavailable",
    "lyrics",
    "maximize",
    "minimize",
    "next",
    "pause",
    "play",
    "previous",
    "repeat-one",
    "repeat",
    "scroll-down",
    "scroll-up",
    "search",
    "sequential",
    "shuffle",
    "song",
    "stop",
    "theme",
    "volume-muted",
    "volume"
);
const XP: Catalog = icons!(
    "xp/",
    "add",
    "chevron-down",
    "chevron-right",
    "clear",
    "close",
    "lyrics-active",
    "lyrics-unavailable",
    "lyrics",
    "maximize",
    "minimize",
    "next",
    "pause",
    "play",
    "previous",
    "repeat-one",
    "repeat",
    "search",
    "sequential",
    "shuffle",
    "stop",
    "theme",
    "volume-muted",
    "volume"
);
const MAC: Catalog = icons!(
    "mac/",
    "add",
    "chevron-down",
    "chevron-right",
    "clear",
    "lyrics-active",
    "lyrics-unavailable",
    "lyrics",
    "next",
    "pause",
    "play",
    "previous",
    "repeat-one",
    "repeat",
    "search",
    "sequential",
    "shuffle",
    "stop",
    "theme",
    "volume-muted",
    "volume",
    "window-close",
    "window-minimize",
    "window-zoom"
);

const LIGHT: [&str; 4] = ["#2B2E34", "#5B616B", "#A6ABB3", "#1478E8"];
fn render(theme: Theme, name: &str, svg: &str, side: u32) -> Vec<u8> {
    let colors = match theme {
        Theme::Light => LIGHT,
        Theme::Dark => ["#E3E5E9", "#AEB3BB", "#5D626B", "#61ACFA"],
        Theme::Xp if matches!(name, "close" | "maximize" | "minimize" | "restore") => {
            ["#FFFFFF"; 4]
        }
        Theme::Xp => ["#173F8A", "#3F5480", "#ACA899", "#C25700"],
        Theme::Mac => ["#333333", "#555555", "#A3A3A3", "#1F63C6"],
    };
    let mut data = svg.to_owned();
    for (from, to) in LIGHT.into_iter().zip(colors) {
        data = data.replace(from, to);
    }
    let tree = usvg::Tree::from_data(data.as_bytes(), &Default::default()).expect("内置 SVG 无效");
    let size = tree.size();
    let transform =
        tiny_skia::Transform::from_scale(side as f32 / size.width(), side as f32 / size.height());
    let mut pixmap = tiny_skia::Pixmap::new(side, side).unwrap();
    resvg::render(&tree, transform, &mut pixmap.as_mut());
    pixmap.encode_png().unwrap()
}

type Cache = HashMap<(Theme, &'static str, u32), Arc<Vec<u8>>>;
static CACHE: LazyLock<Mutex<Cache>> = LazyLock::new(Mutex::default);

pub fn icon_png(theme: Theme, name: &str, side: u32) -> Arc<Vec<u8>> {
    let name = if name == "restore" { "maximize" } else { name };
    let catalog: Catalog = match theme {
        Theme::Xp => XP,
        Theme::Mac => MAC,
        _ => &[],
    };
    let Some(&(key, svg)) = catalog.iter().chain(BASE).find(|(id, _)| *id == name) else {
        return Arc::default();
    };
    let side = side.clamp(1, 512);
    let mut cache = CACHE.lock().unwrap();
    if cache.len() >= 512 {
        cache.clear();
    }
    cache
        .entry((theme, key, side))
        .or_insert_with(|| Arc::new(render(theme, key, svg, side)))
        .clone()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn embedded_icons_render_at_device_size() {
        for theme in [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac] {
            for (name, _) in BASE.iter().chain(
                MAC.iter()
                    .filter(|(n, _)| theme == Theme::Mac && n.starts_with("window-")),
            ) {
                let image = tiny_skia::Pixmap::decode_png(&icon_png(theme, name, 24)).unwrap();
                assert_eq!(image.width(), 24);
                assert!(image.pixels().iter().any(|p| p.alpha() > 0), "{name}");
            }
        }
    }
}
