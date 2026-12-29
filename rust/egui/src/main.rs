mod frame;
mod library;
mod player;
mod skin;

use eframe::egui::{self, Align2, Frame, Key, Modifiers, Sense, Ui, UiBuilder, vec2};
use player_core::{Command, Player, Snapshot, Theme};
use player_desktop::{
    Tray, TrayEvent,
    library::{Entries, Library, ListKey, SearchState},
    tint::{Fade, cover_gradient},
};
use skin::{Skin, area, label};
use std::{
    sync::mpsc,
    time::{Duration, Instant},
};

const WINDOW_MIN_WIDTH: f32 = 340.;
const LYRICS_PANEL_WIDTH: f32 = 360.;
const BESIDE_MIN_WIDTH: f32 = WINDOW_MIN_WIDTH + LYRICS_PANEL_WIDTH;

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let window_size = player.snapshot().window_size;
    let (w, h, maximized) = window_size;
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title(player_desktop::WINDOW_TITLE)
            .with_decorations(false)
            .with_maximized(maximized)
            .with_inner_size([w as f32, h as f32])
            .with_min_inner_size([WINDOW_MIN_WIDTH, 400.]),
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
            let updates = player.updates();
            let ctx = cc.egui_ctx.clone();
            std::thread::Builder::new()
                .name("egui-refresh".into())
                .spawn(move || {
                    while updates.recv_blocking().is_ok() {
                        ctx.request_repaint();
                    }
                })?;
            let state = player.snapshot();
            Ok(Box::new(App {
                tray: Some(tray),
                tray_events,
                hidden: false,
                fade: Fade::new(&state),
                query: state.query,
                cover: None,
                player,
                gradient: None,
                tint: None,
                library: Library::default(),
                previous: None,
                reveal: None,
                page_rows: 0.,
                search: SearchState::Closed,
                window_size,
                title: String::new(),
                title_start: 0.,
                last_click: None,
                lyrics: false,
                expansion: Default::default(),
                lyric_scroll: Default::default(),
                wheel: Default::default(),
                dialog: None,
                context: Vec::new(),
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
    reveal: Option<usize>,
    page_rows: f32,
    search: SearchState,
    window_size: (u32, u32, bool),
    title: String,
    title_start: f64,
    last_click: Option<(egui::Id, f64)>,
    dialog: Option<library::Dialog>,
    context: Entries,
    cover: Option<egui::TextureHandle>,
    fade: Fade,
    gradient: Option<egui::TextureHandle>,
    tint: Option<[u8; 3]>,
    theme: Option<Theme>,
    lyrics: bool,
    expansion: player_desktop::lyrics::Expansion,
    lyric_scroll: player_desktop::lyrics::Scroll,
    wheel: player_desktop::transport::Wheel,
}

impl eframe::App for App {
    fn logic(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        use egui::ViewportCommand as Window;
        if ctx.input(|i| i.viewport().close_requested())
            && self.tray.as_ref().is_some_and(Tray::close_to_tray)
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

    fn ui(&mut self, ui: &mut Ui, frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        let state = self.player.snapshot();
        let k = Skin::new(state.theme);
        let restyle = self.theme != Some(state.theme);
        if restyle {
            k.apply(&ctx);
            self.theme = Some(state.theme);
        }
        if let Some((label, cmd)) =
            player_desktop::library::cleanup_prompt(self.previous.as_ref(), &state)
        {
            self.dialog = Some(library::Dialog::Confirm(label, cmd));
        }
        self.reveal = self.library.sync(self.previous.as_ref(), &state).reveal;
        if self
            .previous
            .as_ref()
            .is_some_and(|old| old.locate_request != state.locate_request)
        {
            self.dismiss_search(&ctx);
            if self.lyrics && ctx.content_rect().width() < BESIDE_MIN_WIDTH {
                self.toggle_lyrics(&ctx);
            }
        }
        let cover_changed = state.cover_changed(self.previous.as_ref());
        if cover_changed {
            self.cover = state
                .cover
                .as_ref()
                .and_then(|data| skin::texture(&ctx, "cover", data));
        }
        if cover_changed || restyle {
            self.fade.update(&state);
        }
        let now = Instant::now();
        let color = self.fade.color(now);
        if self.tint != Some(color) || restyle {
            self.tint = Some(color);
            self.gradient = cover_gradient(state.theme, color).map(|ramp| {
                let pixels =
                    egui::ColorImage::from_rgba_unmultiplied([1, ramp.height() as usize], &ramp);
                ctx.load_texture("cover-gradient", pixels, egui::TextureOptions::NEAREST)
            });
        }
        if self.fade.running(now) {
            ctx.request_repaint();
        }
        let mut dropped = Vec::new();
        if !egui::Popup::is_any_open(&ctx) {
            self.context.clear();
            if self.dialog.is_none() {
                dropped = ctx.input_mut(|i| {
                    std::mem::take(&mut i.raw.dropped_files)
                        .into_iter()
                        .filter_map(|f| f.path)
                        .collect()
                });
                self.handle_input(&ctx, &state);
            }
        }
        egui::CentralPanel::default()
            .frame(Frame::new().fill(k.bg))
            .show(ui, |ui| {
                let size = ui.max_rect().size();
                let beside = self.lyrics && size.x >= BESIDE_MIN_WIDTH;
                let w = size.x - if beside { LYRICS_PANEL_WIDTH } else { 0. };
                let maximized = ui.input(|i| i.viewport().maximized == Some(true));
                let new_size = if maximized {
                    (self.window_size.0, self.window_size.1, maximized)
                } else {
                    (
                        self.expansion.normal_width(size.x) as u32,
                        size.y as u32,
                        false,
                    )
                };
                if new_size != self.window_size {
                    self.window_size = new_size;
                    self.player
                        .send(Command::WindowSize(new_size.0, new_size.1, new_size.2));
                }
                frame::frame(ui, k, &state.analysis_hint, self.gradient.as_ref());
                let center = self.controls(ui, &state, k, w);
                let y = self.toolbar(ui, &state, k, w, center);
                if beside {
                    let panel_left = w - (k.margin - 10.);
                    ui.painter()
                        .vline(panel_left + 0.5, k.top..=size.y, (1., k.border));
                    let mut lines = ui.new_child(UiBuilder::new().max_rect(area(
                        panel_left,
                        k.top + 14.,
                        LYRICS_PANEL_WIDTH - 10.,
                        size.y - k.top - 14. - k.margin,
                    )));
                    self.lines(&mut lines, &state, k);
                }
                let mut body = ui.new_child(UiBuilder::new().max_rect(area(
                    k.margin,
                    y,
                    w - 2. * k.margin,
                    size.y - y - k.margin,
                )));
                let row = if self.lyrics && !beside {
                    self.lines(&mut body, &state, k);
                    None
                } else {
                    let point = if dropped.is_empty() {
                        None
                    } else {
                        player_desktop::drop_files::position(frame, ctx.pixels_per_point())
                            .map(|(x, y)| egui::pos2(x, y))
                            .or_else(|| ctx.pointer_hover_pos())
                    };
                    self.library(&mut body, &state, k, point)
                };
                if !dropped.is_empty() {
                    player_desktop::drop_files::import(
                        &self.player,
                        self.library.drop_target(row),
                        dropped,
                    );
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
                        k.font(13., false),
                        k.fg,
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
        self.lyric_scroll
            .reset(self.previous.as_ref().and_then(|s| s.line));
        let monitor = ctx.input(|i| {
            let v = i.viewport();
            if v.maximized == Some(true) || v.fullscreen == Some(true) {
                None
            } else {
                v.monitor_size
            }
        });
        let size = ctx.content_rect().size();
        if let Some(screen) = monitor {
            let pos = ctx.input(|i| i.viewport().outer_rect.map(|r| r.min));
            let (width, moved) =
                self.expansion
                    .resize(self.lyrics, size.x, pos.map(|p| p.x), 0.0..screen.x);
            if let (Some(mut pos), Some(x)) = (pos, moved) {
                pos.x = x;
                ctx.send_viewport_cmd(egui::ViewportCommand::OuterPosition(pos));
            }
            if width != size.x {
                ctx.send_viewport_cmd(egui::ViewportCommand::InnerSize(vec2(width, size.y)));
            }
        }
    }

    fn handle_input(&mut self, ctx: &egui::Context, s: &Snapshot) {
        // 快速组合键可能在一帧内按下并释放，用按键事件携带的修饰键判断。
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::F5)) {
            self.player.send(Command::RefreshFolders);
            return;
        }
        if ctx.input_mut(|i| i.consume_key(Modifiers::COMMAND, Key::F)) {
            self.open_search(ctx);
        }
        if self.search != SearchState::Closed && ctx.input(|i| i.key_pressed(Key::Escape)) {
            self.close_search(ctx);
            return;
        }
        if !ctx.text_edit_focused()
            && ctx.input(|i| {
                i.events.iter().any(|event| {
                    matches!(
                        event,
                        egui::Event::Key {
                            key: Key::Z,
                            pressed: true,
                            repeat: false,
                            modifiers,
                            ..
                        } if modifiers.matches_exact(Modifiers::COMMAND)
                    )
                })
            })
        {
            self.player.send(Command::UndoRemove);
            return;
        }
        if ctx.egui_wants_keyboard_input() {
            return;
        }
        let list_visible = !self.lyrics || ctx.content_rect().width() >= BESIDE_MIN_WIDTH;
        ctx.input_mut(|i| {
            if list_visible {
                for (key, direction) in [
                    (Key::ArrowDown, ListKey::Down),
                    (Key::ArrowUp, ListKey::Up),
                    (Key::PageUp, ListKey::PageUp(self.page_rows)),
                    (Key::PageDown, ListKey::PageDown(self.page_rows)),
                    (Key::Home, ListKey::Home),
                    (Key::End, ListKey::End),
                ] {
                    let extend = i.consume_key(Modifiers::SHIFT, key);
                    if extend || i.consume_key(Modifiers::NONE, key) {
                        self.reveal = self.library.navigate(direction, extend);
                        if self.reveal.is_some() && self.library.source() != s.playlist {
                            self.player.send(Command::Open(self.library.source()));
                        }
                        return;
                    }
                }
                // consume_key 会忽略额外的 Shift 和 Alt，移除歌曲只接受单独的 Delete。
                if i.events.iter().any(|event| {
                    matches!(
                        event,
                        egui::Event::Key {
                            key: Key::Delete,
                            pressed: true,
                            modifiers: Modifiers::NONE,
                            ..
                        }
                    )
                }) && let Some(choice) = self.library.remove_selected(s)
                {
                    self.choose(choice, s);
                    return;
                }
                if i.key_pressed(Key::Enter)
                    && let Some(index) = self.library.focused_header()
                {
                    self.library.toggle(index, s);
                    return;
                }
            }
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
                && let Some(cmd) = self.library.play_selected()
            {
                cmd
            } else if i.consume_key(Modifiers::COMMAND, Key::A) {
                self.library.select_all();
                return;
            } else {
                return;
            };
            self.player.send(command);
        });
    }

    fn lines(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin) {
        let bounds = k.panel(ui);
        ui.set_clip_rect(bounds.intersect(ui.clip_rect()));
        if s.lyrics.is_empty() {
            label(
                ui,
                bounds.center(),
                Align2::CENTER_CENTER,
                "没有歌词",
                k.font(16., false),
                k.muted,
            );
            return;
        }
        self.lyric_scroll.reflow(s, bounds.width(), bounds.height());
        let now = Instant::now();
        if ui.rect_contains_pointer(bounds) {
            ui.input(|input| {
                for event in &input.events {
                    if let egui::Event::MouseWheel { delta, unit, .. } = event {
                        if delta.y == 0.
                            || (*unit == egui::MouseWheelUnit::Line && !self.wheel.accept(delta.y))
                        {
                            continue;
                        }
                        let step = match unit {
                            egui::MouseWheelUnit::Line => 60.,
                            egui::MouseWheelUnit::Page => bounds.height(),
                            egui::MouseWheelUnit::Point => 1.,
                        };
                        self.lyric_scroll.wheel(-delta.y * step, now);
                    }
                }
            });
        }
        if self.lyric_scroll.step(s.line, now) {
            ui.ctx().request_repaint_after(Duration::from_millis(16));
        } else if let Some(deadline) = self.lyric_scroll.resume_at() {
            ui.ctx()
                .request_repaint_after(deadline.saturating_duration_since(now));
        }
        let offset = self.lyric_scroll.offset();
        let layout = &self.lyric_scroll.layout;
        let top = bounds.top() + layout.leading(bounds.height()) - offset;
        let mut seek = None;
        for i in layout.visible(bounds.height(), offset) {
            let row = &layout.rows[i];
            let line = &s.lyrics[i];
            let active = s.line == Some(i);
            let r = area(bounds.left(), top + row.top, bounds.width(), row.height);
            let response = ui
                .interact(r, ui.id().with(("lyric", i)), Sense::click())
                .on_hover_cursor(egui::CursorIcon::PointingHand);
            response.widget_info(|| {
                egui::WidgetInfo::labeled(egui::WidgetType::Button, true, &line.text)
            });
            if active || response.hovered() {
                ui.painter().rect_filled(
                    r.shrink2(vec2(if k.classic { 0. } else { 10. }, 0.)),
                    if k.classic { 0 } else { 8 },
                    if active {
                        k.lyric_background
                    } else {
                        k.fg.gamma_multiply(0.06)
                    },
                );
            }
            let size = layout.font(active);
            let text = row.text(active);
            let step = row.line_height(active);
            let first = r.center().y - (text.lines().count() as f32 - 1.) * step / 2.;
            let mut sung = if active {
                row.sung_end(line, s.sung)
            } else {
                0
            };
            for (n, part) in text.lines().enumerate() {
                let pos = egui::pos2(r.center().x, first + n as f32 * step);
                let font = k.font(size, active);
                let end = sung.min(part.len());
                if end == 0 || end == part.len() {
                    label(
                        ui,
                        pos,
                        Align2::CENTER_CENTER,
                        part,
                        font,
                        if end == 0 { k.muted } else { k.lyric_text },
                    );
                } else {
                    let mut job = egui::text::LayoutJob::default();
                    for (piece, color) in [(&part[..end], k.lyric_text), (&part[end..], k.muted)] {
                        job.append(piece, 0., egui::TextFormat::simple(font.clone(), color));
                    }
                    let galley = ui.painter().layout_job(job);
                    let rect = Align2::CENTER_CENTER.anchor_size(pos, galley.size());
                    ui.painter().galley(rect.min, galley, k.muted);
                }
                sung = sung.saturating_sub(part.len() + 1);
            }
            if response.clicked() {
                seek = Some((i, line.ms));
            }
        }
        if self.lyric_scroll.holding()
            && ui
                .put(
                    area(bounds.right() - 92., bounds.bottom() - 40., 80., 28.),
                    egui::Button::new(
                        egui::RichText::new("回到当前")
                            .size(13.)
                            .color(k.lyric_text),
                    )
                    .fill(k.lyric_background)
                    .stroke((1., k.lyric_text)),
                )
                .clicked()
        {
            self.lyric_scroll.reset(s.line);
            ui.ctx().request_repaint();
        } else if let Some((index, ms)) = seek {
            self.lyric_scroll.reset(Some(index));
            self.player.send(Command::Seek(ms));
        }
    }
}
