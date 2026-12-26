mod editor;
mod frame;
mod library;
mod transport;
mod widgets;

use editor::{Editor, Purpose};
use gpui::{
    App, Bounds, Context, EntityInputHandler, ExternalPaths, FocusHandle, Image, ImageFormat,
    KeyDownEvent, MouseButton, Pixels, Point, QuitMode, Render, ScrollHandle, Window, WindowBounds,
    WindowDecorations, WindowOptions, div, linear_color_stop, linear_gradient, prelude::*, px, rgb,
    size,
};
use player_core::*;
use player_desktop::library::{Choice, Entries, Library};
use player_desktop::{Tray, TrayEvent};
use std::{rc::Rc, sync::Arc, time::Duration, time::Instant};
use widgets::{Palette, row};

struct View {
    player: Player,
    state: Snapshot,
    cover: Arc<Image>,
    focus: FocusHandle,
    editor: Editor,
    editing: bool,
    searching: bool,
    menu: Entries,
    menu_index: Option<usize>,
    menu_origin: Point<Pixels>,
    library: Library,
    started: Instant,
    status_since: Instant,
    dragging: Option<&'static str>,
    panel_height: Pixels,
    top_color: u32,
    saved: (u32, u32, bool),
    lyrics: bool,
    growth: gpui::Pixels,
    scroll: ScrollHandle,
}

fn cover(state: &Snapshot) -> Arc<Image> {
    Arc::new(match &state.cover {
        Some(bytes) => Image::from_bytes(ImageFormat::Png, bytes.as_ref().clone()),
        None => Image::from_bytes(
            ImageFormat::Svg,
            include_bytes!("../../../icons/app_icon.svg").to_vec(),
        ),
    })
}

fn top_color(state: &Snapshot) -> u32 {
    let [r, g, b] = player_desktop::tint::cover_tint(
        state.theme,
        state.cover.as_deref().map_or(&[], |v| v.as_slice()),
    );
    u32::from_be_bytes([0, r, g, b])
}

impl View {
    fn new(player: Player, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        window.set_window_title("MusicPlayer · GPUI");
        cx.spawn(async |view, cx| {
            loop {
                cx.background_executor()
                    .timer(Duration::from_millis(160))
                    .await;
                if view.update(cx, |view, cx| view.refresh(cx)).is_err() {
                    break;
                }
            }
        })
        .detach();
        let state = player.snapshot();
        let mut library = Library::default();
        library.rebuild(&state);
        Self {
            player,
            cover: cover(&state),
            focus,
            editor: Editor::new(Purpose::Search, state.query.clone()),
            searching: !state.query.is_empty(),
            menu: vec![],
            menu_index: None,
            menu_origin: Default::default(),
            library,
            dragging: None,
            started: Instant::now(),
            status_since: Instant::now(),
            panel_height: px(0.),
            top_color: top_color(&state),
            saved: state.window_size,
            state,
            editing: false,
            lyrics: false,
            growth: px(0.),
            scroll: ScrollHandle::new(),
        }
    }

    fn refresh(&mut self, cx: &mut Context<Self>) {
        let next = self.player.snapshot();
        let last = &self.state;
        if let Some(i) = next.line
            && self.lyrics
            && next.line != last.line
        {
            self.scroll
                .set_offset(gpui::point(px(0.), -px(i as f32 * 46.)));
        }
        let changed = last.current.as_ref().map(|t| t.id) != next.current.as_ref().map(|t| t.id)
            || last.playing_list != next.playing_list;
        if last.status != next.status {
            self.status_since = Instant::now();
        }
        if changed
            || !Arc::ptr_eq(&last.tracks, &next.tracks)
            || !Arc::ptr_eq(&last.tree, &next.tree)
            || last.playlist != next.playlist
            || last.grouping != next.grouping
            || last.query != next.query
        {
            self.library.rebuild(&next);
        }
        if changed {
            self.started = Instant::now();
        }
        if last.theme != next.theme {
            self.top_color = top_color(&next)
        }
        if !matches!((&last.cover, &next.cover), (None, None))
            && !matches!((&last.cover,&next.cover),(Some(a),Some(b)) if Arc::ptr_eq(a,b))
        {
            self.cover.clone().remove_asset(cx);
            self.cover = cover(&next);
            self.top_color = top_color(&next);
        }
        self.state = next;
        cx.notify();
    }

    fn toggle_lyrics(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.lyrics = !self.lyrics;
        if self.lyrics
            && let Some(i) = self.state.line
        {
            self.scroll
                .set_offset(gpui::point(px(0.), -px(i as f32 * 46.)));
        }
        let mut size = window.viewport_size();
        if window.is_maximized() || window.is_fullscreen() {
            self.growth = px(0.);
        } else if self.lyrics {
            if let Some(display) = window.display(cx) {
                let width = display.bounds().size.width;
                if width >= px(700.) {
                    self.growth = (width - size.width).clamp(px(0.), px(360.));
                    size.width += self.growth;
                    window.resize(size);
                }
            }
        } else if self.growth > px(0.) {
            if size.width >= px(700.) {
                size.width = (size.width - self.growth).max(px(340.));
            }
            self.growth = px(0.);
            window.resize(size);
        }
        cx.notify();
    }

    fn start_edit(&mut self, purpose: Purpose) {
        self.searching = matches!(purpose, Purpose::Search);
        let value = match purpose {
            Purpose::Search => self.state.query.clone(),
            Purpose::Create => String::new(),
            Purpose::Rename(id) => self
                .state
                .playlists
                .iter()
                .find(|p| p.id == id)
                .map(|p| p.name.clone())
                .unwrap_or_default(),
        };
        self.editor = Editor::new(purpose, value);
        self.editing = true;
    }

    fn finish_edit(&mut self, accept: bool) {
        let text = self.editor.text.clone();
        match self.editor.purpose {
            Purpose::Search if !accept => {
                self.searching = false;
                self.editor = Editor::new(Purpose::Search, String::new());
                self.player.send(Command::Search(String::new()));
            }
            Purpose::Search => (),
            Purpose::Create | Purpose::Rename(_) => {
                if accept {
                    let command = if let Purpose::Rename(id) = self.editor.purpose {
                        Command::Rename(id, text)
                    } else {
                        Command::Create(text)
                    };
                    self.player.send(command);
                }
                self.searching = !self.state.query.is_empty();
                self.editor = Editor::new(Purpose::Search, self.state.query.clone());
            }
        }
        self.editing = false;
    }

    fn key(&mut self, event: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        let key = event.keystroke.key.as_str();
        let ctrl = event.keystroke.modifiers.control || event.keystroke.modifiers.platform;
        if !self.menu.is_empty() {
            let n = self.menu.len();
            match key {
                "escape" => self.menu.clear(),
                "up" | "down" | "tab" => {
                    let backwards =
                        key == "up" || (key == "tab" && event.keystroke.modifiers.shift);
                    self.menu_index = Some(if backwards {
                        self.menu_index.map_or(n - 1, |i| (i + n - 1) % n)
                    } else {
                        self.menu_index.map_or(0, |i| (i + 1) % n)
                    });
                }
                "enter" | "space" => {
                    if let Some(i) = self.menu_index {
                        self.apply(self.menu[i].1.clone());
                    }
                }
                _ => return,
            }
            window.prevent_default();
        } else if key == "tab" {
            if event.keystroke.modifiers.shift {
                window.focus_prev(cx);
            } else {
                window.focus_next(cx);
            }
        } else if !self.focus.is_focused(window) && matches!(key, "enter" | "space") {
            // 交给当前按钮的键盘点击处理，避免同时触发全局播放快捷键。
            return;
        } else if self.editing {
            let pos = self.editor.cursor;
            match key {
                "escape" => self.finish_edit(false),
                "enter" => self.finish_edit(true),
                "backspace" => {
                    self.editor.backspace();
                    self.edited(window, cx);
                }
                "left" => {
                    self.editor.cursor = self.editor.text.floor_char_boundary(pos.saturating_sub(1))
                }
                "right" => self.editor.cursor = self.editor.text.ceil_char_boundary(pos + 1),
                "home" => self.editor.cursor = 0,
                "end" => self.editor.cursor = self.editor.text.len(),
                "v" if ctrl => {
                    if let Some(item) = cx.read_from_clipboard() {
                        self.paste(item, window, cx);
                    }
                }
                _ => return,
            }
        } else {
            match key {
                "a" if ctrl => {
                    self.library.select_all();
                }
                "f" if ctrl => {
                    if self.lyrics && window.viewport_size().width < px(700.) {
                        self.toggle_lyrics(window, cx)
                    }
                    self.start_edit(Purpose::Search)
                }
                "space" => self.player.send(Command::Toggle),
                "left" if ctrl => self.player.send(Command::Previous),
                "right" if ctrl => self.player.send(Command::Next),
                "left" => self
                    .player
                    .send(Command::Seek(self.state.position_ms.saturating_sub(5000))),
                "right" => self
                    .player
                    .send(Command::Seek(self.state.position_ms.saturating_add(5000))),
                "enter" => {
                    if let Some(i) =
                        (0..self.library.rows.len()).find(|&i| self.library.selected(i))
                        && let Some(c) = self.library.rows[i].play()
                    {
                        self.player.send(c)
                    }
                }
                "delete" => {
                    let ids = self.library.selection();
                    if !ids.is_empty() {
                        self.apply(Choice::Confirm(
                            "确认移除所选歌曲".into(),
                            Command::Remove(ids),
                        ))
                    }
                }
                "escape" if self.searching => self.finish_edit(false),
                "escape" => {
                    if self.lyrics {
                        self.toggle_lyrics(window, cx);
                    }
                    self.library.clear();
                }
                _ => return,
            }
        }
        cx.stop_propagation();
        cx.notify();
    }
}

impl Render for View {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let p = Palette::new(self.state.theme);
        let size = window.viewport_size();
        let zoomed = window.is_maximized();
        let beside = self.lyrics && size.width >= px(700.);
        let width = if beside {
            size.width - px(360.)
        } else {
            size.width
        };
        let geometry = if zoomed {
            (self.saved.0, self.saved.1, true)
        } else {
            (
                f32::from(size.width - if beside { self.growth } else { px(0.) }) as u32,
                f32::from(size.height) as u32,
                false,
            )
        };
        if self.saved != geometry && !window.is_fullscreen() {
            self.saved = geometry;
            self.player
                .send(Command::WindowSize(geometry.0, geometry.1, geometry.2));
        }
        self.panel_height = size.height
            - px(if p.xp {
                35.
            } else if p.mac {
                31.
            } else {
                41.
            });
        let main = div()
            .w(width - px(if p.xp { 6. } else { 2. }))
            .flex_none()
            .h_full()
            .flex()
            .flex_col()
            .child(self.transport(p, width, cx))
            .child(self.toolbar(p, cx))
            .when(self.editing || self.searching, |d| {
                d.child(self.field(p, cx))
            })
            .when(!self.lyrics || beside, |d| {
                d.child(self.songs(p, width - px(20.), cx))
            })
            .when(self.lyrics && !beside, |d| d.child(self.lyric_panel(p, cx)));
        div()
            .id("player")
            .track_focus(&self.focus)
            .relative()
            .size_full()
            .flex()
            .flex_col()
            .border(px(if p.xp { 3. } else { 1. }))
            .border_color(p.edge)
            .bg(p.page)
            .when(!p.classic && self.state.cover.is_some(), |d| {
                d.child(
                    div()
                        .absolute()
                        .top_0()
                        .left_0()
                        .w_full()
                        .h(gpui::relative(0.55))
                        .bg(linear_gradient(
                            180.,
                            linear_color_stop(rgb(self.top_color), 0.),
                            linear_color_stop(p.page, 1.),
                        )),
                )
            })
            .text_color(p.ink)
            .text_size(px(14.))
            .font_family("Noto Sans CJK SC")
            .on_key_down(cx.listener(Self::key))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|s, _, _, _| s.dragging = None),
            )
            .on_drop(cx.listener(|s, paths: &ExternalPaths, _, _| {
                s.open_source();
                s.player.send(Command::Import(paths.paths().to_vec()))
            }))
            .child(self.title_bar(p, zoomed))
            .child(
                row()
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .child(main)
                    .when(beside, |d| d.child(self.lyric_panel(p, cx))),
            )
            .when(
                !self.state.status.is_empty()
                    && (self.state.scanning
                        || self.status_since.elapsed() < Duration::from_secs(5)),
                |d| {
                    d.child(
                        div()
                            .absolute()
                            .left(px(18.))
                            .right(px(18.))
                            .bottom(px(12.))
                            .rounded_md()
                            .bg(p.surface)
                            .p(px(8.))
                            .text_center()
                            .truncate()
                            .shadow_sm()
                            .child(self.state.status.clone()),
                    )
                },
            )
            .when(!zoomed, |d| {
                d.children(frame::handles(size.width, size.height))
            })
            .when(!self.menu.is_empty(), |d| {
                d.child(self.popup_view(p, size, cx))
            })
    }
}

async fn open_player(player: Player, cx: &mut gpui::AsyncApp) -> anyhow::Result<()> {
    let (w, h, zoom) = player.snapshot().window_size;
    let bounds = cx.update(|cx| Bounds::centered(None, size(px(w as f32), px(h as f32)), cx));
    let options = WindowOptions {
        window_bounds: Some(if zoom {
            WindowBounds::Maximized(bounds)
        } else {
            WindowBounds::Windowed(bounds)
        }),
        titlebar: None,
        window_decorations: Some(WindowDecorations::Client),
        app_owns_titlebar_drag: true,
        window_min_size: Some(size(px(340.), px(400.))),
        ..Default::default()
    };
    cx.open_window(options, move |window, cx| {
        cx.new(|cx| View::new(player, window, cx))
    })
    .await?;
    Ok(())
}

fn main() -> anyhow::Result<()> {
    // 窗口关闭后仍可从托盘恢复。事件循环结束时，先释放播放器再退出进程。
    let owner = Rc::new(Player::new()?);
    let player = Rc::downgrade(&owner);
    gpui_platform::application()
        .with_quit_mode(QuitMode::Explicit)
        .run(move |cx: &mut App| {
            let (send, events) = async_channel::unbounded();
            let tray = Tray::new(move |event| {
                let _ = send.try_send(event);
            });
            cx.on_window_closed(move |cx, _| {
                if cx.windows().is_empty() && !tray.available() {
                    cx.quit();
                }
            })
            .detach();

            // GPUI 的 Linux 后端未实现 hide。托盘保留播放器，按需重建窗口。
            cx.spawn(async move |cx| {
                let Some(initial) = player.upgrade().map(|p| p.as_ref().clone()) else {
                    return;
                };
                if let Err(error) = open_player(initial, cx).await {
                    eprintln!("无法打开播放器窗口：{error:#}");
                    cx.update(|cx| cx.quit());
                    return;
                }
                while let Ok(event) = events.recv().await {
                    if matches!(event, TrayEvent::Quit) {
                        cx.update(|cx| cx.quit());
                        break;
                    }
                    if let Some(window) = cx.update(|cx| cx.windows().first().copied()) {
                        let _ = window.update(cx, |_, window, _| {
                            if matches!(event, TrayEvent::Toggle) {
                                window.remove_window();
                            } else {
                                window.activate_window();
                            }
                        });
                    } else if let Some(p) = player.upgrade()
                        && let Err(error) = open_player(p.as_ref().clone(), cx).await
                    {
                        eprintln!("无法恢复播放器窗口：{error:#}");
                    }
                }
            })
            .detach();
        });
    Ok(())
}
