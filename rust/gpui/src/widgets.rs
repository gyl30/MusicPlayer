use crate::View;
use gpui::{
    Bounds, Context, Div, Hsla, Image, ImageFormat, MouseButton, Pixels, Render, Stateful, Window,
    canvas, div, img, prelude::*, px, relative, rgb, white,
};
use player_core::{Command, Theme};
use std::{cell::Cell, collections::HashMap, rc::Rc, sync::Arc};

#[derive(Clone, Copy)]
pub struct Palette {
    pub theme: Theme,
    pub page: Hsla,
    pub surface: Hsla,
    pub ink: Hsla,
    pub muted: Hsla,
    pub accent: Hsla,
    pub active: Hsla,
    pub lyric_text: Hsla,
    pub lyric_background: Hsla,
    pub tint: Hsla,
    pub selection: Hsla,
    pub edge: Hsla,
    pub classic: bool,
    pub xp: bool,
    pub mac: bool,
}

impl Palette {
    pub fn new(theme: Theme) -> Self {
        let colors = player_desktop::theme::Palette::new(theme, |v| Hsla::from(rgb(v)));
        Self {
            theme,
            page: colors.bg,
            surface: if theme == Theme::Dark {
                rgb(0x202126).into()
            } else {
                white()
            },
            ink: colors.fg,
            muted: colors.muted,
            accent: colors.accent,
            active: colors.active,
            selection: colors.selected,
            edge: colors.border,
            tint: if colors.classic {
                rgb(0xd1dbea).into()
            } else {
                colors.tab
            },
            lyric_text: colors.lyric_text,
            lyric_background: colors.lyric_background,
            classic: colors.classic,
            xp: theme == Theme::Xp,
            mac: theme == Theme::Mac,
        }
    }

    pub fn image(self, name: &'static str, side: u32) -> impl IntoElement {
        // GPUI 的图像缓存依赖稳定的 Image 标识，不能每帧重新构造。
        type Icons = HashMap<(u8, &'static str, u32), Arc<Image>>;
        thread_local! {static ICONS: std::cell::RefCell<Icons> = Default::default();}
        let icon = ICONS.with_borrow_mut(|icons| {
            icons
                .entry((self.theme as u8, name, side))
                .or_insert_with(|| {
                    Arc::new(Image::from_bytes(
                        ImageFormat::Png,
                        player_desktop::icon_png(self.theme, name, side * 2)
                            .as_ref()
                            .clone(),
                    ))
                })
                .clone()
        });
        img(icon).size(px(side as f32)).flex_none()
    }

    pub fn icon(self, name: &'static str, side: u32) -> Stateful<Div> {
        self.icon_button(name, name, side)
    }

    // 图标随播放状态改变时，按钮标识必须保持不变，否则 GPUI 会丢失键盘焦点。
    pub fn icon_button(self, id: &'static str, name: &'static str, side: u32) -> Stateful<Div> {
        row()
            .id(id)
            .tab_index(0)
            .focus_visible(move |d| d.border_2().border_color(self.lyric_text))
            .flex_none()
            .justify_center()
            .cursor_pointer()
            .size(px(32.))
            .rounded_md()
            .hover(move |d| d.bg(self.tint))
            .child(self.image(name, side))
    }

    pub fn command(
        self,
        name: &'static str,
        side: u32,
        command: Command,
        cx: &Context<View>,
    ) -> Stateful<Div> {
        let id = match command {
            Command::CycleMode => "mode",
            Command::Toggle => "toggle",
            Command::Mute => "mute",
            _ => name,
        };
        self.icon_button(id, name, side)
            .when(side < 20, |d| d.w(px(28.)))
            .on_click(cx.listener(move |s, _, _, _| s.player.send(command.clone())))
    }
}

pub fn row() -> Div {
    div().flex().flex_row().items_center()
}

pub fn slider(
    id: &'static str,
    p: Palette,
    value: f32,
    on_change: impl Fn(f32) -> Command + 'static,
    cx: &Context<View>,
) -> Stateful<Div> {
    let geometry = Rc::new(Cell::new(Bounds::<Pixels>::default()));
    let target = geometry.clone();
    let seek = id == "seek";
    let position = relative(value.clamp(0., 1.));
    let send = move |s: &View, x: Pixels| {
        let bounds = target.get();
        if bounds.size.width > px(0.) {
            let percent = (x - bounds.left()) / bounds.size.width;
            s.player.send(on_change(percent.clamp(0., 1.)));
        }
    };
    let drag = Rc::new(send);
    let click = drag.clone();
    row()
        .id(id)
        .relative()
        .h(px(22.))
        .w_full()
        .cursor_pointer()
        .child(
            canvas(move |bounds, _, _| geometry.set(bounds), |_, _, _, _| {})
                .absolute()
                .size_full(),
        )
        .child(
            div()
                .h(px(4.))
                .w_full()
                .rounded_full()
                .bg(p.ink.opacity(0.15))
                .child(div().h_full().rounded_full().bg(p.accent).w(position)),
        )
        .when(seek, |d| {
            d.child(
                div().absolute().left_0().right(px(12.)).h(px(12.)).child(
                    div()
                        .relative()
                        .left(position)
                        .size(px(12.))
                        .rounded_full()
                        .bg(p.accent)
                        .when(p.xp, |d| {
                            d.rounded_sm().bg(white()).border_1().border_color(p.muted)
                        }),
                ),
            )
        })
        .when(!seek, |d| {
            d.on_scroll(cx.listener(|s, e: &gpui::ScrollEvent, _, cx| {
                let delta = e.delta.pixel_delta(px(1.)).y;
                if delta != px(0.) {
                    let value = s.player.snapshot().volume;
                    let volume = if delta > px(0.) {
                        value.saturating_add(5).min(100)
                    } else {
                        value.saturating_sub(5)
                    };
                    s.player.send(Command::Volume(volume));
                    cx.stop_propagation();
                }
            }))
        })
        .on_mouse_move(cx.listener(move |s, e: &gpui::MouseMoveEvent, _, _| {
            if e.pressed_button == Some(MouseButton::Left) && s.dragging == Some(id) {
                drag(s, e.position.x)
            }
        }))
        .on_mouse_down(
            MouseButton::Left,
            cx.listener(move |s, e: &gpui::MouseDownEvent, _, _| {
                s.dragging = Some(id);
                click(s, e.position.x)
            }),
        )
}

#[derive(Clone)]
pub struct TrackDrag(pub usize);

impl Render for TrackDrag {
    fn render(&mut self, _: &mut Window, _: &mut Context<Self>) -> impl IntoElement {
        div()
            .px_3()
            .py_2()
            .rounded_md()
            .bg(rgb(0x1568d9))
            .text_color(white())
            .child("移动歌曲")
    }
}
