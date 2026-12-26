use super::{button, dialogs, gtk, label, set_icon};
use gtk::{
    Orientation::{Horizontal, Vertical},
    gdk, glib,
    prelude::*,
};
use player_core::{Command, Player, Snapshot, clock};
use player_desktop::library::{Library, Menu};
use std::sync::Arc;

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
    let start_time = std::cell::Cell::new(None);
    marquee.add_tick_callback(move |scroll, frame| {
        let adjust = scroll.hadjustment();
        let distance = adjust.upper() - adjust.page_size();
        if distance <= 0. {
            start_time.set(None);
        } else {
            let now = frame.frame_time();
            let start = start_time.get().unwrap_or(now);
            start_time.set(Some(start));
            let cycle = distance + 36.;
            let t = ((now - start) as f64 * 0.000026) % (2. * cycle);
            adjust.set_value((cycle - (t - cycle).abs() - 18.).clamp(0., distance));
        }
        glib::ControlFlow::Continue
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
    seek.set_focusable(false);
    seek.set_hexpand(true);
    seek.set_tooltip_text(Some("播放进度"));
    let controller = player.clone();
    seek.connect_change_value(move |_, _, value| {
        controller.send(Command::Seek(value as u64));
        glib::Propagation::Proceed
    });
    details.append(&progress);
    grid.attach(&details, 1, 0, 1, 1);
    root.append(&grid);

    let controls = gtk::Box::new(Horizontal, 0);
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
    let volume = gtk::Scale::with_range(Horizontal, 0., 100., 1.);
    volume.add_css_class("volume");
    volume.set_margin_start(2);
    let controller = player.clone();
    volume.connect_change_value(move |_, _, value| {
        controller.send(Command::Volume(value.clamp(0., 100.) as u8));
        glib::Propagation::Proceed
    });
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
                progress.remove(&seek);
            }
            if compact {
                grid.add_css_class("compact");
                grid.attach(&controls, 0, 1, 2, 1);
                progress.attach(&seek, 0, 0, 3, 1);
                progress.attach(&start, 0, 1, 1, 1);
                progress.attach(&end, 2, 1, 1, 1);
                start.set_hexpand(true);
            } else {
                grid.remove_css_class("compact");
                details.append(&controls);
                progress.attach(&start, 0, 0, 1, 1);
                progress.attach(&seek, 1, 0, 1, 1);
                progress.attach(&end, 2, 0, 1, 1);
                start.set_hexpand(false);
            }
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
        if restyle {
            for (btn, name) in [(&previous, "previous"), (&next, "next"), (&stop, "stop")] {
                set_icon(btn, theme, name, 22);
            }
        }
        let t = player_desktop::transport::Transport::from(state);
        if restyle || last.is_none_or(|old| old.mode != state.mode) {
            set_icon(&mode, theme, t.mode.icon, 22);
            mode.set_tooltip_text(Some(t.mode.label));
        }
        if restyle || last.is_none_or(|old| old.playback != state.playback) {
            set_icon(&toggle, theme, t.toggle.icon, if compact { 26 } else { 30 });
            toggle.set_tooltip_text(Some(t.toggle.label));
        }
        if restyle || last.is_none_or(|old| old.volume != state.volume) {
            set_icon(&mute, theme, t.mute.icon, 20);
            mute.set_tooltip_text(Some(t.mute.label));
            volume.set_value(state.volume as f64);
            volume.set_tooltip_text(Some(&format!("{}%", state.volume)));
        }
        let current = state.current.as_ref();
        title.set_label(current.map_or("欢迎使用", |t| &t.title));
        artist.set_label(current.map_or("本地音乐", |t| {
            if t.artist.is_empty() {
                "未知歌手"
            } else {
                &t.artist
            }
        }));
        album.set_label(current.map_or("", |t| &t.album));
        let new_cover = match (last.map(|s| &s.cover), &state.cover) {
            (Some(Some(a)), Some(b)) => !Arc::ptr_eq(a, b),
            (Some(None), None) => false,
            _ => true,
        };
        if restyle || new_cover {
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
        start.set_label(&clock(state.position_ms));
        end.set_label(&if state.duration_ms == 0 {
            "--:--".into()
        } else {
            clock(state.duration_ms)
        });
        seek.set_range(0., state.duration_ms.max(1) as f64);
        seek.set_sensitive(state.duration_ms != 0);
        seek.set_value(state.position_ms as f64);
    }
}
