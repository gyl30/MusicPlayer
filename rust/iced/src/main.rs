mod frame;
mod meter;
mod navigation;
mod player;
mod skin;
mod tree;
mod view;

use iced::{
    Point, Size, Subscription, Task, event,
    keyboard::{self, Key, Modifiers, key::Named},
    mouse,
    widget::{image, operation},
    window,
};
use player_core::{Command, Player, PlaylistId, Snapshot};
use player_desktop::{
    Tray, TrayEvent,
    library::{Choice, Entries, Library, ListKey, Menu, SearchState},
    lyrics::Scroll,
    transport::VolumeKey,
};
use skin::Art;
use std::{
    sync::{Arc, mpsc},
    time::Instant,
};

const WINDOW_MIN_WIDTH: f32 = 340.;
const LYRICS_PANEL_WIDTH: f32 = 360.;
const BESIDE_MIN_WIDTH: f32 = WINDOW_MIN_WIDTH + LYRICS_PANEL_WIDTH;

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let (w, h, maximized) = player.snapshot().window_size;
    iced::application(
        move || {
            let refresh = Task::run(player.updates(), |()| Message::Tick);
            (App::new(player.clone()), refresh)
        },
        App::update,
        App::view,
    )
    .title("MusicPlayer · iced")
    .window(window::Settings {
        size: Size::new(w as f32, h as f32),
        maximized,
        decorations: false,
        exit_on_close_request: false,
        min_size: Some(Size::new(WINDOW_MIN_WIDTH, 400.)),
        ..Default::default()
    })
    .centered()
    .theme(App::theme)
    .subscription(App::subscription)
    .run()?;
    Ok(())
}

#[derive(Debug, Clone)]
enum Message {
    Tick,
    Send(Command),
    Select(usize),
    Activate(usize),
    Drop(usize),
    FileDropped(window::Id, std::path::PathBuf),
    ImportDrop(std::path::PathBuf, Option<Point>),
    Release,
    Scroll(f32),
    Modifiers(Modifiers),
    Key(Key, Modifiers),
    Resize(Size),
    Resized(Size, bool),
    Cursor(Point),
    MenuAnchor,
    Drag,
    Edge(window::Direction),
    Minimize,
    Maximize,
    Close,
    Lyrics,
    LyricsWheel(mouse::ScrollDelta),
    VolumeWheel(mouse::ScrollDelta),
    LyricsFrame(Instant),
    LyricsSeek(usize),
    Volume(u8),
    AdjustVolume(VolumeKey),
    BlurVolume,
    Back,
    LyricsWindow(window::Id, Option<Point>, Size),
    Search,
    SubmitSearch,
    SearchFocused(bool),
    Menu(Menu),
    Choose(Choice),
    Cancel,
    Name(String),
    Confirm,
    ImportTo(PlaylistId, bool),
    Slider(f64),
    Seek,
}

#[derive(Default)]
enum Popup {
    #[default]
    Closed,
    Menu {
        kind: Menu,
        source: Option<PlaylistId>,
        anchor: Point,
        entries: Entries,
        submenu: Option<Entries>,
    },
    Import(bool),
    Name(Option<PlaylistId>, String),
    Confirm(String, Command),
}

struct App {
    player: Player,
    tray: Tray,
    tray_events: mpsc::Receiver<TrayEvent>,
    hidden: bool,
    state: Snapshot,
    query: String,
    search: SearchState,
    popup: Popup,
    focus: Option<navigation::Target>,
    menu_index: Option<usize>,
    art: Art,
    library: Library,
    dragging: Option<usize>,
    modifiers: Modifiers,
    cursor: Point,
    offset: f32,
    size: Size,
    maximized: bool,
    lyrics: bool,
    lyric_scroll: Scroll,
    wheel: player_desktop::transport::Wheel,
    animate_lyrics: bool,
    expansion: player_desktop::lyrics::Expansion,
    seek: Option<f64>,
    title_start: Instant,
}

impl App {
    fn new(player: Player) -> Self {
        let (sender, tray_events) = mpsc::channel();
        let tray = Tray::new(move |event| {
            let _ = sender.send(event);
        });
        let state = player.snapshot();
        let (w, h, maximized) = state.window_size;
        let mut library = Library::default();
        library.sync(None, &state);
        Self {
            player,
            tray,
            tray_events,
            hidden: false,
            query: state.query.clone(),
            search: SearchState::Closed,
            popup: Popup::Closed,
            focus: None,
            menu_index: None,
            art: Art::new(&state),
            library,
            state,
            dragging: None,
            modifiers: Modifiers::default(),
            cursor: Point::ORIGIN,
            offset: 0.,
            size: Size::new(w as f32, h as f32),
            maximized,
            lyrics: false,
            lyric_scroll: Scroll::default(),
            wheel: Default::default(),
            animate_lyrics: false,
            expansion: Default::default(),
            seek: None,
            title_start: Instant::now(),
        }
    }
    fn subscription(&self) -> Subscription<Message> {
        use iced::Event;
        let events = event::listen_with(|event, status, id| match event {
            Event::Mouse(mouse::Event::ButtonPressed(mouse::Button::Right))
            | Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left))
                if status == event::Status::Captured =>
            {
                Some(Message::MenuAnchor)
            }
            Event::Mouse(mouse::Event::CursorMoved { position }) => Some(Message::Cursor(position)),
            Event::Window(window::Event::FileDropped(file)) => Some(Message::FileDropped(id, file)),
            Event::Window(window::Event::CloseRequested) => Some(Message::Close),
            Event::Window(window::Event::Resized(size)) => Some(Message::Resize(size)),
            Event::Keyboard(keyboard::Event::ModifiersChanged(mods)) => {
                Some(Message::Modifiers(mods))
            }
            Event::Keyboard(keyboard::Event::KeyPressed { key, modifiers, .. })
                if status == event::Status::Ignored || key == Key::Named(Named::Escape) =>
            {
                Some(Message::Key(key, modifiers))
            }
            Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left))
                if status == event::Status::Ignored =>
            {
                Some(Message::Release)
            }
            Event::Window(window::Event::Unfocused) => Some(Message::Release),
            _ => None,
        });
        if self.lyrics && self.animate_lyrics && !self.hidden {
            Subscription::batch([events, window::frames().map(Message::LyricsFrame)])
        } else {
            events
        }
    }

    fn send(&mut self, cmd: Command) -> Task<Message> {
        let reset = matches!(
            cmd,
            Command::Open(_)
                | Command::Search(_)
                | Command::Remove(..)
                | Command::MoveTo { .. }
                | Command::Create(_)
                | Command::Delete(_)
                | Command::Group(_)
        );
        if let Command::Search(ref q) = cmd {
            self.query = q.clone();
        } else if reset {
            self.library.clear();
        }
        self.popup = Popup::Closed;
        self.player.send(cmd);
        if reset {
            if self.search == SearchState::Submitted {
                self.search = SearchState::Open;
            }
            self.offset = 0.;
            return operation::scroll_to("library", operation::AbsoluteOffset::<f32>::default());
        }
        Task::none()
    }

    fn open_search(&mut self) -> Task<Message> {
        self.focus = None;
        self.search = SearchState::Open;
        let focus = operation::focus("search").chain(operation::select_all("search"));
        if self.lyrics && self.size.width < BESIDE_MIN_WIDTH {
            self.handle(Message::Lyrics).chain(focus)
        } else {
            focus
        }
    }

    fn focus_first_match(&mut self) -> Task<Message> {
        self.search = SearchState::Open;
        let Some(i) = self.library.select_first(&self.state) else {
            return Task::none();
        };
        self.focus = None;
        self.open_source();
        iced::advanced::widget::operate(iced::advanced::widget::operation::focusable::unfocus())
            .chain(self.reveal(i))
    }

    fn key(&mut self, key: Key, mods: Modifiers) -> Task<Message> {
        if let Some(task) = self.navigation(&key, mods) {
            return task;
        }
        if key == Key::Named(Named::Escape) {
            self.menu_index = None;
            self.focus = None;
            if matches!(self.popup, Popup::Closed) {
                if self.search != SearchState::Closed {
                    return self.update(Message::Search);
                }
                return Task::none();
            }
            self.popup = Popup::Closed;
        }
        if !matches!(self.popup, Popup::Closed) {
            return Task::none();
        }
        match key.as_ref() {
            Key::Named(Named::ArrowDown) => self.navigate_list(ListKey::Down, mods.shift()),
            Key::Named(Named::ArrowUp) => self.navigate_list(ListKey::Up, mods.shift()),
            Key::Named(page @ (Named::PageUp | Named::PageDown)) => {
                let list = self.panel_layout().list;
                let rows = list.height / Self::row_height(list.width);
                let step = if page == Named::PageUp {
                    ListKey::PageUp(rows)
                } else {
                    ListKey::PageDown(rows)
                };
                self.navigate_list(step, mods.shift())
            }
            Key::Named(Named::Home) => self.navigate_list(ListKey::Home, mods.shift()),
            Key::Named(Named::End) => self.navigate_list(ListKey::End, mods.shift()),
            Key::Named(Named::Space) => self.send(Command::Toggle),
            Key::Named(Named::ArrowLeft) if mods.command() => self.send(Command::Previous),
            Key::Named(Named::ArrowRight) if mods.command() => self.send(Command::Next),
            Key::Named(Named::ArrowLeft) => {
                self.send(Command::Seek(self.state.position_ms.saturating_sub(5000)))
            }
            Key::Named(Named::ArrowRight) => self.send(Command::Seek(
                (self.state.position_ms + 5000).min(self.state.duration_ms),
            )),
            Key::Named(Named::Enter) => {
                if let Some(i) = self.library.focused_header() {
                    return self.handle(Message::Activate(i));
                }
                self.library
                    .play_selected()
                    .map_or_else(Task::none, |cmd| self.send(cmd))
            }
            Key::Named(Named::Delete) => {
                let ids = self.library.selection();
                if ids.is_empty() {
                    return Task::none();
                }
                self.popup = Popup::Confirm(
                    player_desktop::library::removal_prompt(self.library.source(), ids.len()),
                    Command::Remove(self.library.source(), ids),
                );
                Task::none()
            }
            Key::Character("f") if mods.command() => self.open_search(),
            Key::Character("a") if mods.command() => {
                self.library.select_all();
                Task::none()
            }
            _ => Task::none(),
        }
    }

    fn navigate_list(&mut self, key: ListKey, extend: bool) -> Task<Message> {
        if self.lyrics && self.size.width < BESIDE_MIN_WIDTH {
            return Task::none();
        }
        let Some(i) = self.library.navigate(key, extend) else {
            return Task::none();
        };
        self.focus = None;
        self.open_source();
        self.reveal(i)
    }

    fn reveal(&mut self, i: usize) -> Task<Message> {
        let size = self.panel_layout().list;
        let height = Self::row_height(size.width);
        let top = i as f32 * height;
        self.offset = self
            .offset
            .clamp((top + height - size.height).clamp(0., top), top);
        operation::scroll_to(
            "library",
            operation::AbsoluteOffset {
                x: 0.,
                y: self.offset,
            },
        )
    }

    fn follow(&self) -> Task<Message> {
        let height = self.panel_layout().lyrics.height;
        let first_row_overflow = (-self.lyric_scroll.layout.leading(height)).max(0.);
        let y = self.lyric_scroll.offset() + first_row_overflow;
        operation::scroll_to("lyrics", operation::AbsoluteOffset { x: 0., y })
    }

    fn set_hidden(&mut self, hidden: bool) -> Task<Message> {
        self.hidden = hidden;
        window::oldest().and_then(move |id| {
            if hidden {
                window::set_mode(id, window::Mode::Hidden)
            } else {
                window::set_mode(id, window::Mode::Windowed)
                    .chain(window::minimize(id, false))
                    .chain(window::gain_focus(id))
            }
        })
    }

    fn update(&mut self, msg: Message) -> Task<Message> {
        let previous = self.lyrics.then(|| self.panel_layout().lyrics);
        let task = self.handle(msg);
        if self.lyrics {
            let size = self.panel_layout().lyrics;
            let changed = self
                .lyric_scroll
                .reflow(&self.state, size.width, size.height);
            if previous.is_none() && !changed {
                self.lyric_scroll.reset(self.state.line);
            }
            if changed || previous.is_none() {
                self.animate_lyrics = false;
            }
            if changed || previous != Some(size) {
                return Task::batch([task, self.follow()]);
            }
        }
        task
    }

    fn handle(&mut self, msg: Message) -> Task<Message> {
        match msg {
            Message::Close => {
                return if self.tray.close_to_tray() {
                    self.set_hidden(true)
                } else {
                    iced::exit()
                };
            }
            Message::Tick => {
                if let Ok(event) = self.tray_events.try_recv() {
                    return match event {
                        TrayEvent::Toggle => self.set_hidden(!self.hidden),
                        TrayEvent::Show => self.set_hidden(false),
                        TrayEvent::Quit => iced::exit(),
                    };
                }
                if self.hidden {
                    return if self.tray.available() {
                        Task::none()
                    } else {
                        self.set_hidden(false)
                    };
                }
                let next = self.player.snapshot();
                if next.theme != self.state.theme || !same_cover(&next, &self.state) {
                    self.art = Art::new(&next);
                }
                if next.current.as_ref().map(|t| t.id) != self.state.current.as_ref().map(|t| t.id)
                {
                    self.title_start = Instant::now();
                }
                if let Some((label, cmd)) =
                    player_desktop::library::cleanup_prompt(Some(&self.state), &next)
                {
                    self.popup = Popup::Confirm(label, cmd);
                }
                let update = self.library.sync(Some(&self.state), &next);
                if update.rebuilt {
                    self.offset = self
                        .offset
                        .min((self.library.rows.len() as f32 * 40.).max(0.));
                }
                if self.lyrics && next.line != self.state.line {
                    self.animate_lyrics = true;
                }
                self.state = next;
                if self.search == SearchState::Submitted && self.state.query == self.query.trim() {
                    return operation::is_focused("search").map(Message::SearchFocused);
                }
                return update.reveal.map_or_else(Task::none, |i| self.reveal(i));
            }
            Message::Volume(value) => {
                let prior = self.focus.replace(navigation::Target::Volume);
                self.state.volume = value;
                self.player.send(Command::Volume(value));
                if prior != self.focus && self.search != SearchState::Closed {
                    return iced::advanced::widget::operate(
                        iced::advanced::widget::operation::focusable::unfocus(),
                    );
                }
            }
            Message::AdjustVolume(key) => {
                let value = key.apply(self.state.volume);
                if value != self.state.volume {
                    self.state.volume = value;
                    self.player.send(Command::Volume(value));
                }
            }
            Message::BlurVolume => {
                if self.focus == Some(navigation::Target::Volume) {
                    self.focus = None;
                }
            }
            Message::Slider(value) => {
                self.focus = None;
                self.seek = Some(value);
            }
            Message::Seek => {
                if let Some(ms) = self.seek.take()
                    && self.state.duration_ms > 0
                {
                    return self.send(Command::Seek(ms as u64));
                }
            }
            Message::Send(cmd) => return self.send(cmd),
            Message::Key(key, mods) => return self.key(key, mods),
            Message::Modifiers(mods) => self.modifiers = mods,
            Message::Resize(size) => {
                self.size = size;
                return window::oldest().and_then(move |id| {
                    window::is_maximized(id).map(move |max| Message::Resized(size, max))
                });
            }
            Message::Resized(size, maximized) => {
                if size == self.size {
                    self.maximized = maximized;
                    let (w, h, _) = self.state.window_size;
                    let (w, h) = if self.lyrics || maximized {
                        (w, h)
                    } else {
                        (size.width as u32, size.height as u32)
                    };
                    self.player.send(Command::WindowSize(w, h, maximized));
                }
            }
            Message::Cursor(p) => self.cursor = p,
            Message::MenuAnchor => {
                self.focus = None;
                // 控件消息先于同一批鼠标位置订阅送达，按事件顺序修正弹出点。
                if let Popup::Menu {
                    anchor,
                    submenu: None,
                    ..
                } = &mut self.popup
                {
                    *anchor = self.cursor;
                }
            }
            Message::Drag => return window::oldest().and_then(window::drag),
            Message::Edge(dir) => {
                return window::oldest().and_then(move |id| window::drag_resize(id, dir));
            }
            Message::Minimize => return window::oldest().and_then(|id| window::minimize(id, true)),
            Message::Maximize => {
                self.maximized = !self.maximized;
                return window::oldest().and_then(window::toggle_maximize);
            }
            Message::Search => {
                if self.search == SearchState::Closed {
                    return self.open_search();
                }
                self.search = SearchState::Closed;
                if !self.query.is_empty() {
                    return self.send(Command::Search(String::new()));
                }
            }
            Message::SubmitSearch => {
                if self.state.query == self.query.trim() {
                    return self.focus_first_match();
                }
                self.search = SearchState::Submitted;
            }
            Message::SearchFocused(focused) => {
                if self.search == SearchState::Submitted {
                    if focused {
                        return self.focus_first_match();
                    }
                    self.search = SearchState::Open;
                }
            }
            Message::Cancel => self.popup = Popup::Closed,
            Message::Menu(menu) => {
                if let Menu::Context(Some(i)) = menu
                    && !self.library.selected(i)
                {
                    self.select(i, false, false);
                }
                self.menu_index = None;
                let pos = if self.focus.is_some() {
                    Point::new(self.size.width - 200., self.art.skin.top + 220.)
                } else {
                    self.cursor
                };
                let mut entries = self.library.menu(&self.state, menu);
                if let Menu::Context(Some(i)) = menu
                    && let Some(cmd) = self.library.rows.get(i).and_then(|row| row.play())
                {
                    entries.push((String::new(), Choice::Separator));
                    entries.push(("播放".to_owned(), Choice::Send(cmd)));
                }
                self.popup = Popup::Menu {
                    kind: menu,
                    source: self.library.source(),
                    anchor: pos,
                    entries,
                    submenu: None,
                };
            }
            Message::Back => {
                self.menu_index = None;
                if let Popup::Menu { submenu, .. } = &mut self.popup {
                    *submenu = None;
                }
            }
            Message::Choose(choice) => {
                let choose_target = matches!(
                    self.popup,
                    Popup::Menu {
                        kind: Menu::Import,
                        ..
                    }
                ) && self.state.playlist.is_some()
                    && self.state.playlists.len() > 1;
                match choice {
                    Choice::Separator | Choice::Disabled => {}
                    Choice::Submenu(children) => {
                        if let Popup::Menu { submenu, .. } = &mut self.popup
                            && !children.is_empty()
                        {
                            self.menu_index = children
                                .iter()
                                .position(|(_, choice)| choice.enabled())
                                .map(|i| i + 1);
                            *submenu = Some(children);
                        }
                    }
                    Choice::Send(cmd) => return self.send(cmd),
                    Choice::Edit(id) => {
                        let name = player_desktop::library::playlist_name(&self.state, id);
                        self.popup = Popup::Name(id, name.into());
                        return operation::focus("name").chain(operation::select_all("name"));
                    }
                    Choice::Confirm(prompt, cmd) => self.popup = Popup::Confirm(prompt, cmd),
                    Choice::Files | Choice::Folder => {
                        let folder = matches!(choice, Choice::Folder);
                        if choose_target {
                            self.popup = Popup::Import(folder);
                        } else {
                            if let Popup::Menu {
                                kind: Menu::Context(Some(_)),
                                source: Some(list),
                                ..
                            } = self.popup
                            {
                                self.player.send(Command::Open(Some(list)));
                            }
                            return self.pick(folder);
                        }
                    }
                }
            }
            Message::ImportTo(id, folder) => {
                self.player.send(Command::Open(Some(id)));
                return self.pick(folder);
            }
            Message::Name(value) => {
                if let Popup::Name(_, name) = &mut self.popup {
                    *name = value;
                }
            }
            Message::Confirm => {
                let cmd = match &self.popup {
                    Popup::Name(_, v) if v.trim().is_empty() => return Task::none(),
                    Popup::Name(Some(id), v) => Command::Rename(*id, v.clone()),
                    Popup::Name(None, v) => Command::Create(v.clone()),
                    Popup::Confirm(_, cmd) => cmd.clone(),
                    _ => return Task::none(),
                };
                return self.send(cmd);
            }
            Message::LyricsWheel(delta) | Message::VolumeWheel(delta) => {
                let now = Instant::now();
                let y = match delta {
                    mouse::ScrollDelta::Lines { y, .. } if self.wheel.accept(y) => y * 60.,
                    mouse::ScrollDelta::Pixels { y, .. } => y,
                    _ => return Task::none(),
                };
                if y == 0. {
                    return Task::none();
                }
                if matches!(msg, Message::VolumeWheel(_)) {
                    return self.update(Message::AdjustVolume(if y > 0. {
                        VolumeKey::Up
                    } else {
                        VolumeKey::Down
                    }));
                }
                self.lyric_scroll.wheel(-y, now);
                self.animate_lyrics = true;
                return self.follow();
            }
            Message::LyricsFrame(now) => {
                self.animate_lyrics = self.lyric_scroll.step(self.state.line, now);
                return self.follow();
            }
            Message::LyricsSeek(i) => {
                if let Some(line) = self.state.lyrics.get(i) {
                    self.lyric_scroll.reset(Some(i));
                    self.animate_lyrics = false;
                    self.player.send(Command::Seek(line.ms));
                    return self.follow();
                }
            }
            Message::Lyrics => {
                self.popup = Popup::Closed;
                self.lyrics = !self.lyrics;
                if !self.maximized {
                    return window::oldest().and_then(|id| {
                        window::position(id).then(move |pos| {
                            window::monitor_size(id).and_then(move |screen| {
                                Task::done(Message::LyricsWindow(id, pos, screen))
                            })
                        })
                    });
                }
            }
            Message::LyricsWindow(id, pos, screen) => {
                let (width, moved) = self.expansion.resize(
                    self.lyrics,
                    self.size.width,
                    pos.map(|p| p.x),
                    0.0..screen.width,
                );
                let mut tasks = vec![];
                if let (Some(mut pos), Some(x)) = (pos, moved) {
                    pos.x = x;
                    tasks.push(window::move_to(id, pos));
                }
                if width != self.size.width {
                    tasks.push(window::resize(id, Size::new(width, self.size.height)));
                }
                return Task::batch(tasks);
            }
            Message::Select(i) => {
                self.focus = None;
                if !self.library.selected(i) || self.modifiers.shift() || self.modifiers.command() {
                    self.select(i, self.modifiers.command(), self.modifiers.shift());
                }
                self.dragging = Some(i);
            }
            Message::Activate(i) => {
                if let Some(cmd) = self.library.rows.get(i).and_then(|row| row.play()) {
                    return self.send(cmd);
                }
                self.library.toggle(i, &self.state);
            }
            Message::FileDropped(id, path) => {
                return window::scale_factor(id).then(move |scale| {
                    let path = path.clone();
                    window::run(id, move |window| {
                        let point = player_desktop::drop_files::position(window, scale)
                            .map(|(x, y)| Point::new(x, y));
                        Message::ImportDrop(path, point)
                    })
                });
            }
            Message::ImportDrop(path, point) => {
                let row = self.song_at(point.unwrap_or(self.cursor)).map(|(i, _)| i);
                player_desktop::drop_files::import(
                    &self.player,
                    self.library.drop_target(row),
                    vec![path],
                );
            }
            Message::Drop(i) => {
                if let Some(from) = self.dragging.take() {
                    if from == i {
                        if !self.modifiers.command() && !self.modifiers.shift() {
                            self.select(i, false, false);
                        }
                    } else {
                        let after = self.song_at(self.cursor) == Some((i, true));
                        if let Some(cmd) = self.library.reorder(from, i, after) {
                            return self.send(cmd);
                        }
                    }
                }
            }
            Message::Release => self.dragging = None,
            Message::Scroll(y) => self.offset = y,
        }
        Task::none()
    }

    fn select(&mut self, i: usize, ctrl: bool, shift: bool) {
        self.library.select(i, ctrl, shift);
        self.open_source();
    }
    fn open_source(&self) {
        if self.state.playlist != self.library.source() {
            self.player.send(Command::Open(self.library.source()));
        }
    }
    fn pick(&mut self, folder: bool) -> Task<Message> {
        self.popup = Popup::Closed;
        let dialog = rfd::FileDialog::new();
        let files = if folder {
            dialog.pick_folder().map(|p| vec![p])
        } else {
            dialog
                .add_filter("音频文件", player_core::AUDIO_EXTENSIONS)
                .pick_files()
        };
        files.map_or_else(Task::none, |files| {
            self.send(Command::ImportTo(self.library.source(), files))
        })
    }
}
fn same_cover(next: &Snapshot, prev: &Snapshot) -> bool {
    match (&next.cover, &prev.cover) {
        (Some(a), Some(b)) => Arc::ptr_eq(a, b),
        (None, None) => true,
        _ => false,
    }
}
