#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod dialogs;
mod frame;
mod lyrics;
mod tracks;
mod transport;

use gtk::{
    Orientation::{Horizontal, Vertical},
    gdk, gio, glib, pango,
    prelude::*,
};
use gtk4 as gtk;
use player_core::{Command, Player, Snapshot, Theme};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
    sync::Arc,
};

fn main() -> anyhow::Result<()> {
    let player = Player::new()?;
    let app = gtk::Application::builder()
        .application_id("io.github.gyl30.musicplayer.gtk4")
        .flags(gio::ApplicationFlags::NON_UNIQUE)
        .build();
    app.connect_activate(move |app| build(app, &player));
    app.run_with_args::<&str>(&[]);
    Ok(())
}

fn label(class: &str) -> gtk::Label {
    let label = gtk::Label::builder()
        .xalign(0.)
        .ellipsize(pango::EllipsizeMode::End)
        .build();
    label.add_css_class(class);
    label
}

fn button(text: &str, clicked: impl Fn(&gtk::Button) + 'static) -> gtk::Button {
    let button = gtk::Button::new();
    button.set_tooltip_text(Some(text));
    button.connect_clicked(clicked);
    button
}

fn icon(theme: Theme, name: &str, size: i32) -> gtk::Image {
    let data = player_desktop::icon_png(theme, name, (size * 2) as u32);
    let image = gtk::Image::new();
    image.set_halign(gtk::Align::Center);
    image.set_valign(gtk::Align::Center);
    if let Ok(texture) = gdk::Texture::from_bytes(&glib::Bytes::from(data.as_slice())) {
        image.set_paintable(Some(&texture));
    }
    image.set_pixel_size(size);
    image
}

fn set_icon(button: &impl IsA<gtk::Button>, theme: Theme, name: &str, size: i32) {
    button.set_child(Some(&icon(theme, name, size)));
}

fn build(app: &gtk::Application, player: &Player) {
    use player_desktop::library::{Library, Menu};
    let (width, height, maximized) = player.snapshot().window_size;
    let window = gtk::ApplicationWindow::builder()
        .application(app)
        .title(player_desktop::WINDOW_TITLE)
        .decorated(false)
        .width_request(340)
        .height_request(400)
        .default_width(width.max(340) as i32)
        .default_height(height.max(400) as i32)
        .maximized(maximized)
        .build();
    let css = gtk::CssProvider::new();
    css.load_from_data(include_str!("style.css"));
    gtk::style_context_add_provider_for_display(
        &gtk::prelude::WidgetExt::display(&window),
        &css,
        gtk::STYLE_PROVIDER_PRIORITY_APPLICATION,
    );
    let root = gtk::Box::new(Vertical, 0);
    root.add_css_class("panel");
    window.set_child(Some(&root));
    let mut tint = frame::background(&root, &player.snapshot());
    let (title_handle, caption) = frame::mount(&root, &window);
    let content = gtk::Box::new(Horizontal, 0);
    content.set_vexpand(true);
    let left = gtk::Box::new(Vertical, 0);
    left.add_css_class("left");
    left.set_hexpand(true);
    content.append(&left);
    let viewport = gtk::ScrolledWindow::builder()
        .child(&content)
        .hexpand(true)
        .hscrollbar_policy(gtk::PolicyType::External)
        .vscrollbar_policy(gtk::PolicyType::Never)
        .build();
    root.append(&viewport);
    let mut transport = transport::mount(&left, player);
    let tools = gtk::Box::new(Horizontal, 6);
    tools.add_css_class("tools");
    left.append(&tools);
    let library = gtk::Button::with_label("音乐库");
    let playlists = gtk::Button::with_label("歌单");
    for tab in [&library, &playlists] {
        tab.add_css_class("tab");
        tools.append(tab);
    }
    let controller = player.clone();
    library.connect_clicked(move |_| controller.send(Command::Open(None)));
    let controller = player.clone();
    let last_list = std::rc::Rc::new(std::cell::Cell::new(None));
    let active = last_list.clone();
    playlists.connect_clicked(move |_| {
        let state = controller.snapshot();
        if let Some(p) = state
            .playlists
            .iter()
            .find(|p| Some(p.id) == active.get())
            .or_else(|| state.playlists.first())
        {
            controller.send(Command::Open(Some(p.id)));
        }
    });
    let search = gtk::SearchEntry::builder()
        .placeholder_text("搜索歌曲（Esc 关闭）")
        .hexpand(true)
        .visible(false)
        .build();
    let controller = player.clone();
    search
        .connect_search_changed(move |input| controller.send(Command::Search(input.text().into())));
    let submitted = Rc::new(Cell::new(false));
    let pending = submitted.clone();
    search.connect_changed(move |_| pending.set(false));
    let pending = submitted.clone();
    let controller = player.clone();
    search.connect_activate(move |input| {
        pending.set(true);
        controller.send(Command::Search(input.text().into()));
    });
    let entry = search.clone();
    let find = button("搜索歌曲 (Ctrl+F)", move |_| {
        if entry.is_visible() {
            entry.set_text("");
            entry.hide();
        } else {
            entry.show();
            entry.grab_focus();
        }
    });
    find.set_hexpand(true);
    find.set_halign(gtk::Align::End);
    let open_menu = |title, menu: Menu| {
        let player = player.clone();
        button(title, move |b| {
            dialogs::menu(
                b.upcast_ref(),
                &player,
                &Library::default(),
                menu,
                0.,
                f64::from(b.height()),
            )
        })
    };
    let add = open_menu("添加音乐", Menu::Import);
    let theme = open_menu("切换主题", Menu::Theme);
    let lyrics_toggle = gtk::ToggleButton::new();
    tools.append(&find);
    tools.append(&add);
    tools.append(&lyrics_toggle);
    tools.append(&theme);
    let filter = gtk::Box::new(Horizontal, 8);
    filter.append(&search);
    let results = gtk::Label::new(None);
    results.add_css_class("hint");
    results.set_margin_bottom(8);
    filter.append(&results);
    left.append(&filter);

    let tracks = tracks::Tracks::new();
    let view = tracks.view(player);
    let scroll = gtk::ScrolledWindow::builder()
        .child(&view)
        .hexpand(true)
        .vexpand(true)
        .hscrollbar_policy(gtk::PolicyType::Never)
        .build();
    scroll.add_css_class("tracks");
    scroll.set_overlay_scrolling(false);
    let overlay = gtk::Overlay::new();
    overlay.set_child(Some(&scroll));
    let update_scroll_buttons = tracks::scroll_buttons(&overlay, &scroll);
    overlay.set_vexpand(true);
    let stack = gtk::Stack::new();
    stack.set_hhomogeneous(false);
    stack.set_vhomogeneous(false);
    stack.set_vexpand(true);
    stack.add_named(&overlay, Some("list"));
    left.append(&stack);
    let hint = gtk::Box::new(Vertical, 12);
    hint.set_halign(gtk::Align::Center);
    hint.set_valign(gtk::Align::Center);
    let empty = gtk::Label::new(None);
    empty.add_css_class("hint");
    let import = gtk::Button::with_label("添加音乐");
    import.set_halign(gtk::Align::Center);
    import.add_css_class("import");
    let add_button = add.clone();
    let entry = search.clone();
    import.connect_clicked(move |_| {
        if entry.text().trim().is_empty() {
            add_button.emit_clicked();
        } else {
            entry.set_text("");
            entry.hide();
        }
    });
    hint.append(&empty);
    hint.append(&import);
    overlay.add_overlay(&hint);
    let status = label("status");
    status.set_valign(gtk::Align::End);
    status.set_halign(gtk::Align::Center);
    status.set_visible(false);
    overlay.add_overlay(&status);
    let mut update_lyrics = lyrics::mount(&content, &stack, &lyrics_toggle, player);
    for tab in [&library, &playlists, &find] {
        let toggle = lyrics_toggle.clone();
        let weak = window.downgrade();
        tab.connect_clicked(move |_| {
            if weak.upgrade().is_some_and(|w| w.width() < 700) {
                toggle.set_active(false);
            }
        });
    }
    install_input(&window, player, &search, &tracks, &lyrics_toggle);
    let window_ref = window.downgrade();
    let player = player.clone();
    let mut last: Option<Snapshot> = None;
    let mut dimensions = (width, height, maximized);
    let mut open = false;
    let tray_window = glib::SendWeakRef::from(window.downgrade());
    let tray = player_desktop::Tray::new(move |event| {
        let weak = tray_window.clone();
        glib::idle_add_once(move || {
            use player_desktop::TrayEvent;
            let Some(window) = weak.upgrade() else {
                return;
            };
            match event {
                TrayEvent::Toggle if window.is_visible() => window.hide(),
                TrayEvent::Toggle | TrayEvent::Show => window.present(),
                TrayEvent::Quit => window.destroy(),
            }
        });
    });
    window.connect_close_request(move |window| {
        if tray.close_to_tray() {
            window.hide();
            glib::Propagation::Stop
        } else {
            glib::Propagation::Proceed
        }
    });
    let updates = player.updates();
    let toggle = lyrics_toggle.clone();
    let mut refresh = move || {
        let Some(window) = window_ref.upgrade() else {
            return glib::ControlFlow::Break;
        };
        let state = player.snapshot();
        let old = last.as_ref();
        if let Some((label, cmd)) = player_desktop::library::cleanup_prompt(old, &state) {
            let controller = player.clone();
            dialogs::ask(&window, &label, None, "移除", move |_| {
                controller.send(cmd.clone())
            });
        }
        if old.is_none_or(|s| s.analysis_hint != state.analysis_hint) {
            title_handle.set_tooltip_text(
                (!state.analysis_hint.is_empty()).then_some(&state.analysis_hint),
            );
        }
        let restyle = old.is_none_or(|s| s.theme != state.theme);
        let maximized = window.is_maximized();
        if restyle || dimensions.2 != maximized {
            caption(state.theme, maximized);
        }
        if restyle {
            root.set_css_classes(&[
                "panel",
                match state.theme {
                    Theme::Light => "light",
                    Theme::Dark => "dark",
                    Theme::Xp => "xp",
                    Theme::Mac => "mac",
                },
            ]);
            for (b, name) in [(&find, "search"), (&add, "add"), (&theme, "theme")] {
                set_icon(b, state.theme, name, 20);
            }
        }
        if restyle || state.cover_changed(old) {
            tint(&root, &state);
        }
        if old.is_some_and(|s| s.locate_request != state.locate_request) {
            search.set_text("");
            search.hide();
            if window.width() < 700 {
                lyrics_toggle.set_active(false);
            }
        }
        if old.is_none_or(|s| {
            s.query != state.query
                || s.playlist != state.playlist
                || !Arc::ptr_eq(&s.tree, &state.tree)
                || !Arc::ptr_eq(&s.tracks, &state.tracks)
        }) {
            results.set_visible(!state.query.is_empty());
            if !state.query.is_empty() {
                results.set_label(&format!("{} 首", state.result_count()));
            }
        }
        let opening = lyrics_toggle.is_active() != open;
        if restyle || opening || old.is_none_or(|s| s.lyrics.is_empty() != state.lyrics.is_empty())
        {
            open = lyrics_toggle.is_active();
            let available = !state.lyrics.is_empty();
            let control = player_desktop::transport::lyrics_button(available, open);
            set_icon(&lyrics_toggle, state.theme, control.icon, 20);
            lyrics_toggle.update_property(&[gtk::accessible::Property::Label(control.label)]);
            lyrics_toggle.set_tooltip_text(Some(player_desktop::transport::lyrics_tooltip(
                available, open,
            )));
        }
        if old.is_none_or(|s| s.playlist != state.playlist) {
            if state.playlist.is_some() {
                last_list.set(state.playlist);
                library.remove_css_class("selected");
                playlists.add_css_class("selected");
            } else {
                playlists.remove_css_class("selected");
                library.add_css_class("selected");
            }
        }
        let growth = update_lyrics(&window, &state, old);
        let width = window.width();
        let layout_width = if width == 0 {
            window.default_width()
        } else {
            width
        };
        let sidebar = if open && layout_width >= 700 { 360 } else { 0 };
        let compact = player_desktop::layout::compact((layout_width - sidebar) as f32, state.theme);
        transport(&state, old, compact);
        let list_width =
            layout_width - sidebar - 2 * player_desktop::layout::margin(state.theme) as i32;
        if list_width < 460 {
            left.add_css_class("narrow");
        } else {
            left.remove_css_class("narrow");
        }
        if !opening && width >= 340 && window.height() >= 400 {
            let (w, h, _) = dimensions;
            let size = if maximized {
                (w, h, true)
            } else {
                (
                    (width - growth).max(340) as u32,
                    window.height() as u32,
                    false,
                )
            };
            if dimensions != size {
                dimensions = size;
                player.send(Command::WindowSize(size.0, size.1, size.2));
            }
        }
        update_scroll_buttons(state.theme);
        let row_height = if list_width < 460 { 34. } else { 40. };
        if let Some(text) = tracks.update(&state, list_width >= 800, &view)
            && let Some(layout) = player_desktop::layout::Hint::fit(
                text,
                !state.query.is_empty(),
                if state.playlist.is_some() {
                    state.tree.len() as f32 * row_height
                } else {
                    0.
                },
                overlay.height() as f32,
            )
        {
            hint.set_margin_top(layout.top as i32);
            empty.set_label(layout.text);
            import.set_visible(layout.button);
            import.set_label(if state.query.is_empty() {
                "添加音乐"
            } else {
                "清空搜索"
            });
            hint.show();
        } else {
            hint.hide();
        }
        if old.is_some_and(|s| s.playlist.is_some() != state.playlist.is_some()) {
            let tab = if state.playlist.is_some() {
                &playlists
            } else {
                &library
            };
            if tab.has_focus() {
                view.grab_focus();
            }
        }
        if submitted.get() && search.text().trim() == state.query {
            submitted.set(false);
            if gtk::prelude::GtkWindowExt::focus(&window).is_some_and(|w| w.is_ancestor(&search)) {
                tracks.focus_first(&view, &player);
            }
        }
        if old.is_none_or(|s| s.status != state.status) {
            status.set_label(&state.status);
            status.set_tooltip_text(Some(&state.status));
            status.set_visible(!state.status.is_empty());
        }
        last = Some(state);
        glib::ControlFlow::Continue
    };
    if refresh().is_break() {
        return;
    }
    let refresh = Rc::new(RefCell::new(refresh));
    let queue = {
        let weak = Rc::downgrade(&refresh);
        let pending = Rc::new(Cell::new(false));
        move || {
            if pending.replace(true) {
                return;
            }
            let pending = pending.clone();
            let weak = weak.clone();
            glib::idle_add_local_once(move || {
                pending.set(false);
                if let Some(refresh) = weak.upgrade() {
                    refresh.borrow_mut()();
                }
            });
        }
    };
    for adjustment in [
        viewport.hadjustment(),
        viewport.vadjustment(),
        scroll.vadjustment(),
    ] {
        let wake = queue.clone();
        adjustment.connect_page_size_notify(move |_| wake());
    }
    let wake = queue.clone();
    scroll.vscrollbar().connect_map(move |_| wake());
    let wake = queue.clone();
    scroll.vscrollbar().connect_unmap(move |_| wake());
    let wake = queue.clone();
    window.connect_maximized_notify(move |_| wake());
    toggle.connect_toggled(move |_| queue());
    let task = glib::spawn_future_local(async move {
        while updates.recv().await.is_ok() && refresh.borrow_mut()().is_continue() {}
    });
    window.connect_destroy(move |_| task.abort());
    window.present();
}

fn file_drop(player: &Player, list: Option<player_core::PlaylistId>) -> gtk::DropTarget {
    let drop = gtk::DropTarget::new(gdk::FileList::static_type(), gdk::DragAction::COPY);
    let controller = player.clone();
    drop.connect_drop(move |_, value, _, _| {
        let Ok(files) = value.get::<gdk::FileList>() else {
            return false;
        };
        let paths = files
            .files()
            .iter()
            .filter_map(|file| file.path())
            .collect::<Vec<_>>();
        if paths.is_empty() {
            return false;
        }
        player_desktop::drop_files::import(&controller, list, paths);
        true
    });
    drop
}

fn install_input(
    window: &gtk::ApplicationWindow,
    player: &Player,
    search: &gtk::SearchEntry,
    tracks: &tracks::Tracks,
    lyrics_toggle: &gtk::ToggleButton,
) {
    window.add_controller(file_drop(player, None));
    let keys = gtk::EventControllerKey::new();
    keys.set_propagation_phase(gtk::PropagationPhase::Capture);
    let window_ref = window.downgrade();
    let search = search.clone();
    let player = player.clone();
    let tracks = tracks.clone();
    let lyrics_toggle = lyrics_toggle.clone();
    keys.connect_key_pressed(move |_, key, _, modifiers| {
        use gdk::Key;
        let Some(window) = window_ref.upgrade() else {
            return glib::Propagation::Proceed;
        };
        let focus = gtk::prelude::GtkWindowExt::focus(&window);
        if focus
            .as_ref()
            .is_some_and(|w| w.ancestor(gtk::Popover::static_type()).is_some())
        {
            return glib::Propagation::Proceed;
        }
        let ctrl = modifiers.contains(gdk::ModifierType::CONTROL_MASK);
        if key == Key::F5 {
            player.send(Command::RefreshFolders);
        } else if ctrl && key == Key::f {
            if window.width() < 700 {
                lyrics_toggle.set_active(false);
            }
            search.show();
            search.grab_focus();
            search.select_region(0, -1);
        } else if key == Key::Escape && search.is_visible() {
            search.set_text("");
            search.hide();
        } else if focus.as_ref().is_some_and(|w| w.is_ancestor(&search)) {
            return glib::Propagation::Proceed;
        } else if key == Key::z
            && modifiers & gtk::accelerator_get_default_mod_mask()
                == gdk::ModifierType::CONTROL_MASK
        {
            player.send(Command::UndoRemove);
        } else if focus.is_some_and(|w| w.is::<gtk::Scale>()) {
            return glib::Propagation::Proceed;
        } else {
            match key {
                Key::space => player.send(Command::Toggle),
                Key::Right if ctrl => player.send(Command::Next),
                Key::Left if ctrl => player.send(Command::Previous),
                Key::Right => player.send(Command::Seek(
                    player.snapshot().position_ms.saturating_add(5000),
                )),
                Key::Left => player.send(Command::Seek(
                    player.snapshot().position_ms.saturating_sub(5000),
                )),
                Key::Delete
                    if (modifiers & gtk::accelerator_get_default_mod_mask()).is_empty()
                        && (!lyrics_toggle.is_active() || window.width() >= 700) =>
                {
                    if let Some(choice) = tracks.remove_selected() {
                        dialogs::apply(&window, player.clone(), choice);
                    }
                }
                _ => return glib::Propagation::Proceed,
            }
        }
        glib::Propagation::Stop
    });
    window.add_controller(keys);
}
