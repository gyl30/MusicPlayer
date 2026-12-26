use crate::navigation::Target;
use crate::{
    App, LINE_HEIGHT, Message, Popup, frame,
    skin::{flat, font},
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
use player_desktop::library::Menu;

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
    pub fn view(&self) -> Element<'_, Message> {
        let k = self.art.skin;
        let beside = self.lyrics && self.size.width >= 700.;
        let w = self.size.width - if beside { 360. } else { 0. };
        let margin = k.margin;
        let height = self.size.height - k.top;
        let (controls, controls_height) = self.controls(w);
        let tools_height = if player_desktop::layout::compact(w, k.theme) {
            36.
        } else {
            40.
        };
        let bottom = if k.classic { margin } else { 1. };
        let mut list_height = height - controls_height - tools_height - bottom;
        let mut body = column![controls, self.toolbar(w, tools_height)].width(w);
        if self.search {
            list_height -= 39.;
            let query = text_input("搜索歌曲（Esc 关闭）", &self.query)
                .id("search")
                .on_input(|q| Message::Send(Command::Search(q)))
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
                    .height(39),
            );
        }
        if self.state.scanning || !self.state.status.is_empty() {
            list_height -= 20.;
            body = body.push(
                container(
                    text(&self.state.status)
                        .size(13)
                        .color(k.muted)
                        .wrapping(text::Wrapping::None),
                )
                .padding(padding::horizontal(margin))
                .height(20),
            );
        }
        body = body.push(
            container(if self.lyrics && !beside {
                self.lines(height - 230.)
            } else {
                self.tracks(w - 2. * margin, list_height)
            })
            .height(Fill)
            .padding(padding::horizontal(margin).bottom(bottom)),
        );
        let mut layout = row![body].height(Fill);
        if beside {
            let panel = container(self.lines(height))
                .padding(padding::left(9).right(21))
                .width(359)
                .height(Fill);
            let divider = container(space())
                .width(1)
                .height(Fill)
                .style(move |_| container::background(k.border));
            layout = layout.push(divider).push(panel);
        }
        let tint = self.art.tint;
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
        if !self.maximized {
            layers = layers.push(frame::edges());
        }
        if !matches!(self.popup, Popup::Closed) {
            layers = layers.push(self.overlay());
        }
        layers.into()
    }

    fn toolbar(&self, w: f32, height: f32) -> Element<'_, Message> {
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
            let color = if s.theme == Skin::Xp {
                k.fg
            } else if active {
                k.active
            } else {
                k.muted
            };
            let widget = button(
                container(text(title).font(font(!k.classic)).size(13).color(color))
                    .center_x(width)
                    .center_y(28),
            )
            .padding(0)
            .on_press_maybe(target.message(self))
            .style(move |theme, status| {
                let mut style = flat(theme, status);
                if active {
                    style.background = Some(k.tab.into());
                }
                if k.classic {
                    if !active {
                        style.background = Some(color!(0xf6f6f6).into());
                    }
                    style.border = border::rounded(3).width(1).color(color!(0x969696));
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
        let lyrics = if self.lyrics {
            "lyrics-active"
        } else if s.lyrics.is_empty() {
            "lyrics-unavailable"
        } else {
            "lyrics"
        };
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
                lyrics,
                20,
                32.,
                "歌词",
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
            tab("音乐库", 68, false),
            space().width(5),
            tab("歌单", 54, true),
            space().width(Fill),
            controls
        ]
        .align_y(Center);
        container(line)
            .padding(padding::horizontal(k.margin))
            .width(w)
            .height(height)
            .into()
    }

    fn overlay(&self) -> Element<'_, Message> {
        let k = self.art.skin;
        let mut items = Column::new().spacing(3);
        let mut anchor = None;
        let mut height = (self.size.height - 20.).min(360.);
        let action = |caption: String, msg| {
            button(text(caption).size(14).wrapping(text::Wrapping::None))
                .on_press(msg)
                .style(flat)
                .width(Fill)
                .padding([7, 10])
        };
        let width = match &self.popup {
            Popup::Menu(..) | Popup::Import(_) => {
                let entries = self.menu_actions();
                height = height.min(entries.len() as f32 * 36. + 12.);
                for (i, (name, msg)) in entries.into_iter().enumerate() {
                    let focused = self.menu_index == Some(i);
                    items = items.push(action(name, msg).style(move |theme, status| {
                        let mut style = flat(theme, status);
                        if focused {
                            style.border = border::rounded(4).width(2).color(k.lyric_text);
                        }
                        style
                    }));
                }
                if let Popup::Menu(_, p) = self.popup {
                    anchor = Some(p);
                    192.
                } else {
                    222.
                }
            }
            Popup::Confirm(name, _) => {
                items = items
                    .push(text(format!("{name}？音乐文件将保留。")).size(15))
                    .push(action("确定".into(), Message::Confirm));
                300.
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
                    .border(border::rounded(8).width(1).color(k.border))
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
        if self.state.lyrics.is_empty() {
            return container(text("暂无歌词").color(k.muted))
                .center(Fill)
                .into();
        }
        let pad = ((height + 60. - self.state.lyrics.len() as f32 * LINE_HEIGHT) / 2.).max(0.);
        let mut lines = Column::new().width(Fill).push(space().height(pad));
        for (i, line) in self.state.lyrics.iter().enumerate() {
            let active = self.state.line == Some(i);
            let label = text(&line.text)
                .size(if active { 20 } else { 16 })
                .font(font(active))
                .color(if active { k.lyric_text } else { k.muted })
                .wrapping(text::Wrapping::None);
            lines = lines.push(
                button(container(label).center_x(Fill).center_y(LINE_HEIGHT))
                    .padding(0)
                    .style(move |theme, status| {
                        let mut style = flat(theme, status);
                        if active {
                            style.background = Some(k.lyric_background.into());
                        }
                        style
                    })
                    .on_press(Message::Send(Command::Seek(line.ms))),
            );
        }
        scrollable(lines)
            .id("lyrics")
            .height(Fill)
            .width(Fill)
            .into()
    }
}
