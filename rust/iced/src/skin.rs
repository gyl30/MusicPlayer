use crate::{Message, image};
use iced::{
    Color, Element, Font, Theme as IcedTheme, border, color, font,
    widget::{button, container, slider, tooltip},
};
use player_core::{Snapshot, Theme};
use player_desktop::{icon_png, tint::cover_tint};
use std::{cell::RefCell, collections::HashMap};

pub struct Art {
    pub cover: Option<image::Handle>,
    pub tint: Color,
    pub skin: Skin,
    icons: RefCell<HashMap<(&'static str, u32), image::Handle>>,
}
impl Art {
    pub fn new(s: &Snapshot) -> Self {
        let skin = Skin::new(s.theme);
        let tint = s
            .cover
            .as_ref()
            .map(|bytes| {
                let [r, g, b] = cover_tint(s.theme, bytes);
                Color::from_rgb8(r, g, b)
            })
            .unwrap_or(skin.bg);
        let cover = s
            .cover
            .as_ref()
            .and_then(|bytes| artwork(bytes, skin.classic));
        Self {
            skin,
            tint,
            cover,
            icons: RefCell::default(),
        }
    }
    pub fn icon(&self, name: &'static str, size: u32) -> Element<'static, Message> {
        let handle = self
            .icons
            .borrow_mut()
            .entry((name, size))
            .or_insert_with(|| {
                image::Handle::from_bytes(
                    icon_png(self.skin.theme, name, size * 2).as_ref().clone(),
                )
            })
            .clone();
        image(handle).width(size as f32).height(size as f32).into()
    }
    pub fn button(
        &self,
        name: &'static str,
        size: u32,
        side: f32,
        hint: &'static str,
        message: Option<Message>,
        focused: bool,
    ) -> Element<'static, Message> {
        let control = button(container(self.icon(name, size)).center(side))
            .padding(0)
            .on_press_maybe(message)
            .style({
                let ring = self.skin.lyric_text;
                move |theme, status| {
                    let mut style = flat(theme, status);
                    if focused {
                        style.border = border::rounded(6).width(2).color(ring);
                    }
                    style
                }
            });
        tooltip(control, hint, tooltip::Position::Bottom)
            .style(container::bordered_box)
            .padding(5)
            .delay(std::time::Duration::from_millis(600))
            .into()
    }
}
fn rgb(n: u32) -> Color {
    Color::from_rgb8((n >> 16) as u8, (n >> 8) as u8, n as u8)
}

pub fn font(bold: bool) -> Font {
    Font {
        weight: if bold {
            font::Weight::Bold
        } else {
            font::Weight::Normal
        },
        ..Font::DEFAULT
    }
}

pub fn flat(theme: &IcedTheme, status: button::Status) -> button::Style {
    let bg = match status {
        button::Status::Pressed => Some(theme.palette().text.scale_alpha(0.13).into()),
        button::Status::Hovered => Some(theme.palette().text.scale_alpha(0.07).into()),
        _ => None,
    };
    button::Style {
        background: bg,
        border: border::rounded(8),
        text_color: theme.palette().text,
        ..Default::default()
    }
}
#[derive(Clone, Copy)]
pub struct Skin(player_desktop::theme::Palette<Color>);
impl std::ops::Deref for Skin {
    type Target = player_desktop::theme::Palette<Color>;
    fn deref(&self) -> &Self::Target {
        &self.0
    }
}
impl Skin {
    pub fn new(theme: Theme) -> Self {
        Self(player_desktop::theme::Palette::new(theme, rgb))
    }

    pub fn meter(self, volume: bool) -> slider::Style {
        let rest = if self.theme == Theme::Dark {
            color!(0x42464d)
        } else if volume {
            color!(0xcdcfd4)
        } else {
            color!(0xdadada)
        };
        slider::Style {
            rail: slider::Rail {
                backgrounds: (self.accent.into(), rest.into()),
                width: 4.,
                border: border::rounded(2),
            },
            handle: slider::Handle {
                shape: if self.theme == Theme::Xp && !volume {
                    slider::HandleShape::Rectangle {
                        width: 10,
                        border_radius: 2.into(),
                    }
                } else {
                    slider::HandleShape::Circle {
                        radius: if volume { 2. } else { 6. },
                    }
                },
                background: self.accent.into(),
                border_color: self.accent,
                border_width: 0.,
            },
        }
    }
}

// tiny-skia 的图片渲染器忽略 border_radius。只在封面变化时计算一次圆角遮罩。
fn artwork(bytes: &[u8], classic: bool) -> Option<image::Handle> {
    let image = ::image::load_from_memory(bytes).ok()?;
    let side = image.width().min(image.height());
    let mut pixels = image
        .crop_imm(
            (image.width() - side) / 2,
            (image.height() - side) / 2,
            side,
            side,
        )
        .into_rgba8();
    if !classic {
        let radius = side as f32 * 12. / 160.;
        let n = radius.ceil() as u32;
        for y in 0..n {
            for x in 0..n {
                let distance = (radius - x as f32 - 0.5).hypot(radius - y as f32 - 0.5);
                let alpha = (radius + 0.5 - distance).clamp(0., 1.);
                for x in [x, side - 1 - x] {
                    for y in [y, side - 1 - y] {
                        let p = pixels.get_pixel_mut(x, y);
                        p[3] = (f32::from(p[3]) * alpha).round() as u8;
                    }
                }
            }
        }
    }
    Some(image::Handle::from_rgba(side, side, pixels.into_raw()))
}
