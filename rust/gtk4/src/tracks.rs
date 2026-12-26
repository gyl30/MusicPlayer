use super::{dialogs, gtk, icon, label};
use gtk::{gdk, prelude::*};
use player_core::{Command, Grouping, Player, Snapshot, TrackId};
use player_desktop::library::{Library, Menu, Row};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
    sync::Arc,
};

#[derive(Clone)]
pub struct Tracks {
    items: gtk::StringList,
    columns: Rc<Cell<bool>>,
    selection: gtk::MultiSelection,
    state: Rc<RefCell<Snapshot>>,
    library: Rc<RefCell<Library>>,
}

impl Tracks {
    pub fn new() -> Self {
        let items = gtk::StringList::new(&[]);
        Self {
            selection: gtk::MultiSelection::new(Some(items.clone())),
            items,
            columns: Rc::default(),
            state: Rc::default(),
            library: Rc::default(),
        }
    }

    pub fn view(&self, player: &Player) -> gtk::ListView {
        let factory = gtk::SignalListItemFactory::new();
        let tracks = self.clone();
        let playback = player.clone();
        factory.connect_bind(move |_, item| {
            let index = item.position() as usize;
            let state = tracks.state.borrow();
            let model = tracks.library.borrow();
            let row = &model.rows[index];
            let widget = if row.track.is_some() {
                song(&state, row, tracks.columns.get())
            } else {
                branch(&state, row)
            };
            if index % 2 == 0 {
                widget.add_css_class("even");
            }
            let click = gtk::GestureClick::builder().button(0).build();
            let tracks = tracks.clone();
            let model = tracks.clone();
            let player = playback.clone();
            let controller = player.clone();
            let list = row.list;
            let expandable = row.expandable;
            click.connect_pressed(move |g, count, x, y| {
                if let Some(id) = list
                    && player.snapshot().playlist != list
                {
                    player.send(Command::Open(Some(id)));
                }
                if g.current_button() == 3 {
                    // GTK 更新选择时可能回收这一行，必须先计算菜单坐标。
                    model.sync_selection(index);
                    dialogs::menu(
                        &g.widget().unwrap(),
                        &player,
                        &model.library.borrow(),
                        Menu::Context(Some(index)),
                        x,
                        y,
                    );
                    g.set_state(gtk::EventSequenceState::Claimed);
                    if !model.selection.is_selected(index as u32) {
                        model.selection.select_item(index as u32, true);
                    }
                } else if g.current_button() == 1
                    && count == 1
                    && expandable
                    && (x < 20. || list.is_none())
                {
                    g.set_state(gtk::EventSequenceState::Claimed);
                    model.toggle(index);
                }
            });
            widget.add_controller(click);
            if list.is_some() && state.query.is_empty() {
                if row.track.is_some() {
                    let drag = gtk::DragSource::builder()
                        .actions(gdk::DragAction::MOVE)
                        .build();
                    drag.connect_prepare(move |_, _, _| {
                        Some(gdk::ContentProvider::for_value(&(index as u32).to_value()))
                    });
                    widget.add_controller(drag);
                }
                let drop = gtk::DropTarget::new(u32::static_type(), gdk::DragAction::MOVE);
                drop.connect_drop(move |target, value, _, y| {
                    let Ok(from) = value.get::<u32>() else {
                        return false;
                    };
                    let from = from as usize;
                    tracks.sync_selection(from);
                    let lib = tracks.library.borrow();
                    let Some(command) = lib.reorder(
                        from,
                        index,
                        y > f64::from(target.widget().unwrap().height()) / 2.,
                    ) else {
                        return false;
                    };
                    if let Some(source) = lib.rows[from].list {
                        controller.send(Command::Open(Some(source)));
                        controller.send(command);
                        return true;
                    }
                    false
                });
                widget.add_controller(drop);
            }
            item.set_child(Some(&widget));
        });
        let view = gtk::ListView::new(Some(self.selection.clone()), Some(factory));
        let tracks = self.clone();
        let playback = player.clone();
        view.connect_activate(move |_, index| {
            let i = index as usize;
            let command = tracks.library.borrow().rows.get(i).and_then(Row::play);
            if let Some(command) = command {
                playback.send(command);
            } else {
                tracks.toggle(i);
            }
        });
        let menu = gtk::GestureClick::builder().button(3).build();
        let tracks = self.clone();
        let player = player.clone();
        menu.connect_pressed(move |g, _, x, y| {
            dialogs::menu(
                &g.widget().unwrap(),
                &player,
                &tracks.library.borrow(),
                Menu::Context(None),
                x,
                y,
            );
        });
        view.add_controller(menu);
        view
    }

    fn sync_selection(&self, index: usize) {
        let selected = self.selection.selection();
        let mut model = self.library.borrow_mut();
        model.clear();
        model.select(index, false, false);
        let source = model.source();
        if selected.contains(index as u32)
            && model.rows.get(index).is_some_and(|r| r.track.is_some())
        {
            for n in 0..selected.size() as u32 {
                let i = selected.nth(n) as usize;
                if i != index
                    && model
                        .rows
                        .get(i)
                        .is_some_and(|r| r.list == source && r.track.is_some())
                {
                    model.select(i, true, false);
                }
            }
        }
    }

    pub fn ids(&self) -> Vec<TrackId> {
        let selected = self.selection.selection();
        if selected.size() == 0 {
            return Vec::new();
        }
        let state = self.state.borrow();
        let library = self.library.borrow();
        (0..selected.size() as u32)
            .filter_map(|i| library.rows.get(selected.nth(i) as usize))
            .filter(|row| row.list == state.playlist)
            .filter_map(|r| r.track)
            .collect()
    }

    fn toggle(&self, index: usize) {
        self.library
            .borrow_mut()
            .toggle(index, &self.state.borrow());
        self.replace();
    }

    fn replace(&self) {
        let model = self.library.borrow();
        let titles = model
            .rows
            .iter()
            .map(|row| row.title.as_str())
            .collect::<Vec<_>>();
        self.items.splice(0, self.items.n_items(), &titles);
    }

    pub fn update(&self, state: &Snapshot, columns: bool) -> Option<&'static str> {
        let old = self.state.borrow();
        let changed = !Arc::ptr_eq(&old.tracks, &state.tracks)
            || !Arc::ptr_eq(&old.tree, &state.tree)
            || old.playlist != state.playlist
            || old.grouping != state.grouping
            || old.query != state.query;
        let old_id = old.current.as_ref().map(|t| t.id);
        let new_id = state.current.as_ref().map(|t| t.id);
        let redraw = self.columns.replace(columns) != columns
            || old_id != new_id
            || old.theme != state.theme
            || old.playing_list != state.playing_list;
        drop(old);
        if changed || redraw {
            let selected = self
                .ids()
                .into_iter()
                .collect::<std::collections::HashSet<_>>();
            self.state.replace(state.clone());
            self.library.borrow_mut().rebuild(state);
            self.replace();
            for (index, row) in self.library.borrow().rows.iter().enumerate() {
                if row.list == state.playlist && row.track.is_some_and(|id| selected.contains(&id))
                {
                    self.selection.select_item(index as u32, false);
                }
            }
        }
        self.library.borrow().empty_hint(state)
    }
}

fn branch(state: &Snapshot, row: &Row) -> gtk::Box {
    let widget = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    widget.add_css_class("branch");
    let arrow = icon(
        state.theme,
        if row.expanded {
            "chevron-down"
        } else {
            "chevron-right"
        },
        18,
    );
    if !row.expandable {
        arrow.set_opacity(0.);
    }
    widget.append(&arrow);
    let name = label("name");
    name.set_label(&row.title);
    name.set_hexpand(true);
    widget.append(&name);
    widget
}
fn song(state: &Snapshot, row: &Row, columns: bool) -> gtk::Box {
    let widget = gtk::Box::new(gtk::Orientation::Horizontal, 10);
    widget.add_css_class("song");
    if row.list.is_some() || state.grouping != Grouping::None {
        widget.add_css_class("child");
    }
    if (row.list.is_none() || row.list == state.playing_list)
        && state
            .current
            .as_ref()
            .is_some_and(|t| Some(t.id) == row.track)
    {
        widget.add_css_class("active");
    }
    let title = label("name");
    title.set_label(&row.title);
    let time = gtk::Label::new(Some(&row.duration));
    time.set_hexpand(!columns);
    time.set_xalign(1.);
    let details = gtk::Box::new(gtk::Orientation::Horizontal, 10);
    let fields = if columns {
        let content = gtk::Box::new(gtk::Orientation::Horizontal, 12);
        content.set_hexpand(true);
        content.set_homogeneous(true);
        details.set_homogeneous(true);
        content.append(&title);
        content.append(&details);
        widget.append(&content);
        time.set_width_chars(6);
        &details
    } else {
        widget.append(&title);
        &widget
    };
    if row.list.is_some() || state.grouping != Grouping::Artist {
        let artist = label("artist-name");
        artist.set_label(&row.artist);
        fields.append(&artist);
    }
    if columns && (row.list.is_some() || state.grouping != Grouping::Album) {
        let album = label("artist-name");
        album.set_label(&row.album);
        fields.append(&album);
    }
    widget.append(&time);
    widget
}
