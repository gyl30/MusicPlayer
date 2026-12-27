use super::{PlayerWindow, View};
use player_core::{Command, Player};
use slint::{
    ComponentHandle, LogicalSize,
    winit_030::{
        EventResult, WinitWindowAccessor,
        winit::{
            event::{ElementState, MouseButton, MouseScrollDelta, WindowEvent},
            window::{CursorIcon, ResizeDirection},
        },
    },
};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
};

fn edge(x: f64, y: f64, width: f64, height: f64) -> Option<ResizeDirection> {
    use ResizeDirection::*;
    Some(match (x < 5., x > width - 5., y < 5., y > height - 5.) {
        (true, _, true, _) => NorthWest,
        (true, _, _, true) => SouthWest,
        (_, true, true, _) => NorthEast,
        (_, true, _, true) => SouthEast,
        (true, _, _, _) => West,
        (_, true, _, _) => East,
        (_, _, true, _) => North,
        (_, _, _, true) => South,
        _ => return None,
    })
}

pub fn install(ui: &PlayerWindow, player: Player, view: Rc<RefCell<View>>) {
    let (w, h, maximized) = player.snapshot().window_size;
    ui.window().set_size(LogicalSize::new(w as f32, h as f32));
    ui.window().set_maximized(maximized);
    let weak = ui.as_weak();
    ui.on_window_action(move |action| {
        if let Some(ui) = weak.upgrade() {
            match action.as_str() {
                "drag" => {
                    ui.window().with_winit_window(|w| {
                        let _ = w.drag_window();
                    });
                }
                "minimize" => ui.window().set_minimized(true),
                "maximize" => ui.window().set_maximized(!ui.window().is_maximized()),
                "close" => {
                    ui.window()
                        .dispatch_event(slint::platform::WindowEvent::CloseRequested);
                }
                _ => (),
            }
        }
    });
    let weak = ui.as_weak();
    let growth = Rc::new(Cell::new(0u32));
    let delta = growth.clone();
    ui.on_resize_for_lyrics(move |open| {
        if let Some(ui) = weak.upgrade() {
            ui.window().with_winit_window(|w| {
                if w.is_maximized() || w.fullscreen().is_some() {
                    delta.set(0);
                    return;
                }
                let mut size = w.inner_size();
                let scale = w.scale_factor();
                if open {
                    let Some(monitor) = w.current_monitor() else {
                        return;
                    };
                    if monitor.size().width < (700. * scale) as u32 {
                        return;
                    }
                    delta.set(
                        monitor
                            .size()
                            .width
                            .saturating_sub(size.width)
                            .min((360. * scale) as u32),
                    );
                    size.width += delta.get();
                } else {
                    let amount = delta.replace(0);
                    if size.width >= (700. * scale) as u32 {
                        size.width = size.width.saturating_sub(amount);
                    }
                }
                let _ = w.request_inner_size(size);
            });
        }
    });
    let weak = ui.as_weak();
    let mut direction = None;
    let mut wheel = player_desktop::transport::Wheel::default();
    ui.window().on_winit_window_event(move |window, event| {
        match event {
            WindowEvent::MouseWheel {
                delta: MouseScrollDelta::LineDelta(_, y),
                ..
            } if !wheel.accept(*y) => {
                return EventResult::PreventDefault;
            }
            WindowEvent::DroppedFile(path) => {
                view.borrow().open_source(&player);
                player.send(Command::Import(vec![path.clone()]));
            }
            WindowEvent::ModifiersChanged(mods) => {
                let mut v = view.borrow_mut();
                v.ctrl = mods.state().control_key();
                v.shift = mods.state().shift_key();
            }
            WindowEvent::Resized(size) if size.width > 0 && size.height > 0 => {
                let zoom = window.is_maximized();
                if let Some(ui) = weak.upgrade() {
                    ui.set_zoomed(zoom)
                }
                let scale = window.scale_factor();
                let (w, h) = if zoom {
                    let (w, h, _) = player.snapshot().window_size;
                    (w, h)
                } else {
                    let mut width = size.width;
                    if width as f32 >= 700. * scale {
                        width = width.saturating_sub(growth.get());
                    }
                    (
                        (width as f32 / scale).round() as u32,
                        (size.height as f32 / scale).round() as u32,
                    )
                };
                player.send(Command::WindowSize(w, h, zoom));
            }
            WindowEvent::CursorMoved { position, .. } => {
                let size = window.size();
                let scale = f64::from(window.scale_factor());
                let next = if window.is_maximized() {
                    None
                } else {
                    edge(
                        position.x / scale,
                        position.y / scale,
                        f64::from(size.width) / scale,
                        f64::from(size.height) / scale,
                    )
                };
                if next != direction {
                    direction = next;
                    window.with_winit_window(|w| {
                        w.set_cursor(direction.map(CursorIcon::from).unwrap_or_default())
                    });
                }
            }
            WindowEvent::MouseInput {
                state: ElementState::Pressed,
                button: MouseButton::Left,
                ..
            } if direction.is_some() => {
                if let Some(edge) = direction {
                    window.with_winit_window(|w| {
                        let _ = w.drag_resize_window(edge);
                    });
                    return EventResult::PreventDefault;
                }
            }
            _ => (),
        }
        EventResult::Propagate
    });
}
