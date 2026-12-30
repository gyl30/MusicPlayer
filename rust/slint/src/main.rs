slint::slint! { export { PlayerWindow, Song, Fragment, Search, Colors, Action, MenuItem, LyricButton, LyricRow, LyricRange, ListStep, VolumeStep } from "player.slint"; }
mod frame;

use player_core::*;
use player_desktop::{
    Tray, TrayEvent,
    library::{Choice, Entries, Library, ListKey, Menu, Row},
};
use slint::{
    ComponentHandle, Image, Model, ModelExt, ModelRc, VecModel, winit_030::WinitWindowAccessor,
};
use std::{cell::RefCell, rc::Rc, sync::Arc};

#[derive(Clone, PartialEq)]
struct SongRow {
    row: Row,
    active: bool,
    selected: bool,
}

impl SongRow {
    fn into_song(self) -> Song {
        let row = self.row;
        Song {
            title: row.title().into(),
            group: row.group_name().unwrap_or_default().into(),
            hint: row.tooltip().unwrap_or_default().into(),
            artist: row.artist().into(),
            album: row.album().into(),
            duration: row.duration().into(),
            header: row.id().is_none(),
            striped: row.striped,
            expanded: row.expanded,
            expandable: row.expandable,
            active: self.active,
            selected: self.selected,
        }
    }
}

#[derive(Default)]
struct View {
    snapshot: Snapshot,
    initialized: bool,
    lyric_layout: Rc<RefCell<player_desktop::lyrics::Layout>>,
    library: Library,
    model: Rc<VecModel<SongRow>>,
    selected_rows: Vec<usize>,
    menu: Entries,
    parent: Entries,
    rename: Option<PlaylistId>,
    search_submitted: bool,
    ctrl: bool,
    shift: bool,
}

fn fragments(text: &str, source: &str, query: &str) -> ModelRc<Fragment> {
    let ranges = match_ranges(source, query);
    if ranges.is_empty() {
        return ModelRc::default();
    }
    let mut parts = Vec::new();
    let mut push = |text: &str, matched| {
        if !text.is_empty() {
            parts.push(Fragment {
                text: text.into(),
                matched,
            });
        }
    };
    let mut start = 0;
    for range in ranges {
        push(&text[start..range.start], false);
        start = range.end;
        push(&text[range], true);
    }
    push(&text[start..], false);
    ModelRc::new(VecModel::from(parts))
}

fn png(data: &[u8]) -> Image {
    Image::load_from_data(data, Some("png")).unwrap_or_default()
}

// 软件渲染器的矩形裁剪不保留圆角，在切换封面时生成带透明边缘的正方形。
fn cover(image: Image, theme: Theme) -> Image {
    if matches!(theme, Theme::Mac | Theme::Xp) {
        return image;
    }
    let Some(source) = image.to_rgba8() else {
        return image;
    };
    let side = source.width().min(source.height());
    if side == 0 {
        return image;
    }
    let left = (source.width() - side) / 2;
    let top = (source.height() - side) / 2;
    let mut pixels = slint::SharedPixelBuffer::new(side, side);
    let radius = side as f32 * 12. / 160.;
    for (i, pixel) in pixels.make_mut_slice().iter_mut().enumerate() {
        let (x, y) = (i as u32 % side, i as u32 / side);
        *pixel = source.as_slice()[((y + top) * source.width() + x + left) as usize];
        let dx = (radius - x.min(side - 1 - x) as f32 - 0.5).max(0.);
        let dy = (radius - y.min(side - 1 - y) as f32 - 0.5).max(0.);
        if dx > 0. && dy > 0. {
            let alpha = (radius + 0.5 - dx.hypot(dy)).clamp(0., 1.);
            pixel.a = (pixel.a as f32 * alpha).round() as u8;
        }
    }
    Image::from_rgba8(pixels)
}

impl View {
    fn reflow(&mut self, ui: &PlayerWindow) {
        if !ui.get_showing_lyrics() {
            return;
        }
        let width = ui.get_lyric_width();
        let height = ui.get_lyric_height();
        if !self
            .lyric_layout
            .borrow_mut()
            .update(&self.snapshot, width, height)
        {
            self.highlight(ui);
            return;
        }
        let layout = self.lyric_layout.borrow();
        let first_row_top_from_center = layout.leading(0.);
        let rows = layout
            .rows
            .iter()
            .enumerate()
            .map(|(i, row)| LyricRow {
                normal: row.text(false).into(),
                normal_height: row.line_height(false),
                top: first_row_top_from_center + row.top,
                size: row.height,
                target: layout.target(Some(i)),
            })
            .collect::<Vec<_>>();
        ui.set_lines(ModelRc::new(VecModel::from(rows)));
        ui.set_normal_font(layout.font(false));
        ui.set_active_font(layout.font(true));
        self.highlight(ui);
        ui.invoke_align_lyrics();
    }

    fn highlight(&self, ui: &PlayerWindow) {
        ui.set_line(self.snapshot.line.map_or(-1, |i| i as i32));
        if let Some(i) = self.snapshot.line
            && let Some(row) = self.lyric_layout.borrow().rows.get(i)
        {
            let end = row.sung_end(&self.snapshot.lyrics[i], self.snapshot.sung);
            let (sung, pending) = row.text(true).split_at(end);
            ui.set_sung(sung.into());
            ui.set_pending(pending.into());
        }
    }

    fn update(&mut self, ui: &PlayerWindow, player: &Player) {
        let next = player.snapshot();
        let first = !self.initialized;
        self.initialized = true;
        let last = &self.snapshot;
        let update = self.library.sync(Some(last), &next);
        let changed_track = last.current_id() != next.current_id();
        let active = last.playing_list != next.playing_list || changed_track;
        let new_lyrics = !Arc::ptr_eq(&last.lyrics, &next.lyrics);
        if last.analysis_hint != next.analysis_hint {
            ui.set_analysis_hint(next.analysis_hint.as_str().into());
        }
        if last.status != next.status {
            ui.set_status(next.status.as_str().into());
        }
        let lyrics_changed = last.theme != next.theme || new_lyrics;
        if lyrics_changed {
            ui.set_has_lyrics(!next.lyrics.is_empty());
        }
        if last.theme != next.theme || next.cover_changed(Some(last)) {
            let bytes = next
                .cover
                .as_deref()
                .map_or(&[][..], |data| data.as_slice());
            ui.set_cover(if bytes.is_empty() {
                Image::default()
            } else {
                cover(png(bytes), next.theme)
            });
            let [r, g, b] = player_desktop::tint::target(&next);
            let ms = if last.theme == next.theme {
                player_desktop::tint::FADE_TIME.as_millis() as i32
            } else {
                0
            };
            ui.set_fade_ms(ms);
            ui.set_cover_target(slint::Color::from_rgb_u8(r, g, b));
        }
        if last.locate_request != next.locate_request {
            self.search_submitted = false;
            ui.invoke_show_current();
        }
        if update.rebuilt {
            ui.global::<Search>().set_query(next.query.as_str().into());
            if !next.query.is_empty() {
                ui.set_result_count(next.result_count() as i32);
            }
        }
        ui.set_playlist(next.playlist.is_some());
        ui.set_show_artist(next.playlist.is_some() || next.grouping != Grouping::Artist);
        ui.set_show_album(next.playlist.is_some() || next.grouping != Grouping::Album);
        ui.set_grouped(next.grouping != Grouping::None);
        if first || last.current != next.current || last.album_label != next.album_label {
            let track = next.current.as_ref();
            ui.set_has_current(track.is_some());
            ui.set_song_title(track.map_or("欢迎使用", |t| t.title.as_str()).into());
            ui.set_artist(next.artist_label().into());
            ui.set_album(next.album_label.as_str().into());
        }
        ui.set_playing(next.playback == Playback::Playing);
        if first || last.mode != next.mode {
            let transport = player_desktop::transport::Transport::from(&next);
            ui.set_mode(transport.mode.icon.into());
            ui.set_mode_label(transport.mode.label.into());
        }
        if !first
            && (update.rebuilt
                || last.mode != next.mode
                || last.playback != next.playback
                || changed_track)
        {
            ui.window()
                .with_winit_window(|window| window.request_redraw());
        }
        if first || last.theme != next.theme {
            ui.set_theme(next.theme as i32);
            let palette = player_desktop::theme::Palette::new(next.theme, |v| {
                slint::Color::from_argb_encoded(v | 0xff000000)
            });
            ui.global::<Colors>()
                .set_match_background(palette.match_background);
            ui.set_row_selection(palette.row_selection);
            ui.set_playing_selection(palette.selected);
            ui.set_lyric_text(palette.lyric_text);
            ui.set_lyric_background(palette.lyric_background);
        }
        ui.set_volume(next.volume as f32 / 100.);
        if first || last.position_ms / 1000 != next.position_ms / 1000 {
            ui.set_elapsed(clock(next.position_ms).into());
        }
        if first || last.duration_ms != next.duration_ms {
            ui.set_duration(if next.duration_ms == 0 {
                "--:--".into()
            } else {
                clock(next.duration_ms).into()
            });
        }
        ui.set_progress(next.position_ms as f32 / next.duration_ms.max(1) as f32);
        if active && !update.rebuilt {
            for state in [last, &next] {
                if let Some(i) = self.library.current_index(state)
                    && let Some(mut song) = self.model.row_data(i)
                {
                    song.active = self.library.rows[i].is_current(&next);
                    self.model.set_row_data(i, song);
                }
            }
        }
        let highlight = last.line != next.line || last.sung != next.sung;
        if let Some((label, cmd)) = player_desktop::library::cleanup_prompt(Some(last), &next) {
            self.menu(ui, vec![(label, Choice::Send(cmd))]);
        }
        self.snapshot = next;
        if lyrics_changed {
            self.reflow(ui);
        } else if highlight && ui.get_showing_lyrics() {
            self.highlight(ui);
        }
        if active || new_lyrics {
            ui.invoke_resume_follow();
        }
        if update.rebuilt {
            self.rows(ui);
        }
        if let Some(i) = update.reveal {
            if !update.rebuilt {
                self.refresh_selection(Some(i));
            }
            ui.invoke_reveal(i as i32);
        }
        if self.search_submitted {
            self.submit_search(ui, player);
        }
    }

    fn submit_search(&mut self, ui: &PlayerWindow, player: &Player) {
        let focused = ui.get_search_focused();
        self.search_submitted = focused && self.snapshot.query != ui.get_name().trim();
        if !focused || self.search_submitted {
            return;
        }
        if let Some(i) = self.library.select_first(&self.snapshot) {
            self.open_source(player);
            if self.model.row_count() == self.library.rows.len() {
                self.refresh_selection(Some(i));
            } else {
                self.rows(ui);
            }
            ui.invoke_focus_result(i as i32);
        }
    }

    fn refresh_selection(&mut self, single: Option<usize>) {
        let set = |i, selected| {
            if let Some(mut song) = self.model.row_data(i)
                && song.selected != selected
            {
                song.selected = selected;
                self.model.set_row_data(i, song);
            }
        };
        for i in self.selected_rows.drain(..) {
            if !self.library.selected(i) {
                set(i, false);
            }
        }
        let candidates = match single {
            Some(i) if i < self.model.row_count() => i..i + 1,
            _ => 0..self.model.row_count(),
        };
        for i in candidates {
            if self.library.selected(i) {
                set(i, true);
                self.selected_rows.push(i);
            }
        }
    }

    fn rows(&mut self, ui: &PlayerWindow) {
        self.selected_rows.clear();
        let rows = self.library.rows.iter().enumerate().map(|(i, row)| {
            let selected = self.library.selected(i);
            if selected {
                self.selected_rows.push(i);
            }
            SongRow {
                row: row.clone(),
                active: row.is_current(&self.snapshot),
                selected,
            }
        });
        if rows.len() != self.model.row_count() {
            self.model.set_vec(rows.collect::<Vec<_>>());
        } else {
            // 保留行控件，确保两次按下之间的选中状态更新不会中断双击。
            for (i, row) in rows.enumerate() {
                if self.model.row_data(i).as_ref() != Some(&row) {
                    self.model.set_row_data(i, row);
                }
            }
        }
        ui.set_hint(self.library.empty_hint(&self.snapshot).unwrap_or("").into());
    }

    fn menu(&mut self, ui: &PlayerWindow, entries: Entries) {
        self.parent.clear();
        self.show_menu(ui, entries);
    }

    fn show_menu(&mut self, ui: &PlayerWindow, entries: Entries) {
        let compact = matches!(
            entries.first(),
            Some((
                _,
                Choice::Send(player_core::Command::PlayIn(..) | player_core::Command::Play(_))
            ))
        );
        let confirmation = player_desktop::library::confirmation(&entries);
        let mut height = 0;
        let labels = entries
            .iter()
            .map(|(label, choice)| {
                let item = MenuItem {
                    label: label.as_str().into(),
                    enabled: choice.enabled(),
                    submenu: matches!(choice, Choice::Submenu(_)),
                    separator: matches!(choice, Choice::Separator),
                    top: height,
                };
                height += if item.separator {
                    3
                } else if compact {
                    29
                } else {
                    32
                };
                item
            })
            .collect::<Vec<_>>();
        ui.set_menu_index(-1);
        ui.set_confirm_action(confirmation.unwrap_or_default().into());
        ui.set_information(player_desktop::library::is_information(&entries));
        ui.set_compact_menu(compact);
        ui.set_menu_height(height);
        ui.set_in_submenu(!self.parent.is_empty());
        self.menu = entries;
        ui.set_options(ModelRc::new(VecModel::from(labels)));
    }

    fn open_source(&self, player: &Player) {
        if self.library.source() != self.snapshot.playlist {
            player.send(Command::Open(self.library.source()));
        }
    }

    fn apply(&mut self, ui: &PlayerWindow, choice: Choice) -> Option<Command> {
        if !choice.enabled() {
            return None;
        }
        if let Choice::Submenu(entries) = choice {
            self.parent = std::mem::take(&mut self.menu);
            self.show_menu(ui, entries);
            return None;
        }
        self.menu(ui, vec![]);
        match choice {
            Choice::Submenu(_) | Choice::Separator | Choice::Disabled => None,
            Choice::Send(command) => Some(command),
            Choice::Files(target) | Choice::Folder(target) => {
                let paths = if matches!(choice, Choice::Files(_)) {
                    rfd::FileDialog::new()
                        .add_filter("音频文件", player_core::AUDIO_EXTENSIONS)
                        .pick_files()?
                } else {
                    vec![rfd::FileDialog::new().pick_folder()?]
                };
                Some(Command::ImportTo(target, paths))
            }
            Choice::Edit(id) => {
                self.rename = id;
                ui.set_name(player_desktop::library::playlist_name(&self.snapshot, id).into());
                ui.set_prompt(
                    if id.is_some() {
                        "修改歌单名称"
                    } else {
                        "新歌单名称"
                    }
                    .into(),
                );
                ui.set_editing(true);
                None
            }
            Choice::Confirm(label, cmd) => {
                self.menu(ui, vec![(label, Choice::Send(cmd))]);
                None
            }
        }
    }

    fn toggle(&mut self, ui: &PlayerWindow, index: usize) {
        self.library.toggle(index, &self.snapshot);
        self.rows(ui);
    }

    fn command(
        &mut self,
        ui: &PlayerWindow,
        player: &Player,
        action: Action,
        index: usize,
    ) -> Option<Command> {
        let state = &self.snapshot;
        Some(match action {
            Action::LocateCurrent => Command::LocateCurrent,
            Action::UndoRemove => Command::UndoRemove,
            Action::Previous => Command::Previous,
            Action::Next => Command::Next,
            Action::RefreshFolders => Command::RefreshFolders,
            Action::Toggle => Command::Toggle,
            Action::Stop => Command::Stop,
            Action::Mode => Command::CycleMode,
            Action::Mute => Command::Mute,
            Action::Play if index == usize::MAX => {
                if let Some(i) = self.library.focused_header() {
                    self.toggle(ui, i);
                    return None;
                }
                self.library.play_selected()?
            }
            Action::Play => self.library.rows.get(index)?.play()?,
            Action::SeekLine => Command::Seek(state.lyrics.get(index)?.ms),
            Action::Back => Command::Seek(state.position_ms.saturating_sub(5000)),
            Action::Forward => Command::Seek(state.position_ms.saturating_add(5000)),
            Action::Open => Command::Open(if index == 0 {
                None
            } else {
                Some(state.playlists.first()?.id)
            }),
            Action::Select | Action::Expand | Action::SelectAll => {
                if action == Action::SelectAll {
                    self.library.select_all();
                } else {
                    self.library.select(index, self.ctrl, self.shift);
                    if self
                        .library
                        .rows
                        .get(index)
                        .is_some_and(|r| r.id().is_none())
                    {
                        self.open_source(player);
                    }
                }
                if action == Action::Expand {
                    self.toggle(ui, index);
                } else {
                    let single = action == Action::Select && !self.ctrl && !self.shift;
                    self.refresh_selection(single.then_some(index));
                }
                return None;
            }
            Action::ImportMenu | Action::ModeMenu | Action::ThemeMenu | Action::Context => {
                let menu = match action {
                    Action::ImportMenu => Menu::Import,
                    Action::ModeMenu => Menu::Mode,
                    Action::ThemeMenu => Menu::Theme,
                    _ if index == usize::MAX => Menu::Context(None),
                    _ => {
                        if !self.library.selected(index) {
                            self.library.select(index, false, false);
                            self.refresh_selection(Some(index));
                        }
                        Menu::Context(Some(index))
                    }
                };
                self.menu(ui, self.library.menu(&self.snapshot, menu));
                return None;
            }
            Action::PrepareSearch => Command::PrepareSearch,
            Action::SubmitSearch => {
                self.submit_search(ui, player);
                return None;
            }
            Action::Submit => {
                let name = ui.get_name().to_string();
                if let Some(id) = self.rename.take() {
                    Command::Rename(id, name)
                } else {
                    Command::Create(name)
                }
            }
            Action::Remove => return self.apply(ui, self.library.remove_selected(&self.snapshot)?),
            Action::MenuBack => {
                let parent = std::mem::take(&mut self.parent);
                self.show_menu(ui, parent);
                return None;
            }
            Action::Choose => return self.apply(ui, self.menu.get(index)?.1.clone()),
        })
    }
}

fn main() -> anyhow::Result<()> {
    #[cfg(not(target_os = "linux"))]
    let (player, ui) = (Player::new()?, PlayerWindow::new()?);
    #[cfg(target_os = "linux")]
    let (ui, player) = std::thread::scope(|scope| -> anyhow::Result<_> {
        let player = std::thread::Builder::new().spawn_scoped(scope, Player::new)?;
        let ui = PlayerWindow::new()?;
        let player = player
            .join()
            .map_err(|_| anyhow::anyhow!("播放器初始化异常"))??;
        Ok((ui, player))
    })?;
    ui.global::<Search>()
        .on_fragments(|text, source, query| fragments(&text, &source, &query));
    ui.global::<Colors>().on_icon(|theme, name, side| {
        let theme = [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac][theme as usize];
        png(&player_desktop::icon_png(theme, &name, side as u32 * 2))
    });
    ui.on_cover_gradient(|dark, color| {
        let theme = if dark { Theme::Dark } else { Theme::Light };
        let top = [color.red(), color.green(), color.blue()];
        player_desktop::tint::cover_gradient(theme, top)
            .map(|ramp| {
                Image::from_rgba8(slint::SharedPixelBuffer::clone_from_slice(
                    ramp.as_raw(),
                    ramp.width(),
                    ramp.height(),
                ))
            })
            .unwrap_or_default()
    });
    ui.set_hold_ms(player_desktop::lyrics::HOLD.as_millis() as i32);
    ui.on_lyric_button(|available, open| {
        let button = player_desktop::transport::lyrics_button(available, open);
        LyricButton {
            icon: button.icon.into(),
            label: button.label.into(),
            hint: player_desktop::transport::lyrics_tooltip(available, open).into(),
        }
    });
    let mut view = View::default();
    let layout = view.lyric_layout.clone();
    ui.on_visible_lyrics(move |height, offset| {
        let visible = layout.borrow().visible(height, offset);
        LyricRange {
            first: visible.start as i32,
            count: visible.len() as i32,
        }
    });
    ui.set_songs(ModelRc::new(view.model.clone().map(SongRow::into_song)));
    view.update(&ui, &player);
    let view = Rc::new(RefCell::new(view));
    let model = view.clone();
    let weak = ui.as_weak();
    ui.on_reflow_lyrics(move || {
        if let Some(ui) = weak.upgrade() {
            model.borrow_mut().reflow(&ui);
        }
    });
    let controller = player.clone();
    let model = view.clone();
    let weak = ui.as_weak();
    ui.on_act(move |action, index| {
        if let Some(ui) = weak.upgrade()
            && let Some(command) =
                model
                    .borrow_mut()
                    .command(&ui, &controller, action, index as usize)
        {
            controller.send(command);
        }
    });
    let controller = player.clone();
    let model = view.clone();
    ui.on_next_option(move |current, backwards| {
        let model = model.borrow();
        let n = model.menu.len() as i32;
        let start = if backwards && current < 0 { 0 } else { current };
        (1..=n)
            .map(|step| (start + if backwards { -step } else { step }).rem_euclid(n))
            .find(|&i| model.menu[i as usize].1.enabled())
            .unwrap_or(-1)
    });
    let model = view.clone();
    let window = ui.as_weak();
    ui.on_navigate(move |step, extend| {
        let key = match step {
            ListStep::PageUp => ListKey::PageUp(window.unwrap().get_page_rows()),
            ListStep::PageDown => ListKey::PageDown(window.unwrap().get_page_rows()),
            ListStep::Up => ListKey::Up,
            ListStep::Down => ListKey::Down,
            ListStep::Home => ListKey::Home,
            ListStep::End => ListKey::End,
        };
        let mut view = model.borrow_mut();
        let Some(index) = view.library.navigate(key, extend) else {
            return -1;
        };
        view.open_source(&controller);
        view.refresh_selection((!extend).then_some(index));
        index as i32
    });
    let controller = player.clone();
    let model = view.clone();
    ui.on_search(move |s| {
        model.borrow_mut().search_submitted = false;
        controller.send(Command::Search(s.to_string()));
    });
    ui.on_drag_data(|i| slint::DataTransfer::from(slint::SharedString::from(i.to_string())));
    let controller = player.clone();
    let model = view.clone();
    ui.on_reorder(move |data, index, after| {
        let model = model.borrow();
        if let Some(source) = data.plain_text().ok().and_then(|s| s.parse::<usize>().ok())
            && let Some(cmd) = model.library.reorder(source, index as usize, after)
        {
            controller.send(cmd);
        }
    });
    let controller = player.clone();
    ui.on_preview_volume(move |v| controller.send(Command::PreviewVolume((v * 100.) as u8)));
    let controller = player.clone();
    ui.on_set_volume(move |v| controller.send(Command::Volume((v * 100.) as u8)));
    let controller = player.clone();
    ui.on_adjust_volume(move |step| {
        use player_desktop::transport::VolumeKey;
        let key = match step {
            VolumeStep::Up => VolumeKey::Up,
            VolumeStep::Down => VolumeKey::Down,
            VolumeStep::Home => VolumeKey::Home,
            VolumeStep::End => VolumeKey::End,
        };
        controller.send(Command::Volume(key.apply(controller.snapshot().volume)));
    });
    let controller = player.clone();
    let position = move |fraction: f32| {
        (controller.snapshot().duration_ms as f64 * f64::from(fraction)) as u64
    };
    ui.on_preview_time(move |fraction| clock(position(fraction)).into());
    let controller = player.clone();
    ui.on_begin_seek(move || controller.send(Command::BeginSeek));
    let controller = player.clone();
    ui.on_seek(move |fraction| controller.send(Command::CommitSeek(fraction.into())));
    frame::install(&ui, player.clone(), view.clone());
    let weak = ui.as_weak();
    let updates = player.updates();
    // Slint 退出后不一定再次轮询被取消的任务，不能让任务延长播放器的生命周期。
    let owner = Rc::new(player);
    let player = Rc::downgrade(&owner);
    let refresh = slint::spawn_local(async move {
        while updates.recv().await.is_ok() {
            let (Some(ui), Some(player)) = (weak.upgrade(), player.upgrade()) else {
                break;
            };
            view.borrow_mut().update(&ui, &player);
        }
    })?;
    let weak = ui.as_weak();
    let tray = Tray::new(move |event| {
        let _ = weak.upgrade_in_event_loop(move |ui| {
            let result = match event {
                TrayEvent::Quit => {
                    let _ = slint::quit_event_loop();
                    return;
                }
                TrayEvent::Toggle if ui.window().is_visible() => ui.hide(),
                TrayEvent::Toggle | TrayEvent::Show => ui.show(),
            };
            if let Err(error) = result {
                eprintln!("无法切换播放器窗口：{error}");
            } else {
                ui.set_window_hidden(!ui.window().is_visible());
            }
        });
    });
    let weak = ui.as_weak();
    ui.window().on_close_requested(move || {
        if !tray.close_to_tray() {
            let _ = slint::quit_event_loop();
        } else if let Some(ui) = weak.upgrade() {
            ui.set_window_hidden(true);
        }
        slint::CloseRequestResponse::HideWindow
    });
    ui.show()?;
    slint::run_event_loop_until_quit()?;
    refresh.abort();
    ui.hide()?;
    Ok(())
}
