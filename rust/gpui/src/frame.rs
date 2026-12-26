use crate::{
    View,
    widgets::{Palette, row},
};
use gpui::{ResizeEdge::*, prelude::*, *};

impl View {
    pub fn title_bar(&self, p: Palette, zoomed: bool) -> impl IntoElement {
        let title = row()
            .gap(px(6.))
            .child(p.image("app_icon", 20))
            .text_size(px(13.))
            .when(!p.mac, |d| d.font_weight(FontWeight::BOLD))
            .when(p.xp, |d| d.text_color(white()).text_size(px(15.)))
            .child("MusicPlayer");
        let controls = if p.mac {
            ["close", "minimize", "maximize"]
        } else {
            ["minimize", "maximize", "close"]
        };
        let buttons = row()
            .absolute()
            .when(p.mac, |d| d.left(px(12.)).gap(px(7.)))
            .when(!p.mac, |d| {
                d.right(px(if p.xp { 6. } else { 5. }))
                    .gap(px(if p.xp { 3. } else { 1. }))
            })
            .children(controls.into_iter().map(|action| {
                let name = if p.mac {
                    match action {
                        "maximize" => "window-zoom",
                        "close" => "window-close",
                        _ => "window-minimize",
                    }
                } else if zoomed && action == "maximize" {
                    "restore"
                } else {
                    action
                };
                let (w, h, side) = if p.xp {
                    (26., 24., 16)
                } else if p.mac {
                    (14., 14., 12)
                } else {
                    (46., 34., 24)
                };
                row()
                    .id(action)
                    .justify_center()
                    .w(px(w))
                    .h(px(h))
                    .cursor_pointer()
                    .group(action)
                    .when(p.mac, |d| {
                        let (start, end) = match action {
                            "close" => (0xc72413, 0xff9884),
                            "minimize" => (0xe99400, 0xffe791),
                            _ => (0x58a028, 0xbcf07c),
                        };
                        d.rounded_full()
                            .border_1()
                            .border_color(black().opacity(0.4))
                            .bg(linear_gradient(
                                180.,
                                linear_color_stop(rgb(start), 0.),
                                linear_color_stop(rgb(end), 1.),
                            ))
                    })
                    .when(p.xp, |d| {
                        let (start, end) = if action == "close" {
                            (0xff985f, 0xcb2d09)
                        } else {
                            (0x669afa, 0x0a3fc7)
                        };
                        d.rounded_sm()
                            .border_1()
                            .border_color(white())
                            .bg(linear_gradient(
                                135.,
                                linear_color_stop(rgb(start), 0.),
                                linear_color_stop(rgb(end), 1.),
                            ))
                    })
                    .when(!p.classic, |d| d.hover(move |d| d.bg(p.tint)))
                    .child(
                        div()
                            .when(p.mac, |d| {
                                d.invisible().group_hover(action, |d| d.visible())
                            })
                            .child(p.image(name, side)),
                    )
                    .on_click(move |_, win, _| match action {
                        "close" => win.remove_window(),
                        "minimize" => win.minimize_window(),
                        _ => win.zoom_window(),
                    })
            }));
        row()
            .flex_none()
            .relative()
            .w_full()
            .h(px(if p.xp {
                32.
            } else if p.mac {
                30.
            } else {
                40.
            }))
            .when(p.xp, |d| {
                d.bg(linear_gradient(
                    180.,
                    linear_color_stop(rgb(0x307af1), 0.),
                    linear_color_stop(rgb(0x0052c8), 1.),
                ))
            })
            .when(p.mac, |d| {
                d.bg(linear_gradient(
                    180.,
                    linear_color_stop(rgb(0xd4d4d4), 0.),
                    linear_color_stop(rgb(0xaaaaaa), 1.),
                ))
                .border_b_1()
                .border_color(p.edge)
            })
            .child(
                row()
                    .size_full()
                    .when(p.mac, |d| d.justify_center())
                    .when(!p.mac, |d| d.pl(px(13.)))
                    .child(title)
                    .on_mouse_down(MouseButton::Left, |e, w, _| {
                        if e.click_count == 2 {
                            w.zoom_window()
                        } else {
                            w.start_window_move()
                        }
                    }),
            )
            .child(buttons)
    }
}

pub fn handles(width: Pixels, height: Pixels) -> impl Iterator<Item = Div> {
    use CursorStyle::*;
    let edge = px(5.);
    let right = width - edge;
    let bottom = height - edge;
    let zero = px(0.);
    [
        (Top, edge, zero, right - edge, edge, ResizeUpDown),
        (Bottom, edge, bottom, right - edge, edge, ResizeUpDown),
        (Left, zero, edge, edge, bottom - edge, ResizeLeftRight),
        (Right, right, edge, edge, bottom - edge, ResizeLeftRight),
        (TopLeft, zero, zero, edge, edge, ResizeUpLeftDownRight),
        (
            BottomRight,
            right,
            bottom,
            edge,
            edge,
            ResizeUpLeftDownRight,
        ),
        (TopRight, right, zero, edge, edge, ResizeUpRightDownLeft),
        (BottomLeft, zero, bottom, edge, edge, ResizeUpRightDownLeft),
    ]
    .into_iter()
    .map(|(direction, x, y, w, h, cursor)| {
        div()
            .absolute()
            .left(x)
            .top(y)
            .w(w)
            .h(h)
            .cursor(cursor)
            .on_mouse_down(MouseButton::Left, move |_, window, cx| {
                window.start_window_resize(direction);
                cx.stop_propagation()
            })
    })
}
