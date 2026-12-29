use super::gtk;
use gtk::{gdk, glib, pango, prelude::*};
use player_core::{Command, Player, Snapshot};
use player_desktop::lyrics::{HOLD, Motion};
use std::{cell::Cell, rc::Rc, sync::Arc, time::Instant};

// GDK X11 缓存上次请求的尺寸，用户手动缩窗后再请求相同尺寸会被忽略。
#[cfg(target_os = "linux")]
fn repeat_x11_width(window: &gtk::ApplicationWindow, width: i32) -> anyhow::Result<()> {
    use x11rb::protocol::xproto::{ConfigureWindowAux, ConnectionExt};

    let Some(surface) = window.surface().and_downcast::<gdk4_x11::X11Surface>() else {
        return Ok(());
    };
    let xid = u32::try_from(surface.xid())?;
    let pixels = u32::try_from(i64::from(width) * i64::from(surface.scale_factor()))?;
    let (connection, _) = x11rb::connect(Some(surface.display().name().as_str()))?;
    connection
        .configure_window(xid, &ConfigureWindowAux::new().width(pixels))?
        .check()?;
    Ok(())
}

fn step(
    panel: &gtk::ScrolledWindow,
    lyrics: &gtk::ListBox,
    current: Option<usize>,
    holding: bool,
    motion: &mut Option<Motion>,
) -> bool {
    let adjustment = panel.vadjustment();
    let height = adjustment.page_size();
    if height <= 180. {
        lyrics.add_css_class("short");
    } else {
        lyrics.remove_css_class("short");
    }
    let inset = |row: Option<gtk::Widget>| {
        let row_height = row.map_or(0, |row| row.allocation().height());
        ((height - f64::from(row_height)) / 2.).max(0.) as i32
    };
    let top = inset(lyrics.first_child());
    let bottom = inset(lyrics.last_child());
    if lyrics.margin_top() != top || lyrics.margin_bottom() != bottom {
        lyrics.set_margin_top(top);
        lyrics.set_margin_bottom(bottom);
        return true;
    }
    if holding {
        return false;
    }
    if let Some(row) = lyrics.row_at_index(current.unwrap_or_default() as i32) {
        let rect = row.allocation();
        let center = f64::from(top + rect.y()) + f64::from(rect.height()) / 2.;
        let now = Instant::now();
        let target = (center - height / 2.).clamp(0., (adjustment.upper() - height).max(0.));
        if (target - adjustment.value()).abs() > 0.5 {
            let value = Motion::step(motion, adjustment.value() as f32, target as f32, now, now);
            adjustment.set_value(f64::from(value));
            return true;
        }
        adjustment.set_value(target);
    }
    false
}

fn follow(
    panel: &gtk::ScrolledWindow,
    lyrics: &gtk::ListBox,
    current: Rc<Cell<Option<usize>>>,
) -> (gtk::Button, Rc<dyn Fn(bool)>) {
    let resume = gtk::Button::builder()
        .label("回到当前")
        .visible(false)
        .halign(gtk::Align::End)
        .valign(gtk::Align::End)
        .margin_end(12)
        .margin_bottom(10)
        .build();
    resume.add_css_class("import");
    // 仅在布局变化、换行或手动滚动结束时启动帧时钟。
    let active = Rc::new(Cell::new(false));
    let weak = panel.downgrade();
    let rows = lyrics.downgrade();
    let button = resume.downgrade();
    let wake = Rc::new(move || {
        let (Some(panel), Some(rows), Some(button)) =
            (weak.upgrade(), rows.upgrade(), button.upgrade())
        else {
            return;
        };
        if active.replace(true) {
            return;
        }
        let active = active.clone();
        let current = current.clone();
        let motion = std::cell::RefCell::new(None);
        panel.add_tick_callback(move |panel, _| {
            let running = step(
                panel,
                &rows,
                current.get(),
                button.is_visible(),
                &mut motion.borrow_mut(),
            );
            active.set(running);
            running.into()
        });
    });
    let layout = wake.clone();
    panel.vadjustment().connect_changed(move |_| layout());
    let timer = Rc::new(Cell::new(None::<glib::SourceId>));
    let button = resume.downgrade();
    let follow: Rc<dyn Fn(bool)> = Rc::new(move |manual| {
        if let Some(timer) = timer.take() {
            timer.remove();
        }
        let Some(button) = button.upgrade() else {
            return;
        };
        button.set_visible(manual);
        if manual {
            let wake = wake.clone();
            let button = button.downgrade();
            let pending = timer.clone();
            timer.set(Some(glib::timeout_add_local_once(HOLD, move || {
                pending.take();
                if let Some(button) = button.upgrade() {
                    button.hide();
                    wake();
                }
            })));
        } else {
            wake();
        }
    });
    let reset = follow.clone();
    resume.connect_clicked(move |_| reset(false));
    let wheel = gtk::EventControllerScroll::new(gtk::EventControllerScrollFlags::VERTICAL);
    wheel.set_propagation_phase(gtk::PropagationPhase::Capture);
    let adjustment = panel.vadjustment();
    let manual = follow.clone();
    let rows = lyrics.downgrade();
    wheel.connect_scroll(move |_, _, dy| {
        if rows
            .upgrade()
            .and_then(|rows| rows.row_at_index(0))
            .is_some_and(|row| row.is_activatable())
        {
            manual(true);
            adjustment.set_value(adjustment.value() + dy * 60.);
        }
        glib::Propagation::Stop
    });
    panel.add_controller(wheel);
    (resume, follow)
}

pub fn mount(
    content: &gtk::Box,
    stack: &gtk::Stack,
    lyrics_toggle: &gtk::ToggleButton,
    player: &Player,
) -> impl FnMut(&gtk::ApplicationWindow, &Snapshot, Option<&Snapshot>) -> i32 + use<> {
    let lyrics_toggle = lyrics_toggle.clone();
    let lyrics = gtk::ListBox::new();
    lyrics.add_css_class("lyrics");
    lyrics.set_selection_mode(gtk::SelectionMode::None);
    let current = Rc::new(Cell::new(None));
    let panel = gtk::ScrolledWindow::builder()
        .child(&lyrics)
        .hexpand(false)
        .hscrollbar_policy(gtk::PolicyType::Never)
        .vscrollbar_policy(gtk::PolicyType::External)
        .build();
    let right = gtk::Overlay::new();
    right.set_child(Some(&panel));
    let (resume, follow) = follow(&panel, &lyrics, current.clone());
    right.add_overlay(&resume);
    let manual = follow.clone();
    let controller = player.clone();
    lyrics.connect_row_activated(move |_, row| {
        if let Some(line) = controller.snapshot().lyrics.get(row.index() as usize) {
            manual(false);
            controller.send(Command::Seek(line.ms));
        }
    });

    right.hide();
    let content = content.clone();
    let stack = stack.clone();
    content.append(&right);
    right.add_css_class("lyric-panel");
    let mut beside = true;
    let mut show_lyrics = false;
    let mut expansion = player_desktop::lyrics::Expansion::default();
    #[cfg(target_os = "linux")]
    let mut last_request = None;
    move |window, state, last| {
        let opening = show_lyrics != lyrics_toggle.is_active();
        if opening {
            show_lyrics = lyrics_toggle.is_active();
            if !window.is_maximized() && !window.is_fullscreen() {
                let width = window.width();
                let monitor = window
                    .surface()
                    .and_then(|s| s.display().monitor_at_surface(&s));
                let screen = monitor.map_or(0.0..0.0, |m| {
                    let rect = m.geometry();
                    rect.x() as f32..(rect.x() + rect.width()) as f32
                });
                #[cfg(target_os = "linux")]
                let target = {
                    let xid = window
                        .surface()
                        .and_downcast::<gdk4_x11::X11Surface>()
                        .and_then(|s| u32::try_from(s.xid()).ok());
                    expansion.resize_x11(
                        show_lyrics,
                        width as f32,
                        screen,
                        xid,
                        window.scale_factor() as f32,
                    )
                };
                #[cfg(not(target_os = "linux"))]
                let target = expansion.resize(show_lyrics, width as f32, None, screen).0;
                let target = target.round() as i32;
                if target != width {
                    let size = (target, window.height());
                    window.set_default_size(size.0, size.1);
                    #[cfg(target_os = "linux")]
                    if last_request.replace(size) == Some(size)
                        && let Err(error) = repeat_x11_width(window, target)
                    {
                        glib::g_debug!("MusicPlayer", "X11 调整歌词窗口宽度失败：{error}");
                    }
                }
            }
        }
        let wide = !show_lyrics || window.width() >= 700 || (opening && expansion.growth > 0.);
        if beside != wide {
            if wide {
                stack.set_visible_child_name("list");
                stack.remove(&right);
                content.append(&right);
            } else {
                content.remove(&right);
                stack.add_named(&right, Some("lyrics"));
                right.show();
                stack.set_visible_child(&right);
            }
            beside = wide;
        }
        right.set_width_request(if wide { 350 } else { -1 });
        right.set_margin_top(if wide { 14 } else { 0 });
        right.set_margin_bottom(if wide { 10 } else { 0 });
        right.set_margin_end(if wide { 10 } else { 0 });
        right.set_visible(show_lyrics);
        current.set(state.line);
        let changed = last.is_none_or(|old| !Arc::ptr_eq(&old.lyrics, &state.lyrics));
        if opening
            || changed
            || show_lyrics
                && !resume.is_visible()
                && last.is_some_and(|old| old.line != state.line || old.theme != state.theme)
        {
            follow(false);
        }
        if changed {
            while let Some(child) = lyrics.first_child() {
                lyrics.remove(&child);
            }
            if state.lyrics.is_empty() {
                lyrics.append(&gtk::Label::new(Some("没有歌词")));
                lyrics.row_at_index(0).unwrap().set_activatable(false);
            }
            for line in state.lyrics.iter() {
                let label = || {
                    gtk::Label::builder()
                        .label(&line.text)
                        .wrap(true)
                        .wrap_mode(pango::WrapMode::WordChar)
                        .justify(gtk::Justification::Center)
                        .build()
                };
                let row = gtk::Overlay::new();
                let measure = label();
                measure.set_accessible_role(gtk::AccessibleRole::Presentation);
                measure.add_css_class("measure");
                measure.set_opacity(0.);
                row.set_child(Some(&measure));
                row.add_overlay(&label());
                row.connect_get_child_position(|row, _| {
                    Some(gdk::Rectangle::new(0, 0, row.width(), row.height()))
                });
                lyrics.append(&row);
            }
        }
        if changed || last.is_some_and(|old| old.line != state.line) {
            if let Some(old) = last
                .and_then(|s| s.line)
                .and_then(|n| lyrics.row_at_index(n as i32))
            {
                old.remove_css_class("active");
                if let Some(label) = caption(&old) {
                    label.set_attributes(None);
                }
            }
            if let Some(row) = state.line.and_then(|n| lyrics.row_at_index(n as i32)) {
                row.add_css_class("active");
            }
        }
        if (changed
            || last
                .is_none_or(|s| (s.line, s.sung, s.theme) != (state.line, state.sung, state.theme)))
            && let Some(i) = state.line
            && let Some(row) = lyrics.row_at_index(i as i32)
            && let Some(label) = caption(&row)
        {
            let muted = player_desktop::theme::Palette::new(state.theme, |rgb| rgb).muted;
            let channel = |shift| ((muted >> shift) as u16 & 255) * 257;
            let mut pending = pango::AttrColor::new_foreground(channel(16), channel(8), channel(0));
            pending.set_start_index(state.sung as u32);
            let attrs = pango::AttrList::new();
            attrs.insert(pending);
            label.set_attributes(Some(&attrs));
        }
        if window.width() >= 700 {
            expansion.growth.round() as i32
        } else {
            0
        }
    }
}

fn caption(row: &gtk::ListBoxRow) -> Option<gtk::Label> {
    row.child()?.last_child()?.downcast().ok()
}
