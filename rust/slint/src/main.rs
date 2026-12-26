slint::slint! { export { PlayerWindow, Song, Colors, Action } from "player.slint"; }
mod frame;

use player_core::*;
use player_desktop::{
    Tray, TrayEvent,
    library::{Choice, Entries, Library, Menu},
};
use slint::{ComponentHandle, Image, Model, ModelRc, VecModel};
use std::{cell::RefCell, rc::Rc, sync::Arc};

#[derive(Default)]
struct View {
    snapshot: Snapshot,
    library: Library,
    model: Rc<VecModel<Song>>,
    menu: Entries,
    rename: Option<PlaylistId>,
    ctrl: bool,
    shift: bool,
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
    fn update(&mut self, ui: &PlayerWindow, next: Snapshot) {
        let last = &self.snapshot;
        let rebuild = !Arc::ptr_eq(&last.tracks, &next.tracks)
            || !Arc::ptr_eq(&last.tree, &next.tree)
            || last.playlist != next.playlist
            || last.grouping != next.grouping
            || last.query != next.query;
        let active = last.playing_list != next.playing_list
            || last.current.as_ref().map(|t| t.id) != next.current.as_ref().map(|t| t.id);
        if last.status != next.status || last.scanning != next.scanning {
            ui.set_status(next.status.as_str().into());
            ui.set_scanning(next.scanning);
        }
        if !Arc::ptr_eq(&last.lyrics, &next.lyrics) {
            ui.set_lines(ModelRc::new(VecModel::from(
                next.lyrics
                    .iter()
                    .map(|l| l.text.as_str().into())
                    .collect::<Vec<_>>(),
            )));
        }
        if last.theme != next.theme
            || !matches!((&last.cover, &next.cover), (None, None))
                && !matches!((&last.cover,&next.cover),(Some(a),Some(b)) if Arc::ptr_eq(a,b))
        {
            let bytes = next
                .cover
                .as_deref()
                .map_or(&[][..], |data| data.as_slice());
            ui.set_cover(if bytes.is_empty() {
                Image::default()
            } else {
                cover(png(bytes), next.theme)
            });
            let [r, g, b] = player_desktop::tint::cover_tint(next.theme, bytes);
            ui.set_top_color(slint::Color::from_rgb_u8(r, g, b));
        }
        ui.set_playlist(next.playlist.is_some());
        ui.set_show_artist(next.playlist.is_some() || next.grouping != Grouping::Artist);
        ui.set_show_album(next.playlist.is_some() || next.grouping != Grouping::Album);
        ui.set_grouped(next.grouping != Grouping::None);
        ui.set_line(next.line.map_or(-1, |i| i as i32));
        ui.set_theme(next.theme as i32);
        let track = next.current.as_ref();
        ui.set_song_title(track.map_or("欢迎使用", |t| t.title.as_str()).into());
        ui.set_artist(track.map_or("本地音乐", |t| t.artist.as_str()).into());
        ui.set_album(track.map_or("", |t| t.album.as_str()).into());
        ui.set_playing(next.playback == Playback::Playing);
        let transport = player_desktop::transport::Transport::from(&next);
        ui.set_mode(transport.mode.icon.into());
        ui.set_mode_label(transport.mode.label.into());
        let palette = player_desktop::theme::Palette::new(next.theme, |v| {
            slint::Color::from_argb_encoded(v | 0xff000000)
        });
        ui.set_lyric_text(palette.lyric_text);
        ui.set_lyric_background(palette.lyric_background);
        ui.set_volume(next.volume as f32 / 100.);
        ui.set_elapsed(clock(next.position_ms).into());
        ui.set_duration(if next.duration_ms == 0 {
            "--:--".into()
        } else {
            clock(next.duration_ms).into()
        });
        ui.set_progress(next.position_ms as f32 / next.duration_ms.max(1) as f32);
        self.snapshot = next;

        if rebuild || active {
            self.library.rebuild(&self.snapshot);
            self.rows(ui);
        }
    }

    fn rows(&self, ui: &PlayerWindow) {
        let current = self.snapshot.current.as_ref().map(|t| t.id);
        let rows = self
            .library
            .rows
            .iter()
            .enumerate()
            .map(|(i, r)| Song {
                title: r.title.as_str().into(),
                artist: r.artist.as_str().into(),
                album: r.album.as_str().into(),
                duration: r.duration.as_str().into(),
                header: r.track.is_none(),
                expanded: r.expanded,
                expandable: r.expandable,
                active: r.track.is_some()
                    && r.track == current
                    && (r.list.is_none() || r.list == self.snapshot.playing_list),
                selected: self.library.selected(i),
            })
            .collect::<Vec<_>>();
        if rows.len() != self.model.row_count() {
            self.model.set_vec(rows);
        } else {
            // 保留行控件，确保两次按下之间的选中状态更新不会中断双击。
            for (i, row) in rows.into_iter().enumerate() {
                if self.model.row_data(i).as_ref() != Some(&row) {
                    self.model.set_row_data(i, row);
                }
            }
        }
        ui.set_hint(self.library.empty_hint(&self.snapshot).unwrap_or("").into());
    }

    fn menu(&mut self, ui: &PlayerWindow, entries: Entries) {
        let labels = entries
            .iter()
            .map(|(label, _)| label.as_str().into())
            .collect::<Vec<_>>();
        self.menu = entries;
        ui.set_options(ModelRc::new(VecModel::from(labels)));
    }

    fn open_source(&self, player: &Player) {
        if self.library.source() != self.snapshot.playlist {
            player.send(Command::Open(self.library.source()));
        }
    }

    fn apply(&mut self, ui: &PlayerWindow, player: &Player, choice: Choice) -> Option<Command> {
        self.menu(ui, vec![]);
        match choice {
            Choice::Send(command) => {
                if matches!(
                    command,
                    Command::Sort | Command::Remove(_) | Command::MoveTo(..) | Command::AddTo(..)
                ) {
                    self.open_source(player);
                }
                Some(command)
            }
            Choice::Files | Choice::Folder => {
                let paths = if matches!(choice, Choice::Files) {
                    rfd::FileDialog::new().pick_files()?
                } else {
                    vec![rfd::FileDialog::new().pick_folder()?]
                };
                self.open_source(player);
                Some(Command::Import(paths))
            }
            Choice::Edit(id) => {
                self.rename = id;
                ui.set_name(
                    self.snapshot
                        .playlists
                        .iter()
                        .find(|p| Some(p.id) == id)
                        .map_or("", |p| p.name.as_str())
                        .into(),
                );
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

    fn command(
        &mut self,
        ui: &PlayerWindow,
        player: &Player,
        action: Action,
        index: usize,
    ) -> Option<Command> {
        let state = &self.snapshot;
        Some(match action {
            Action::Previous => Command::Previous,
            Action::Next => Command::Next,
            Action::Toggle => Command::Toggle,
            Action::Stop => Command::Stop,
            Action::Mode => Command::CycleMode,
            Action::Mute => Command::Mute,
            Action::Play => {
                let index = if index == usize::MAX {
                    (0..self.library.rows.len()).find(|&i| self.library.selected(i))?
                } else {
                    index
                };
                self.library.rows.get(index)?.play()?
            }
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
                    if action == Action::Expand {
                        self.library.toggle(index, state);
                    }
                    if self
                        .library
                        .rows
                        .get(index)
                        .is_some_and(|r| r.track.is_none())
                    {
                        self.open_source(player);
                    }
                }
                self.rows(ui);
                return None;
            }
            Action::ImportMenu | Action::ModeMenu | Action::ThemeMenu | Action::Context => {
                let menu = match action {
                    Action::ImportMenu => Menu::Import,
                    Action::ModeMenu => Menu::Mode,
                    Action::ThemeMenu => Menu::Theme,
                    _ => {
                        if !self.library.selected(index) {
                            self.library.select(index, false, false);
                            self.rows(ui);
                        }
                        Menu::Context(Some(index))
                    }
                };
                self.menu(ui, self.library.menu(state, menu));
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
            Action::Remove => {
                let ids = self.library.selection();
                if !ids.is_empty() {
                    self.menu(
                        ui,
                        vec![(
                            "确认移除所选歌曲".into(),
                            Choice::Send(Command::Remove(ids)),
                        )],
                    );
                }
                return None;
            }
            Action::Choose => return self.apply(ui, player, self.menu.get(index)?.1.clone()),
        })
    }
}

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let ui = PlayerWindow::new()?;
    ui.global::<Colors>().on_icon(|theme, name, side| {
        let theme = [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac][theme as usize];
        png(&player_desktop::icon_png(theme, &name, side as u32 * 2))
    });
    let mut view = View::default();
    ui.set_songs(view.model.clone().into());
    view.update(&ui, player.snapshot());
    let view = Rc::new(RefCell::new(view));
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
    ui.on_search(move |s| controller.send(Command::Search(s.to_string())));
    ui.on_drag_data(|i| slint::DataTransfer::from(slint::SharedString::from(i.to_string())));
    let controller = player.clone();
    let model = view.clone();
    ui.on_reorder(move |data, index, after| {
        let model = model.borrow();
        if let Some(source) = data.plain_text().ok().and_then(|s| s.parse::<usize>().ok())
            && let Some(cmd) = model.library.reorder(source, index as usize, after)
        {
            controller.send(Command::Open(model.library.rows[source].list));
            controller.send(cmd);
        }
    });
    let controller = player.clone();
    ui.on_set_volume(move |v| controller.send(Command::Volume((v * 100.).round() as u8)));
    let controller = player.clone();
    ui.on_seek(move |fraction| {
        controller.send(Command::Seek(
            (controller.snapshot().duration_ms as f64 * f64::from(fraction)) as u64,
        ))
    });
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
            view.borrow_mut().update(&ui, player.snapshot());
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
            }
        });
    });
    ui.window().on_close_requested(move || {
        if !tray.available() {
            let _ = slint::quit_event_loop();
        }
        slint::CloseRequestResponse::HideWindow
    });
    ui.show()?;
    slint::run_event_loop_until_quit()?;
    refresh.abort();
    ui.hide()?;
    Ok(())
}
