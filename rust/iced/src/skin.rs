use crate::{Message, image};
use iced::{
    Color, Element, Font, Point, Radians, Size, Theme as IcedTheme,
    advanced::{Text, graphics::text::Paragraph, text::Paragraph as _},
    border, color, font,
    gradient::Linear,
    widget::{button, container, scrollable, text, tooltip},
};
use player_core::{Snapshot, Theme};
use player_desktop::icon_png;
use std::{cell::RefCell, collections::HashMap};

pub struct Art {
    pub cover: Option<image::Handle>,
    pub skin: Skin,
    icons: RefCell<HashMap<(&'static str, u32), image::Handle>>,
}
impl Art {
    pub fn new(s: &Snapshot) -> Self {
        let skin = Skin::new(s.theme);
        let cover = s
            .cover
            .as_ref()
            .and_then(|bytes| artwork(bytes, skin.classic));
        Self {
            skin,
            cover,
            icons: RefCell::default(),
        }
    }
    pub fn update(&mut self, state: &Snapshot) {
        if state.theme != self.skin.theme {
            *self = Self::new(state);
        } else {
            self.cover = state
                .cover
                .as_ref()
                .and_then(|bytes| artwork(bytes, self.skin.classic));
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
pub fn rgb(n: u32) -> Color {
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

pub fn measure(value: &str, size: f32, bold: bool) -> Paragraph {
    Paragraph::with_text(Text {
        content: value,
        bounds: Size::INFINITE,
        size: size.into(),
        font: font(bold),
        line_height: Default::default(),
        align_x: Default::default(),
        align_y: iced::alignment::Vertical::Top,
        shaping: text::Shaping::Advanced,
        wrapping: text::Wrapping::None,
    })
}

pub fn elide(value: &str, size: f32, bold: bool, width: f32, detail: bool) -> String {
    if value.is_empty() || width <= 0. {
        return String::new();
    }
    let line = measure(value, size, bold);
    if line.min_width() <= width {
        return value.to_owned();
    }
    let space = width - measure("…", size, bold).min_width();
    if space < 0. {
        return String::new();
    }
    let mut end = line
        .hit_test(Point::new(space, size / 2.))
        .map_or(0, |hit| hit.cursor());
    // 命中测试取最近的光标位置，可能落在右边界之外。
    if end > 0 && measure(&value[..end], size, bold).min_width() > space {
        end = value[..end]
            .char_indices()
            .next_back()
            .map_or(0, |(i, _)| i);
    }
    if detail && end == 0 {
        String::new()
    } else {
        format!("{}…", &value[..end])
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
    pub fn caption_font(self, bold: bool) -> Font {
        let mut f = font(bold);
        if self.classic {
            f.family = font::Family::Name(match self.theme {
                Theme::Xp if cfg!(target_os = "windows") => "Tahoma",
                Theme::Mac if cfg!(target_os = "macos") => "Helvetica Neue",
                _ => "Noto Sans CJK SC",
            });
        }
        f
    }

    pub fn panel(self) -> container::Style {
        if self.classic {
            let edge = if self.theme == Theme::Xp {
                0x7f9db9
            } else {
                0xa5a5a5
            };
            container::background(Color::WHITE).border(border::width(1).color(rgb(edge)))
        } else {
            container::Style::default()
        }
    }

    pub fn scroll_width(self) -> f32 {
        match self.theme {
            Theme::Xp => 16.,
            Theme::Mac => 15.,
            _ => 8.,
        }
    }

    pub fn scroll_style(self, theme: &IcedTheme, status: scrollable::Status) -> scrollable::Style {
        use scrollable::Status;
        let mut style = scrollable::default(theme, status);
        if matches!(
            status,
            Status::Active {
                is_vertical_scrollbar_disabled: true,
                ..
            } | Status::Hovered {
                is_vertical_scrollbar_disabled: true,
                ..
            } | Status::Dragged {
                is_vertical_scrollbar_disabled: true,
                ..
            }
        ) {
            return style;
        }
        let hover = matches!(
            status,
            Status::Hovered {
                is_vertical_scrollbar_hovered: true,
                ..
            } | Status::Dragged {
                is_vertical_scrollbar_dragged: true,
                ..
            }
        );
        let rail = &mut style.vertical_rail;
        let gradient = |a, b, c| {
            Linear::new(Radians(std::f32::consts::FRAC_PI_2))
                .add_stop(0., rgb(a))
                .add_stop(0.35, rgb(b))
                .add_stop(1., rgb(c))
                .into()
        };
        match self.theme {
            Theme::Mac => {
                rail.background = Some(gradient(0xd6d6d6, 0xf6f6f6, 0xffffff));
                rail.scroller.background = if hover {
                    gradient(0x7db3f0, 0xcbe3fb, 0x4c8cdb)
                } else {
                    gradient(0x6ba5e8, 0xb9d8f8, 0x3e7fd0)
                };
                rail.scroller.border = border::rounded(6).width(1).color(color!(0x3767a8));
            }
            Theme::Xp => {
                rail.background = Some(color!(0xf7f7f2).into());
                rail.scroller.background = if hover {
                    gradient(0xe4ecfe, 0xd5e2fd, 0xc3d5f9)
                } else {
                    gradient(0xd2defc, 0xc1d3fb, 0xadc3f4)
                };
                rail.scroller.border = border::rounded(2).width(1).color(color!(0x9ab0e8));
            }
            _ => {
                rail.background = None;
                rail.scroller.border = border::rounded(3);
                rail.scroller.background = rgb(match (self.theme, hover) {
                    (Theme::Dark, false) => 0x454a52,
                    (Theme::Dark, true) => 0x636973,
                    (_, false) => 0xcdd1d7,
                    (_, true) => 0xa9afb8,
                })
                .into();
            }
        }
        style
    }

    pub fn new(theme: Theme) -> Self {
        Self(player_desktop::theme::Palette::new(theme, rgb))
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
