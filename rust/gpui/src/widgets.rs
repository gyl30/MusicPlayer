use crate::{SliderDrag, View};
use gpui::{
    Bounds, Context, Div, Hsla, Image, ImageFormat, MouseButton, Pixels, Render, Stateful, Window,
    canvas, div, img, prelude::*, px, relative, rgb, white,
};
use gpui::{KeyDownEvent, MouseDownEvent, Role, linear_color_stop, linear_gradient, point};
use player_core::{Command, Theme};
use player_desktop::transport::VolumeKey;
use std::{cell::Cell, collections::HashMap, rc::Rc, sync::Arc};

#[derive(Clone, Copy)]
pub struct Palette {
    pub window_hovered: bool,
    colors: player_desktop::theme::Palette<Hsla>,
    pub surface: Hsla,
    pub tint: Hsla,
    pub list_border: Hsla,
    pub row_hover: Hsla,
    pub xp: bool,
    pub mac: bool,
}

impl std::ops::Deref for Palette {
    type Target = player_desktop::theme::Palette<Hsla>;
    fn deref(&self) -> &Self::Target {
        &self.colors
    }
}

impl Palette {
    pub fn new(theme: Theme, window_hovered: bool) -> Self {
        let colors = player_desktop::theme::Palette::new(theme, |v| Hsla::from(rgb(v)));
        Self {
            colors,
            window_hovered,
            surface: if theme == Theme::Dark {
                rgb(0x212327).into()
            } else {
                white()
            },
            tint: if colors.classic {
                rgb(0xd1dbea).into()
            } else {
                colors.tab
            },
            row_hover: rgb(match theme {
                Theme::Light => 0xeff0f3,
                Theme::Dark => 0x25272b,
                Theme::Xp => 0xeff3fb,
                Theme::Mac => 0xe3ecf7,
            })
            .into(),
            list_border: rgb(if theme == Theme::Xp {
                0x7f9db9
            } else {
                0xa5a5a5
            })
            .into(),
            xp: theme == Theme::Xp,
            mac: theme == Theme::Mac,
        }
    }

    pub fn scrollbar_width(self) -> Pixels {
        px(if self.xp {
            16.
        } else if self.mac {
            15.
        } else {
            8.
        })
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
            .when(self.window_hovered, |d| d.hover(move |d| d.bg(self.tint)))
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

pub enum Tooltip {
    Text(String, Palette),
    Lyrics(gpui::WeakEntity<View>, Palette),
    Song(gpui::WeakEntity<View>, Palette, usize),
}

impl Render for Tooltip {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        if !window.is_window_hovered() {
            return div();
        }
        let (text, palette) = match self {
            Self::Text(text, palette) => (text.clone(), *palette),
            Self::Lyrics(view, palette) => {
                let Some(view) = view.upgrade() else {
                    return div();
                };
                let view = view.read(cx);
                let tip = player_desktop::transport::lyrics_tooltip(
                    !view.state.lyrics.is_empty(),
                    view.lyrics,
                );
                (tip.to_owned(), *palette)
            }
            Self::Song(view, palette, index) => {
                let Some(text) = view
                    .upgrade()
                    .filter(|v| v.read(cx).menu.is_empty())
                    .and_then(|v| v.read(cx).library.rows.get(*index)?.tooltip())
                else {
                    return div();
                };
                (text, *palette)
            }
        };
        div()
            .rounded_md()
            .border_1()
            .border_color(palette.border)
            .bg(palette.surface)
            .text_color(palette.fg)
            .text_size(px(13.))
            .px(px(8.))
            .py(px(4.))
            .child(text)
    }
}

pub fn gradient(angle: f32, a: u32, b: u32) -> gpui::Background {
    linear_gradient(
        angle,
        linear_color_stop(rgb(a), 0.),
        linear_color_stop(rgb(b), 1.),
    )
}

fn slider_position(bounds: Bounds<Pixels>, x: Pixels) -> Option<f32> {
    (bounds.size.width > px(0.)).then(|| ((x - bounds.left()) / bounds.size.width).clamp(0., 1.))
}

pub fn slider(id: &'static str, p: Palette, value: f32, cx: &Context<View>) -> Stateful<Div> {
    let geometry = Rc::new(Cell::new(Bounds::<Pixels>::default()));
    let target = geometry.clone();
    let seek = id == "seek";
    let position = relative(value.clamp(0., 1.));
    let hover_bounds = geometry.clone();
    let send = move |s: &mut View, x: Pixels, cx: &mut Context<View>| {
        let bounds = target.get();
        if let Some(value) = slider_position(bounds, x) {
            if seek {
                if s.state.duration_ms > 0 {
                    s.dragging = Some(SliderDrag::Seek(
                        (value * s.state.duration_ms as f32) as u64,
                    ));
                    cx.notify();
                }
            } else {
                s.dragging = Some(SliderDrag::Volume(bounds));
                s.player.send(Command::PreviewVolume((value * 100.) as u8));
            }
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
        .when(!seek || !p.classic, |d| {
            d.child(
                div()
                    .h(px(4.))
                    .w_full()
                    .rounded_full()
                    .bg(p.fg.opacity(0.15))
                    .child(div().h_full().rounded_full().bg(p.accent).w(position)),
            )
        })
        .when(seek && p.classic, |d| {
            d.child(
                div()
                    .h(px(6.))
                    .w_full()
                    .border_1()
                    .when(p.xp, |d| d.bg(white()).border_color(rgb(0x9d9a8b)))
                    .when(p.mac, |d| {
                        d.rounded_full()
                            .bg(gradient(180., 0xb4b4b4, 0xe2e2e2))
                            .border_color(rgb(0x9a9a9a))
                    })
                    .child(
                        div()
                            .w(position)
                            .h_full()
                            .when(p.xp, |d| d.bg(gradient(180., 0x8fe08f, 0x1e8e1e)))
                            .when(p.mac, |d| d.bg(gradient(180., 0xa9cff5, 0x3b78be))),
                    ),
            )
        })
        .when(seek, |d| {
            let w = if p.xp {
                10.
            } else if p.mac {
                14.
            } else {
                12.
            };
            let h = if p.xp { 16. } else { w };
            d.child(
                div().absolute().left_0().right(px(w)).h(px(h)).child(
                    div()
                        .relative()
                        .left(position)
                        .w(px(w))
                        .h(px(h))
                        .rounded_full()
                        .bg(p.accent)
                        .when(p.xp, |d| {
                            d.rounded(px(2.))
                                .bg(gradient(180., 0xffffff, 0xc9c3b5))
                                .border_1()
                                .border_color(rgb(0x5b7a95))
                        })
                        .when(p.mac, |d| {
                            d.bg(gradient(180., 0x3e7fd0, 0xe4f3ff))
                                .border_1()
                                .border_color(rgb(0x2a5890))
                        }),
                ),
            )
        })
        .when(!seek, |d| {
            d.tab_index(0)
                .role(Role::Slider)
                .aria_label("音量")
                .aria_numeric_value((value * 100.).round().into())
                .aria_min_numeric_value(0.)
                .aria_max_numeric_value(100.)
                .rounded(px(3.))
                .focus(move |d| d.border_1().border_color(p.accent))
                .on_key_down(cx.listener(|s, e: &KeyDownEvent, window, cx| {
                    if !s.menu.is_empty() || e.keystroke.modifiers != Default::default() {
                        return;
                    }
                    let key = match e.keystroke.key.as_str() {
                        "up" | "right" => VolumeKey::Up,
                        "down" | "left" => VolumeKey::Down,
                        "home" => VolumeKey::Home,
                        "end" => VolumeKey::End,
                        _ => return,
                    };
                    s.player
                        .send(Command::Volume(key.apply(s.player.snapshot().volume)));
                    window.prevent_default();
                    cx.stop_propagation();
                }))
                .on_scroll(cx.listener(|s, e: &gpui::ScrollEvent, _, cx| {
                    let delta = e.delta.pixel_delta(px(1.)).y;
                    if delta != px(0.) {
                        let key = if delta > px(0.) {
                            VolumeKey::Up
                        } else {
                            VolumeKey::Down
                        };
                        s.player
                            .send(Command::Volume(key.apply(s.player.snapshot().volume)));
                        cx.stop_propagation();
                    }
                }))
        })
        .when(seek, |d| {
            d.on_hover(cx.listener(|s, hover: &bool, _, cx| {
                if !hover && s.seek_hover.take().is_some() {
                    cx.notify();
                }
            }))
        })
        .on_mouse_move(cx.listener(move |s, e: &gpui::MouseMoveEvent, _, cx| {
            if seek && e.pressed_button.is_none() && s.state.duration_ms > 0 {
                s.seek_hover = slider_position(hover_bounds.get(), e.position.x);
                cx.notify();
            } else if e.pressed_button == Some(MouseButton::Left)
                && matches!(
                    (s.dragging, seek),
                    (Some(SliderDrag::Seek(_)), true) | (Some(SliderDrag::Volume(_)), false)
                )
            {
                drag(s, e.position.x, cx)
            }
        }))
        .on_mouse_down(
            MouseButton::Left,
            cx.listener(move |s, e: &gpui::MouseDownEvent, _, cx| {
                s.seek_hover = None;
                if !seek && s.searching {
                    s.editing = false;
                }
                click(s, e.position.x, cx)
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

impl View {
    pub fn scroll_bar(
        &self,
        p: Palette,
        height: Pixels,
        step: Pixels,
        extent: Pixels,
        cx: &Context<Self>,
    ) -> impl IntoElement {
        let handle = self.songs.0.borrow().base_handle.clone();
        let track = height
            - px(if p.mac {
                34.
            } else if p.xp {
                32.
            } else {
                0.
            });
        let page = step * (height / step).floor();
        let inset = px(if p.classic { 1. } else { 0. });
        let thumb = (track * (page / extent) - inset * 2.)
            .max(px(if p.classic { 28. } else { 36. }))
            .min((track - inset * 2.).max(px(0.)));
        let range = extent - height;
        let travel = (track - thumb - inset * 2.).max(px(1.));
        let top = inset
            + px(if p.xp { 16. } else { 0. })
            + travel * (-handle.offset().y / range).clamp(0., 1.);
        let bounds = Rc::new(Cell::new(Bounds::<Pixels>::default()));
        let origin = bounds.clone();
        let button = move |down| {
            let icon = if down { "scroll-down" } else { "scroll-up" };
            row()
                .id(icon)
                .absolute()
                .w_full()
                .justify_center()
                .h(px(if p.mac { 17. } else { 16. }))
                .border_1()
                .when(p.xp, |d| {
                    d.bg(gradient(90., 0xd2defc, 0xadc3f4))
                        .border_color(rgb(0x9ab0e8))
                })
                .when(p.mac, |d| {
                    d.bg(gradient(90., 0xffffff, 0xd9d9d9))
                        .border_color(rgb(0xb0b0b0))
                })
                .when(down, |d| d.bottom_0())
                .when(!down && p.mac, |d| d.bottom(px(17.)))
                .when(!down && !p.mac, |d| d.top_0())
                .child(p.image(icon, 9))
                .on_mouse_down(
                    MouseButton::Left,
                    cx.listener(move |s, _, _, cx| {
                        let bar = &s.songs.0.borrow().base_handle;
                        let offset = bar.offset().y + if down { -step } else { step };
                        bar.set_offset(point(px(0.), offset.clamp(-range, px(0.))));
                        cx.stop_propagation();
                        cx.notify();
                    }),
                )
        };
        div()
            .id("list-bar")
            .relative()
            .w(p.scrollbar_width())
            .h_full()
            .flex_none()
            .when(p.xp, |d| d.bg(rgb(0xf7f7f2)))
            .when(p.mac, |d| d.bg(gradient(90., 0xe3e3e3, 0xffffff)))
            .child(
                canvas(move |b, _, _| bounds.set(b), |_, _, _, _| {})
                    .absolute()
                    .size_full(),
            )
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(move |s, e: &MouseDownEvent, _, cx| {
                    let y = e.position.y - origin.get().top();
                    let old = handle.offset().y;
                    if y >= top && y <= top + thumb {
                        s.bar_drag = Some((e.position.y, old, range / travel));
                    } else {
                        let offset = old + if y < top { height } else { -height };
                        handle.set_offset(point(px(0.), offset.clamp(-range, px(0.))));
                        cx.notify();
                    }
                }),
            )
            .on_scroll(cx.listener(move |s, e: &gpui::ScrollEvent, _, cx| {
                let bar = &s.songs.0.borrow().base_handle;
                let y = bar.offset().y + e.delta.pixel_delta(step).y;
                bar.set_offset(point(px(0.), y.clamp(-range, px(0.))));
                cx.notify();
            }))
            .child(
                div()
                    .absolute()
                    .left(px(1.))
                    .right(px(1.))
                    .top(top)
                    .h(thumb)
                    .when(!p.classic, |d| {
                        d.rounded(px(3.)).bg(rgb(if p.theme == Theme::Dark {
                            0x454a52
                        } else {
                            0xcdd1d7
                        }))
                    })
                    .when(p.classic, |d| d.border_1())
                    .when(p.mac, |d| {
                        d.rounded(px(6.))
                            .bg(gradient(90., 0xc8e6ff, 0x3e7fd0))
                            .child(
                                div()
                                    .absolute()
                                    .top(px(4.))
                                    .bottom(px(4.))
                                    .left_0()
                                    .w(px(3.))
                                    .bg(gradient(90., 0x6ba5e8, 0xb9d8f8)),
                            )
                            .border_color(rgb(0x3767a8))
                    })
                    .when(p.xp, |d| {
                        d.rounded(px(2.))
                            .bg(gradient(90., 0xd2defc, 0xadc3f4))
                            .border_color(rgb(0x9ab0e8))
                    }),
            )
            .when(p.classic, |d| d.child(button(false)).child(button(true)))
    }
}
