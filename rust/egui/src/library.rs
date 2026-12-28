use super::{
    App, BESIDE_MIN_WIDTH, SearchState,
    skin::{Skin, area, label, rgb},
};
use eframe::egui::{
    self, Align2, Button, Color32, Popup, ScrollArea, Sense, StrokeKind, TextEdit, Ui, UiBuilder,
    pos2,
    text::{CCursor, CCursorRange},
    vec2,
};
use player_core::{Command, Grouping, PlaylistId, Snapshot, Theme};
use player_desktop::{
    library::{Choice, Entries, Menu, Row},
    transport,
};

pub enum Dialog {
    Name(Option<PlaylistId>, String, bool),
    Confirm(String, Command),
}

impl App {
    pub fn toolbar(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin, w: f32, y: f32) -> f32 {
        let (library, playlist, height) = match k.theme {
            Theme::Xp => (69., 56., 30.),
            Theme::Mac => (69., 56., 27.),
            _ => (67., 54., 28.),
        };
        for (list, text, x, width) in [
            (false, "音乐库", k.margin, library),
            (true, "歌单", k.margin + library + 6., playlist),
        ] {
            let active = list == s.playlist.is_some();
            let rect = area(x, (y - height / 2.).floor(), width, height);
            let r = ui.interact(rect, ui.id().with(text), Sense::click());
            if k.classic || active || r.hovered() {
                let bg = if active {
                    k.tab
                } else if k.classic {
                    rgb(0xf6f6f6)
                } else {
                    k.fg.gamma_multiply(0.08)
                };
                ui.painter()
                    .rect_filled(rect, if k.classic { 3 } else { 14 }, bg);
                if k.classic {
                    let (top, bottom, edge) = match (k.theme, active) {
                        (Theme::Xp, true) => (0xfcfcfe, 0xfcfcfe, 0x919b9c),
                        (Theme::Xp, false) => (0xffffff, 0xecebe5, 0x919b9c),
                        (_, true) => (0x5e6670, 0x727c88, 0x4a5058),
                        (_, false) => (0xfdfdfd, 0xd3d3d3, 0x8e8e8e),
                    };
                    crate::skin::gradient(ui, rect.shrink(1.), rgb(top), rgb(bottom));
                    ui.painter()
                        .rect_stroke(rect, 3, (1., rgb(edge)), StrokeKind::Inside);
                }
                if k.theme == Theme::Xp && active {
                    ui.painter()
                        .hline(rect.x_range(), rect.top() + 1., (3., rgb(0xe68b2c)));
                }
            }
            let color = if k.theme == Theme::Xp || k.classic && !active {
                k.fg
            } else if active {
                k.active
            } else {
                k.muted
            };
            label(
                ui,
                rect.center(),
                Align2::CENTER_CENTER,
                text,
                k.font(13., !k.classic),
                color,
            );
            k.focus(ui, &r, text);
            if r.clicked() && !active {
                self.library.clear();
                if !list {
                    self.player.send(Command::Open(None));
                } else if let Some(first) = s.playlists.first() {
                    self.player.send(Command::Open(Some(first.id)));
                } else {
                    self.dialog = Some(Dialog::Name(None, "新建歌单".into(), true));
                }
            }
            if active {
                self.context_menu(&r, s, None);
            }
        }
        let right = w - k.margin - 16.;
        if k.button(ui, "search", "搜索（Ctrl+F）", pos2(right - 114., y), 20)
            .clicked()
        {
            if self.search != SearchState::Closed {
                self.close_search(ui.ctx());
            } else {
                self.open_search(ui.ctx());
            }
        }
        let add = k.button(ui, "add", "添加音乐", pos2(right - 76., y), 20);
        Popup::menu(&add).show(|ui| self.add_menu(ui, s));
        let available = !s.lyrics.is_empty();
        let lyrics = transport::lyrics_button(available, self.lyrics);
        if k.button_with_id(
            ui,
            "lyrics",
            lyrics.icon,
            lyrics.label,
            pos2(right - 38., y),
            20,
        )
        .on_hover_text(transport::lyrics_tooltip(available, self.lyrics))
        .clicked()
        {
            self.toggle_lyrics(ui.ctx());
        }
        let theme = k.button(ui, "theme", "切换主题", pos2(right, y), 20);
        Popup::menu(&theme).show(|ui| {
            for theme in [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac] {
                if ui
                    .selectable_label(theme == s.theme, theme.label())
                    .clicked()
                {
                    self.player.send(Command::SetTheme(theme));
                    ui.close();
                }
            }
        });
        let body = y + 24.;
        if self.search == SearchState::Closed {
            return body;
        }
        let rect = area(k.margin, body, w - 2. * k.margin, 31.);
        ui.painter().rect(
            rect,
            8,
            if s.theme == Theme::Dark {
                rgb(0x212327)
            } else {
                rgb(0xeff1f3)
            },
            (1., k.accent),
            StrokeKind::Inside,
        );
        let mut input = area(rect.left() + 9., rect.top() + 2., rect.width() - 40., 27.);
        if !s.query.is_empty() && self.query.trim() == s.query {
            let count = label(
                ui,
                pos2(input.right(), rect.center().y),
                Align2::RIGHT_CENTER,
                &format!("{} 首", s.result_count()),
                k.font(13., false),
                k.muted,
            );
            input.set_right(count.left() - 8.);
        }
        let response = ui.put(
            input,
            TextEdit::singleline(&mut self.query)
                .frame(egui::Frame::NONE)
                .id("search".into())
                .return_key(None)
                .hint_text("搜索歌曲（Esc 关闭）"),
        );
        if response.changed() {
            self.player.send(Command::Search(self.query.clone()));
        }
        if !response.has_focus() || response.changed() {
            self.search = SearchState::Open;
        }
        if response.has_focus()
            && ui.input_mut(|i| i.consume_key(egui::Modifiers::NONE, egui::Key::Enter))
        {
            self.search = SearchState::Submitted;
        }
        if self.search == SearchState::Submitted && self.query.trim() == s.query {
            self.search = SearchState::Open;
            if let Some(i) = self.library.select_first(s) {
                self.reveal = Some(i);
                if self.library.source() != s.playlist {
                    self.player.send(Command::Open(self.library.source()));
                }
                response.surrender_focus();
            }
        }
        if !self.query.is_empty()
            && k.button(ui, "clear", "清空", pos2(right, rect.center().y), 16)
                .clicked()
        {
            self.query.clear();
            self.player.send(Command::Search(String::new()));
            ui.memory_mut(|m| m.request_focus("search".into()));
        }
        body + 39.
    }

    pub(super) fn open_search(&mut self, ctx: &egui::Context) {
        if self.lyrics && ctx.content_rect().width() < BESIDE_MIN_WIDTH {
            self.toggle_lyrics(ctx);
        }
        self.search = SearchState::Open;
        let id = "search".into();
        ctx.memory_mut(|m| m.request_focus(id));
        if let Some(mut state) = TextEdit::load_state(ctx, id) {
            let end = CCursor::new(self.query.chars().count());
            state
                .cursor
                .set_char_range(Some(CCursorRange::two(CCursor::new(0), end)));
            state.store(ctx, id);
        }
    }

    pub(super) fn dismiss_search(&mut self, ctx: &egui::Context) {
        self.search = SearchState::Closed;
        self.query.clear();
        ctx.memory_mut(|m| m.surrender_focus("search".into()));
    }

    pub fn close_search(&mut self, ctx: &egui::Context) {
        self.dismiss_search(ctx);
        self.player.send(Command::Search(String::new()));
    }

    fn pick(&self, folder: bool, list: Option<PlaylistId>) {
        let picker = rfd::FileDialog::new();
        let files = if folder {
            picker.pick_folder().map(|p| vec![p])
        } else {
            picker
                .add_filter("音频文件", player_core::AUDIO_EXTENSIONS)
                .pick_files()
        };
        if let Some(files) = files {
            self.player.send(Command::ImportTo(list, files));
        }
    }

    fn add_menu(&mut self, ui: &mut Ui, s: &Snapshot) {
        if let Some(choice) = actions(ui, &self.library.menu(s, Menu::Import)) {
            self.choose(choice, s);
        }
    }

    fn context_menu(&mut self, hit: &egui::Response, s: &Snapshot, index: Option<usize>) {
        if hit.secondary_clicked() {
            self.context = self.library.menu(s, Menu::Context(index));
        }
        let k = Skin::new(s.theme);
        let frame = egui::Frame::new()
            .inner_margin(5)
            .fill(match s.theme {
                Theme::Dark => rgb(0x212327),
                Theme::Mac => rgb(0xfafafa),
                _ => Color32::WHITE,
            })
            .stroke((1., k.border));
        Popup::context_menu(hit).frame(frame).show(|ui| {
            ui.spacing_mut().interact_size.y = 26.;
            ui.spacing_mut().button_padding.x = 10.;
            if let Some(choice) = actions(ui, &self.context) {
                self.choose(choice, s);
            }
        });
    }

    pub(super) fn choose(&mut self, choice: Choice, s: &Snapshot) {
        match choice {
            Choice::Files(target) => self.pick(false, target),
            Choice::Folder(target) => self.pick(true, target),
            Choice::Send(cmd) => {
                if matches!(cmd, Command::MoveTo { .. } | Command::Group(_)) {
                    self.library.clear();
                }
                self.player.send(cmd);
            }
            Choice::Edit(id) => {
                let name = player_desktop::library::playlist_name(s, id);
                self.dialog = Some(Dialog::Name(id, name.into(), true));
            }
            Choice::Confirm(prompt, cmd) => self.dialog = Some(Dialog::Confirm(prompt, cmd)),
            Choice::Disabled | Choice::Separator | Choice::Submenu(_) => {}
        }
    }

    pub fn library(
        &mut self,
        ui: &mut Ui,
        s: &Snapshot,
        k: Skin,
        drop_point: Option<egui::Pos2>,
    ) -> Option<usize> {
        let mut target = None;
        let width = ui.max_rect().width();
        let bounds = k.panel(ui);
        let count = self.library.rows.len();
        let height = if width >= 460. { 40. } else { 34. };
        self.page_rows = bounds.height() / height;

        let mut toggle = None;
        let mut rows = ui.new_child(UiBuilder::new().max_rect(bounds));
        rows.spacing_mut().item_spacing.y = 0.;
        k.scroll_style(&mut rows);
        let mut body = ScrollArea::vertical()
            .scroll_bar_rect(k.scroll_track(bounds))
            .auto_shrink([false, true])
            .id_salt(("library", s.playlist.is_some(), &s.query))
            .show_rows(&mut rows, height, count, |ui, range| {
                if let Some(i) = self.reveal.take() {
                    let top = ui.max_rect().top() + (i as f32 - range.start as f32) * height;
                    let rect =
                        egui::Rect::from_min_size(pos2(bounds.left(), top), vec2(1., height));
                    ui.scroll_to_rect(rect, None);
                }
                for i in range {
                    let row = &self.library.rows[i];
                    let (r, hit) = ui.allocate_exact_size(
                        vec2(ui.available_width(), height),
                        Sense::click_and_drag(),
                    );
                    if drop_point.is_some_and(|p| r.contains(p) && ui.clip_rect().contains(p)) {
                        target = Some(i);
                    }
                    let selected = self.library.selected(i);
                    paint_row(ui, &hit, k, row, s, selected, width);
                    if hit.has_focus() {
                        ui.painter()
                            .rect_stroke(r, 4, (2., k.lyric_text), StrokeKind::Inside);
                    }
                    let list = row.list;
                    let header = row.id().is_none();
                    let hit = if header {
                        hit
                    } else {
                        hit.on_hover_ui_at_pointer(|ui| {
                            if let Some(text) = row.tooltip() {
                                ui.label(text);
                            }
                        })
                    };
                    let play = row.play();
                    if hit.clicked()
                        || ((hit.secondary_clicked() || hit.drag_started()) && !selected)
                    {
                        let mods = ui.input(|i| i.modifiers);
                        self.library.select(
                            i,
                            hit.clicked() && mods.command,
                            hit.clicked() && mods.shift,
                        );
                        if list != s.playlist {
                            self.player.send(Command::Open(list));
                        }
                    }
                    let now = ui.input(|i| i.time);
                    let double = hit.clicked()
                        && self
                            .last_click
                            .is_some_and(|(id, time)| id == hit.id && now - time < 0.4);
                    if hit.clicked() {
                        self.last_click = (!double).then_some((hit.id, now));
                    }
                    if double || (hit.has_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter)))
                    {
                        if let Some(cmd) = play {
                            self.player.send(cmd);
                        } else {
                            toggle = Some(i);
                        }
                    } else if header
                        && hit.clicked()
                        && hit
                            .interact_pointer_pos()
                            .is_some_and(|p| p.x <= r.left() + 24.)
                    {
                        toggle = Some(i);
                    }
                    self.context_menu(&hit, s, Some(i));
                    if list.is_some() {
                        if hit.drag_started() && !header {
                            hit.dnd_set_drag_payload(i);
                        }
                        let after =
                            ui.input(|i| i.pointer.hover_pos().is_some_and(|p| p.y > r.center().y));
                        if hit.dnd_hover_payload::<usize>().is_some() {
                            ui.painter().hline(
                                r.x_range(),
                                if after { r.bottom() } else { r.top() },
                                (2., k.accent),
                            );
                        }
                        if let Some(from) = hit.dnd_release_payload::<usize>()
                            && let Some(cmd) = self.library.reorder(*from, i, after)
                        {
                            self.player.send(cmd);
                        }
                    }
                }
            });
        k.classic_scrollbar(ui, bounds, &mut body, height);
        if let Some(i) = toggle {
            self.library.toggle(i, s);
        }
        let end = bounds.top() + body.content_size.y;
        let blank = area(
            bounds.left(),
            end,
            bounds.width(),
            (bounds.bottom() - end).max(0.),
        );
        let blank = ui.interact(blank, ui.id().with("blank"), Sense::CLICK);
        self.context_menu(&blank, s, None);
        if let Some(text) = self.library.empty_hint(s)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                text,
                !s.query.is_empty(),
                count as f32 * height,
                bounds.height(),
            )
        {
            let button = if s.query.is_empty() {
                "添加音乐"
            } else {
                "清空搜索"
            };
            let y = bounds.center().y + hint.top / 2. - if hint.button { 24. } else { 0. };
            label(
                ui,
                pos2(bounds.center().x, y),
                Align2::CENTER_CENTER,
                hint.text,
                k.font(13., false),
                k.muted,
            );
            if !hint.button {
                return target;
            }
            let hit = ui.put(
                area(bounds.center().x - 37., y + 21., 74., 36.),
                Button::new(button),
            );
            if s.query.is_empty() {
                Popup::menu(&hit).show(|ui| self.add_menu(ui, s));
            } else if hit.clicked() {
                self.close_search(ui.ctx());
            }
        }
        target
    }
    pub fn show_dialog(&mut self, ctx: &egui::Context) {
        let Some(dialog) = &mut self.dialog else {
            return;
        };
        let response = egui::Modal::new("confirm".into()).show(ctx, |ui| {
            let merge = matches!(dialog, Dialog::Confirm(_, Command::Merge { .. }));
            let width = if merge {
                480_f32.min(ctx.content_rect().width() - 32.)
            } else {
                300.
            };
            ui.set_width(width);
            let mut enter = false;
            let command = match dialog {
                Dialog::Name(id, text, opening) => {
                    ui.heading(if id.is_some() {
                        "重命名歌单"
                    } else {
                        "新建歌单"
                    });
                    let mut edit = TextEdit::singleline(text).show(ui);
                    if std::mem::take(opening) {
                        edit.response.request_focus();
                        let end = CCursor::new(text.chars().count());
                        edit.state
                            .cursor
                            .set_char_range(Some(CCursorRange::two(CCursor::new(0), end)));
                        edit.state.store(ctx, edit.response.id);
                    }
                    enter = ui.input(|i| i.key_pressed(egui::Key::Enter));
                    (!text.trim().is_empty()).then(|| match *id {
                        Some(id) => Command::Rename(id, text.clone()),
                        None => Command::Create(text.clone()),
                    })
                }
                Dialog::Confirm(prompt, cmd) => {
                    ScrollArea::vertical()
                        .max_height(ctx.content_rect().height() - 100.)
                        .show(ui, |ui| {
                            ui.label(prompt.as_str());
                        });
                    Some(cmd.clone())
                }
            };
            ui.horizontal(|ui| {
                let button = |text| {
                    let button = Button::new(text);
                    if merge {
                        button.min_size(vec2(88., 30.))
                    } else {
                        button
                    }
                };
                if ui.add(button("取消")).clicked() {
                    ui.close();
                }
                let label = command
                    .as_ref()
                    .and_then(player_desktop::library::confirmation_action)
                    .unwrap_or("确定");
                if (ui.add_enabled(command.is_some(), button(label)).clicked() || enter)
                    && let Some(command) = command
                {
                    self.library.clear();
                    self.player.send(command);
                    ui.close();
                }
            });
        });
        if response.should_close() {
            self.dialog = None;
        }
    }
}

fn actions(ui: &mut Ui, entries: &Entries) -> Option<Choice> {
    let mut selected = None;
    for (name, choice) in entries {
        match choice {
            Choice::Separator => {
                ui.separator();
            }
            Choice::Submenu(targets) => {
                ui.add_enabled_ui(choice.enabled(), |ui| {
                    ui.menu_button(name, |ui| selected = actions(ui, targets));
                });
            }
            _ => {
                if ui
                    .add_enabled(choice.enabled(), Button::new(name))
                    .clicked()
                {
                    selected = Some(choice.clone());
                    ui.close();
                }
            }
        }
    }
    selected
}

fn paint_row(
    ui: &mut Ui,
    hit: &egui::Response,
    k: Skin,
    row: &Row,
    s: &Snapshot,
    selected: bool,
    width: f32,
) {
    let playing = row.is_current(s);
    let colors = k.song(playing, selected);
    let r = hit.rect;
    let size = if width >= 460. { 15. } else { 13. };
    let rect = if k.classic {
        r
    } else {
        r.shrink2(vec2(4., 1.5))
    };
    if colors.background.is_some() || hit.hovered() || k.theme == Theme::Mac && row.striped {
        let bg = colors.background.unwrap_or_else(|| {
            if k.classic {
                rgb(0xf1f5fa)
            } else {
                k.fg.gamma_multiply(0.06)
            }
        });
        ui.painter()
            .rect_filled(rect, if k.classic { 0 } else { 8 }, bg);
    }
    let y = r.center().y - if k.classic { 1. } else { 2. };
    let grouping = if row.list.is_none() {
        s.grouping
    } else {
        Grouping::None
    };
    let title_left = r.left()
        + if row.id().is_none() {
            22.
        } else if row.list.is_some() || grouping != Grouping::None {
            34.
        } else {
            10.
        };
    let column = |left: f32, end: f32, text: &str, color: Color32, bold: bool| {
        let width = (end - left).max(0.);
        let mut job = egui::text::LayoutJob::default();
        let normal = egui::TextFormat::simple(k.font(size, bold), color);
        let mut start = 0;
        let source = if row.id().is_none() {
            row.group_name().unwrap_or_default()
        } else {
            text
        };
        for range in player_core::match_ranges(source, &s.query) {
            job.append(&text[start..range.start], 0., normal.clone());
            job.append(
                &text[range.clone()],
                0.,
                egui::TextFormat {
                    color: k.fg,
                    background: k.match_background,
                    ..normal.clone()
                },
            );
            start = range.end;
        }
        job.append(&text[start..], 0., normal);
        job.wrap = egui::text::TextWrapping::truncate_at_width(width);
        job.break_on_newline = false;
        let galley = ui.painter().layout_job(job);
        let rect = Align2::LEFT_CENTER.anchor_size(pos2(left, y), galley.size());
        let only_ellipsis = galley.elided
            && galley
                .rows
                .first()
                .is_none_or(|line| line.glyphs.len() <= 1);
        if rect.width() <= width && (left == title_left || !only_ellipsis) {
            ui.painter().galley(rect.min, galley, color);
        }
        rect
    };
    if row.id().is_none() {
        if row.expandable {
            k.icon(
                ui,
                if row.expanded {
                    "chevron-down"
                } else {
                    "chevron-right"
                },
                pos2(r.left() + 11., y),
                18,
            );
        }
        column(
            title_left,
            r.right() - 12.,
            row.title(),
            colors.detail,
            true,
        );
    } else {
        let color = colors.title;
        let duration = label(
            ui,
            pos2(r.right() - 12., r.center().y),
            Align2::RIGHT_CENTER,
            &row.duration,
            k.font(size, playing),
            colors.duration,
        );
        let x = title_left;
        let right = r.right() - 12. - (duration.width() + 24.).max(64.);
        let wide = width >= 800.;
        let details = (x + right) / 2.;
        let muted = colors.detail;
        let name = column(
            x,
            if wide { details - 16. } else { right },
            row.title(),
            color,
            playing,
        );
        if wide {
            let split = (details + right) / 2.;
            if grouping != Grouping::Artist {
                column(
                    details,
                    if grouping == Grouping::None {
                        split - 16.
                    } else {
                        right
                    },
                    row.artist(),
                    muted,
                    false,
                );
            }
            if grouping != Grouping::Album {
                column(
                    if grouping == Grouping::None {
                        split
                    } else {
                        details
                    },
                    right,
                    row.album(),
                    muted,
                    false,
                );
            }
        } else if grouping != Grouping::Artist && name.right() + 10. < right {
            column(name.right() + 10., right, row.artist(), muted, false);
        }
    }
}
