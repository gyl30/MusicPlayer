use crate::{
    SliderDrag, View,
    widgets::{Palette, Tooltip, row, slider},
};
use gpui::{prelude::*, *};
use player_core::{Command, clock};
use player_desktop::library::Menu;
use std::time::Instant;

impl View {
    pub(super) fn lyric_panel(
        &self,
        p: Palette,
        height: Pixels,
        cx: &Context<Self>,
    ) -> Stateful<Div> {
        let mut panel = div()
            .id("lyrics-panel")
            .h(height)
            .relative()
            .flex_1()
            .min_w_0()
            .min_h_0()
            .overflow_hidden()
            .when(p.classic, |d| {
                d.bg(p.surface).border_1().border_color(p.list_border)
            });
        if self.state.lyrics.is_empty() {
            return panel
                .flex()
                .justify_center()
                .items_center()
                .text_color(p.muted)
                .pt(px(1.))
                .text_size(px(if height > px(180.) { 16. } else { 13. }))
                .child("没有歌词");
        }
        let height = f32::from(height);
        let layout = &self.lyric_scroll.layout;
        let offset = self.lyric_scroll.offset();
        let top = layout.leading(height) - offset;
        let inset = px(if p.classic { 0. } else { 10. });
        panel = panel.on_scroll(cx.listener(|s, e: &ScrollEvent, _, cx| {
            let delta = e.delta.pixel_delta(px(20.)).y;
            s.lyric_scroll.wheel(-f32::from(delta), Instant::now());
            let timer = cx.background_executor().timer(player_desktop::lyrics::HOLD);
            s.lyric_wake = Some(cx.spawn(async move |view, cx| {
                timer.await;
                let _ = view.update(cx, |s, cx| {
                    if s.lyric_scroll.holding() {
                        cx.notify();
                    }
                });
            }));
            cx.stop_propagation();
            cx.notify();
        }));
        panel = panel.children(layout.visible(height, offset).map(|i| {
            let line = &layout.rows[i];
            let active = self.state.line == Some(i);
            let ms = self.state.lyrics[i].ms;
            let font = layout.font(active);
            let text = line.text(active).to_owned();
            let highlight = active
                .then(|| {
                    (
                        0..line.sung_end(&self.state.lyrics[i], self.state.sung),
                        HighlightStyle {
                            color: Some(p.lyric_text),
                            ..Default::default()
                        },
                    )
                })
                .filter(|(range, _)| !range.is_empty());
            row()
                .id(("lyric", i))
                .absolute()
                .top(px(top + line.top))
                .left(inset)
                .right(inset)
                .h(px(line.height))
                .justify_center()
                .when(!p.classic, |d| d.rounded_lg())
                .cursor_pointer()
                .text_color(p.muted)
                .text_size(px(font))
                .line_height(px(line.line_height(active)))
                .when(p.window_hovered && !active, |d| {
                    d.hover(move |d| d.bg(p.row_hover))
                })
                .when(active, |d| {
                    d.bg(p.lyric_background).font_weight(FontWeight::BOLD)
                })
                .child(
                    div()
                        .w_full()
                        .text_center()
                        .whitespace_nowrap()
                        .child(StyledText::new(text).with_highlights(highlight)),
                )
                .on_click(cx.listener(move |s, _, _, cx| {
                    s.lyric_scroll.reset(Some(i));
                    s.player.send(Command::Seek(ms));
                    cx.notify();
                }))
        }));
        panel.when(self.lyric_scroll.holding(), |d| {
            d.child(
                row()
                    .id("resume-lyrics")
                    .block_mouse_except_scroll()
                    .absolute()
                    .right(px(12.))
                    .bottom(px(10.))
                    .rounded_md()
                    .border_1()
                    .border_color(p.border)
                    .px(px(10.))
                    .h(px(30.))
                    .bg(p.surface)
                    .text_color(p.lyric_text)
                    .text_size(px(13.))
                    .cursor_pointer()
                    .hover(move |d| d.bg(p.row_hover))
                    .child("回到当前")
                    .on_click(cx.listener(|s, _, _, cx| {
                        s.lyric_scroll.reset(s.state.line);
                        cx.notify();
                    })),
            )
        })
    }

    pub(super) fn transport_height(p: Palette, width: Pixels) -> f32 {
        if player_desktop::layout::compact(width.into(), p.theme) {
            185.
        } else if p.classic {
            180.
        } else {
            182.
        }
    }

    pub(super) fn transport(
        &self,
        p: Palette,
        width: Pixels,
        window: &mut Window,
        cx: &Context<Self>,
    ) -> impl IntoElement {
        let compact = player_desktop::layout::compact(width.into(), p.theme);
        let side = if compact { 104. } else { 160. };
        let left = px(side + 30.);
        let state = &self.state;
        let current = state.current.as_ref();
        let title = current.map_or("欢迎使用", |t| &t.title);
        let artist = state.artist_label();
        let album = state.album_label.as_str();
        let detail = |id: &'static str, text: &str| {
            div()
                .id(id)
                .when(current.is_some() && !text.is_empty(), |d| {
                    let tip = text.to_owned();
                    d.tooltip(move |_, cx| cx.new(|_| Tooltip::Text(tip.clone(), p)).into())
                })
        };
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
            .when(self.cover.is_none(), |d| {
                d.bg(if p.theme == player_core::Theme::Dark {
                    rgb(0x282a2e)
                } else {
                    rgb(0xeceef1)
                })
            })
            .when(self.cover.is_none(), |d| {
                d.child(p.image("song", (side * 0.4) as u32))
            })
            .when_some(self.cover.clone(), |d, cover| {
                d.child(
                    img(cover)
                        .size_full()
                        .when(!p.classic, |d| d.rounded(px(12.)))
                        .object_fit(ObjectFit::Cover),
                )
            });
        let elapsed = match self.dragging {
            Some(SliderDrag::Seek(_, fraction)) => {
                (f64::from(fraction) * duration as f64).round() as u64
            }
            _ => state.position_ms,
        };
        let progress = slider("seek", p, elapsed as f32 / duration.max(1) as f32, cx).when_some(
            self.seek_hover
                .filter(|_| duration > 0 && self.dragging.is_none() && p.window_hovered),
            |d, fraction| {
                d.child(
                    div()
                        .absolute()
                        .left_0()
                        .right(px(68.))
                        .top(px(-20.))
                        .child(
                            div()
                                .relative()
                                .left(relative(fraction))
                                .w(px(68.))
                                .rounded_md()
                                .text_center()
                                .text_color(p.fg)
                                .bg(p.surface)
                                .border_1()
                                .border_color(p.border)
                                .child(clock((fraction * duration as f32) as u64)),
                        ),
                )
            },
        );
        let timeline = row()
            .absolute()
            .left(left)
            .right(px(16.))
            .top(px(if compact {
                84.
            } else if p.classic {
                97.
            } else {
                102.
            }))
            .gap(px(8.))
            .text_color(p.muted)
            .text_size(px(13.))
            .when(compact, |d| d.flex_col().gap_0().line_height(px(18.)))
            .when(!compact, |d| d.child(clock(elapsed)))
            .child(
                div()
                    .when(!compact, |d| d.flex_1())
                    .when(compact, |d| d.w_full())
                    .child(progress),
            )
            .child(
                row()
                    .when(compact, |d| {
                        d.w_full().justify_between().child(clock(elapsed))
                    })
                    .child(if duration == 0 {
                        "--:--".to_owned()
                    } else {
                        clock(duration)
                    }),
            );
        let y = px(if compact {
            137.
        } else if p.classic {
            128.
        } else {
            130.
        });
        let t = player_desktop::transport::Transport::from(state);
        let icon_side = if compact { 18 } else { 22 };
        let controls = row()
            .absolute()
            .top(y)
            .when(compact, |d| d.w_full().justify_center())
            .when(!compact, |d| d.left(left))
            .h(px(40.))
            .gap(px(if compact { 2. } else { 6. }))
            .child(
                p.command(t.mode.icon, icon_side, Command::CycleMode, cx)
                    .on_mouse_down(
                        MouseButton::Right,
                        cx.listener(|s, e: &MouseDownEvent, _, cx| {
                            s.popup(Menu::Mode, e.position, cx)
                        }),
                    ),
            )
            .child(p.command("previous", icon_side, Command::Previous, cx))
            .child(
                p.command(
                    t.toggle.icon,
                    if compact { 26 } else { 30 },
                    Command::Toggle,
                    cx,
                )
                .size(px(if compact { 40. } else { 44. })),
            )
            .child(p.command("next", icon_side, Command::Next, cx))
            .child(p.command("stop", icon_side, Command::Stop, cx));
        let volume = row()
            .absolute()
            .top(y)
            .right(px(17.))
            .h(px(40.))
            .gap(px(4.))
            .child(p.command(t.mute.icon, icon_side, Command::Mute, cx))
            .child(div().w(px(if compact { 38. } else { 78. })).child(slider(
                "volume",
                p,
                state.volume as f32 / 100.,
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
            if state.playback != player_core::Playback::Playing {
                window.request_animation_frame();
            }
            (px((self.started.elapsed().as_secs_f32() * 36.) % (f32::from(overflow) + 96.))
                - px(48.))
            .clamp(px(0.), overflow)
        } else {
            px(0.)
        };
        let info = div()
            .absolute()
            .top(px(if compact { 15. } else { 14. }))
            .left(left)
            .right(px(16.))
            .overflow_hidden()
            .child(
                detail("track-title", title)
                    .when(current.is_some(), |d| {
                        d.cursor_pointer()
                            .on_click(cx.listener(|s, e: &ClickEvent, window, cx| {
                                if e.click_count() != 2 {
                                    return;
                                }
                                if s.lyrics && window.viewport_size().width < px(700.) {
                                    s.toggle_lyrics(window, cx);
                                }
                                if s.searching {
                                    s.editing = false;
                                }
                                window.focus(&s.focus, cx);
                                s.player.send(Command::LocateCurrent);
                            }))
                    })
                    .relative()
                    .left(-offset)
                    .top(px(-1.))
                    .whitespace_nowrap()
                    .font_weight(FontWeight::BOLD)
                    .text_size(px(title_size))
                    .line_height(px(if compact {
                        27.
                    } else if p.classic {
                        37.
                    } else {
                        42.
                    }))
                    .when(p.xp, |d| d.text_color(rgb(0x08246b)))
                    .child(title.to_owned()),
            )
            .child(
                detail("track-artist", artist)
                    .text_color(p.muted)
                    .text_size(px(if compact { 13. } else { 16. }))
                    .line_height(px(if compact { 21. } else { 25. }))
                    .truncate()
                    .child(artist.to_owned()),
            )
            .child(
                detail("track-album", album)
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
