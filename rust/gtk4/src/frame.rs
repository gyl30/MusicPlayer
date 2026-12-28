use super::{gtk, set_icon};
use gtk::{gdk, prelude::*};
use player_core::{Snapshot, Theme};
use std::time::Instant;

pub fn background(root: &gtk::Box, initial: &Snapshot) -> impl FnMut(&gtk::Box, &Snapshot) + use<> {
    let css = gtk::CssProvider::new();
    root.style_context()
        .add_provider(&css, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    let mut fade = player_desktop::tint::Fade::new(initial);
    let mut pending: Option<gtk::TickCallbackId> = None;
    move |root, state| {
        if let Some(tick) = pending.take() {
            tick.remove();
        }
        fade.update(state);
        let [red, green, blue] = player_desktop::tint::cover_tint(state.theme, &[]);
        let paint = {
            let css = css.clone();
            move |now| {
                let [r, g, b] = fade.color(now);
                css.load_from_data(&format!(".panel {{ background-image: linear-gradient(to bottom,rgb({r},{g},{b}),rgb({red},{green},{blue}) 55%); }}"));
                fade.running(now)
            }
        };
        if paint(Instant::now()) {
            pending = Some(root.add_tick_callback(move |_, _| paint(Instant::now()).into()));
        }
    }
}

pub fn mount(
    root: &gtk::Box,
    window: &gtk::ApplicationWindow,
) -> (gtk::Box, impl Fn(Theme, bool) + use<>) {
    let bar = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    bar.add_css_class("caption");
    let brand = gtk::Label::new(Some("MusicPlayer"));
    let handle = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    handle.set_hexpand(true);
    brand.set_hexpand(true);
    handle.append(&brand);
    let press = gtk::EventControllerLegacy::new();
    let weak = window.downgrade();
    let clicks = std::cell::RefCell::new(player_desktop::layout::TitlePress::default());
    press.connect_event(move |_, event| {
        use gtk::glib::Propagation;
        if !matches!(
            event.event_type(),
            gdk::EventType::ButtonPress | gdk::EventType::TouchBegin
        ) || event
            .downcast_ref::<gdk::ButtonEvent>()
            .is_some_and(|e| e.button() != gdk::BUTTON_PRIMARY)
        {
            return Propagation::Proceed;
        }
        let (Some(window), Some((x, y))) = (weak.upgrade(), event.position()) else {
            return Propagation::Proceed;
        };
        if clicks.borrow_mut().double_click(x as f32, y as f32) {
            if window.is_maximized() {
                window.unmaximize();
            } else {
                window.maximize();
            }
        } else if let Some(surface) = window.surface().and_downcast::<gdk::Toplevel>()
            && let Some(device) = event.device()
        {
            surface.begin_move(&device, 1, x, y, event.time());
        }
        Propagation::Stop
    });
    handle.add_controller(press);
    let minimize = gtk::Button::new();
    minimize.set_tooltip_text(Some("最小化"));
    let maximize = gtk::Button::new();
    let close = gtk::Button::new();
    close.set_tooltip_text(Some("关闭"));
    for (btn, action) in [(&minimize, 0), (&maximize, 1), (&close, 2)] {
        let weak = window.downgrade();
        btn.connect_clicked(move |_| {
            let Some(window) = weak.upgrade() else { return };
            match action {
                0 => window.minimize(),
                1 if window.is_maximized() => window.unmaximize(),
                1 => window.maximize(),
                _ => window.close(),
            }
        });
    }
    close.add_css_class("close");
    minimize.add_css_class("minimize");
    maximize.add_css_class("maximize");
    bar.append(&handle);
    bar.append(&minimize);
    bar.append(&maximize);
    bar.append(&close);
    root.append(&bar);
    resize(window);

    let caption = handle.clone();
    let update = move |theme, maximized| {
        let mac = theme == Theme::Mac;
        if mac {
            bar.reorder_child_after(&close, None::<&gtk::Widget>);
            bar.reorder_child_after(&handle, Some(&maximize));
        } else {
            bar.reorder_child_after(&handle, None::<&gtk::Widget>);
            bar.reorder_child_after(&close, Some(&maximize));
        }
        brand.set_halign(if mac {
            gtk::Align::Center
        } else {
            gtk::Align::Start
        });
        brand.set_margin_end(if mac { 71 } else { 0 });
        let size = match theme {
            Theme::Mac => 12,
            Theme::Xp => 16,
            _ => 24,
        };
        set_icon(
            &minimize,
            theme,
            if mac { "window-minimize" } else { "minimize" },
            size,
        );
        set_icon(
            &maximize,
            theme,
            if mac {
                "window-zoom"
            } else if maximized {
                "restore"
            } else {
                "maximize"
            },
            size,
        );
        maximize.set_tooltip_text(Some(if maximized { "还原" } else { "最大化" }));
        set_icon(
            &close,
            theme,
            if mac { "window-close" } else { "close" },
            size,
        );
    };
    (caption, update)
}

fn edge(
    window: &gtk::ApplicationWindow,
    x: f64,
    y: f64,
) -> Option<(gdk::SurfaceEdge, &'static str)> {
    use gdk::SurfaceEdge::*;
    if window.is_maximized() || window.is_fullscreen() {
        return None;
    }
    let border = f64::from(player_desktop::layout::RESIZE_BORDER);
    let x = if x < border {
        -1
    } else if x >= f64::from(window.width()) - border {
        1
    } else {
        0
    };
    let y = if y < border {
        -1
    } else if y >= f64::from(window.height()) - border {
        1
    } else {
        0
    };
    Some(match (x, y) {
        (-1, -1) => (NorthWest, "nw-resize"),
        (0, -1) => (North, "n-resize"),
        (1, -1) => (NorthEast, "ne-resize"),
        (-1, 0) => (West, "w-resize"),
        (1, 0) => (East, "e-resize"),
        (-1, 1) => (SouthWest, "sw-resize"),
        (0, 1) => (South, "s-resize"),
        (1, 1) => (SouthEast, "se-resize"),
        _ => return None,
    })
}

fn resize(window: &gtk::ApplicationWindow) {
    let click = gtk::GestureClick::builder()
        .button(1)
        .propagation_phase(gtk::PropagationPhase::Capture)
        .build();
    let weak = window.downgrade();
    click.connect_pressed(move |click, _, x, y| {
        let Some(window) = weak.upgrade() else { return };
        if let Some((edge, _)) = edge(&window, x, y)
            && let Some(surface) = window.surface().and_downcast::<gdk::Toplevel>()
        {
            click.set_state(gtk::EventSequenceState::Claimed);
            surface.begin_resize(
                edge,
                click.current_event_device().as_ref(),
                1,
                x,
                y,
                click.current_event_time(),
            );
        }
    });
    window.add_controller(click);
    let motion = gtk::EventControllerMotion::new();
    let weak = window.downgrade();
    motion.connect_motion(move |_, x, y| {
        if let Some(window) = weak.upgrade() {
            window.set_cursor_from_name(edge(&window, x, y).map(|e| e.1));
        }
    });
    window.add_controller(motion);
}
