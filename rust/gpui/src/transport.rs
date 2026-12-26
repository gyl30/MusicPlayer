use crate::{
    View,
    widgets::{Palette, row, slider},
};
use gpui::{prelude::*, *};
use player_core::{Command, clock};
use player_desktop::library::Menu;

impl View {
    pub(super) fn lyric_panel(&self, p: Palette, cx: &Context<Self>) -> impl IntoElement {
        let active = self.state.line.unwrap_or(0);
        let lines = &self.state.lyrics;
        let mut panel = div()
            .id("lyrics-panel")
            .h_full()
            .flex_1()
            .min_w_0()
            .px(px(10.))
            .pr(px(20.))
            .border_l_1()
            .border_color(p.edge)
            .overflow_y_scroll()
            .track_scroll(&self.scroll);
        if lines.is_empty() {
            panel = panel
                .flex()
                .justify_center()
                .items_center()
                .text_color(p.muted)
                .child("暂无歌词");
        } else {
            panel = panel
                .child(div().h((self.panel_height / 2. - px(39.)).max(px(0.))))
                .children(lines.iter().enumerate().map(|(i, line)| {
                    let ms = line.ms;
                    row()
                        .id(("lyric", i))
                        .h(px(46.))
                        .w_full()
                        .justify_center()
                        .rounded_lg()
                        .cursor_pointer()
                        .text_color(p.muted)
                        .text_size(px(16.))
                        .hover(move |d| d.bg(p.tint))
                        .when(i == active, |d| {
                            d.bg(p.lyric_background)
                                .text_size(px(20.))
                                .font_weight(FontWeight::BOLD)
                                .text_color(p.lyric_text)
                        })
                        .child(div().truncate().child(line.text.clone()))
                        .on_click(cx.listener(move |s, _, _, _| s.player.send(Command::Seek(ms))))
                }))
                .child(div().h(self.panel_height / 2.));
        }
        panel
    }

    pub(super) fn transport_height(p: Palette, width: Pixels) -> f32 {
        if player_desktop::layout::compact(width.into(), p.theme) {
            185.
        } else if p.xp {
            180.
        } else {
            182.
        }
    }

    pub(super) fn transport(
        &self,
        p: Palette,
        width: Pixels,
        cx: &Context<Self>,
    ) -> impl IntoElement {
        let compact = player_desktop::layout::compact(width.into(), p.theme);
        let side = if compact { 104. } else { 160. };
        let left = px(side + 30.);
        let x = if compact { width / 2. - px(80.) } else { left };
        let state = &self.state;
        let current = state.current.as_ref();
        let title = current.map_or("欢迎使用", |t| &t.title);
        let artist = current.map_or("本地音乐", |t| &t.artist);
        let album = current.map_or("", |t| &t.album);
        let title_size = if compact {
            19.
        } else if p.classic {
            24.
        } else {
            27.
        };
        let duration = state.duration_ms;
        let cover = row()
            .absolute()
            .top(px(if compact { 16. } else { 14. }))
            .left(px(16.))
            .size(px(side))
            .justify_center()
            .overflow_hidden()
            .when(!p.classic, |d| d.rounded(px(12.)))
            .when(state.cover.is_none(), |d| {
                d.bg(if p.theme == player_core::Theme::Dark {
                    rgb(0x282a2e)
                } else {
                    rgb(0xeceef1)
                })
            })
            .when(state.cover.is_none(), |d| {
                d.child(p.image("song", (side * 0.4) as u32))
            })
            .when(state.cover.is_some(), |d| {
                d.child(
                    img(self.cover.clone())
                        .size_full()
                        .when(!p.classic, |d| d.rounded(px(12.)))
                        .object_fit(ObjectFit::Cover),
                )
            });
        let progress = slider(
            "seek",
            p,
            state.position_ms as f32 / duration.max(1) as f32,
            move |v| Command::Seek((v * duration as f32) as u64),
            cx,
        );
        let timeline = row()
            .absolute()
            .left(left)
            .right(px(16.))
            .top(px(if compact {
                84.
            } else if p.classic {
                98.
            } else {
                102.
            }))
            .gap(px(8.))
            .text_color(p.muted)
            .text_size(px(13.))
            .when(compact, |d| d.flex_col().gap_0())
            .when(!compact, |d| d.child(clock(state.position_ms)))
            .child(
                div()
                    .when(!compact, |d| d.flex_1())
                    .when(compact, |d| d.w_full())
                    .child(progress),
            )
            .child(
                row()
                    .when(compact, |d| {
                        d.w_full().justify_between().child(clock(state.position_ms))
                    })
                    .child(if duration == 0 {
                        "--:--".to_owned()
                    } else {
                        clock(duration)
                    }),
            );
        let y = px(if compact { 137. } else { 130. });
        let t = player_desktop::transport::Transport::from(state);
        let controls = row()
            .absolute()
            .top(y)
            .left(x)
            .h(px(40.))
            .gap(px(if compact { 2. } else { 6. }))
            .child(
                p.command(
                    t.mode.icon,
                    if compact { 18 } else { 22 },
                    Command::CycleMode,
                    cx,
                )
                .on_mouse_down(
                    MouseButton::Right,
                    cx.listener(|s, e: &MouseDownEvent, _, cx| s.popup(Menu::Mode, e.position, cx)),
                ),
            )
            .child(p.command(
                "previous",
                if compact { 16 } else { 20 },
                Command::Previous,
                cx,
            ))
            .child(
                p.command(
                    t.toggle.icon,
                    if compact { 22 } else { 26 },
                    Command::Toggle,
                    cx,
                )
                .w(px(if compact { 40. } else { 44. })),
            )
            .child(p.command("next", if compact { 16 } else { 20 }, Command::Next, cx))
            .child(p.command("stop", if compact { 16 } else { 20 }, Command::Stop, cx));
        let volume = row()
            .absolute()
            .top(y)
            .right(px(16.))
            .h(px(40.))
            .gap(px(if compact { 2. } else { 4. }))
            .child(p.command(
                t.mute.icon,
                if compact { 16 } else { 20 },
                Command::Mute,
                cx,
            ))
            .child(div().w(px(if compact { 38. } else { 78. })).child(slider(
                "volume",
                p,
                state.volume as f32 / 100.,
                |v| Command::Volume((v * 100.).round() as u8),
                cx,
            )));
        let title_width = title
            .chars()
            .map(|c| {
                if c.is_ascii() {
                    title_size * 0.58
                } else {
                    title_size
                }
            })
            .sum::<f32>();
        let overflow = (px(title_width) + left + px(17.) - width).max(px(0.));
        let offset = if overflow > px(0.) {
            (px((self.started.elapsed().as_secs_f32() * 36.) % (f32::from(overflow) + 96.))
                - px(48.))
            .clamp(px(0.), overflow)
        } else {
            px(0.)
        };
        let info = div()
            .absolute()
            .top(px(14.))
            .left(left)
            .right(px(16.))
            .overflow_hidden()
            .child(
                div()
                    .relative()
                    .left(-offset)
                    .whitespace_nowrap()
                    .font_weight(FontWeight::BOLD)
                    .text_size(px(title_size))
                    .line_height(px(if compact { 27. } else { 42. }))
                    .when(p.xp, |d| d.text_color(rgb(0x08246b)))
                    .child(title.to_owned()),
            )
            .child(
                div()
                    .text_color(p.muted)
                    .text_size(px(if compact { 13. } else { 16. }))
                    .line_height(px(if compact { 21. } else { 25. }))
                    .truncate()
                    .child(artist.to_owned()),
            )
            .child(
                div()
                    .text_color(p.muted)
                    .text_size(px(13.))
                    .line_height(px(20.))
                    .truncate()
                    .child(album.to_owned()),
            );
        div()
            .relative()
            .flex_none()
            .w_full()
            .h(px(Self::transport_height(p, width)))
            .child(cover)
            .child(info)
            .child(timeline)
            .child(controls)
            .child(volume)
    }
}
