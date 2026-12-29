use crate::{
    App, Message,
    skin::{font, measure},
};
use crate::{
    meter::{Bar, Meter},
    navigation::Target,
};
use iced::{
    Center, Color, Element, Fill,
    advanced::text::Paragraph as _,
    border, color,
    widget::{column, container, image, mouse_area, pin, row, space, stack, text, tooltip},
};
use player_core::{Command, Theme, clock};
use player_desktop::library::Menu;

impl App {
    pub fn controls_height(&self, compact: bool) -> f32 {
        if compact {
            193.
        } else if self.art.skin.classic {
            188.
        } else {
            190.
        }
    }

    fn title_metrics(&self, w: f32, compact: bool) -> (f32, f32, f32) {
        let k = self.art.skin;
        let size = if compact {
            19.
        } else if k.classic {
            24.
        } else {
            27.
        };
        let side = if compact { 104. } else { 160. };
        (size, side, w - 2. * (k.margin + 6.) - side - 14.)
    }

    pub(super) fn title_scrolls(&self) -> bool {
        let Some(track) = &self.state.current else {
            return false;
        };
        if self.state.playback == player_core::Playback::Playing {
            return false;
        }
        let w = self.panel_layout().width;
        let (size, _, width) =
            self.title_metrics(w, player_desktop::layout::compact(w, self.state.theme));
        measure(&track.title, size, true).min_width() > width
    }

    pub fn controls(&self, w: f32) -> Element<'_, Message> {
        let k = self.art.skin;
        let s = &self.state;
        let compact = player_desktop::layout::compact(w, k.theme);
        let (title_size, side, width) = self.title_metrics(w, compact);
        let top = if compact { 16. } else { 14. };
        let left = k.margin + 6.;
        let right = w - left;
        let radius = if k.classic { 0 } else { 12 };
        let art: Element<_> = if let Some(handle) = &self.art.cover {
            image(handle.clone())
                .width(side)
                .height(side)
                .border_radius(radius)
                .content_fit(iced::ContentFit::Cover)
                .into()
        } else {
            container(self.art.icon("song", if compact { 42 } else { 64 }))
                .center(side)
                .style(move |_| {
                    container::background(if k.theme == Theme::Dark {
                        color!(0x26292e)
                    } else {
                        color!(0xeceef1)
                    })
                    .border(border::rounded(radius))
                })
                .into()
        };
        let track = s.current.as_ref();
        let title = track.map_or("欢迎使用", |t| &t.title);
        let artist = s.artist_label();
        let album = s.album_label.as_str();
        let x = right - width;
        let progress_y = top
            + if compact {
                79.
            } else if k.classic {
                94.
            } else {
                99.
            };
        let height = self.controls_height(compact);
        let y = height - if compact { 36. } else { 40. };
        let title_view = marquee(
            title,
            title_size,
            width,
            if k.theme == Theme::Xp {
                color!(0x0a246a)
            } else {
                k.fg
            },
            self.title_start.elapsed().as_secs_f32(),
        );
        let artist_view = text(artist)
            .size(if compact { 13 } else { 16 })
            .color(k.muted)
            .wrapping(text::Wrapping::None);
        let album_view = text(album)
            .size(if compact { 12 } else { 13 })
            .color(k.muted)
            .wrapping(text::Wrapping::None);
        let heading = if track.is_some() {
            let area = mouse_area(title_view)
                .on_double_click(Message::Send(Command::LocateCurrent))
                .interaction(iced::mouse::Interaction::Pointer);
            detail(area.into(), format!("{title}\n双击定位当前歌曲"))
        } else {
            title_view
        };
        let meta = column![
            heading,
            detail(
                container(artist_view)
                    .center_y(if compact { 22 } else { 26 })
                    .clip(true)
                    .width(Fill)
                    .into(),
                track.map_or("", |t| t.artist.as_str())
            ),
            detail(
                container(album_view)
                    .center_y(if compact { 18 } else { 20 })
                    .clip(true)
                    .width(Fill)
                    .into(),
                album
            )
        ]
        .width(width);
        let position = self.seek.map_or(s.position_ms as f64, |fraction| {
            (fraction * s.duration_ms as f64).round()
        });
        let progress = Element::new(Bar(
            k,
            Meter::Seek {
                position,
                duration: s.duration_ms,
            },
        ));
        let progress = if s.duration_ms > 0 {
            let ms = self.hover_seek as f64 * s.duration_ms as f64;
            tooltip(
                progress,
                text(clock(ms as u64)).size(13),
                tooltip::Position::FollowCursor,
            )
            .style(container::bordered_box)
            .padding(5)
            .into()
        } else {
            progress
        };
        let start = text(clock(position as u64)).size(13).color(k.muted);
        let end = text(if s.duration_ms == 0 {
            "--:--".to_owned()
        } else {
            clock(s.duration_ms)
        })
        .size(13)
        .color(k.muted);
        let seek: Element<Message> = if compact {
            column![
                progress,
                row![start, space().width(Fill), end].align_y(Center)
            ]
            .spacing(1)
            .width(width)
            .into()
        } else {
            row![start, progress, end]
                .width(width)
                .spacing(9)
                .align_y(Center)
                .into()
        };
        let controls_left = if compact { w / 2. - 80. } else { x };
        let buttons = self.transport(compact, right - controls_left);
        stack![
            space().width(w).height(height),
            pin(art).position([left, top]),
            pin(meta).position([x, top + if compact || k.classic { 0. } else { 1. }]),
            pin(seek).position([x, progress_y - 10.]),
            pin(buttons).position([controls_left, y - if compact { 20. } else { 22. }])
        ]
        .width(w)
        .height(height)
        .into()
    }

    fn transport(&self, compact: bool, width: f32) -> Element<'_, Message> {
        let s = &self.state;
        let k = self.art.skin;
        let side = if compact { 28. } else { 32. };
        let size = if compact { 18 } else { 22 };
        let t = player_desktop::transport::Transport::from(s);
        let action = |name, hint, target: Target| {
            self.art.button(
                name,
                size,
                side,
                hint,
                target.message(self),
                self.focus == Some(target),
            )
        };
        let play = self.art.button(
            t.toggle.icon,
            size + 8,
            side + 12.,
            t.toggle.label,
            Target::Toggle.message(self),
            self.focus == Some(Target::Toggle),
        );
        let controls = row![
            mouse_area(action(t.mode.icon, t.mode.label, Target::Mode))
                .on_right_press(Message::Menu(Menu::Mode)),
            action("previous", "上一首", Target::Previous),
            play,
            action("next", "下一首", Target::Next),
            action("stop", "停止", Target::Stop)
        ]
        .spacing(if compact { 2 } else { 6 })
        .align_y(Center);
        let volume = Element::new(Bar(
            k,
            Meter::Volume {
                width: if compact { 38. } else { 78. },
                value: s.volume,
                focused: self.focus == Some(Target::Volume),
            },
        ));
        row![
            controls,
            space().width(Fill),
            action(t.mute.icon, t.mute.label, Target::Mute),
            space().width(3),
            volume
        ]
        .width(width - 1.)
        .align_y(Center)
        .into()
    }
}

pub(super) fn detail<'a>(
    content: Element<'a, Message>,
    hint: impl Into<std::borrow::Cow<'a, str>>,
) -> Element<'a, Message> {
    let hint = hint.into();
    if hint.is_empty() {
        return content;
    }
    tooltip(
        content,
        text(hint).size(13),
        tooltip::Position::FollowCursor,
    )
    .style(container::bordered_box)
    .padding(5)
    .delay(std::time::Duration::from_millis(600))
    .into()
}

fn marquee(value: &str, size: f32, width: f32, color: Color, seconds: f32) -> Element<'_, Message> {
    let height = if size < 20. {
        26.
    } else if size == 24. {
        36.
    } else {
        41.
    };
    let paragraph = measure(value, size, true);
    let overflow = (paragraph.min_width() - width).max(0.);
    let span = overflow + 50.;
    let offset = (span - ((seconds * 35.) % (2. * span) - span).abs() - 25.).clamp(0., overflow);
    let title = text(value)
        .size(size)
        .font(font(true))
        .color(color)
        .height(height)
        .align_y(Center)
        .wrapping(text::Wrapping::None);
    container(pin(title).x(-offset).width(width).height(height))
        .width(width)
        .height(height)
        .clip(true)
        .into()
}
