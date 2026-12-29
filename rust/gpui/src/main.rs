mod editor;
mod frame;
mod library;
mod transport;
mod widgets;

use editor::{Editor, Purpose};
use gpui::{
    App, Bounds, ClipboardItem, Context, EntityInputHandler, ExternalPaths, FocusHandle, Image,
    ImageFormat, KeyDownEvent, MouseButton, ObjectFit, Pixels, Point, QuitMode, Render,
    RenderImage, ScrollHandle, ScrollStrategy, StyledImage, UniformListScrollHandle, Window,
    WindowBounds, WindowDecorations, WindowOptions, div, img, prelude::*, px, size,
};
use player_core::*;
use player_desktop::library::{Choice, Entries, Library, ListKey};
use player_desktop::{Tray, TrayEvent};
use std::{rc::Rc, sync::Arc, time::Instant};
use widgets::{Palette, row};

#[derive(Clone, Copy)]
enum SliderDrag {
    Seek(Bounds<Pixels>, u64),
    Volume(Bounds<Pixels>),
}

struct View {
    player: Player,
    state: Snapshot,
    cover: Arc<Image>,
    focus: FocusHandle,
    editor: Editor,
    editing: bool,
    searching: bool,
    menu: Entries,
    parent_menu: Entries,
    menu_scroll: ScrollHandle,
    menu_index: Option<usize>,
    menu_origin: Point<Pixels>,
    library: Library,
    started: Instant,
    dragging: Option<SliderDrag>,
    seek_hover: Option<f32>,
    background: Option<Arc<RenderImage>>,
    fade: player_desktop::tint::Fade,
    tint: Option<[u8; 3]>,
    saved: (u32, u32, bool),
    bounds: WindowBounds,
    lyrics: bool,
    expansion: player_desktop::lyrics::Expansion,
    lyric_scroll: player_desktop::lyrics::Scroll,
    lyric_wake: Option<gpui::Task<()>>,
    bar_drag: Option<(Pixels, Pixels, f32)>,
    songs: UniformListScrollHandle,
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

fn background(state: &Snapshot, color: [u8; 3]) -> Option<Arc<RenderImage>> {
    let mut ramp = player_desktop::tint::cover_gradient(state.theme, color)?;
    for pixel in ramp.pixels_mut() {
        pixel.0.swap(0, 2);
    }
    Some(Arc::new(RenderImage::new([image::Frame::new(ramp)])))
}

impl View {
    fn new(player: Player, cx: &mut Context<Self>) -> Self {
        let focus = cx.focus_handle();
        let updates = player.updates();
        cx.spawn(async move |view, cx| {
            while updates.recv().await.is_ok() {
                if view.update(cx, |view, cx| view.refresh(cx)).is_err() {
                    break;
                }
            }
        })
        .detach();
        let state = player.snapshot();
        let (w, h, zoom) = state.window_size;
        let bounds = Bounds::centered(None, size(px(w as f32), px(h as f32)), cx);
        let mut library = Library::default();
        library.sync(None, &state);
        Self {
            player,
            cover: cover(&state),
            focus,
            editor: Editor::new(Purpose::Search, state.query.clone()),
            searching: !state.query.is_empty(),
            menu: vec![],
            parent_menu: vec![],
            menu_scroll: ScrollHandle::new(),
            menu_index: None,
            menu_origin: Default::default(),
            library,
            dragging: None,
            seek_hover: None,
            started: Instant::now(),
            background: None,
            fade: player_desktop::tint::Fade::new(&state),
            tint: None,
            saved: state.window_size,
            bounds: if zoom {
                WindowBounds::Maximized(bounds)
            } else {
                WindowBounds::Windowed(bounds)
            },
            state,
            editing: false,
            lyrics: false,
            expansion: Default::default(),
            lyric_scroll: Default::default(),
            lyric_wake: None,
            bar_drag: None,
            songs: UniformListScrollHandle::new(),
        }
    }

    fn refresh(&mut self, cx: &mut Context<Self>) {
        let next = self.player.snapshot();
        let last = &self.state;
        let changed =
            last.current_id() != next.current_id() || last.playing_list != next.playing_list;
        if let Some(i) = self.library.sync(Some(last), &next).reveal {
            self.songs.scroll_to_item(i, ScrollStrategy::Center);
        }
        if last.locate_request != next.locate_request && self.searching {
            self.editing = false;
            self.searching = false;
            self.editor = Editor::new(Purpose::Search, String::new());
        }
        if changed {
            if matches!(self.dragging, Some(SliderDrag::Seek(..))) {
                self.dragging = None;
            }
            self.seek_hover = None;
            self.started = Instant::now();
            self.lyric_wake = None;
            self.lyric_scroll.reset(next.line);
        }
        let cover_changed = next.cover_changed(Some(last));
        if cover_changed {
            self.cover.clone().remove_asset(cx);
            self.cover = cover(&next);
        }
        if cover_changed || last.theme != next.theme {
            self.fade.update(&next);
            self.tint = None;
        }
        if let Some((label, cmd)) = player_desktop::library::cleanup_prompt(Some(last), &next) {
            self.menu = vec![(label, Choice::Send(cmd))];
            self.menu_index = None;
            self.parent_menu.clear();
        }
        self.state = next;
        if self.editing && self.editor.pending_submit {
            self.finish_edit(true);
        }
        cx.notify();
    }

    fn toggle_lyrics(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.lyrics = !self.lyrics;
        self.lyric_wake = None;
        self.lyric_scroll.reset(self.state.line);
        let mut size = window.viewport_size();
        if !window.is_maximized()
            && !window.is_fullscreen()
            && let Some(display) = window.display(cx)
        {
            let bounds = display.visible_bounds();
            let left = f32::from(bounds.origin.x);
            let screen = left..left + f32::from(bounds.size.width);
            let width = f32::from(size.width);
            #[cfg(target_os = "linux")]
            let target = self.expansion.resize_x11(
                self.lyrics,
                width,
                screen,
                player_desktop::x11_window_id(window),
                window.scale_factor(),
            );
            #[cfg(not(target_os = "linux"))]
            let target = self.expansion.resize(self.lyrics, width, None, screen).0;
            if width != target {
                size.width = px(target);
                window.resize(size);
            }
        }
        cx.notify();
    }

    fn open_search(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.lyrics && window.viewport_size().width < px(700.) {
            self.toggle_lyrics(window, cx);
        }
        if self.searching {
            window.focus(&self.focus, cx);
            self.editing = true;
        } else {
            self.start_edit(Purpose::Search, window, cx);
        }
        self.editor.select_all();
        window.notify_text_selection_changed(&self.focus);
    }

    fn start_edit(&mut self, purpose: Purpose, window: &mut Window, cx: &mut Context<Self>) {
        window.focus(&self.focus, cx);
        self.searching = matches!(purpose, Purpose::Search);
        let value = match purpose {
            Purpose::Search => self.state.query.clone(),
            Purpose::Create => "新建歌单".into(),
            Purpose::Rename(id) => {
                player_desktop::library::playlist_name(&self.state, Some(id)).into()
            }
        };
        self.editor = Editor::new(purpose, value);
        self.editor.select_all();
        self.editing = true;
    }

    fn finish_edit(&mut self, accept: bool) {
        match self.editor.purpose {
            Purpose::Search if !accept => {
                self.searching = false;
                self.editor = Editor::new(Purpose::Search, String::new());
                self.player.send(Command::Search(String::new()));
            }
            Purpose::Search => {
                self.editor.pending_submit = self.editor.text.trim() != self.state.query;
                if self.editor.pending_submit {
                    return;
                }
                let Some(i) = self.library.select_first(&self.state) else {
                    return;
                };
                self.open_source();
                self.songs.scroll_to_item(i, ScrollStrategy::Center);
            }
            Purpose::Create | Purpose::Rename(_) => {
                if accept {
                    if self.editor.text.trim().is_empty() {
                        return;
                    }
                    let text = self.editor.text.clone();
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
        if key == "f5" {
            self.player.send(Command::RefreshFolders);
            return;
        }
        let ctrl = event.keystroke.modifiers.control || event.keystroke.modifiers.platform;
        let list_visible = !self.lyrics || window.viewport_size().width >= px(700.);
        if !self.menu.is_empty() {
            let n = self.menu.len();
            match key {
                "escape" => self.menu_back(),
                "left" if !self.parent_menu.is_empty() => self.menu_back(),
                "right" => {
                    if let Some(i) = self.menu_index
                        && matches!(self.menu[i].1, Choice::Submenu(_))
                    {
                        self.apply(self.menu[i].1.clone(), window, cx);
                        self.menu_index = self.menu.iter().position(|(_, choice)| choice.enabled());
                    }
                }
                "home" | "end" | "up" | "down" | "tab" => {
                    if matches!(key, "home" | "end") {
                        self.menu_index = None;
                    }
                    let backwards = matches!(key, "up" | "end")
                        || (key == "tab" && event.keystroke.modifiers.shift);
                    let start = self.menu_index.unwrap_or(if backwards { 0 } else { n - 1 });
                    self.menu_index = (1..=n)
                        .map(|step| {
                            if backwards {
                                (start + n - step) % n
                            } else {
                                (start + step) % n
                            }
                        })
                        .find(|&i| self.menu[i].1.enabled());
                    if let Some(i) = self.menu_index {
                        self.menu_scroll.scroll_to_item(i);
                    }
                }
                "enter" | "space" => {
                    if let Some(i) = self.menu_index {
                        self.apply(self.menu[i].1.clone(), window, cx);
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
        } else if ctrl && key == "f" && (!self.editing || self.searching) {
            self.open_search(window, cx);
        } else if self.editing {
            match key {
                "escape" => self.finish_edit(false),
                "enter" => self.finish_edit(true),
                "backspace" | "delete" => {
                    self.editor.delete(key == "backspace");
                    self.edited(window, cx);
                }
                "a" if ctrl => {
                    self.editor.select_all();
                    window.notify_text_input_changed(&self.focus);
                }
                "c" | "x" if ctrl => {
                    let selection = self.editor.selection();
                    if !selection.is_empty() {
                        cx.write_to_clipboard(ClipboardItem::new_string(
                            self.editor.text[selection].to_owned(),
                        ));
                        if key == "x" {
                            self.editor.delete(false);
                            self.edited(window, cx);
                        }
                    }
                }
                "left" | "right" | "home" | "end" => {
                    self.editor.move_to(key, event.keystroke.modifiers.shift);
                    window.notify_text_input_changed(&self.focus);
                }
                "v" if ctrl => {
                    if let Some(item) = cx.read_from_clipboard() {
                        self.paste(item, window, cx);
                    }
                }
                _ => return,
            }
        } else if list_visible
            && let Some(direction) = list_key(key, {
                let songs = self.songs.0.borrow();
                songs.base_handle.bounds().size
            })
        {
            if let Some(i) = self
                .library
                .navigate(direction, event.keystroke.modifiers.shift)
            {
                self.open_source();
                window.focus(&self.focus, cx);
                let strategy = match direction {
                    ListKey::PageUp(_) => ScrollStrategy::Top,
                    ListKey::PageDown(_) => ScrollStrategy::Bottom,
                    _ => ScrollStrategy::Center,
                };
                self.songs.scroll_to_item(i, strategy);
            }
        } else {
            match key {
                "a" if ctrl => {
                    self.library.select_all();
                }
                "z" if ctrl
                    && !event.keystroke.modifiers.shift
                    && !event.keystroke.modifiers.alt =>
                {
                    self.player.send(Command::UndoRemove);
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
                    if list_visible && let Some(i) = self.library.focused_header() {
                        self.library.toggle(i, &self.state);
                    } else if let Some(c) = self.library.play_selected() {
                        self.player.send(c)
                    }
                }
                "delete" if list_visible && !event.keystroke.modifiers.modified() => {
                    if let Some(choice) = self.library.remove_selected(&self.state) {
                        self.apply(choice, window, cx);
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

fn list_key(key: &str, size: gpui::Size<Pixels>) -> Option<ListKey> {
    let rows = f32::from(size.height) / if size.width < px(460.) { 34. } else { 40. };
    match key {
        "up" => Some(ListKey::Up),
        "down" => Some(ListKey::Down),
        "pageup" => Some(ListKey::PageUp(rows)),
        "pagedown" => Some(ListKey::PageDown(rows)),
        "home" => Some(ListKey::Home),
        "end" => Some(ListKey::End),
        _ => None,
    }
}

impl Render for View {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let p = Palette::new(self.state.theme, window.is_window_hovered());
        let now = Instant::now();
        let top = self.fade.color(now);
        if self.tint != Some(top) {
            self.tint = Some(top);
            if let Some(previous) = self.background.take() {
                cx.drop_image(previous, Some(window));
            }
            self.background = background(&self.state, top);
        }
        if self.fade.running(now) {
            window.request_animation_frame();
        }
        self.bounds = window.window_bounds();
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
                self.expansion.normal_width(size.width.into()) as u32,
                f32::from(size.height) as u32,
                false,
            )
        };
        if self.saved != geometry && !window.is_fullscreen() {
            self.saved = geometry;
            self.player
                .send(Command::WindowSize(geometry.0, geometry.1, geometry.2));
        }
        let border = px(if p.xp { 3. } else { 1. });
        let panel_height = size.height - px(p.top) - border;
        let list_width = width - px(2. * p.margin);
        let list_height = panel_height
            - px(Self::transport_height(p, width)
                + 48.
                + 10.
                + if self.editing || self.searching {
                    41.
                } else {
                    0.
                });
        let (lyric_width, lyric_height) = if beside {
            (px(350.), panel_height - px(24.))
        } else {
            (list_width, list_height)
        };
        if self.lyrics {
            self.lyric_scroll
                .reflow(&self.state, lyric_width.into(), lyric_height.into());
            if self.lyric_scroll.step(self.state.line, Instant::now()) {
                window.request_animation_frame();
            }
        }
        let mut font = gpui::font(if p.classic {
            "Noto Sans CJK SC"
        } else {
            "DejaVu Sans"
        });
        if !p.classic {
            font.fallbacks = Some(gpui::FontFallbacks::from_fonts(vec![
                "Noto Sans CJK SC".into(),
            ]));
        }
        let main = div()
            .w(width - border * 2.)
            .flex_none()
            .h_full()
            .flex()
            .flex_col()
            .child(self.transport(p, width, window, cx))
            .child(self.toolbar(p, cx))
            .when(self.editing || self.searching, |d| {
                d.child(self.field(p, cx))
            })
            .when(!self.lyrics || beside, |d| {
                d.child(self.songs(p, list_width, list_height, cx))
            })
            .when(self.lyrics && !beside, |d| {
                d.child(self.lyric_panel(p, list_height, cx).mx(px(10.)).mb(px(10.)))
            });
        div()
            .id("player")
            .track_focus(&self.focus)
            .relative()
            .size_full()
            .flex()
            .flex_col()
            .border(px(if p.xp { 3. } else { 1. }))
            .border_color(p.border)
            .bg(p.bg)
            .when_some(self.background.clone(), |d, ramp| {
                d.child(
                    img(ramp)
                        .object_fit(ObjectFit::Fill)
                        .absolute()
                        .top_0()
                        .left_0()
                        .w_full()
                        .h(gpui::relative(0.55)),
                )
            })
            .text_color(p.fg)
            .text_size(px(14.))
            .font(font)
            .on_key_down(cx.listener(Self::key))
            .on_mouse_move(cx.listener(|s, e: &gpui::MouseMoveEvent, _, cx| {
                if let Some(SliderDrag::Seek(bounds, ref mut ms)) = s.dragging
                    && e.pressed_button == Some(MouseButton::Left)
                    && let Some(value) = widgets::slider_position(bounds, e.position.x)
                {
                    *ms = (value * s.state.duration_ms as f32) as u64;
                    cx.notify();
                }
                if let Some((start, offset, scale)) = s.bar_drag
                    && e.pressed_button == Some(MouseButton::Left)
                {
                    let bar = &s.songs.0.borrow().base_handle;
                    let y = (offset - (e.position.y - start) * scale)
                        .clamp(-bar.max_offset().y, px(0.));
                    bar.set_offset(gpui::point(px(0.), y));
                    cx.notify();
                }
            }))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|s, e: &gpui::MouseUpEvent, _, _| {
                    match s.dragging.take() {
                        Some(SliderDrag::Seek(bounds, _)) => {
                            if let Some(ratio) = widgets::slider_position(bounds, e.position.x) {
                                s.player.send(Command::Seek(
                                    (ratio * s.state.duration_ms as f32) as u64,
                                ));
                            }
                        }
                        Some(SliderDrag::Volume(bounds)) => {
                            let ratio =
                                ((e.position.x - bounds.left()) / bounds.size.width).clamp(0., 1.);
                            s.player.send(Command::Volume((ratio * 100.) as u8));
                        }
                        None => {}
                    }
                    s.bar_drag = None;
                }),
            )
            .on_drop(cx.listener(|s, paths: &ExternalPaths, _, _| {
                player_desktop::drop_files::import(
                    &s.player,
                    s.library.source(),
                    paths.paths().to_vec(),
                );
            }))
            .child(self.title_bar(p, zoomed))
            .child(
                row()
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .child(main)
                    .when(beside, |d| {
                        d.child(
                            div()
                                .w(px(360.))
                                .h_full()
                                .flex()
                                .flex_col()
                                .pt(px(14.))
                                .pr(px(10.))
                                .pb(px(10.))
                                .when(!p.classic, |d| {
                                    d.child(
                                        div()
                                            .absolute()
                                            .left_0()
                                            .top_0()
                                            .h_full()
                                            .w(px(1.))
                                            .bg(p.border),
                                    )
                                })
                                .child(self.lyric_panel(p, lyric_height, cx)),
                        )
                    }),
            )
            .when(!self.state.status.is_empty(), |d| {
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
            })
            .when(!zoomed && !window.is_fullscreen(), |d| {
                d.children(frame::handles(size.width, size.height, border))
            })
            .when(!self.menu.is_empty(), |d| {
                d.child(self.popup_view(p, size, cx))
            })
    }
}

async fn open_player(view: gpui::Entity<View>, cx: &mut gpui::AsyncApp) -> anyhow::Result<()> {
    let options = WindowOptions {
        window_bounds: Some(cx.update(|cx| view.read(cx).bounds)),
        titlebar: None,
        window_decorations: Some(WindowDecorations::Client),
        app_owns_titlebar_drag: true,
        window_min_size: Some(size(px(340.), px(400.))),
        ..Default::default()
    };
    cx.open_window(options, move |window, cx| {
        window.set_window_title(player_desktop::WINDOW_TITLE);
        view.update(cx, |view, cx| {
            view.dragging = None;
            view.bar_drag = None;
            window.focus(&view.focus, cx);
        });
        view
    })
    .await?;
    Ok(())
}

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    gpui_platform::application()
        .with_quit_mode(QuitMode::Explicit)
        .run(move |cx: &mut App| {
            let (send, events) = async_channel::unbounded();
            let tray = Tray::new(move |event| {
                let _ = send.try_send(event);
            });
            let tray_action = Rc::new(std::cell::Cell::new(false));
            let from_tray = tray_action.clone();
            cx.on_window_closed(move |cx, _| {
                if cx.windows().is_empty() && !from_tray.replace(false) && !tray.close_to_tray() {
                    cx.quit();
                }
            })
            .detach();

            // GPUI 的 Linux 后端未实现 hide。托盘保留同一视图，只重建原生窗口。
            let view = cx.new(|cx| View::new(player, cx));
            cx.spawn(async move |cx| {
                if let Err(error) = open_player(view.clone(), cx).await {
                    eprintln!("无法打开播放器窗口：{error:#}");
                    cx.update(|cx| cx.quit());
                    return;
                }
                while let Ok(event) = events.recv().await {
                    if matches!(event, TrayEvent::Quit) {
                        tray_action.set(true);
                        cx.update(|cx| cx.quit());
                        break;
                    }
                    if let Some(window) = cx.update(|cx| cx.windows().first().copied()) {
                        let _ = window.update(cx, |_, window, _| {
                            if matches!(event, TrayEvent::Toggle) {
                                tray_action.set(true);
                                window.remove_window();
                            } else {
                                window.activate_window();
                            }
                        });
                    } else if let Err(error) = open_player(view.clone(), cx).await {
                        eprintln!("无法恢复播放器窗口：{error:#}");
                    }
                }
            })
            .detach();
        });
    Ok(())
}
