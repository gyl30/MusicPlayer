use super::{button, dialogs, gtk, label, set_icon};
use gtk::{
    Orientation::{Horizontal, Vertical},
    gdk, glib,
    prelude::*,
};
use player_core::{Command, Player, Snapshot, clock};
use player_desktop::{
    library::{Library, Menu},
    transport::VolumeKey,
};
use std::{cell::Cell, rc::Rc};

#[derive(Clone, Copy, PartialEq)]
enum Drag {
    Idle,
    Active,
    Cancelled,
}

fn track_drag(scale: &gtk::Scale, commit: impl Fn(f64) + 'static) -> Rc<Cell<Drag>> {
    let dragging = Rc::new(Cell::new(Drag::Idle));
    let pointer = gtk::EventControllerLegacy::new();
    pointer.set_propagation_phase(gtk::PropagationPhase::Capture);
    let pressed = dragging.clone();
    pointer.connect_event(move |source, event| {
        use gdk::EventType;
        if let Some(button) = event.downcast_ref::<gdk::ButtonEvent>()
            && button.button() != gdk::BUTTON_PRIMARY
        {
            return glib::Propagation::Proceed;
        }
        match event.event_type() {
            EventType::ButtonPress | EventType::TouchBegin => pressed.set(Drag::Active),
            EventType::ButtonRelease | EventType::TouchEnd
                if pressed.replace(Drag::Idle) == Drag::Active =>
            {
                if let Some(scale) = source.widget().and_downcast::<gtk::Scale>() {
                    commit(scale.value());
                }
            }
            EventType::TouchCancel | EventType::GrabBroken => pressed.set(Drag::Idle),
            _ => {}
        }
        glib::Propagation::Proceed
    });
    scale.add_controller(pointer);
    dragging
}

fn volume_control(player: &Player) -> gtk::Scale {
    let volume = gtk::Scale::with_range(Horizontal, 0., 100., 1.);
    volume.add_css_class("volume");
    volume.set_margin_start(2);
    volume.set_focusable(true);
    volume.set_valign(gtk::Align::Center);
    volume.update_property(&[gtk::accessible::Property::Label("音量")]);
    let press = gtk::GestureClick::new();
    press.set_propagation_phase(gtk::PropagationPhase::Capture);
    press.connect_pressed(|g, _, _, _| {
        g.widget().unwrap().grab_focus();
    });
    volume.add_controller(press);

    let controller = player.clone();
    let dragging = track_drag(&volume, move |v| controller.send(Command::Volume(v as u8)));
    let controller = player.clone();
    volume.connect_change_value(move |_, _, value| {
        let value = value.clamp(0., 100.) as u8;
        controller.send(if dragging.get() == Drag::Active {
            Command::PreviewVolume(value)
        } else {
            Command::Volume(value)
        });
        glib::Propagation::Proceed
    });
    let controller = player.clone();
    let scale = volume.downgrade();
    let adjust = move |key: VolumeKey| {
        let Some(scale) = scale.upgrade() else {
            return glib::Propagation::Proceed;
        };
        let next = key.apply(scale.value() as u8);
        scale.set_value(f64::from(next));
        controller.send(Command::Volume(next));
        glib::Propagation::Stop
    };
    let keys = gtk::EventControllerKey::new();
    keys.set_propagation_phase(gtk::PropagationPhase::Capture);
    let change = adjust.clone();
    keys.connect_key_pressed(move |_, key, _, _| {
        let key = match key {
            gdk::Key::Right | gdk::Key::Up => VolumeKey::Up,
            gdk::Key::Left | gdk::Key::Down => VolumeKey::Down,
            gdk::Key::Home => VolumeKey::Home,
            gdk::Key::End => VolumeKey::End,
            _ => return glib::Propagation::Proceed,
        };
        change(key)
    });
    volume.add_controller(keys);
    let wheel = gtk::EventControllerScroll::new(
        gtk::EventControllerScrollFlags::VERTICAL | gtk::EventControllerScrollFlags::DISCRETE,
    );
    wheel.set_propagation_phase(gtk::PropagationPhase::Capture);
    wheel.connect_scroll(move |_, _, dy| {
        if dy == 0. {
            return glib::Propagation::Proceed;
        }
        adjust(if dy < 0. {
            VolumeKey::Up
        } else {
            VolumeKey::Down
        })
    });
    volume.add_controller(wheel);
    volume
}

fn seek_preview(seek: &gtk::Scale) -> gtk::Overlay {
    let overlay = gtk::Overlay::new();
    overlay.set_child(Some(seek));
    let tip = gtk::Label::builder()
        .visible(false)
        .can_target(false)
        .build();
    tip.add_css_class("status");
    tip.add_css_class("preview");
    overlay.add_overlay(&tip);
    let pointer = Rc::new(Cell::new(0));
    let x = pointer.clone();
    overlay.connect_get_child_position(move |overlay, child| {
        let (_, size) = child.preferred_size();
        let left = (x.get() - size.width() / 2).clamp(0, (overlay.width() - size.width()).max(0));
        Some(gdk::Rectangle::new(
            left,
            -size.height(),
            size.width(),
            size.height(),
        ))
    });
    let motion = gtk::EventControllerMotion::new();
    let preview = tip.clone();
    motion.connect_motion(move |event, x, _| {
        let Some(scale) = event.widget().and_downcast::<gtk::Scale>() else {
            return;
        };
        let (start, end) = scale.slider_range();
        let thumb = f64::from(end - start);
        let fraction =
            ((x - thumb / 2.) / (f64::from(scale.width()) - thumb).max(1.)).clamp(0., 1.);
        pointer.set(x.round() as i32);
        preview.set_label(&clock(
            (fraction * scale.adjustment().upper()).round() as u64
        ));
        preview.show();
        preview.queue_allocate();
    });
    let preview = tip.clone();
    seek.adjustment()
        .connect_upper_notify(move |_| preview.hide());
    motion.connect_leave(move |_| tip.hide());
    seek.add_controller(motion);
    overlay
}

pub fn mount(
    root: &gtk::Box,
    player: &Player,
) -> impl FnMut(&Snapshot, Option<&Snapshot>, bool) + use<> {
    let grid = gtk::Grid::builder().column_spacing(14).build();
    grid.add_css_class("transport");
    let art = gtk::Box::new(Horizontal, 0);
    art.set_overflow(gtk::Overflow::Hidden);
    art.add_css_class("art");
    let cover = gtk::Image::builder()
        .hexpand(true)
        .halign(gtk::Align::Center)
        .valign(gtk::Align::Center)
        .build();
    art.set_hexpand(false);
    grid.set_vexpand(false);
    art.append(&cover);
    grid.attach(&art, 0, 0, 1, 1);

    let details = gtk::Box::new(Vertical, 0);
    details.set_hexpand(true);
    let title = gtk::Label::builder().xalign(0.).build();
    title.add_css_class("song-title");
    let marquee = gtk::ScrolledWindow::builder()
        .child(&title)
        .hscrollbar_policy(gtk::PolicyType::External)
        .vscrollbar_policy(gtk::PolicyType::Never)
        .build();
    let locate = gtk::GestureClick::new();
    let controller = player.clone();
    locate.connect_pressed(move |_, count, _, _| {
        if count == 2 {
            controller.send(Command::LocateCurrent);
        }
    });
    marquee.add_controller(locate);
    let scroll = marquee.downgrade();
    let animation = Cell::new(None::<gtk::TickCallbackId>);
    marquee.hadjustment().connect_changed(move |adjust| {
        if let Some(tick) = animation.take() {
            tick.remove();
        }
        let distance = adjust.upper() - adjust.page_size();
        if distance <= 0. {
            return;
        }
        let Some(scroll) = scroll.upgrade() else {
            return;
        };
        let start_time = Cell::new(None);
        let cycle = distance + 36.;
        animation.set(Some(scroll.add_tick_callback(move |scroll, frame| {
            let now = frame.frame_time();
            let start = start_time.get().unwrap_or(now);
            start_time.set(Some(start));
            let t = ((now - start) as f64 * 0.000026) % (2. * cycle);
            scroll
                .hadjustment()
                .set_value((cycle - (t - cycle).abs() - 18.).clamp(0., distance));
            glib::ControlFlow::Continue
        })));
    });
    let artist = label("artist");
    let album = label("album");
    details.append(&marquee);
    details.append(&artist);
    details.append(&album);
    let progress = gtk::Grid::builder().column_spacing(8).build();
    let start = gtk::Label::new(None);
    start.set_xalign(0.);
    let end = gtk::Label::new(None);
    end.set_xalign(1.);
    let seek = gtk::Scale::with_range(Horizontal, 0., 1., 1000.);
    seek.add_css_class("seek");
    seek.set_focusable(false);
    seek.set_hexpand(true);
    seek.update_property(&[gtk::accessible::Property::Label("播放进度")]);
    let timeline = seek_preview(&seek);
    let controller = player.clone();
    let dragging = track_drag(&seek, move |v| controller.send(Command::Seek(v as u64)));
    let pressed = dragging.clone();
    let preview = start.clone();
    let controller = player.clone();
    seek.connect_change_value(move |scale, _, value| {
        let ms = value.clamp(0., scale.adjustment().upper()) as u64;
        match pressed.get() {
            Drag::Active => preview.set_label(&clock(ms)),
            Drag::Idle => controller.send(Command::Seek(ms)),
            Drag::Cancelled => return glib::Propagation::Stop,
        }
        glib::Propagation::Proceed
    });
    details.append(&progress);
    grid.attach(&details, 1, 0, 1, 1);
    root.append(&grid);

    let controls = gtk::Box::new(Horizontal, 0);
    controls.add_css_class("controls");
    let buttons = gtk::Box::new(Horizontal, 6);
    let spacer = gtk::Box::new(Horizontal, 0);
    controls.append(&spacer);
    controls.append(&buttons);
    let action = |text: &str, command: Command| {
        let controller = player.clone();
        button(text, move |_| controller.send(command.clone()))
    };
    let mode = action("播放模式", Command::CycleMode);
    let context = gtk::GestureClick::builder().button(3).build();
    let controller = player.clone();
    context.connect_pressed(move |g, _, x, y| {
        dialogs::menu(
            &g.widget().unwrap(),
            &controller,
            &Library::default(),
            Menu::Mode,
            x,
            y,
        );
    });
    mode.add_controller(context);
    let previous = action("上一首", Command::Previous);
    let toggle = action("播放", Command::Toggle);
    let next = action("下一首", Command::Next);
    let stop = action("停止", Command::Stop);
    toggle.add_css_class("toggle");
    for button in [&mode, &previous, &toggle, &next, &stop] {
        buttons.append(button);
    }
    let mute = action("静音", Command::Mute);
    mute.add_css_class("mute");
    mute.set_hexpand(true);
    mute.set_halign(gtk::Align::End);
    controls.append(&mute);
    let volume = volume_control(player);
    controls.append(&volume);
    let mut was_compact = None;
    move |state, last, compact| {
        let layout = was_compact != Some(compact);
        if layout {
            if let Some(old) = was_compact {
                if old {
                    grid.remove(&controls);
                } else {
                    details.remove(&controls);
                }
                progress.remove(&start);
                progress.remove(&end);
                progress.remove(&timeline);
            }
            if compact {
                grid.add_css_class("compact");
                grid.attach(&controls, 0, 1, 2, 1);
                progress.attach(&timeline, 0, 0, 3, 1);
                progress.attach(&start, 0, 1, 1, 1);
                progress.attach(&end, 2, 1, 1, 1);
                start.set_hexpand(true);
            } else {
                grid.remove_css_class("compact");
                details.append(&controls);
                progress.attach(&start, 0, 0, 1, 1);
                progress.attach(&timeline, 1, 0, 1, 1);
                progress.attach(&end, 2, 0, 1, 1);
                start.set_hexpand(false);
            }
            art.set_valign(if compact {
                gtk::Align::Start
            } else {
                gtk::Align::Fill
            });
            spacer.set_hexpand(compact);
            // 紧凑模式给音量区预留同宽空白，播放键居中。
            spacer.set_width_request(if compact { 70 } else { 0 });
            buttons.set_spacing(if compact { 2 } else { 6 });
            volume.set_width_request(if compact { 40 } else { 80 });
            let side = if compact { 104 } else { 160 };
            art.set_size_request(side, side);
            was_compact = Some(compact);
        }
        let theme = state.theme;
        let restyle = layout || last.is_none_or(|old| old.theme != theme);
        let icon_size = if compact { 18 } else { 22 };
        if restyle {
            for (btn, name) in [(&previous, "previous"), (&next, "next"), (&stop, "stop")] {
                set_icon(btn, theme, name, icon_size);
            }
        }
        let t = player_desktop::transport::Transport::from(state);
        if restyle || last.is_none_or(|old| old.mode != state.mode) {
            set_icon(&mode, theme, t.mode.icon, icon_size);
            mode.set_tooltip_text(Some(t.mode.label));
        }
        if restyle || last.is_none_or(|old| old.playback != state.playback) {
            set_icon(&toggle, theme, t.toggle.icon, if compact { 26 } else { 30 });
            toggle.set_tooltip_text(Some(t.toggle.label));
        }
        if restyle || last.is_none_or(|old| old.volume != state.volume) {
            set_icon(&mute, theme, t.mute.icon, if compact { 18 } else { 20 });
            mute.set_tooltip_text(Some(t.mute.label));
            volume.set_value(state.volume as f64);
            volume.set_tooltip_text(Some(&format!("{}%", state.volume)));
        }
        let current = state.current.as_ref();
        for (label, text) in [
            (&title, current.map_or("欢迎使用", |t| t.title.as_str())),
            (&artist, state.artist_label()),
            (&album, state.album_label.as_str()),
        ] {
            if label.label() != text {
                label.set_label(text);
                if label == &title && current.is_some() {
                    label.set_tooltip_text(Some(&format!("{text}\n双击定位当前歌曲")));
                } else {
                    label.set_tooltip_text((current.is_some() && !text.is_empty()).then_some(text));
                }
            }
        }
        if restyle || state.cover_changed(last) {
            let pixels = match (compact, state.cover.is_some()) {
                (true, true) => 104,
                (true, false) => 42,
                (false, true) => 160,
                (false, false) => 64,
            };
            let data = state
                .cover
                .clone()
                .unwrap_or_else(|| player_desktop::icon_png(theme, "song", 128));
            cover.set_pixel_size(pixels);
            let texture = gdk::Texture::from_bytes(&glib::Bytes::from(data.as_slice())).ok();
            cover.set_paintable(texture.as_ref());
        }
        end.set_label(&if state.duration_ms == 0 {
            "--:--".into()
        } else {
            clock(state.duration_ms)
        });
        seek.set_range(0., state.duration_ms.max(1) as f64);
        seek.set_sensitive(state.duration_ms != 0);
        if dragging.get() == Drag::Active
            && last.is_some_and(|old| old.current_id() != state.current_id())
        {
            dragging.set(Drag::Cancelled);
        }
        if dragging.get() != Drag::Active {
            start.set_label(&clock(state.position_ms));
            seek.set_value(state.position_ms as f64);
        }
    }
}
