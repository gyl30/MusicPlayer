use super::gtk;
use gtk::{ResponseType, gio, glib, prelude::*};
use player_core::{Command, Player, PlaylistId, TrackId};
use player_desktop::library::{Choice, Entries, Library, Menu};

fn pick(
    window: &gtk::ApplicationWindow,
    player: &Player,
    source: Option<PlaylistId>,
    folder: bool,
) {
    let action = if folder {
        gtk::FileChooserAction::SelectFolder
    } else {
        gtk::FileChooserAction::Open
    };
    let chooser = gtk::FileChooserNative::new(
        Some("添加音乐"),
        Some(window),
        action,
        Some("添加"),
        Some("取消"),
    );
    if !folder {
        let filter = gtk::FileFilter::new();
        filter.set_name(Some("音频文件"));
        for extension in player_core::AUDIO_EXTENSIONS {
            filter.add_suffix(extension);
        }
        chooser.add_filter(&filter);
    }
    chooser.set_select_multiple(true);
    let player = player.clone();
    glib::spawn_future_local(async move {
        if chooser.run_future().await == ResponseType::Accept {
            let files = chooser
                .files()
                .iter::<gio::File>()
                .filter_map(|file| file.ok()?.path())
                .collect();
            player.send(Command::ImportTo(source, files));
        }
        chooser.destroy();
    });
}

fn inherit_theme(parent: &gtk::ApplicationWindow, widget: &impl IsA<gtk::Widget>) {
    if let Some(root) = parent.child() {
        for class in root.css_classes() {
            widget.add_css_class(&class);
        }
    }
}

pub(super) fn ask(
    parent: &gtk::ApplicationWindow,
    title: &str,
    value: Option<&str>,
    accept: impl Fn(String) + 'static,
) {
    let dialog = gtk::Dialog::builder()
        .modal(true)
        .transient_for(parent)
        .title("MusicPlayer")
        .build();
    dialog.add_button("取消", ResponseType::Cancel);
    dialog.add_button("确定", ResponseType::Accept);
    let body = dialog.content_area();
    inherit_theme(parent, &body);
    body.set_spacing(12);
    let label = gtk::Label::new(Some(title));
    label.set_wrap(true);
    label.set_wrap_mode(gtk::pango::WrapMode::WordChar);
    label.set_max_width_chars(38);
    body.append(&label);
    let input = value.map(|name| {
        let input = gtk::Entry::builder()
            .text(name)
            .activates_default(true)
            .build();
        body.append(&input);
        input
    });
    dialog.set_default_response(if input.is_some() {
        ResponseType::Accept
    } else {
        ResponseType::Cancel
    });
    if let Some(entry) = &input {
        gtk::prelude::GtkWindowExt::set_focus(&dialog, Some(entry));
        entry.select_region(0, -1);
    }
    dialog.connect_response(move |d, response| {
        if response == ResponseType::Accept {
            let text = input.as_ref().map(|e| e.text().trim().to_string());
            if text.as_deref() == Some("") {
                return;
            }
            accept(text.unwrap_or_default());
        }
        d.close();
    });
    dialog.present();
}

pub fn remove(
    parent: &gtk::ApplicationWindow,
    player: Player,
    (source, ids): (Option<PlaylistId>, Vec<TrackId>),
) {
    if ids.is_empty() {
        return;
    }
    let title = player_desktop::library::removal_prompt(source, ids.len());
    ask(parent, &title, None, move |_| {
        player.send(Command::Remove(source, ids.clone()))
    });
}

pub fn menu(anchor: &gtk::Widget, player: &Player, library: &Library, menu: Menu, x: f64, y: f64) {
    let Some(window) = anchor.root().and_downcast::<gtk::ApplicationWindow>() else {
        return;
    };
    let popover = gtk::Popover::builder().has_arrow(false).build();
    // 列表项在滚动、换歌和切换歌单时可被回收，弹出菜单挂在窗口根节点。
    let Some(root) = window.child() else { return };
    let Some(point) = anchor.compute_point(&root, &gtk::graphene::Point::new(x as f32, y as f32))
    else {
        return;
    };
    popover.set_parent(&root);
    if matches!(menu, Menu::Context(_)) {
        popover.set_halign(gtk::Align::Start);
    }
    popover.set_pointing_to(Some(&gtk::gdk::Rectangle::new(
        point.x() as i32,
        point.y() as i32,
        1,
        1,
    )));
    // 窗口退出时菜单可能还开着。在取消映射时释放按钮回调持有的 Player，让核心保存会话。
    popover.connect_unmap(|p| p.set_child(gtk::Widget::NONE));
    popover.connect_closed(|p| p.unparent());
    let items = gtk::Box::new(gtk::Orientation::Vertical, 1);
    items.add_css_class("menu");
    let state = player.snapshot();
    let mut entries = library.menu(&state, menu);
    if matches!(menu, Menu::Context(Some(i)) if library.rows.get(i).is_some_and(|r| r.list.is_some() && r.id().is_some()))
    {
        entries.push((
            "重新读取歌曲信息".into(),
            Choice::Send(Command::Rescan(library.selection())),
        ));
    }
    let source = match menu {
        Menu::Context(Some(i)) => library.rows.get(i).and_then(|row| row.list),
        _ => state.playlist,
    };
    let targets = gtk::ComboBoxText::new();
    if matches!(menu, Menu::Import) && source.is_some() && state.playlists.len() > 1 {
        for p in state.playlists.iter() {
            targets.append(Some(&p.id.to_string()), &p.name);
        }
        targets.set_active_id(source.map(|v| v.to_string()).as_deref());
        items.append(&targets);
    }
    let pages = gtk::Stack::new();
    pages.set_vhomogeneous(false);
    pages.add_named(&items, Some("main"));
    let commands = Actions {
        window: &window,
        popover: &popover,
        player,
        targets,
        source,
    };
    commands.populate(&pages, &items, entries);
    let keys = gtk::EventControllerKey::new();
    keys.set_propagation_phase(gtk::PropagationPhase::Capture);
    let stack = pages.downgrade();
    keys.connect_key_pressed(move |_, key, _, _| {
        use gtk::gdk::Key;
        let Some(page) = stack.upgrade().and_then(|s| s.visible_child()) else {
            return glib::Propagation::Proceed;
        };
        let mut buttons = menu_buttons(&page);
        let target = match key {
            Key::Escape | Key::Left => buttons.find(|b| b.has_css_class("back")),
            Key::Right => buttons.find(|b| b.has_focus() && b.has_css_class("submenu")),
            Key::Home => buttons.find(|b| !b.has_css_class("back")),
            Key::End => buttons.last(),
            _ => None,
        };
        let Some(target) = target else {
            return glib::Propagation::Proceed;
        };
        if matches!(key, Key::Home | Key::End) {
            target.grab_focus();
        } else {
            target.emit_clicked();
        }
        glib::Propagation::Stop
    });
    popover.add_controller(keys);
    let scroll = gtk::ScrolledWindow::builder()
        .propagate_natural_width(true)
        .propagate_natural_height(true)
        .max_content_height((window.height() / 2).max(120))
        .hscrollbar_policy(gtk::PolicyType::Never)
        .child(&pages)
        .build();
    popover.set_child(Some(&scroll));
    glib::idle_add_local_once(move || {
        if popover.root().is_some() {
            popover.popup();
        }
    });
}

fn menu_buttons(page: &gtk::Widget) -> impl Iterator<Item = gtk::Button> {
    std::iter::successors(page.first_child(), |w| w.next_sibling())
        .filter_map(|item| item.downcast::<gtk::Button>().ok())
        .filter(|button| button.is_sensitive())
}

struct Actions<'a> {
    window: &'a gtk::ApplicationWindow,
    popover: &'a gtk::Popover,
    player: &'a Player,
    targets: gtk::ComboBoxText,
    source: Option<PlaylistId>,
}

impl Actions<'_> {
    fn populate(&self, pages: &gtk::Stack, items: &gtk::Box, entries: Entries) {
        for (text, choice) in entries {
            if matches!(choice, Choice::Separator) {
                items.append(&gtk::Separator::new(gtk::Orientation::Horizontal));
                continue;
            }
            let button = gtk::Button::new();
            let caption = super::label("caption-text");
            caption.set_max_width_chars(28);
            caption.set_label(&text);
            button.set_child(Some(&caption));
            button.set_sensitive(choice.enabled());
            items.append(&button);
            if let Choice::Submenu(children) = choice {
                caption.set_label(&format!("{text}    ›"));
                if children.is_empty() {
                    continue;
                }
                button.add_css_class("submenu");
                let submenu = gtk::Box::new(gtk::Orientation::Vertical, 1);
                submenu.add_css_class("menu");
                let back = gtk::Button::with_label("‹  返回");
                back.add_css_class("back");
                let trigger = button.downgrade();
                let stack = pages.downgrade();
                let parent = items.downgrade();
                back.connect_clicked(move |_| {
                    if let (Some(stack), Some(parent)) = (stack.upgrade(), parent.upgrade()) {
                        stack.set_visible_child(&parent);
                        if let Some(trigger) = trigger.upgrade() {
                            trigger.grab_focus();
                        }
                    }
                });
                submenu.append(&back);
                self.populate(pages, &submenu, children);
                pages.add_child(&submenu);
                let stack = pages.downgrade();
                button.connect_clicked(move |_| {
                    if let Some(stack) = stack.upgrade() {
                        stack.set_visible_child(&submenu);
                        if let Some(item) =
                            menu_buttons(submenu.upcast_ref()).find(|b| !b.has_css_class("back"))
                        {
                            item.grab_focus();
                        }
                    }
                });
            } else if choice.enabled() {
                self.bind(&button, choice);
            }
        }
    }

    fn bind(&self, button: &gtk::Button, choice: Choice) {
        let weak = self.popover.downgrade();
        let win = self.window.downgrade();
        let targets = self.targets.clone();
        let player = self.player.clone();
        let source = self.source;
        button.connect_clicked(move |_| {
            let Some(parent) = win.upgrade() else { return };
            if let Some(popover) = weak.upgrade() {
                popover.popdown();
            }
            let player = player.clone();
            let source = targets
                .active_id()
                .and_then(|id| id.parse().ok())
                .or(source);
            match choice.clone() {
                Choice::Submenu(_) | Choice::Separator | Choice::Disabled => unreachable!(),
                Choice::Send(command) => player.send(command),
                Choice::Files => pick(&parent, &player, source, false),
                Choice::Folder => pick(&parent, &player, source, true),
                Choice::Edit(id) => {
                    let state = player.snapshot();
                    let old = player_desktop::library::playlist_name(&state, id);
                    ask(
                        &parent,
                        if id.is_some() {
                            "重命名歌单"
                        } else {
                            "新建歌单"
                        },
                        Some(old),
                        move |name| {
                            player.send(match id {
                                Some(id) => Command::Rename(id, name),
                                None => Command::Create(name),
                            })
                        },
                    );
                }
                Choice::Confirm(question, command) => ask(&parent, &question, None, move |_| {
                    player.send(command.clone())
                }),
            }
        });
    }
}
