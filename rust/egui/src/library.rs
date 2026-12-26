use super::{
    App,
    skin::{Skin, area, label, rgb},
};
use eframe::egui::{
    self, Align2, Button, Color32, Popup, ScrollArea, Sense, StrokeKind, TextEdit, Ui, UiBuilder,
    pos2, vec2,
};
use player_core::{Command, Grouping, PlaylistId, Snapshot, Theme, TrackId};
use player_desktop::library::Row;

pub enum Dialog {
    Name(Option<PlaylistId>, String),
    Delete(PlaylistId, String),
    Cleanup,
    Remove(Vec<TrackId>),
}

impl App {
    pub fn toolbar(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin, w: f32, y: f32) -> f32 {
        for (list, text, x, width) in [
            (false, "音乐库", k.margin, 68.),
            (true, "歌单", k.margin + 73., 54.),
        ] {
            let active = list == s.playlist.is_some();
            let rect = area(x, y - 14., width, 28.);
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
                    ui.painter()
                        .rect_stroke(rect, 3, (1., rgb(0x969696)), StrokeKind::Inside);
                }
                if k.theme == Theme::Xp && active {
                    ui.painter()
                        .hline(rect.x_range(), rect.top() + 1., (3., rgb(0xff8a00)));
                }
            }
            let color = if k.theme == Theme::Xp {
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
                13.,
                color,
                !k.classic,
            );
            k.focus(ui, &r, text);
            if r.clicked() && !active {
                self.library.clear();
                if !list {
                    self.player.send(Command::Open(None));
                } else if let Some(first) = s.playlists.first() {
                    self.player.send(Command::Open(Some(first.id)));
                } else {
                    self.dialog = Some(Dialog::Name(None, String::new()));
                }
            }
            if active {
                r.context_menu(|ui| self.manage(ui, s, None));
            }
        }
        let right = w - k.margin - 16.;
        if k.button(ui, "search", "搜索歌曲 (Ctrl+F)", pos2(right - 114., y), 20)
            .clicked()
        {
            if self.search {
                self.close_search(ui.ctx());
            } else {
                self.search = true;
                ui.memory_mut(|m| m.request_focus("search".into()));
            }
        }
        let add = k.button(ui, "add", "添加音乐", pos2(right - 76., y), 20);
        Popup::menu(&add).show(|ui| self.add_menu(ui, s));
        let lyrics = if self.lyrics {
            "lyrics-active"
        } else if s.lyrics.is_empty() {
            "lyrics-unavailable"
        } else {
            "lyrics"
        };
        if k.button_with_id(ui, "lyrics", lyrics, "歌词", pos2(right - 38., y), 20)
            .clicked()
            && (self.lyrics || !s.lyrics.is_empty())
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
        let body = y + if player_desktop::layout::compact(w, k.theme) {
            20.
        } else {
            24.
        };
        if !self.search {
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
        let input = area(rect.left() + 9., rect.top() + 2., rect.width() - 40., 27.);
        if ui
            .put(
                input,
                TextEdit::singleline(&mut self.query)
                    .frame(egui::Frame::NONE)
                    .id("search".into())
                    .hint_text("搜索歌曲（Esc 关闭）"),
            )
            .changed()
        {
            self.library.clear();
            self.player.send(Command::Search(self.query.clone()));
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

    pub fn close_search(&mut self, ctx: &egui::Context) {
        self.search = false;
        self.query.clear();
        self.library.clear();
        ctx.memory_mut(|m| m.surrender_focus("search".into()));
        self.player.send(Command::Search(String::new()));
    }

    fn pick(&self, folder: bool, list: Option<PlaylistId>) {
        let picker = rfd::FileDialog::new();
        let files = if folder {
            picker.pick_folder().map(|p| vec![p])
        } else {
            picker.pick_files()
        };
        if let Some(files) = files {
            self.player.send(Command::Open(list));
            self.player.send(Command::Import(files));
        }
    }

    fn add_menu(&mut self, ui: &mut Ui, s: &Snapshot) {
        for (name, folder) in [("添加文件…", false), ("添加文件夹…", true)] {
            if s.playlist.is_some() && s.playlists.len() > 1 {
                ui.menu_button(name, |ui| {
                    for p in s.playlists.iter() {
                        if ui
                            .selectable_label(s.playlist == Some(p.id), &p.name)
                            .clicked()
                        {
                            ui.close();
                            self.pick(folder, Some(p.id));
                        }
                    }
                });
            } else if ui.button(name).clicked() {
                ui.close();
                self.pick(folder, s.playlist);
            }
        }
        if ui.button("新建歌单").clicked() {
            self.dialog = Some(Dialog::Name(None, String::new()));
            ui.close();
        }
    }

    fn manage(&mut self, ui: &mut Ui, s: &Snapshot, list: Option<PlaylistId>) {
        if let Some(p) = s.playlists.iter().find(|p| Some(p.id) == list) {
            for (name, folder) in [("添加文件…", false), ("添加文件夹…", true)] {
                if ui.button(name).clicked() {
                    ui.close();
                    self.pick(folder, list);
                }
            }
            if ui.button("排序歌单").clicked() {
                self.player.send(Command::Open(list));
                self.player.send(Command::Sort);
                ui.close();
            }
            if ui.button("重命名").clicked() {
                self.dialog = Some(Dialog::Name(list, p.name.clone()));
                ui.close();
            }
            if s.playlists.len() > 1 && ui.button("删除歌单").clicked() {
                self.dialog = Some(Dialog::Delete(p.id, p.name.clone()));
                ui.close();
            }
        }
        if s.playlist.is_none() {
            ui.menu_button("分组", |ui| {
                for (g, name) in [
                    (Grouping::None, "不分组"),
                    (Grouping::Artist, "按歌手分组"),
                    (Grouping::Album, "按专辑分组"),
                ] {
                    if ui.selectable_label(g == s.grouping, name).clicked() {
                        self.player.send(Command::Group(g));
                        ui.close();
                    }
                }
            });
            if ui.button("重新读取全部歌曲信息").clicked() {
                self.player.send(Command::RescanLibrary);
                ui.close();
            }
        }
        if ui.button("新建歌单").clicked() {
            self.dialog = Some(Dialog::Name(None, String::new()));
            ui.close();
        }
        if ui.button("清理失效文件").clicked() {
            self.dialog = Some(Dialog::Cleanup);
            ui.close();
        }
    }
    fn actions(&mut self, ui: &mut Ui, s: &Snapshot) {
        let ids = self.library.selection();
        if let Some(id) = ids.first()
            && ui.button("播放").clicked()
        {
            self.player.send(Command::Play(*id));
            ui.close();
        }
        if s.playlists.iter().any(|p| Some(p.id) != s.playlist) {
            ui.menu_button("添加到歌单", |ui| {
                for p in s.playlists.iter().filter(|p| Some(p.id) != s.playlist) {
                    if ui.button(&p.name).clicked() {
                        self.player.send(Command::AddTo(p.id, ids.clone()));
                        ui.close();
                    }
                }
            });
        }
        if s.playlist.is_some() {
            ui.menu_button("移动到", |ui| {
                for p in s.playlists.iter() {
                    let label = if Some(p.id) == s.playlist {
                        "当前歌单末尾"
                    } else {
                        &p.name
                    };
                    if ui.button(label).clicked() {
                        self.player.send(Command::MoveTo(p.id, ids.clone(), None));
                        self.library.clear();
                        ui.close();
                    }
                }
            });
        }
        if ui.button("重新读取歌曲信息").clicked() {
            self.player.send(Command::Rescan(ids.clone()));
            ui.close();
        }
        if ui
            .button(if s.playlist.is_some() {
                "从歌单移除"
            } else {
                "从音乐库删除"
            })
            .clicked()
        {
            self.dialog = Some(Dialog::Remove(ids));
            ui.close();
        }
        if s.playlist.is_none() {
            ui.separator();
            self.manage(ui, s, None);
        }
    }

    pub fn library(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin) {
        let bounds = ui.max_rect();
        if k.classic {
            ui.painter().rect(
                bounds,
                0,
                Color32::WHITE,
                (1., rgb(0x93a6c1)),
                StrokeKind::Inside,
            );
        }
        let count = self.library.rows.len();
        let height = if bounds.width() >= 460. { 40. } else { 34. };

        let mut toggle = None;
        let mut rows = ui.new_child(UiBuilder::new().max_rect(bounds));
        rows.spacing_mut().item_spacing.y = 0.;
        let body = ScrollArea::vertical()
            .auto_shrink([false, true])
            .id_salt(("library", s.playlist.is_some(), &s.query))
            .show_rows(&mut rows, height, count, |ui, range| {
                for i in range {
                    let row = &self.library.rows[i];
                    let (r, hit) = ui.allocate_exact_size(
                        vec2(ui.available_width(), height),
                        Sense::click_and_drag(),
                    );
                    let selected = self.library.selected(i);
                    paint_row(ui, &hit, k, row, s, selected, i);
                    if hit.has_focus() {
                        ui.painter()
                            .rect_stroke(r, 4, (2., k.lyric_text), StrokeKind::Inside);
                    }
                    let list = row.list;
                    let header = row.track.is_none();
                    let play = row.play();
                    if hit.clicked()
                        || ((hit.secondary_clicked() || hit.drag_started()) && !selected)
                    {
                        let mods = ui.input(|i| i.modifiers);
                        self.library.select(i, mods.command, mods.shift);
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
                    hit.context_menu(|ui| {
                        if header {
                            self.manage(ui, s, list)
                        } else {
                            self.actions(ui, s)
                        }
                    });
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
                            self.player.send(Command::Open(self.library.source()));
                            self.player.send(cmd);
                        }
                    }
                }
            });
        if let Some(i) = toggle {
            self.library.toggle(i, s);
        }
        let blank = area(
            bounds.left(),
            body.inner_rect.bottom(),
            bounds.width(),
            (bounds.bottom() - body.inner_rect.bottom()).max(0.),
        );
        ui.interact(blank, ui.id().with("blank"), Sense::CLICK)
            .context_menu(|ui| self.manage(ui, s, None));
        if let Some(text) = self.library.empty_hint(s)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                text,
                !s.query.is_empty(),
                count as f32 * height,
                bounds.height(),
            )
        {
            let button = if self.query.is_empty() {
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
                13.,
                k.muted,
                false,
            );
            if !hint.button {
                return;
            }
            let hit = ui.put(
                area(bounds.center().x - 37., y + 21., 74., 36.),
                Button::new(button),
            );
            if self.query.is_empty() {
                Popup::menu(&hit).show(|ui| self.add_menu(ui, s));
            } else if hit.clicked() {
                self.close_search(ui.ctx());
            }
        }
    }
    pub fn show_dialog(&mut self, ctx: &egui::Context) {
        let Some(dialog) = &mut self.dialog else {
            return;
        };
        let response = egui::Modal::new("confirm".into()).show(ctx, |ui| {
            ui.set_width(300.);
            let mut enter = false;
            let command = match dialog {
                Dialog::Name(id, text) => {
                    ui.heading(if id.is_some() {
                        "重命名歌单"
                    } else {
                        "新建歌单"
                    });
                    let edit = ui.text_edit_singleline(text);
                    edit.request_focus();
                    enter = ui.input(|i| i.key_pressed(egui::Key::Enter));
                    (!text.trim().is_empty()).then(|| match *id {
                        Some(id) => Command::Rename(id, text.clone()),
                        None => Command::Create(text.clone()),
                    })
                }
                Dialog::Cleanup => {
                    ui.label("确认清理失效文件？");
                    Some(Command::Cleanup)
                }
                Dialog::Delete(id, name) => {
                    ui.label(format!("删除歌单「{name}」？音乐文件将保留。"));
                    Some(Command::Delete(*id))
                }
                Dialog::Remove(ids) => {
                    ui.label(format!("移除所选的 {} 首歌曲？音乐文件将保留。", ids.len()));
                    Some(Command::Remove(ids.clone()))
                }
            };
            ui.horizontal(|ui| {
                if ui.button("取消").clicked() {
                    ui.close();
                }
                if (ui
                    .add_enabled(command.is_some(), Button::new("确定"))
                    .clicked()
                    || enter)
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

fn paint_row(
    ui: &mut Ui,
    hit: &egui::Response,
    k: Skin,
    row: &Row,
    s: &Snapshot,
    selected: bool,
    i: usize,
) {
    let playing = row.track.is_some()
        && row.track == s.current.as_ref().map(|t| t.id)
        && (row.list.is_none() || row.list == s.playing_list);
    let selected = selected || playing;
    let r = hit.rect;
    let size = if r.width() >= 460. { 15. } else { 13. };
    let rect = if k.classic {
        r.shrink2(vec2(1., 0.))
    } else {
        r.shrink2(vec2(4., 1.5))
    };
    if selected
        || hit.hovered()
        || k.theme == Theme::Mac && i.is_multiple_of(2) && row.track.is_some()
    {
        let bg = if selected {
            k.selected
        } else if k.classic {
            rgb(0xf1f5fa)
        } else {
            k.fg.gamma_multiply(0.06)
        };
        ui.painter()
            .rect_filled(rect, if k.classic { 0 } else { 8 }, bg);
    }
    let y = r.center().y - 1.;
    if row.track.is_none() {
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
        label(
            ui,
            pos2(r.left() + 22., y),
            Align2::LEFT_CENTER,
            &row.title,
            size,
            k.muted,
            true,
        );
    } else {
        let color = if playing || selected { k.active } else { k.fg };
        let duration = label(
            ui,
            pos2(r.right() - 12., y),
            Align2::RIGHT_CENTER,
            &row.duration,
            size,
            if playing || selected { color } else { k.muted },
            playing,
        );
        let grouping = if row.list.is_none() {
            s.grouping
        } else {
            Grouping::None
        };
        let x = r.left()
            + if row.list.is_some() || grouping != Grouping::None {
                34.
            } else {
                10.
            };
        let right = duration.left() - 10.;
        let wide = r.width() >= 800.;
        let details = (x + right) / 2.;
        let muted = if selected && k.classic {
            color
        } else {
            k.muted
        };
        let mut column = |left: f32, end: f32, text: &str, color: Color32, bold: bool| {
            let rect = area(left, r.top(), (end - left).max(0.), r.height());
            let mut clip = ui.new_child(UiBuilder::new().max_rect(rect));
            clip.set_clip_rect(rect.intersect(ui.clip_rect()));
            label(
                &clip,
                pos2(left, y),
                Align2::LEFT_CENTER,
                text,
                size,
                color,
                bold,
            )
        };
        let name = column(
            x,
            if wide { details - 16. } else { right },
            &row.title,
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
                    &row.artist,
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
                    &row.album,
                    muted,
                    false,
                );
            }
        } else if grouping != Grouping::Artist && name.right() + 10. < right {
            column(name.right() + 10., right, &row.artist, muted, false);
        }
    }
}
