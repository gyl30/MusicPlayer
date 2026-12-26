use super::gtk;
use gtk::{ResponseType, gio, glib, prelude::*};
use player_core::{Command, Player, TrackId};
use player_desktop::library::{Choice, Library, Menu};

pub fn pick(window: &gtk::ApplicationWindow, player: &Player, folder: bool) {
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
    chooser.set_select_multiple(true);
    let player = player.clone();
    glib::spawn_future_local(async move {
        if chooser.run_future().await == ResponseType::Accept {
            let files = chooser
                .files()
                .iter::<gio::File>()
                .filter_map(|file| file.ok()?.path())
                .collect();
            player.send(Command::Import(files));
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

fn ask(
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
    body.append(&gtk::Label::new(Some(title)));
    let input = value.map(|name| {
        let input = gtk::Entry::builder()
            .text(name)
            .max_length(120)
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

pub fn remove(parent: &gtk::ApplicationWindow, player: Player, ids: Vec<TrackId>) {
    if ids.is_empty() {
        return;
    }
    let title = if player.snapshot().playlist.is_some() {
        "从歌单移除所选歌曲？"
    } else {
        "从音乐库和所有歌单移除所选歌曲？本地文件会保留。"
    };
    ask(parent, title, None, move |_| {
        player.send(Command::Remove(ids.clone()))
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
    if matches!(menu, Menu::Context(Some(_)))
        && state.playlist.is_some()
        && !library.selection().is_empty()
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
    for (text, choice) in entries {
        let button = gtk::Button::new();
        let caption = super::label("caption-text");
        caption.set_max_width_chars(28);
        caption.set_label(&text);
        button.set_child(Some(&caption));
        let weak = popover.downgrade();
        let win = window.downgrade();
        let targets = targets.clone();
        let player = player.clone();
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
            if source != player.snapshot().playlist
                && matches!(menu, Menu::Import | Menu::Context(_))
            {
                player.send(Command::Open(source));
            }
            match choice.clone() {
                Choice::Send(command) => player.send(command),
                Choice::Files => pick(&parent, &player, false),
                Choice::Folder => pick(&parent, &player, true),
                Choice::Edit(id) => {
                    let state = player.snapshot();
                    let old = state
                        .playlists
                        .iter()
                        .find(|p| Some(p.id) == id)
                        .map_or("", |p| &p.name);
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
        items.append(&button);
    }
    let scroll = gtk::ScrolledWindow::builder()
        .propagate_natural_width(true)
        .propagate_natural_height(true)
        .max_content_height((window.height() / 2).max(120))
        .hscrollbar_policy(gtk::PolicyType::Never)
        .child(&items)
        .build();
    popover.set_child(Some(&scroll));
    glib::idle_add_local_once(move || {
        if popover.root().is_some() {
            popover.popup();
        }
    });
}
