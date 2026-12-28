use crate::{
    View,
    widgets::{Palette, Tooltip, gradient, row},
};
use gpui::{ResizeEdge::*, prelude::*, *};

impl View {
    pub fn title_bar(&self, p: Palette, zoomed: bool) -> impl IntoElement {
        let title = div()
            .text_size(px(13.))
            .when(!p.mac, |d| d.font_weight(FontWeight::BOLD))
            .when(p.mac, |d| d.text_color(rgb(0x1e1e1e)))
            .when(p.xp, |d| d.text_color(white()).text_size(px(15.)))
            .child("MusicPlayer");
        let controls = if p.mac {
            ["close", "minimize", "maximize"]
        } else {
            ["minimize", "maximize", "close"]
        };
        let buttons = row()
            .absolute()
            .when(p.mac, |d| d.left(px(12.)).gap(px(7.)).pt(px(1.)))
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
                        let (start, end, border) = match action {
                            "close" => (0xc2281e, 0xffb3a6, 0x8c2a22),
                            "minimize" => (0xd08a12, 0xffe9a3, 0x94661a),
                            _ => (0x47962b, 0xcdf5b0, 0x3e7429),
                        };
                        d.rounded_full()
                            .border_1()
                            .border_color(rgb(border))
                            .bg(linear_gradient(
                                180.,
                                linear_color_stop(rgb(start), 0.),
                                linear_color_stop(rgb(end), 1.),
                            ))
                    })
                    .when(p.xp, |d| {
                        let (start, end) = if action == "close" {
                            (0xee9c80, 0xb53a13)
                        } else {
                            (0x7daaf8, 0x1c4fc9)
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
                    .when(!p.classic && p.window_hovered, |d| {
                        d.hover(move |d| d.bg(p.tint))
                    })
                    .child(
                        div()
                            .when(p.mac, |d| {
                                d.invisible().when(p.window_hovered, |d| {
                                    d.group_hover(action, |d| d.visible())
                                })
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
                let stops = [
                    (0., 0x3c8cf6),
                    (0.08, 0x2d74ea),
                    (0.18, 0x1462dd),
                    (0.55, 0x0a5ad8),
                    (0.88, 0x0853cf),
                    (1., 0x0640ae),
                ];
                d.children(stops.windows(2).map(|pair| {
                    let (start, a) = pair[0];
                    let (end, b) = pair[1];
                    div()
                        .absolute()
                        .w_full()
                        .top(px(32. * start))
                        .bottom(px(32. * (1. - end)))
                        .bg(gradient(180., a, b))
                }))
            })
            .when(p.mac, |d| {
                d.bg(gradient(180., 0xd1d1d1, 0xa7a7a7))
                    .border_b_1()
                    .border_color(rgb(0x515151))
                    .child(
                        div()
                            .absolute()
                            .top_0()
                            .w_full()
                            .h(px(1.))
                            .bg(rgb(0xdfdfdf)),
                    )
            })
            .child(
                row()
                    .size_full()
                    .when(p.mac, |d| d.justify_center().pt(px(1.)))
                    .when(!p.mac, |d| d.pl(px(13.)))
                    .id("title-bar")
                    .when(!self.state.analysis_hint.is_empty(), |d| {
                        let hint = self.state.analysis_hint.clone();
                        d.tooltip(move |_, cx| cx.new(|_| Tooltip::Text(hint.clone(), p)).into())
                    })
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

pub fn handles(width: Pixels, height: Pixels, border: Pixels) -> impl Iterator<Item = Div> {
    use CursorStyle::*;
    let edge = px(player_desktop::layout::RESIZE_BORDER);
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
    .map(move |(direction, x, y, w, h, cursor)| {
        div()
            .absolute()
            .left(x - border)
            .top(y - border)
            .w(w)
            .h(h)
            .cursor(cursor)
            .on_mouse_down(MouseButton::Left, move |_, window, cx| {
                window.start_window_resize(direction);
                cx.stop_propagation()
            })
    })
}
