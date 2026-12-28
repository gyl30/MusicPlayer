use crate::{
    App, Message,
    skin::{elide, flat, font, measure},
};
use iced::{
    Center, Color, Element, Fill,
    advanced::text::Paragraph as _,
    border, color, mouse, padding,
    widget::{
        Column, button, column, container, mouse_area, rich_text, row, scrollable, space, span,
        stack, text, tooltip,
    },
};
use player_core::{Command, Grouping, Theme};
use player_desktop::library::Menu;

impl App {
    pub fn row_height(width: f32) -> f32 {
        if width >= 460. { 40. } else { 34. }
    }

    pub(super) fn song_at(&self, point: iced::Point) -> Option<(usize, bool)> {
        if self.lyrics && self.size.width < crate::BESIDE_MIN_WIDTH {
            return None;
        }
        let size = self.panel_layout().list;
        let k = self.art.skin;
        let frame = if k.classic { 1. } else { 0. };
        let x = point.x - k.margin;
        let y = point.y - (self.size.height - k.margin - size.height);
        if !(frame..size.width - frame).contains(&x) || !(frame..size.height - frame).contains(&y) {
            return None;
        }
        let row = (y - frame + self.offset) / Self::row_height(size.width);
        Some((row as usize, row.fract() > 0.5))
    }

    pub fn tracks(&self, size: iced::Size) -> Element<'_, Message> {
        let count = self.library.rows.len();
        let width = size.width;
        let height = Self::row_height(width);
        let page = (self.size.height / height).ceil() as usize;
        let start = ((self.offset / height) as usize)
            .saturating_sub(3)
            .min(count.saturating_sub(page));
        let end = count.min(start + page + 6);
        let k = self.art.skin;
        let frame = if k.classic { 1. } else { 0. };
        let scrollbar = if count as f32 * height > size.height - 2. * frame {
            k.scroll_width()
        } else {
            0.
        };
        let mut rows = Column::new()
            .width(Fill)
            .push(space().height(start as f32 * height));
        for i in start..end {
            rows = rows.push(self.entry(i, width, height, scrollbar + 2. * frame));
        }
        rows = rows.push(space().height((count - end) as f32 * height));
        let contents = scrollable(rows)
            .direction(scrollable::Direction::Vertical(
                scrollable::Scrollbar::new()
                    .width(scrollbar)
                    .scroller_width((scrollbar - 2.).max(0.))
                    .spacing(0),
            ))
            .style(move |theme, status| k.scroll_style(theme, status))
            .id("library")
            .on_scroll(|v| Message::Scroll(v.absolute_offset().y))
            .height(Fill)
            .width(Fill);
        let panel = container(contents)
            .width(Fill)
            .height(Fill)
            .padding(frame)
            .style(move |_| k.panel());
        let mut layers =
            stack![mouse_area(panel).on_right_press(Message::Menu(Menu::Context(None)))];
        if let Some(message) = self.library.empty_hint(&self.state)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                message,
                !self.state.query.is_empty(),
                count as f32 * height,
                size.height,
            )
        {
            let (title, msg) = if self.state.query.is_empty() {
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

    fn song_text<'a>(
        &self,
        row: &player_desktop::library::Row,
        source: &'a str,
        shown: String,
        size: f32,
        color: Color,
        bold: bool,
    ) -> Element<'a, Message> {
        let k = self.art.skin;
        let field = if row.id().is_none() {
            row.group_name().unwrap_or_default()
        } else {
            source
        };
        let ranges = player_core::match_ranges(field, &self.state.query);
        if ranges.is_empty() || shown.is_empty() {
            return text(shown)
                .font(font(bold))
                .size(size)
                .color(color)
                .wrapping(text::Wrapping::None)
                .into();
        }
        let visible = if source == shown {
            source.len()
        } else {
            shown.len() - '…'.len_utf8()
        };
        let mut spans = Vec::new();
        let mut start = 0;
        for range in ranges {
            if range.start >= visible {
                break;
            }
            spans.push(span::<(), _>(&source[start..range.start]).color(color));
            start = range.end.min(visible);
            spans.push(
                span(&source[range.start..start])
                    .color(k.fg)
                    .background(k.match_background),
            );
        }
        spans.push(span(&source[start..visible]).color(color));
        if visible != source.len() {
            spans.push(span("…").color(color));
        }
        rich_text(spans)
            .font(font(bold))
            .size(size)
            .wrapping(text::Wrapping::None)
            .into()
    }

    fn entry<'a>(
        &'a self,
        i: usize,
        width: f32,
        height: f32,
        scrollbar: f32,
    ) -> Element<'a, Message> {
        let k = self.art.skin;
        let r = &self.library.rows[i];
        let size = if width >= 460. { 15. } else { 13. };
        let playing = r.is_current(&self.state);
        let colors = k.song(playing, self.library.selected(i));
        let inset = if k.classic || r.id().is_none() {
            0.
        } else {
            4.
        };
        let line = if r.id().is_none() {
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
            let header = row![
                arrow,
                self.song_text(
                    r,
                    r.title(),
                    elide(r.title(), size, true, width - scrollbar - 98., false),
                    size,
                    colors.detail,
                    true
                )
            ]
            .padding(padding::bottom(if k.classic { 0 } else { 2 }))
            .align_y(Center)
            .height(height);
            container(header).width(Fill)
        } else {
            let grouping = if r.list.is_none() {
                self.state.grouping
            } else {
                Grouping::None
            };
            let left = if r.list.is_some() || grouping != Grouping::None {
                34.
            } else {
                10.
            };
            let time_width = (measure(&r.duration, 15., true).min_width() + 24.).max(64.);
            let available = (width - scrollbar - left - time_width - 12.).max(0.);
            let cell = |value: &'a str, color, bold, width: f32, detail| {
                container(self.song_text(
                    r,
                    value,
                    elide(value, size, bold, width, detail),
                    size,
                    color,
                    bold,
                ))
            };
            let title: Element<_> = if width >= 800. {
                let half = (available / 2.).floor();
                let part = if grouping == Grouping::None {
                    (available - half) / 2.
                } else {
                    available - half
                };
                let mut cells = row![
                    cell(r.title(), colors.title, playing, half - 16., false).width(half - 16.)
                ]
                .spacing(16);
                if grouping != Grouping::Artist {
                    let w = if grouping == Grouping::None {
                        part - 16.
                    } else {
                        part
                    };
                    cells = cells.push(cell(r.artist(), colors.detail, false, w, true).width(w));
                }
                if grouping != Grouping::Album {
                    cells =
                        cells.push(cell(r.album(), colors.detail, false, part, true).width(part));
                }
                cells.into()
            } else {
                let title = elide(r.title(), size, playing, available, false);
                let detail_width = available - measure(&title, size, playing).min_width() - 10.;
                let mut cells =
                    row![self.song_text(r, r.title(), title, size, colors.title, playing)];
                if grouping != Grouping::Artist && detail_width > 0. {
                    cells = cells
                        .push(cell(r.artist(), colors.detail, false, detail_width, true))
                        .spacing(10);
                }
                cells.into()
            };
            let duration = text(&r.duration)
                .size(size)
                .font(k.caption_font(playing))
                .wrapping(text::Wrapping::None)
                .color(colors.duration);
            let cells = row![
                container(title).width(available).clip(true),
                space().width(Fill),
                duration
            ]
            .align_y(Center);
            container(cells)
                .padding(
                    padding::left(left - inset)
                        .right(12. - inset)
                        .bottom(if k.classic { 0 } else { 2 }),
                )
                .center_y(if k.classic { height } else { height - 3. })
        };
        let line = line.style(move |_| {
            if let Some(bg) = colors.background {
                container::background(bg).border(border::rounded(if k.classic { 0 } else { 8 }))
            } else if k.theme == Theme::Mac && r.striped {
                container::background(color!(0xf1f5fa))
            } else {
                container::Style::default()
            }
        });
        let area = mouse_area(
            container(line)
                .padding(padding::horizontal(inset))
                .width(Fill)
                .center_y(height),
        )
        .on_press(Message::Select(i))
        .on_double_click(Message::Activate(i))
        .on_release(Message::Drop(i))
        .on_right_press(Message::Menu(Menu::Context(Some(i))));
        if let Some(hint) = r.tooltip() {
            tooltip(area, text(hint).size(13), tooltip::Position::FollowCursor)
                .style(container::bordered_box)
                .padding(5)
                .delay(std::time::Duration::from_millis(600))
                .into()
        } else {
            area.into()
        }
    }
}
