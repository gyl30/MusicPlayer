use super::{button, dialogs, gtk, icon, label, set_icon};
use gtk::{gdk, glib::BoxedAnyObject, pango, prelude::*};
use player_core::{Command, Grouping, Player, PlaylistId, Snapshot, Theme, TrackId};
use player_desktop::library::{Choice, Library, ListKey, Menu, Row};
use std::{
    cell::{Cell, RefCell},
    collections::HashMap,
    rc::Rc,
};

pub fn scroll_buttons(
    overlay: &gtk::Overlay,
    scroll: &gtk::ScrolledWindow,
) -> impl Fn(Theme) + use<> {
    let make = |label, direction: f64| {
        let adjustment = scroll.vadjustment();
        let arrow = button(label, move |_| {
            adjustment.set_value(adjustment.value() + direction * adjustment.step_increment());
        });
        arrow.add_css_class("scroll-arrow");
        arrow.set_visible(false);
        arrow.set_halign(gtk::Align::End);
        arrow.set_valign(gtk::Align::End);
        overlay.add_overlay(&arrow);
        arrow
    };
    let up = make("向上滚动", -1.);
    let down = make("向下滚动", 1.);
    up.add_css_class("scroll-up");
    let scroll = scroll.clone();
    let viewport = Rc::new(Cell::new(None));
    let previous = viewport.clone();
    let weak = scroll.downgrade();
    scroll
        .vadjustment()
        .connect_value_changed(move |adjustment| {
            if let Some(scroll) = weak.upgrade()
                && let Some((size, _)) = previous.get()
                && size == (scroll.width(), scroll.height())
            {
                previous.set(Some((size, adjustment.value() <= adjustment.lower())));
            }
        });
    let scrollbar = scroll.vscrollbar();
    let last = Cell::new(None);
    move |theme| {
        // GtkListView 缩小时会尝试固定焦点行。原先位于顶部时应保留列表起点。
        let adjustment = scroll.vadjustment();
        let size = (scroll.width(), scroll.height());
        if let Some((previous, true)) = viewport.get()
            && size != previous
        {
            adjustment.set_value(adjustment.lower());
        }
        viewport.set(Some((size, adjustment.value() <= adjustment.lower())));
        let classic = matches!(theme, Theme::Xp | Theme::Mac);
        if last.replace(Some(theme)) != Some(theme) && classic {
            set_icon(&up, theme, "scroll-up", 9);
            set_icon(&down, theme, "scroll-down", 9);
            up.set_valign(if theme == Theme::Xp {
                gtk::Align::Start
            } else {
                gtk::Align::End
            });
        }
        let visible = classic && scrollbar.is_mapped();
        up.set_visible(visible);
        down.set_visible(visible);
    }
}

#[derive(Clone)]
pub struct Tracks {
    items: gtk::StringList,
    visible: Rc<RefCell<Vec<gtk::glib::WeakRef<gtk::ListItem>>>>,
    columns: Rc<Cell<bool>>,
    selection: gtk::MultiSelection,
    changed: Rc<gtk::glib::SignalHandlerId>,
    state: Rc<RefCell<Snapshot>>,
    library: Rc<RefCell<Library>>,
}

impl Tracks {
    pub fn new() -> Self {
        let items = gtk::StringList::new(&[]);
        let selection = gtk::MultiSelection::new(Some(items.clone()));
        let library = Rc::new(RefCell::new(Library::default()));
        let model = library.clone();
        let changed = selection.connect_selection_changed(move |selection, start, count| {
            let selected = selection.selection();
            let mut model = model.borrow_mut();
            let focus = (start..start + count)
                .find(|&i| selected.contains(i))
                .or_else(|| (!selected.is_empty()).then(|| selected.minimum()));
            model.clear();
            if let Some(i) = focus {
                model.select(i as usize, false, false);
                let source = model.source();
                for n in 0..selected.size() as u32 {
                    let index = selected.nth(n);
                    if index != i
                        && model
                            .rows
                            .get(index as usize)
                            .is_some_and(|row| row.list == source && row.id().is_some())
                    {
                        model.select(index as usize, true, false);
                    }
                }
            }
        });
        Self {
            selection,
            changed: Rc::new(changed),
            items,
            visible: Rc::default(),
            columns: Rc::default(),
            state: Rc::default(),
            library,
        }
    }

    pub fn view(&self, player: &Player) -> gtk::ListView {
        let factory = gtk::SignalListItemFactory::new();
        let visible = self.visible.clone();
        factory.connect_setup(move |_, item| visible.borrow_mut().push(item.downgrade()));
        let visible = self.visible.clone();
        let bindings = Rc::new(RefCell::new(HashMap::new()));
        let bound = bindings.clone();
        factory.connect_teardown(move |_, item| {
            bound.borrow_mut().remove(item);
            visible.borrow_mut().retain(|weak| weak != item);
        });
        let tracks = self.clone();
        let playback = player.clone();
        factory.connect_bind(move |_, item| {
            let index = item.position() as usize;
            let state = tracks.state.borrow();
            let model = tracks.library.borrow();
            let row = &model.rows[index];
            let value = item.item().unwrap();
            if bindings.borrow().get(item) == Some(&value)
                && let Some(widget) = item.child()
            {
                stripe(&widget, row.striped);
                return;
            }
            bindings.borrow_mut().insert(item.clone(), value.clone());
            let weak = item.downgrade();
            let position = move || {
                let item = weak.upgrade()?;
                (item.item().as_ref() == Some(&value)).then(|| item.position())
            };
            let widget = if row.id().is_some() {
                song(&state, row, tracks.columns.get())
            } else {
                branch(&state, row)
            };
            stripe(&widget, row.striped);
            let click = gtk::GestureClick::builder().button(0).build();
            let tracks = tracks.clone();
            let model = tracks.clone();
            let player = playback.clone();
            let controller = player.clone();
            let list = row.list;
            let expandable = row.expandable;
            let clicked = position.clone();
            click.connect_pressed(move |g, count, x, y| {
                let Some(index) = clicked().map(|i| i as usize) else {
                    return;
                };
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
            if list.is_some() {
                widget.add_controller(super::file_drop(&playback, list));
            }
            if let Some(list) = list
                && state.query.is_empty()
            {
                if let Some(id) = row.id() {
                    let drag = gtk::DragSource::builder()
                        .actions(gdk::DragAction::MOVE)
                        .build();
                    drag.connect_prepare(move |_, _, _| {
                        Some(gdk::ContentProvider::for_value(
                            &BoxedAnyObject::new((list, id)).to_value(),
                        ))
                    });
                    widget.add_controller(drag);
                }
                let drop =
                    gtk::DropTarget::new(BoxedAnyObject::static_type(), gdk::DragAction::MOVE);
                drop.connect_drop(move |target, value, _, y| {
                    let (Some(index), Ok(source)) = (position(), value.get::<BoxedAnyObject>())
                    else {
                        return false;
                    };
                    let Ok(source) = source.try_borrow::<(PlaylistId, TrackId)>() else {
                        return false;
                    };
                    let Some(from) = tracks
                        .library
                        .borrow()
                        .rows
                        .iter()
                        .position(|row| row.list.zip(row.id()) == Some(*source))
                    else {
                        return false;
                    };
                    tracks.sync_selection(from);
                    let lib = tracks.library.borrow();
                    let Some(command) = lib.reorder(
                        from,
                        index as usize,
                        y > f64::from(target.widget().unwrap().height()) / 2.,
                    ) else {
                        return false;
                    };
                    controller.send(command);
                    true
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
        let keys = gtk::EventControllerKey::new();
        keys.set_propagation_phase(gtk::PropagationPhase::Capture);
        let tracks = self.clone();
        keys.connect_key_pressed(move |controller, key, _, modifiers| {
            let Some(view) = controller.widget().and_downcast::<gtk::ListView>() else {
                return gtk::glib::Propagation::Proceed;
            };
            let rows = view.height() as f32 / if view.width() < 460 { 34. } else { 40. };
            let step = match key {
                gdk::Key::Page_Up => ListKey::PageUp(rows),
                gdk::Key::Page_Down => ListKey::PageDown(rows),
                _ => return gtk::glib::Propagation::Proceed,
            };
            let extend = modifiers.contains(gdk::ModifierType::SHIFT_MASK);
            let index = tracks.library.borrow_mut().navigate(step, extend);
            if let Some(index) = index {
                tracks.selection.block_signal(&tracks.changed);
                tracks.focus_row(&view, index, extend);
                tracks.selection.unblock_signal(&tracks.changed);
            }
            gtk::glib::Propagation::Stop
        });
        view.add_controller(keys);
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
        let mut model = self.library.borrow_mut();
        if !model.selected(index) {
            model.select(index, false, false);
        }
    }

    pub fn remove_selected(&self) -> Option<Choice> {
        self.library.borrow().remove_selected(&self.state.borrow())
    }

    pub fn focus_first(&self, view: &gtk::ListView, player: &Player) {
        let mut model = self.library.borrow_mut();
        let state = self.state.borrow();
        let Some(index) = model.select_first(&state) else {
            return;
        };
        if model.source() != state.playlist {
            player.send(Command::Open(model.source()));
        }
        let expanded = model.rows.len() != self.items.n_items() as usize;
        drop(model);
        if expanded {
            self.replace(&[]);
        }
        self.focus_row(view, index, false);
    }

    fn focus_row(&self, view: &gtk::ListView, index: usize, extend: bool) {
        Self::reveal(view, index, extend);
        let row = self
            .visible
            .borrow()
            .iter()
            .filter_map(|w| w.upgrade())
            .find(|item| item.position() == index as u32)
            .and_then(|item| item.child()?.parent());
        row.unwrap_or_else(|| view.clone().upcast()).grab_focus();
    }

    fn reveal(view: &gtk::ListView, index: usize, extend: bool) {
        let pos = index as u32;
        let _ = view.activate_action("list.select-item", Some(&(pos, false, extend).to_variant()));
        let _ = view.activate_action("list.scroll-to-item", Some(&pos.to_variant()));
    }

    fn toggle(&self, index: usize) {
        self.library
            .borrow_mut()
            .toggle(index, &self.state.borrow());
        self.replace(&[]);
    }

    fn replace(&self, previous: &[Row]) {
        let model = self.library.borrow();
        // 原生列表替换模型时会先清空选区，不能把这个临时状态写回。
        self.selection.block_signal(&self.changed);
        self.splice(previous, &model.rows);
        let selected = gtk::Bitset::new_empty();
        for i in 0..model.rows.len() {
            if model.selected(i) {
                selected.add(i as u32);
            }
        }
        self.selection
            .set_selection(&selected, &gtk::Bitset::new_range(0, self.items.n_items()));
        self.selection.unblock_signal(&self.changed);
    }

    fn splice(&self, previous: &[Row], rows: &[Row]) {
        let mut headers = Vec::new();
        let mut start = 0;
        for (a, b) in previous.iter().zip(rows) {
            if !a.same_content(b) {
                if a.list.is_none() || a.list != b.list || a.id().is_some() || b.id().is_some() {
                    break;
                }
                headers.push(start);
            }
            start += 1;
        }
        let suffix = previous[start..]
            .iter()
            .rev()
            .zip(rows[start..].iter().rev())
            .take_while(|(a, b)| a.same_content(b))
            .count();
        let titles = rows[start..rows.len() - suffix]
            .iter()
            .map(Row::title)
            .collect::<Vec<_>>();
        let removed = self.items.n_items() - (start + suffix) as u32;
        if removed > 0 || !titles.is_empty() {
            self.items.splice(start as u32, removed, &titles);
        }
        for i in headers {
            self.items.splice(i as u32, 1, &[rows[i].title()]);
        }
    }

    pub fn update(
        &self,
        state: &Snapshot,
        columns: bool,
        view: &gtk::ListView,
    ) -> Option<&'static str> {
        let old = self.state.borrow();
        let mut model = self.library.borrow_mut();
        let switched = old.playlist != state.playlist && model.source() != state.playlist;
        if switched {
            model.clear();
        }
        let changed = model.prepare(Some(&old), state) || switched;
        drop(model);
        let step = state.reveal_current(&old);
        let locate = old.locate_request != state.locate_request;
        let old_id = old.current.as_ref().map(|t| t.id);
        let new_id = state.current.as_ref().map(|t| t.id);
        let redraw = self.columns.replace(columns) != columns || old.theme != state.theme;
        let active = old_id != new_id || old.playing_list != state.playing_list;
        if changed || redraw {
            let reuse =
                !redraw && !active && old.query == state.query && old.grouping == state.grouping;
            drop(old);
            self.state.replace(state.clone());
            if changed {
                let mut model = self.library.borrow_mut();
                let previous = if reuse {
                    std::mem::take(&mut model.rows)
                } else {
                    Vec::new()
                };
                model.rebuild(state);
                let keep_top = !previous.is_empty()
                    && previous.len() < model.rows.len()
                    && view.vadjustment().is_some_and(|a| a.value() <= a.lower());
                drop(model);
                self.replace(&previous);
                if keep_top {
                    let _ = view.activate_action("list.scroll-to-item", Some(&0u32.to_variant()));
                }
            } else {
                let factory = view.factory();
                view.set_factory(None::<&gtk::ListItemFactory>);
                view.set_factory(factory.as_ref());
            }
        } else if active || locate || old.playlist != state.playlist {
            drop(old);
            self.state.replace(state.clone());
            let library = self.library.borrow();
            for item in self
                .visible
                .borrow()
                .iter()
                .filter_map(|weak| weak.upgrade())
            {
                if let Some(widget) = item.child() {
                    if library
                        .rows
                        .get(item.position() as usize)
                        .is_some_and(|row| row.is_current(state))
                    {
                        widget.add_css_class("active");
                    } else {
                        widget.remove_css_class("active");
                    }
                }
            }
        }
        let reveal = step
            .then(|| self.library.borrow().current_index(state))
            .flatten();
        if let Some(i) = reveal {
            if locate {
                self.focus_row(view, i, false);
            } else {
                Self::reveal(view, i, false);
            }
        }
        self.library.borrow().empty_hint(state)
    }
}

fn stripe(widget: &impl IsA<gtk::Widget>, striped: bool) {
    if striped {
        widget.add_css_class("striped");
    } else {
        widget.remove_css_class("striped");
    }
}

fn field(class: &str, text: &str, state: &Snapshot) -> gtk::Label {
    let label = label(class);
    label.set_label(text);
    let ranges = player_core::match_ranges(text, &state.query);
    if !ranges.is_empty() {
        let palette = player_desktop::theme::Palette::new(state.theme, |rgb| {
            let [_, r, g, b] = rgb.to_be_bytes();
            [r, g, b].map(|v| u16::from(v) * 257)
        });
        let [r, g, b] = palette.fg;
        let [br, bg, bb] = palette.match_background;
        let attrs = pango::AttrList::new();
        for range in ranges {
            for mut attr in [
                pango::AttrColor::new_foreground(r, g, b),
                pango::AttrColor::new_background(br, bg, bb),
            ] {
                attr.set_start_index(range.start as u32);
                attr.set_end_index(range.end as u32);
                attrs.insert(attr);
            }
        }
        label.set_attributes(Some(&attrs));
    }
    label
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
    let name = if let Some(group) = row.group_name() {
        field("name", group, state)
    } else {
        label("name")
    };
    name.set_label(row.title());
    name.set_hexpand(true);
    widget.append(&name);
    widget
}
fn song(state: &Snapshot, row: &Row, columns: bool) -> gtk::Box {
    let widget = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    widget.add_css_class("song");
    widget.set_tooltip_text(row.tooltip().as_deref());
    if row.list.is_some() || state.grouping != Grouping::None {
        widget.add_css_class("child");
    }
    if row.is_current(state) {
        widget.add_css_class("active");
    }
    let title = field("name", row.title(), state);
    let time = gtk::Label::new(Some(&row.duration));
    time.set_width_request(52);
    time.set_margin_start(12);
    time.set_xalign(1.);
    let show_artist = row.list.is_some() || state.grouping != Grouping::Artist;
    let artist = field("artist-name", row.artist(), state);
    if columns {
        let content = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        content.set_hexpand(true);
        content.set_homogeneous(true);
        let details = gtk::Box::new(gtk::Orientation::Horizontal, 0);
        details.set_homogeneous(true);
        title.set_margin_end(16);
        content.append(&title);
        content.append(&details);
        if show_artist {
            details.append(&artist);
        }
        if row.list.is_some() || state.grouping != Grouping::Album {
            artist.set_margin_end(16);
            let album = field("artist-name", row.album(), state);
            details.append(&album);
        }
        widget.append(&content);
    } else if show_artist && !row.artist().is_empty() {
        let fields = gtk::Overlay::new();
        fields.set_hexpand(true);
        fields.set_overflow(gtk::Overflow::Hidden);
        fields.set_child(Some(&title));
        fields.add_overlay(&artist);
        let first = row.artist().chars().next().unwrap();
        let prefix = if row.artist().chars().count() == 1 {
            first.to_string()
        } else {
            format!("{first}…")
        };
        fields.connect_get_child_position(move |fields, artist| {
            let width = fields.width();
            let start = title.measure(gtk::Orientation::Horizontal, -1).1 + 10;
            let min = artist.create_pango_layout(Some(&prefix)).pixel_size().0;
            let x = if width - start < min { width } else { start };
            Some(gdk::Rectangle::new(
                x,
                0,
                (width - x).max(min),
                fields.height(),
            ))
        });
        widget.append(&fields);
    } else {
        title.set_hexpand(true);
        widget.append(&title);
    }
    widget.append(&time);
    widget
}
