mod frame;
mod navigation;
mod player;
mod skin;
mod tree;
mod view;

use iced::{
    Point, Size, Subscription, Task, event,
    keyboard::{self, Key, Modifiers, key::Named},
    mouse, time,
    widget::{image, operation},
    window,
};
use player_core::{Command, Player, PlaylistId, Snapshot};
use player_desktop::{
    Tray, TrayEvent,
    library::{Choice, Library, Menu},
};
use skin::Art;
use std::{
    sync::{Arc, mpsc},
    time::{Duration, Instant},
};

const LINE_HEIGHT: f32 = 46.;
fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let (w, h, maximized) = player.snapshot().window_size;
    iced::application(move || App::new(player.clone()), App::update, App::view)
        .title("MusicPlayer · iced")
        .window(window::Settings {
            size: Size::new(w as f32, h as f32),
            maximized,
            decorations: false,
            exit_on_close_request: false,
            min_size: Some(Size::new(340., 400.)),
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
    Window(window::Id, Option<Point>),
    Monitor(Size),
    Search,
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
    Menu(Menu, Point),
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
    search: bool,
    popup: Popup,
    focus: Option<navigation::Target>,
    menu_index: Option<usize>,
    art: Art,
    library: Library,
    dragging: Option<usize>,
    modifiers: Modifiers,
    cursor: Point,
    window: Option<(window::Id, Option<Point>)>,
    screen: Option<Size>,
    offset: f32,
    size: Size,
    maximized: bool,
    lyrics: bool,
    width_growth: f32,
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
        library.rebuild(&state);
        Self {
            player,
            tray,
            tray_events,
            hidden: false,
            query: state.query.clone(),
            search: false,
            popup: Popup::Closed,
            focus: None,
            menu_index: None,
            art: Art::new(&state),
            library,
            state,
            dragging: None,
            modifiers: Modifiers::default(),
            cursor: Point::ORIGIN,
            window: None,
            screen: None,
            offset: 0.,
            size: Size::new(w as f32, h as f32),
            maximized,
            lyrics: false,
            width_growth: 0.,
            seek: None,
            title_start: Instant::now(),
        }
    }
    fn subscription(&self) -> Subscription<Message> {
        use iced::Event;
        Subscription::batch([
            time::every(Duration::from_millis(150)).map(|_| Message::Tick),
            event::listen_with(|event, status, id| match event {
                Event::Window(window::Event::Opened { position, .. }) => {
                    Some(Message::Window(id, position))
                }
                Event::Window(window::Event::Moved(position)) => {
                    Some(Message::Window(id, Some(position)))
                }
                Event::Mouse(mouse::Event::ButtonPressed(mouse::Button::Right))
                | Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left))
                    if status == event::Status::Captured =>
                {
                    Some(Message::MenuAnchor)
                }
                Event::Mouse(mouse::Event::CursorMoved { position }) => {
                    Some(Message::Cursor(position))
                }
                Event::Window(window::Event::FileDropped(file)) => {
                    Some(Message::Send(Command::Import(vec![file])))
                }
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
            }),
        ])
    }

    fn send(&mut self, cmd: Command) -> Task<Message> {
        let reset = matches!(
            cmd,
            Command::Open(_)
                | Command::Search(_)
                | Command::Remove(_)
                | Command::MoveTo(..)
                | Command::Create(_)
                | Command::Delete(_)
                | Command::Group(_)
        );
        if let Command::Search(ref q) = cmd {
            self.query = q.clone();
        }
        if reset {
            self.library.clear();
        }
        self.popup = Popup::Closed;
        self.player.send(cmd);
        if reset {
            self.offset = 0.;
            return operation::scroll_to("library", operation::AbsoluteOffset::<f32>::default());
        }
        Task::none()
    }

    fn key(&mut self, key: Key, mods: Modifiers) -> Task<Message> {
        if let Some(task) = self.navigation(&key, mods) {
            return task;
        }
        if key == Key::Named(Named::Escape) {
            self.menu_index = None;
            self.focus = None;
            if matches!(self.popup, Popup::Closed) {
                if self.search {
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
            Key::Named(Named::Space) => self.send(Command::Toggle),
            Key::Named(Named::ArrowLeft) if mods.command() => self.send(Command::Previous),
            Key::Named(Named::ArrowRight) if mods.command() => self.send(Command::Next),
            Key::Named(Named::ArrowLeft) => {
                self.send(Command::Seek(self.state.position_ms.saturating_sub(5000)))
            }
            Key::Named(Named::ArrowRight) => self.send(Command::Seek(
                (self.state.position_ms + 5000).min(self.state.duration_ms),
            )),
            Key::Named(Named::Enter) => match self
                .library
                .rows
                .iter()
                .enumerate()
                .find(|(i, _)| self.library.selected(*i))
                .and_then(|(_, row)| row.play())
            {
                Some(cmd) => self.send(cmd),
                None => Task::none(),
            },
            Key::Named(Named::Delete) if !self.library.selection().is_empty() => {
                self.popup = Popup::Confirm(
                    "确认移除所选歌曲".into(),
                    Command::Remove(self.library.selection()),
                );
                Task::none()
            }
            Key::Character("f") if mods.command() => {
                self.focus = None;
                self.search = true;
                operation::focus("search")
            }
            Key::Character("a") if mods.command() => {
                self.library.select_all();
                Task::none()
            }
            _ => Task::none(),
        }
    }

    fn follow(&self) -> Task<Message> {
        let center =
            (self.size.height - if self.size.width >= 700. { 41. } else { 270. }).max(0.) / 2.;
        let y = (self.state.line.unwrap_or_default() as f32 * LINE_HEIGHT - center
            + LINE_HEIGHT / 2.)
            .max(0.);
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
        match msg {
            Message::Close => {
                return if self.tray.available() {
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
                if !Arc::ptr_eq(&next.tracks, &self.state.tracks)
                    || !Arc::ptr_eq(&next.tree, &self.state.tree)
                    || self.state.query != next.query
                    || self.state.playlist != next.playlist
                    || self.state.playing_list != next.playing_list
                    || self.state.current.as_ref().map(|t| t.id)
                        != next.current.as_ref().map(|t| t.id)
                    || self.state.grouping != next.grouping
                {
                    self.library.rebuild(&next);
                    self.offset = self
                        .offset
                        .min((self.library.rows.len() as f32 * 40.).max(0.));
                }
                let follow = self.lyrics
                    && (next.line != self.state.line
                        || !Arc::ptr_eq(&next.lyrics, &self.state.lyrics));
                self.state = next;
                if follow {
                    return self.follow();
                }
            }
            Message::Slider(value) => self.seek = Some(value),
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
                if let Popup::Menu(_, point) = &mut self.popup {
                    *point = self.cursor;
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
                self.search = !self.search;
                if self.search {
                    self.focus = None;
                    return operation::focus("search");
                }
                if !self.query.is_empty() {
                    return self.send(Command::Search(String::new()));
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
                self.popup = Popup::Menu(menu, pos);
            }
            Message::Choose(choice) => {
                let choose_target = matches!(self.popup, Popup::Menu(Menu::Import, _))
                    && self.state.playlist.is_some()
                    && self.state.playlists.len() > 1;
                match choice {
                    Choice::Send(cmd) => return self.send(cmd),
                    Choice::Edit(id) => {
                        let name = self
                            .state
                            .playlists
                            .iter()
                            .find(|p| Some(p.id) == id)
                            .map(|p| p.name.clone())
                            .unwrap_or_default();
                        self.popup = Popup::Name(id, name);
                        return operation::focus("name");
                    }
                    Choice::Confirm(prompt, cmd) => self.popup = Popup::Confirm(prompt, cmd),
                    Choice::Files | Choice::Folder => {
                        let folder = matches!(choice, Choice::Folder);
                        if choose_target {
                            self.popup = Popup::Import(folder);
                        } else {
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
            Message::Window(id, position) => {
                self.window = Some((id, position));
                return window::monitor_size(id)
                    .and_then(|size| Task::done(Message::Monitor(size)));
            }
            Message::Monitor(size) => self.screen = Some(size),
            Message::Lyrics => {
                self.popup = Popup::Closed;
                self.lyrics = !self.lyrics;
                let mut tasks = vec![];
                if self.lyrics {
                    tasks.push(self.follow());
                }
                if !self.maximized
                    && let Some((id, pos)) = self.window
                    && let Some(screen) = self.screen
                    && screen.width >= 700.
                {
                    let delta = if self.lyrics {
                        self.width_growth = (screen.width - self.size.width).clamp(0., 360.);
                        self.width_growth
                    } else if self.size.width >= 700. {
                        -self.width_growth
                    } else {
                        0.
                    };
                    if delta != 0. {
                        let target = Size::new(self.size.width + delta, self.size.height);
                        if let Some(mut pos) = pos
                            && pos.x >= 0.
                            && pos.x < screen.width
                            && pos.x + target.width > screen.width
                        {
                            pos.x = screen.width - target.width;
                            tasks.push(window::move_to(id, pos));
                        }
                        tasks.push(window::resize(id, target));
                    }
                }
                return Task::batch(tasks);
            }
            Message::Select(i) => {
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
            Message::Drop(i) => {
                if let Some(from) = self.dragging.take() {
                    if from == i {
                        if !self.modifiers.command() && !self.modifiers.shift() {
                            self.select(i, false, false);
                        }
                    } else if let Some(cmd) = self.library.reorder(from, i, false) {
                        self.player.send(Command::Open(self.library.source()));
                        return self.send(cmd);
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
            dialog.pick_files()
        };
        files.map_or_else(Task::none, |files| self.send(Command::Import(files)))
    }
}
fn same_cover(next: &Snapshot, prev: &Snapshot) -> bool {
    match (&next.cover, &prev.cover) {
        (Some(a), Some(b)) => Arc::ptr_eq(a, b),
        (None, None) => true,
        _ => false,
    }
}
