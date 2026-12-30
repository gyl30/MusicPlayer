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
    let b = f64::from(player_desktop::layout::RESIZE_BORDER);
    Some(match (x < b, x >= width - b, y < b, y >= height - b) {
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
    let clicks = RefCell::new(player_desktop::layout::TitlePress::default());
    ui.on_title_pressed(move |x, y| {
        let Some(ui) = weak.upgrade() else { return };
        if clicks.borrow_mut().double_click(x, y) {
            ui.window().set_maximized(!ui.window().is_maximized());
        } else {
            ui.window().with_winit_window(|w| {
                let _ = w.drag_window();
            });
        }
    });
    let weak = ui.as_weak();
    ui.on_window_action(move |action| {
        if let Some(ui) = weak.upgrade() {
            match action.as_str() {
                "minimize" => {
                    ui.window().with_winit_window(|w| w.set_minimized(true));
                }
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
    let growth = Rc::new(Cell::new(player_desktop::lyrics::Expansion::default()));
    let delta = growth.clone();
    ui.on_resize_for_lyrics(move |open| {
        if let Some(ui) = weak.upgrade() {
            ui.window().with_winit_window(|w| {
                if w.is_maximized() || w.fullscreen().is_some() {
                    return;
                }
                let Some(monitor) = w.current_monitor() else {
                    return;
                };
                let scale = w.scale_factor();
                let mut size = w.inner_size().to_logical::<f32>(scale);
                let pos = w.outer_position().ok().map(|p| p.to_logical::<f32>(scale));
                let left = monitor.position().to_logical::<f32>(scale).x;
                let right = left + monitor.size().to_logical::<f32>(scale).width;
                let mut expansion = delta.get();
                let (width, moved) =
                    expansion.resize(open, size.width, pos.map(|p| p.x), left..right);
                delta.set(expansion);
                if let (Some(mut pos), Some(x)) = (pos, moved) {
                    pos.x = x;
                    w.set_outer_position(pos);
                }
                if size.width == width {
                    return;
                }
                size.width = width;
                let _ = w.request_inner_size(size);
            });
        }
    });
    let weak = ui.as_weak();
    let mut direction = None;
    let mut cursor = None;
    let mut wheel = player_desktop::transport::Wheel::default();
    ui.window().on_winit_window_event(move |window, event| {
        match event {
            WindowEvent::MouseWheel {
                delta: MouseScrollDelta::LineDelta(_, y),
                ..
            } if !wheel.accept(*y) => {
                return EventResult::PreventDefault;
            }
            WindowEvent::Occluded(hidden) if window.is_visible() => {
                if let Some(ui) = weak.upgrade() {
                    ui.set_window_hidden(*hidden);
                }
            }
            WindowEvent::DroppedFile(path) => {
                let point = window
                    .with_winit_window(|w| {
                        player_desktop::drop_files::position(w, window.scale_factor())
                    })
                    .flatten()
                    .or(cursor);
                let index = point
                    .and_then(|(x, y)| usize::try_from(weak.upgrade()?.invoke_song_at(x, y)).ok());
                let list = view.borrow().library.drop_target(index);
                player_desktop::drop_files::import(&player, list, vec![path.clone()]);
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
                        width = width.saturating_sub((growth.get().growth * scale).round() as u32);
                    }
                    (
                        (width as f32 / scale).round() as u32,
                        (size.height as f32 / scale).round() as u32,
                    )
                };
                player.send(Command::WindowSize(w, h, zoom));
            }
            WindowEvent::CursorLeft { .. } => cursor = None,
            WindowEvent::CursorMoved { position, .. } => {
                cursor = Some((
                    position.x as f32 / window.scale_factor(),
                    position.y as f32 / window.scale_factor(),
                ));
                let size = window.size();
                let scale = f64::from(window.scale_factor());
                let next = if window.is_maximized() || window.is_fullscreen() {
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
                // 边框覆盖标题栏按钮，避免下层控件覆盖缩放指针。
                if direction.is_some() {
                    return EventResult::PreventDefault;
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
