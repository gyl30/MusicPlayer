//! iced 的按钮不会自动参与 Tab 遍历。键盘和指针共用同一份动作映射。
use crate::{App, Message, Popup};
use iced::{
    Task,
    keyboard::{Key, Modifiers, key::Named},
};
use player_core::Command;
use player_desktop::library::{Choice, Menu};
use player_desktop::transport::VolumeKey;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Target {
    Mode,
    Previous,
    Toggle,
    Next,
    Stop,
    Mute,
    Volume,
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
            Self::Lyrics => Message::Lyrics,
            Self::Theme => Message::Menu(Menu::Theme),
            _ => return None,
        })
    }
}

impl App {
    pub fn menu_actions(&self) -> Vec<(String, Message)> {
        match &self.popup {
            Popup::Menu {
                entries, submenu, ..
            } => {
                let back = submenu
                    .is_some()
                    .then(|| ("‹ 返回".to_owned(), Message::Back));
                back.into_iter()
                    .chain(
                        submenu
                            .as_ref()
                            .unwrap_or(entries)
                            .iter()
                            .map(|(label, choice)| {
                                (label.clone(), Message::Choose(choice.clone()))
                            }),
                    )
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
        if matches!(
            self.popup,
            Popup::Menu {
                submenu: Some(_),
                ..
            }
        ) && matches!(key, Key::Named(Named::Escape | Named::ArrowLeft))
        {
            return Some(self.update(Message::Back));
        }
        if matches!(self.popup, Popup::Menu { .. } | Popup::Import(_)) {
            let entries = self.menu_actions();
            let enabled = |&i: &usize| !matches!(&entries[i].1, Message::Choose(c) if !c.enabled());
            if matches!(key, Key::Named(Named::Home | Named::End)) {
                let mut indices = (0..entries.len()).filter(enabled);
                self.menu_index = if *key == Key::Named(Named::Home) {
                    indices.next()
                } else {
                    indices.next_back()
                };
                return Some(Task::none());
            }
            if !entries.is_empty()
                && matches!(
                    key,
                    Key::Named(Named::Tab | Named::ArrowUp | Named::ArrowDown)
                )
            {
                let len = entries.len();
                let start = self.menu_index.unwrap_or(if back { 0 } else { len - 1 });
                self.menu_index = (1..=len)
                    .map(|step| {
                        if back {
                            (start + len - step) % len
                        } else {
                            (start + step) % len
                        }
                    })
                    .find(enabled);
                return Some(Task::none());
            }
            if let Some((_, msg)) = entries.get(self.menu_index?)
                && (activate
                    || (*key == Key::Named(Named::ArrowRight)
                        && matches!(msg, Message::Choose(Choice::Submenu(_)))))
            {
                self.menu_index = None;
                return Some(self.update(msg.clone()));
            }
        }
        if !matches!(self.popup, Popup::Closed) {
            return None;
        }
        if self.focus == Some(Volume) && mods.is_empty() {
            let change = match key {
                Key::Named(Named::ArrowUp | Named::ArrowRight) => Some(VolumeKey::Up),
                Key::Named(Named::ArrowDown | Named::ArrowLeft) => Some(VolumeKey::Down),
                Key::Named(Named::Home) => Some(VolumeKey::Home),
                Key::Named(Named::End) => Some(VolumeKey::End),
                _ => None,
            };
            if let Some(change) = change {
                return Some(self.update(Message::AdjustVolume(change)));
            }
        }
        if *key == Key::Named(Named::Tab) {
            let mut order = [
                Mode, Previous, Toggle, Next, Stop, Mute, Volume, Library, Playlists, Search, Add,
                Lyrics, Theme,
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
                .find(|t| *t == Volume || t.message(self).is_some());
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
