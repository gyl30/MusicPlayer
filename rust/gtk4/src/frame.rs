use super::{gtk, icon, set_icon};
use gtk::{gdk, prelude::*};
use player_core::Theme;

pub fn mount(root: &gtk::Box, window: &gtk::ApplicationWindow) -> impl Fn(Theme, bool) + use<> {
    let bar = gtk::Box::new(gtk::Orientation::Horizontal, 0);
    bar.add_css_class("caption");
    let brand = gtk::Box::new(gtk::Orientation::Horizontal, 6);
    brand.append(&icon(Theme::Light, "app_icon", 20));
    brand.append(&gtk::Label::new(Some("MusicPlayer")));
    let handle = gtk::WindowHandle::new();
    handle.set_hexpand(true);
    handle.set_child(Some(&brand));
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

    move |theme, maximized| {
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
        brand.set_margin_end(if mac { 55 } else { 0 });
        let size = match theme {
            Theme::Mac => 14,
            Theme::Xp => 18,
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
    }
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
    let x = if x < 5. {
        -1
    } else if x >= f64::from(window.width() - 5) {
        1
    } else {
        0
    };
    let y = if y < 5. {
        -1
    } else if y >= f64::from(window.height() - 5) {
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
