mod frame;
mod library;
mod player;
mod skin;

use eframe::egui::{
    self, Align2, Color32, Frame, Key, Modifiers, ScrollArea, Sense, Ui, UiBuilder, vec2,
};
use player_core::{Command, Player, Snapshot, Theme};
use player_desktop::{Tray, TrayEvent, library::Library, tint::cover_tint};
use skin::{Skin, area, label};
use std::{
    sync::{Arc, mpsc},
    time::Duration,
};

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let window_size = player.snapshot().window_size;
    let (w, h, maximized) = window_size;
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_decorations(false)
            .with_maximized(maximized)
            .with_inner_size([w as f32, h as f32])
            .with_min_inner_size([340., 400.]),
        ..Default::default()
    };
    eframe::run_native(
        "MusicPlayer · egui",
        options,
        Box::new(move |cc| {
            skin::configure_fonts(&cc.egui_ctx);
            let (sender, tray_events) = mpsc::channel();
            let ctx = cc.egui_ctx.clone();
            let tray = Tray::new(move |event| {
                let _ = sender.send(event);
                ctx.request_repaint();
            });
            Ok(Box::new(App {
                tray: Some(tray),
                tray_events,
                hidden: false,
                query: player.snapshot().query,
                player,
                cover: None,
                library: Library::default(),
                previous: None,
                search: false,
                window_size,
                title: String::new(),
                title_start: 0.,
                last_click: None,
                lyrics: false,
                width_growth: 0.,
                last_line: None,
                dialog: None,
                theme: None,
            }))
        }),
    )
    .map_err(|e| anyhow::anyhow!("{e}"))
}

struct App {
    player: Player,
    tray: Option<Tray>,
    tray_events: mpsc::Receiver<TrayEvent>,
    hidden: bool,
    query: String,
    library: Library,
    previous: Option<Snapshot>,
    search: bool,
    window_size: (u32, u32, bool),
    title: String,
    title_start: f64,
    last_click: Option<(egui::Id, f64)>,
    dialog: Option<library::Dialog>,
    cover: Option<(Arc<Vec<u8>>, egui::TextureHandle, Color32)>,
    theme: Option<Theme>,
    lyrics: bool,
    width_growth: f32,
    last_line: Option<usize>,
}

impl eframe::App for App {
    fn logic(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        use egui::ViewportCommand as Window;
        if ctx.input(|i| i.viewport().close_requested())
            && self.tray.as_ref().is_some_and(Tray::available)
        {
            ctx.send_viewport_cmd(Window::CancelClose);
            ctx.send_viewport_cmd(Window::Visible(false));
            self.hidden = true;
        }
        while let Ok(event) = self.tray_events.try_recv() {
            self.hidden = match event {
                TrayEvent::Toggle => !self.hidden,
                TrayEvent::Show => false,
                TrayEvent::Quit => {
                    self.tray = None;
                    ctx.send_viewport_cmd(Window::Close);
                    break;
                }
            };
            ctx.send_viewport_cmd(Window::Visible(!self.hidden));
            if !self.hidden {
                ctx.send_viewport_cmd(Window::Minimized(false));
                ctx.send_viewport_cmd(Window::Focus);
            }
        }
    }

    fn ui(&mut self, ui: &mut Ui, _: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        ctx.request_repaint_after(Duration::from_millis(150));
        let state = self.player.snapshot();
        let k = Skin::new(state.theme);
        if self.theme != Some(state.theme) {
            k.apply(&ctx);
            self.theme = Some(state.theme);
            self.cover = None;
        }
        if self.previous.as_ref().is_none_or(|s| {
            !Arc::ptr_eq(&s.tracks, &state.tracks)
                || !Arc::ptr_eq(&s.tree, &state.tree)
                || s.playlist != state.playlist
                || s.playing_list != state.playing_list
                || s.current.as_ref().map(|t| t.id) != state.current.as_ref().map(|t| t.id)
                || s.grouping != state.grouping
                || s.query != state.query
        }) {
            self.library.rebuild(&state);
        }
        if let Some(ref data) = state.cover {
            if self
                .cover
                .as_ref()
                .is_none_or(|(old, _, _)| !Arc::ptr_eq(old, data))
            {
                let [r, g, b] = cover_tint(state.theme, data);
                self.cover = skin::texture(&ctx, "cover", data)
                    .map(|tex| (data.clone(), tex, Color32::from_rgb(r, g, b)));
            }
        } else {
            self.cover = None;
        }
        if self.dialog.is_none() {
            self.handle_input(&ctx, &state);
        }
        egui::CentralPanel::default()
            .frame(Frame::new().fill(k.bg))
            .show(ui, |ui| {
                let size = ui.max_rect().size();
                let beside = self.lyrics && size.x >= 700.;
                let w = size.x - if beside { 360. } else { 0. };
                let maximized = ui.input(|i| i.viewport().maximized == Some(true));
                let new_size = if maximized || self.lyrics {
                    (self.window_size.0, self.window_size.1, maximized)
                } else {
                    (w as u32, size.y as u32, false)
                };
                if new_size != self.window_size {
                    self.window_size = new_size;
                    self.player
                        .send(Command::WindowSize(new_size.0, new_size.1, new_size.2));
                }
                frame::frame(ui, k, self.cover.as_ref().map(|c| c.2));
                let center = self.controls(ui, &state, k, w);
                let y = self.toolbar(ui, &state, k, w, center);
                if beside {
                    ui.painter().vline(w - 0.5, k.top..=size.y, (1., k.border));
                    let mut lines = ui.new_child(UiBuilder::new().max_rect(area(
                        w + 9.,
                        k.top,
                        330.,
                        size.y - k.top - 1.,
                    )));
                    self.lines(&mut lines, &state, k);
                }
                let mut body = ui.new_child(UiBuilder::new().max_rect(area(
                    k.margin,
                    y,
                    w - 2. * k.margin,
                    size.y - y - if k.classic { k.margin } else { 1. },
                )));
                if self.lyrics && !beside {
                    self.lines(&mut body, &state, k);
                } else {
                    self.library(&mut body, &state, k);
                }
                if state.scanning || !state.status.is_empty() {
                    let status = if state.status.is_empty() {
                        "正在导入…"
                    } else {
                        &state.status
                    };
                    let mut toast = ui.new_child(UiBuilder::new().max_rect(area(
                        10.,
                        size.y - 35.,
                        w - 20.,
                        29.,
                    )));
                    toast.set_clip_rect(toast.max_rect());
                    toast.painter().rect_filled(toast.max_rect(), 6, k.tab);
                    label(
                        &toast,
                        toast.max_rect().center(),
                        Align2::CENTER_CENTER,
                        status,
                        13.,
                        k.fg,
                        false,
                    );
                }
            });
        self.previous = Some(state);
        self.show_dialog(&ctx);
    }
}

impl App {
    fn toggle_lyrics(&mut self, ctx: &egui::Context) {
        self.lyrics = !self.lyrics;
        self.last_line = None;
        let monitor = ctx.input(|i| {
            let v = i.viewport();
            if v.maximized == Some(true) || v.fullscreen == Some(true) {
                None
            } else {
                v.monitor_size
            }
        });
        let size = ctx.content_rect().size();
        if let Some(screen) = monitor
            && screen.x >= 700.
        {
            let change = if self.lyrics {
                self.width_growth = (screen.x - size.x).clamp(0., 360.);
                self.width_growth
            } else if size.x >= 688. {
                -self.width_growth
            } else {
                0.
            };
            if change != 0. {
                let target = size + vec2(change, 0.);
                if let Some(mut pos) = ctx.input(|i| i.viewport().outer_rect.map(|r| r.min))
                    && pos.x >= 0.
                    && pos.x < screen.x
                    && pos.x + target.x > screen.x
                {
                    pos.x = screen.x - target.x;
                    ctx.send_viewport_cmd(egui::ViewportCommand::OuterPosition(pos));
                }
                ctx.send_viewport_cmd(egui::ViewportCommand::InnerSize(target));
            }
        }
    }

    fn handle_input(&mut self, ctx: &egui::Context, s: &Snapshot) {
        let dropped: Vec<_> = ctx.input(|i| {
            i.raw
                .dropped_files
                .iter()
                .filter_map(|f| f.path.clone())
                .collect()
        });
        if !dropped.is_empty() {
            self.player.send(Command::Import(dropped));
        }
        // 快速组合键可能在一帧内按下并释放，用按键事件携带的修饰键判断。
        if ctx.input_mut(|i| i.consume_key(Modifiers::COMMAND, Key::F)) {
            self.search = true;
            ctx.memory_mut(|m| m.request_focus("search".into()));
        }
        if self.search && ctx.input(|i| i.key_pressed(Key::Escape)) {
            self.close_search(ctx);
            return;
        }
        if ctx.egui_wants_keyboard_input() {
            return;
        }
        ctx.input_mut(|i| {
            let command = if i.key_pressed(Key::Space) {
                Command::Toggle
            } else if i.consume_key(Modifiers::COMMAND, Key::ArrowLeft) {
                Command::Previous
            } else if i.consume_key(Modifiers::COMMAND, Key::ArrowRight) {
                Command::Next
            } else if i.key_pressed(Key::ArrowLeft) {
                Command::Seek(s.position_ms.saturating_sub(5000))
            } else if i.key_pressed(Key::ArrowRight) {
                Command::Seek((s.position_ms + 5000).min(s.duration_ms))
            } else if i.key_pressed(Key::Enter)
                && let Some(cmd) = self
                    .library
                    .rows
                    .iter()
                    .enumerate()
                    .find(|(i, _)| self.library.selected(*i))
                    .and_then(|(_, row)| row.play())
            {
                cmd
            } else if i.consume_key(Modifiers::COMMAND, Key::A) {
                self.library.select_all();
                return;
            } else if i.key_pressed(Key::Delete) && !self.library.selection().is_empty() {
                self.dialog = Some(library::Dialog::Remove(self.library.selection()));
                return;
            } else {
                return;
            };
            self.player.send(command);
        });
    }

    fn lines(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin) {
        if s.lyrics.is_empty() {
            ui.centered_and_justified(|ui| ui.weak("暂无歌词"));
            return;
        }
        let pad = ((ui.available_height() + 60. - s.lyrics.len() as f32 * 46.) / 2.).max(0.);
        ui.spacing_mut().item_spacing.y = 0.;
        ScrollArea::vertical().id_salt("lines").show(ui, |ui| {
            ui.add_space(pad);
            for (i, line) in s.lyrics.iter().enumerate() {
                let active = s.line == Some(i);
                let (r, response) =
                    ui.allocate_exact_size(vec2(ui.available_width(), 46.), Sense::click());
                if active || response.hovered() {
                    ui.painter().rect_filled(
                        r,
                        8,
                        if active {
                            k.lyric_background
                        } else {
                            k.fg.gamma_multiply(0.06)
                        },
                    );
                }
                label(
                    ui,
                    r.center(),
                    Align2::CENTER_CENTER,
                    &line.text,
                    if active { 20. } else { 16. },
                    if active { k.lyric_text } else { k.muted },
                    active,
                );
                if response.clicked() {
                    self.player.send(Command::Seek(line.ms));
                }
                if active && self.last_line != s.line {
                    response.scroll_to_me(Some(egui::Align::Center));
                }
            }
        });
        self.last_line = s.line;
    }
}
