//! iced 的按钮不会自动参与 Tab 遍历。键盘和指针共用同一份动作映射。
use crate::{App, Message, Popup};
use iced::{
    Task,
    keyboard::{Key, Modifiers, key::Named},
};
use player_core::Command;
use player_desktop::library::{Choice, Menu};

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Target {
    Mode,
    Previous,
    Toggle,
    Next,
    Stop,
    Mute,
    Library,
    Playlists,
    Search,
    Add,
    Lyrics,
    Theme,
}

impl Target {
    pub fn message(self, app: &App) -> Option<Message> {
        Some(match self {
            Self::Mode => Message::Send(Command::CycleMode),
            Self::Previous => Message::Send(Command::Previous),
            Self::Toggle => Message::Send(Command::Toggle),
            Self::Next => Message::Send(Command::Next),
            Self::Stop => Message::Send(Command::Stop),
            Self::Mute => Message::Send(Command::Mute),
            Self::Library if app.state.playlist.is_some() => Message::Send(Command::Open(None)),
            Self::Playlists if app.state.playlist.is_none() => app
                .state
                .playlists
                .first()
                .map_or(Message::Choose(Choice::Edit(None)), |p| {
                    Message::Send(Command::Open(Some(p.id)))
                }),
            Self::Search => Message::Search,
            Self::Add => Message::Menu(Menu::Import),
            Self::Lyrics if app.lyrics || !app.state.lyrics.is_empty() => Message::Lyrics,
            Self::Theme => Message::Menu(Menu::Theme),
            _ => return None,
        })
    }
}

impl App {
    pub fn menu_actions(&self) -> Vec<(String, Message)> {
        match &self.popup {
            Popup::Menu(menu, _) => {
                let mut entries = self.library.menu(&self.state, *menu);
                if let Menu::Context(Some(i)) = menu
                    && let Some(cmd) = self.library.rows.get(*i).and_then(|row| row.play())
                {
                    entries.insert(0, ("播放".to_owned(), Choice::Send(cmd)));
                }
                entries
                    .into_iter()
                    .map(|(label, c)| (label, Message::Choose(c)))
                    .collect()
            }
            Popup::Import(folder) => self
                .state
                .playlists
                .iter()
                .map(|p| (p.name.clone(), Message::ImportTo(p.id, *folder)))
                .collect(),
            _ => vec![],
        }
    }

    pub fn navigation(&mut self, key: &Key, mods: Modifiers) -> Option<Task<Message>> {
        use Target::*;
        let back = mods.shift() || *key == Key::Named(Named::ArrowUp);
        let activate = matches!(key, Key::Named(Named::Enter | Named::Space));
        if matches!(self.popup, Popup::Menu(..) | Popup::Import(_)) {
            let entries = self.menu_actions();
            if !entries.is_empty()
                && matches!(
                    key,
                    Key::Named(Named::Tab | Named::ArrowUp | Named::ArrowDown)
                )
            {
                let len = entries.len();
                self.menu_index = Some(if back {
                    self.menu_index.map_or(len - 1, |i| (i + len - 1) % len)
                } else {
                    self.menu_index.map_or(0, |i| (i + 1) % len)
                });
                return Some(Task::none());
            }
            if activate && let Some((_, msg)) = entries.get(self.menu_index?) {
                self.menu_index = None;
                return Some(self.update(msg.clone()));
            }
        }
        if !matches!(self.popup, Popup::Closed) {
            return None;
        }
        if *key == Key::Named(Named::Tab) {
            let mut order = [
                Mode, Previous, Toggle, Next, Stop, Mute, Library, Playlists, Search, Add, Lyrics,
                Theme,
            ];
            if back {
                order.reverse();
            }
            let next = self
                .focus
                .and_then(|f| order.iter().position(|t| *t == f))
                .map_or(0, |i| i + 1);
            self.focus = order
                .iter()
                .copied()
                .cycle()
                .skip(next)
                .take(order.len())
                .find(|t| t.message(self).is_some());
            return Some(iced::advanced::widget::operate(
                iced::advanced::widget::operation::focusable::unfocus(),
            ));
        }
        if activate {
            let msg = self.focus?.message(self)?;
            return Some(self.update(msg));
        }
        None
    }
}
