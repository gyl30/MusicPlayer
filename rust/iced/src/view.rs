use crate::navigation::Target;
use crate::{
    App, Message, Popup, SearchState, frame,
    skin::{flat, font, rgb},
};
use iced::{
    Center, Color, Element, Fill, Point, Radians, Theme, border, color,
    gradient::Linear,
    padding,
    theme::Palette,
    widget::{
        Column, button, column, container, mouse_area, opaque, pin, row, scrollable, space, stack,
        text, text_input,
    },
};
use player_core::{Command, Theme as Skin};
use player_desktop::{
    library::{Choice, Menu},
    transport,
};

const TOOLBAR_HEIGHT: f32 = 40.;
const LYRICS_WIDTH: f32 = crate::LYRICS_PANEL_WIDTH - 10.;
const LYRICS_TOP: f32 = 14.;
const SEARCH_HEIGHT: f32 = 39.;

pub(super) struct PanelLayout {
    beside: bool,
    pub width: f32,
    bottom: f32,
    pub list: iced::Size,
    pub lyrics: iced::Size,
}

impl App {
    pub fn theme(&self) -> Theme {
        let k = self.art.skin;
        Theme::custom(
            k.theme.label(),
            Palette {
                background: k.bg,
                text: k.fg,
                primary: k.accent,
                ..if k.theme == Skin::Dark {
                    Palette::DARK
                } else {
                    Palette::LIGHT
                }
            },
        )
    }

    pub(super) fn panel_layout(&self) -> PanelLayout {
        let k = self.art.skin;
        let beside = self.lyrics && self.size.width >= crate::BESIDE_MIN_WIDTH;
        let width = self.size.width
            - if beside {
                crate::LYRICS_PANEL_WIDTH
            } else {
                0.
            };
        let compact = player_desktop::layout::compact(width, k.theme);
        let bottom = k.margin;
        let height = self.size.height
            - k.top
            - self.controls_height(compact)
            - TOOLBAR_HEIGHT
            - bottom
            - if self.search != SearchState::Closed {
                SEARCH_HEIGHT
            } else {
                0.
            };
        let list = iced::Size::new(width - 2. * k.margin, height);
        let mut lyrics = if beside {
            iced::Size::new(LYRICS_WIDTH, self.size.height - k.top - LYRICS_TOP - bottom)
        } else {
            list
        };
        if k.classic {
            lyrics.width -= 2.;
            lyrics.height -= 2.;
        }
        PanelLayout {
            beside,
            width,
            bottom,
            list,
            lyrics,
        }
    }

    pub fn view(&self) -> Element<'_, Message> {
        let k = self.art.skin;
        let PanelLayout {
            beside,
            width: w,
            bottom,
            list,
            lyrics,
        } = self.panel_layout();
        let margin = k.margin;
        let mut body = column![self.controls(w), self.toolbar(w)].width(w);
        if self.search != SearchState::Closed {
            let query = text_input("搜索歌曲（Esc 关闭）", &self.query)
                .id("search")
                .on_input(|q| Message::Send(Command::Search(q)))
                .on_submit(Message::SubmitSearch)
                .padding([7, 9])
                .size(13)
                .style(move |theme, status| {
                    let mut style = text_input::default(theme, status);
                    style.background = if k.theme == Skin::Dark {
                        color!(0x212327)
                    } else {
                        color!(0xeff1f3)
                    }
                    .into();
                    style.border = border::rounded(8).width(1).color(k.accent);
                    style
                });
            let mut input = row![query].align_y(Center);
            if !self.state.query.is_empty() && self.query.trim() == self.state.query {
                input = input.push(
                    container(
                        text(format!("{} 首", self.state.result_count()))
                            .size(13)
                            .color(k.muted),
                    )
                    .padding(padding::left(8)),
                );
            }
            if !self.query.is_empty() {
                input = input.push(self.art.button(
                    "clear",
                    16,
                    28.,
                    "清空",
                    Some(Message::Send(Command::Search(String::new()))),
                    false,
                ));
            }
            body = body.push(
                container(input)
                    .padding(padding::horizontal(margin))
                    .height(SEARCH_HEIGHT),
            );
        }
        body = body.push(
            container(if self.lyrics && !beside {
                self.lines(lyrics.height)
            } else {
                self.tracks(list)
            })
            .height(Fill)
            .padding(padding::horizontal(margin).bottom(bottom)),
        );
        let mut layout = stack![body].width(Fill).height(Fill);
        if beside {
            let panel = container(self.lines(lyrics.height))
                .padding(padding::top(LYRICS_TOP).bottom(bottom))
                .width(LYRICS_WIDTH)
                .height(Fill);
            let divider = container(space())
                .width(1)
                .height(Fill)
                .style(move |_| container::background(k.border));
            layout = layout.push(
                container(row![divider, panel])
                    .padding(padding::right(margin))
                    .align_right(Fill)
                    .height(Fill),
            );
        }
        let [r, g, b] = self.fade.color(std::time::Instant::now());
        let tint = Color::from_rgb8(r, g, b);
        let root = container(column![self.title_bar(), layout])
            .width(Fill)
            .height(Fill)
            .style(move |_| {
                let bg = Linear::new(Radians::PI)
                    .add_stop(0., tint)
                    .add_stop(0.55, k.bg)
                    .add_stop(1., k.bg);
                let style = if k.bg == tint {
                    container::background(k.bg)
                } else {
                    container::background(bg)
                };
                style.border(border::width(if k.theme == Skin::Xp { 3 } else { 1 }).color(k.border))
            });
        let mut layers = stack![root];
        if !self.state.status.is_empty() {
            let notice = container(
                text(&self.state.status)
                    .size(13)
                    .color(k.fg)
                    .wrapping(text::Wrapping::None),
            )
            .padding([7, 12])
            .style(move |_| {
                container::background(if k.classic { Color::WHITE } else { k.tab })
                    .border(border::rounded(6))
            });
            layers = layers.push(
                container(notice)
                    .center_x(Fill)
                    .align_bottom(Fill)
                    .padding(12),
            );
        }
        if !self.maximized {
            layers = layers.push(frame::edges());
        }
        if !matches!(self.popup, Popup::Closed) {
            layers = layers.push(self.overlay());
        }
        layers.into()
    }

    fn toolbar(&self, w: f32) -> Element<'_, Message> {
        let s = &self.state;
        let k = self.art.skin;
        let tab = |title: &'static str, width: u32, playlist: bool| {
            let active = s.playlist.is_some() == playlist;
            let target = if playlist {
                Target::Playlists
            } else {
                Target::Library
            };
            let focused = self.focus == Some(target);
            let color = if s.theme == Skin::Xp || k.classic && !active {
                k.fg
            } else if active {
                k.active
            } else {
                k.muted
            };
            let widget = button(
                container(text(title).font(font(!k.classic)).size(13).color(color))
                    .center_x(width)
                    .center_y(match k.theme {
                        Skin::Xp => 30,
                        Skin::Mac => 27,
                        _ => 28,
                    }),
            )
            .padding(0)
            .on_press_maybe(target.message(self))
            .style(move |theme, status| {
                let mut style = flat(theme, status);
                if active {
                    style.background = Some(k.tab.into());
                }
                if k.classic {
                    let (top, bottom, edge) = match (k.theme, active) {
                        (Skin::Xp, true) => (0xe68b2c, 0xfcfcfe, 0x919b9c),
                        (Skin::Xp, false) => (0xffffff, 0xecebe5, 0x919b9c),
                        (_, true) => (0x5e6670, 0x727c88, 0x4a5058),
                        (_, false) => (0xfdfdfd, 0xd3d3d3, 0x8e8e8e),
                    };
                    let mut fill = Linear::new(Radians::PI)
                        .add_stop(0., rgb(top))
                        .add_stop(1., rgb(bottom));
                    if k.theme == Skin::Xp && active {
                        fill = fill
                            .add_stop(0.10, color!(0xe68b2c))
                            .add_stop(0.11, color!(0xfcfcfe));
                    }
                    style.background = Some(fill.into());
                    style.border = border::rounded(3).width(1).color(rgb(edge));
                } else {
                    style.border = border::rounded(14);
                }
                if focused {
                    style.border = style.border.width(2).color(k.lyric_text);
                }
                style
            });
            mouse_area(widget).on_right_press(Message::Menu(Menu::Context(None)))
        };
        let available = !s.lyrics.is_empty();
        let lyrics = transport::lyrics_button(available, self.lyrics);
        let controls = row![
            self.art.button(
                "search",
                20,
                32.,
                "搜索歌曲 (Ctrl+F)",
                Target::Search.message(self),
                self.focus == Some(Target::Search)
            ),
            self.art.button(
                "add",
                20,
                32.,
                "添加音乐",
                Target::Add.message(self),
                self.focus == Some(Target::Add)
            ),
            self.art.button(
                lyrics.icon,
                20,
                32.,
                transport::lyrics_tooltip(available, self.lyrics),
                Target::Lyrics.message(self),
                self.focus == Some(Target::Lyrics)
            ),
            self.art.button(
                "theme",
                20,
                32.,
                "切换主题",
                Target::Theme.message(self),
                self.focus == Some(Target::Theme)
            )
        ]
        .spacing(6);
        let line = row![
            tab("音乐库", if k.classic { 69 } else { 67 }, false),
            space().width(6),
            tab("歌单", if k.classic { 56 } else { 54 }, true),
            space().width(Fill),
            controls
        ]
        .align_y(Center);
        container(line)
            .padding(padding::horizontal(k.margin))
            .width(w)
            .height(TOOLBAR_HEIGHT)
            .into()
    }

    fn overlay(&self) -> Element<'_, Message> {
        let k = self.art.skin;
        let mut items = Column::new().spacing(3);
        let mut anchor = None;
        let mut height = (self.size.height - 20.).min(360.);
        let context = matches!(
            self.popup,
            Popup::Menu {
                kind: Menu::Context(_),
                ..
            }
        );
        let vertical = if context { 5 } else { 7 };
        let horizontal = if context { 19 } else { 10 };
        let size = if context { 13 } else { 14 };
        let disabled = match k.theme {
            Skin::Light => color!(0x8895a7),
            Skin::Dark => color!(0x8a9aae),
            Skin::Xp => color!(0x8a877b),
            Skin::Mac => color!(0x8a8a8a),
        };
        let action = |caption: String, msg| {
            button(text(caption).size(size).wrapping(text::Wrapping::None))
                .on_press(msg)
                .style(flat)
                .width(Fill)
                .padding([vertical, horizontal])
        };
        let width = match &self.popup {
            Popup::Menu {
                anchor: pos,
                submenu,
                ..
            } => {
                let entries = self.menu_actions();
                let song_menu = context
                    && matches!(
                        entries.first(),
                        Some((
                            _,
                            Message::Choose(Choice::Send(player_core::Command::PlayIn(..)))
                        ))
                    )
                    && self.state.playlist.is_some();
                let rows = entries
                    .iter()
                    .map(|(_, msg)| match msg {
                        Message::Choose(Choice::Separator) => 4.,
                        _ if context => 30.,
                        _ => 36.,
                    })
                    .sum::<f32>();
                height = height.min(rows + 12.);
                for (i, (mut name, msg)) in entries.into_iter().enumerate() {
                    if let Message::Choose(choice) = &msg {
                        if matches!(choice, Choice::Separator) {
                            items = items.push(iced::widget::rule::horizontal(1));
                            continue;
                        }
                        if matches!(choice, Choice::Submenu(_)) {
                            name.push_str("    ›");
                        }
                        if !choice.enabled() {
                            items = items.push(
                                container(
                                    text(name)
                                        .size(size)
                                        .color(disabled)
                                        .wrapping(text::Wrapping::None),
                                )
                                .padding([vertical, horizontal]),
                            );
                            continue;
                        }
                    }
                    let focused = self.menu_index == Some(i);
                    items = items.push(action(name, msg).style(move |theme, status| {
                        let mut style = flat(theme, status);
                        if focused {
                            style.border = border::rounded(4).width(2).color(k.lyric_text);
                        }
                        style
                    }));
                }
                anchor = Some(*pos);
                if submenu
                    .as_ref()
                    .is_some_and(player_desktop::library::is_information)
                {
                    310.
                } else if song_menu {
                    134.
                } else if context && submenu.is_none() {
                    168.
                } else {
                    192.
                }
            }
            Popup::Confirm(name, command) => {
                let merge = matches!(command, Command::Merge { .. });
                let label = player_desktop::library::confirmation_action(command).unwrap_or("确定");
                items = items
                    .push(
                        text(name.as_str())
                            .size(if merge { 13 } else { 15 })
                            .wrapping(text::Wrapping::WordOrGlyph),
                    )
                    .push(action(label.into(), Message::Confirm));
                if merge {
                    (self.size.width - 32.).min(480.)
                } else {
                    300.
                }
            }
            Popup::Name(id, v) => {
                items = items
                    .push(text(if id.is_some() {
                        "重命名歌单"
                    } else {
                        "新建歌单"
                    }))
                    .push(
                        text_input("输入歌单名称", v)
                            .id("name")
                            .on_input(Message::Name)
                            .on_submit(Message::Confirm)
                            .padding(8),
                    )
                    .push(action("保存".into(), Message::Confirm));
                300.
            }
            Popup::Closed => unreachable!(),
        };
        if anchor.is_none() {
            items = items.push(action("取消".into(), Message::Cancel));
        }

        let card = opaque(
            container(scrollable(items))
                .max_height(height)
                .width(width)
                .padding(6)
                .style(move |_| {
                    container::background(if k.theme == Skin::Dark {
                        color!(0x212327)
                    } else {
                        Color::WHITE
                    })
                    .border(
                        border::rounded(if context { 0 } else { 8 })
                            .width(1)
                            .color(k.border),
                    )
                }),
        );
        let top: Element<Message> = if let Some(Point { x, y }) = anchor {
            pin(card)
                .position([
                    x.min(self.size.width - width - 8.),
                    y.min(self.size.height - height - 8.),
                ])
                .into()
        } else {
            container(card).center(Fill).into()
        };
        stack![
            opaque(
                mouse_area(space().width(Fill).height(Fill))
                    .on_press(Message::Cancel)
                    .on_right_press(Message::Cancel)
            ),
            top
        ]
        .into()
    }

    fn lines(&self, height: f32) -> Element<'_, Message> {
        let k = self.art.skin;
        let inset = if k.classic { 1. } else { 0. };
        let mut layers = stack![self.lyric_content(height)];
        if self.lyric_scroll.holding() {
            let follow = button(text("回到当前").size(13))
                .padding([6, 12])
                .style(move |_, status| button::Style {
                    background: Some(
                        if status == button::Status::Pressed {
                            k.selected
                        } else {
                            k.lyric_background
                        }
                        .into(),
                    ),
                    text_color: k.lyric_text,
                    border: border::rounded(6).width(1).color(k.lyric_text),
                    ..Default::default()
                })
                .on_press(Message::FollowLyrics);
            layers = layers.push(
                container(follow)
                    .align_right(Fill)
                    .align_bottom(Fill)
                    .padding(12),
            );
        }
        container(layers)
            .padding(inset)
            .style(move |_| k.panel())
            .into()
    }

    fn lyric_content(&self, height: f32) -> Element<'_, Message> {
        let k = self.art.skin;
        if self.state.lyrics.is_empty() {
            return container(text("没有歌词").size(16).color(k.muted))
                .padding(padding::top(2))
                .center(Fill)
                .into();
        }
        let layout = &self.lyric_scroll.layout;
        let side = if k.classic { 0. } else { 10. };
        let mut lines = Column::new()
            .width(Fill)
            .padding(padding::horizontal(side))
            .push(space().height(layout.leading(height).max(0.)));
        for (i, line) in layout.rows.iter().enumerate() {
            let active = self.state.line == Some(i);
            let label: Element<'_, Message> = if active {
                let (sung, rest) = line
                    .text(true)
                    .split_at(line.sung_end(&self.state.lyrics[i], self.state.sung));
                iced::widget::rich_text([
                    iced::widget::span::<(), _>(sung).color(k.lyric_text),
                    iced::widget::span(rest).color(k.muted),
                ])
                .size(layout.font(true))
                .line_height(iced::Pixels(line.line_height(true)))
                .align_x(Center)
                .font(k.caption_font(true))
                .wrapping(text::Wrapping::None)
                .into()
            } else {
                text(line.text(false))
                    .size(layout.font(false))
                    .line_height(iced::Pixels(line.line_height(false)))
                    .align_x(Center)
                    .font(k.caption_font(false))
                    .color(k.muted)
                    .wrapping(text::Wrapping::None)
                    .into()
            };
            lines = lines.push(
                button(container(label).center_x(Fill).center_y(line.height))
                    .padding(0)
                    .style(move |theme, status| {
                        let mut style = flat(theme, status);
                        if active {
                            style.background = Some(k.lyric_background.into());
                        }
                        if k.classic {
                            style.border = border::rounded(0);
                        }
                        style
                    })
                    .on_press(Message::LyricsSeek(i)),
            );
        }
        let contents = mouse_area(lines.push(space().height(layout.trailing(height).max(0.))))
            .on_scroll(Message::LyricsWheel);
        scrollable(contents)
            .direction(scrollable::Direction::Vertical(
                scrollable::Scrollbar::hidden(),
            ))
            .id("lyrics")
            .height(Fill)
            .width(Fill)
            .into()
    }
}
