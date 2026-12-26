use crate::{
    App, Message,
    skin::{flat, font},
};
use iced::{
    Center, Color, Element, Fill, border, color, mouse, padding,
    widget::{
        Column, button, column, container, mouse_area, rich_text, row, scrollable, space, span,
        stack, text,
    },
};
use player_core::{Command, Grouping, Theme};
use player_desktop::library::Menu;

impl App {
    pub fn tracks(&self, width: f32, available: f32) -> Element<'_, Message> {
        let count = self.library.rows.len();
        let height = if width >= 460. { 40. } else { 34. };
        let page = (self.size.height / height).ceil() as usize;
        let start = ((self.offset / height) as usize)
            .saturating_sub(3)
            .min(count.saturating_sub(page));
        let end = count.min(start + page + 6);
        let mut rows = Column::new()
            .width(Fill)
            .push(space().height(start as f32 * height));
        for i in start..end {
            rows = rows.push(self.entry(i, width, height));
        }
        rows = rows.push(space().height((count - end) as f32 * height));
        let k = self.art.skin;
        let contents = scrollable(rows)
            .id("library")
            .on_scroll(|v| Message::Scroll(v.absolute_offset().y))
            .height(Fill)
            .width(Fill);
        let panel = container(contents)
            .width(Fill)
            .height(Fill)
            .style(move |_| {
                if k.classic {
                    container::background(Color::WHITE)
                        .border(border::width(1).color(color!(0x93a6c1)))
                } else {
                    container::Style::default()
                }
            });
        let mut layers =
            stack![mouse_area(panel).on_right_press(Message::Menu(Menu::Context(None)))];
        if let Some(message) = self.library.empty_hint(&self.state)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                message,
                !self.state.query.is_empty(),
                count as f32 * height,
                available,
            )
        {
            let (title, msg) = if self.query.is_empty() {
                ("添加音乐", Message::Menu(Menu::Import))
            } else {
                ("清空搜索", Message::Send(Command::Search(String::new())))
            };
            let add = button(container(text(title).size(13)).center_x(74).center_y(36))
                .padding(0)
                .on_press(msg)
                .style(move |theme, status| {
                    let mut style = flat(theme, status);
                    if style.background.is_none() {
                        style.background = Some(
                            if k.theme == Theme::Dark {
                                color!(0x212327)
                            } else {
                                Color::WHITE
                            }
                            .into(),
                        );
                    }
                    style.border = border::rounded(8).width(1).color(k.border);
                    style
                });
            let mut content = column![text(hint.text).size(13).color(k.muted)]
                .align_x(Center)
                .spacing(12);
            if hint.button {
                content = content.push(add);
            }
            layers = layers.push(
                container(content)
                    .center(Fill)
                    .padding(padding::top(hint.top)),
            );
        }
        layers.into()
    }

    fn entry<'a>(&'a self, i: usize, width: f32, height: f32) -> Element<'a, Message> {
        let k = self.art.skin;
        let r = &self.library.rows[i];
        let size = if width >= 460. { 15 } else { 13 };
        let playing = r.track.is_some()
            && r.track == self.state.current.as_ref().map(|t| t.id)
            && (r.list.is_none() || r.list == self.state.playing_list);
        let selected = playing || self.library.selected(i);
        let contents: Element<_> = if r.track.is_none() {
            let arrow: Element<_> = if r.expandable {
                let name = if r.expanded {
                    "chevron-down"
                } else {
                    "chevron-right"
                };
                mouse_area(
                    container(self.art.icon(name, 18))
                        .center_x(22)
                        .center_y(height),
                )
                .on_press(Message::Activate(i))
                .interaction(mouse::Interaction::Pointer)
                .into()
            } else {
                space().width(22).into()
            };
            row![
                arrow,
                text(&r.title)
                    .font(font(true))
                    .size(size)
                    .color(k.muted)
                    .wrapping(text::Wrapping::None)
            ]
            .align_y(Center)
            .height(height)
            .into()
        } else {
            let color = if playing || selected { k.active } else { k.fg };
            let grouping = if r.list.is_none() {
                self.state.grouping
            } else {
                Grouping::None
            };
            let artist = if grouping == Grouping::Artist {
                ""
            } else {
                r.artist.as_str()
            };
            let muted = if selected && k.classic {
                color
            } else {
                k.muted
            };
            let title: Element<_> = if width >= 800. {
                let cell = |value: &'a str, portion, c, bold| {
                    container(
                        text(value)
                            .size(size)
                            .font(font(bold))
                            .color(c)
                            .wrapping(text::Wrapping::None),
                    )
                    .clip(true)
                    .width(iced::Length::FillPortion(portion))
                };
                let mut cells = row![cell(&r.title, 2, color, playing)].spacing(16);
                let part = if grouping == Grouping::None { 1 } else { 2 };
                if grouping != Grouping::Artist {
                    cells = cells.push(cell(artist, part, muted, false));
                }
                if grouping != Grouping::Album {
                    cells = cells.push(cell(&r.album, part, muted, false));
                }
                cells.into()
            } else {
                rich_text::<Message, _, _, _>([
                    span(&r.title).font(font(playing)).color(color),
                    span("   "),
                    span(artist).color(muted),
                ])
                .size(size)
                .wrapping(text::Wrapping::None)
                .into()
            };
            let duration = text(&r.duration)
                .size(size)
                .font(font(playing))
                .color(if playing || selected { color } else { k.muted });
            let cells = row![container(title).width(Fill).clip(true), duration]
                .spacing(8)
                .align_y(Center);
            let line =
                container(cells)
                    .padding(
                        padding::left(if r.list.is_some() || grouping != Grouping::None {
                            30
                        } else {
                            6
                        })
                        .right(8),
                    )
                    .center_y(if k.classic { height } else { height - 3. })
                    .style(move |_| {
                        if selected {
                            container::background(k.selected)
                                .border(border::rounded(if k.classic { 0 } else { 8 }))
                        } else if k.theme == Theme::Mac && i.is_multiple_of(2) {
                            container::background(color!(0xf1f5fa))
                        } else {
                            container::Style::default()
                        }
                    });
            container(line)
                .padding(padding::horizontal(if k.classic { 1 } else { 4 }))
                .center_y(height)
                .into()
        };
        mouse_area(container(contents).width(Fill).height(height))
            .on_press(Message::Select(i))
            .on_double_click(Message::Activate(i))
            .on_release(Message::Drop(i))
            .on_right_press(Message::Menu(Menu::Context(Some(i))))
            .into()
    }
}
