use crate::{Message, skin::Skin};
use iced::{
    Background, Color, Event, Length, Radians, Rectangle, Renderer, Size, Theme,
    advanced::{
        Clipboard, Layout, Renderer as _, Shell, Widget, layout, renderer,
        widget::{Tree, tree},
    },
    border, color,
    gradient::Linear,
    mouse, touch,
};
use player_core::Theme as SkinTheme;

pub enum Meter {
    Volume {
        width: f32,
        value: u8,
        focused: bool,
    },
    Seek {
        position: f64,
        duration: u64,
    },
}

pub struct Bar(pub Skin, pub Meter);

#[derive(Default)]
struct Pointer {
    dragging: bool,
    pending: Option<iced::Point>,
}

impl Pointer {
    fn cursor(&mut self, event: &Event, cursor: mouse::Cursor) -> mouse::Cursor {
        // iced 同一批事件共用帧末光标，快速点击后鼠标可能已经移出窗口。
        match event {
            Event::Mouse(mouse::Event::CursorMoved { position }) => self.pending = Some(*position),
            Event::Mouse(mouse::Event::CursorLeft | mouse::Event::CursorEntered)
            | Event::Window(
                iced::window::Event::RedrawRequested(_) | iced::window::Event::Unfocused,
            ) => self.pending = None,
            Event::Mouse(_) => {}
            _ => return cursor,
        }
        if matches!(cursor, mouse::Cursor::Levitating(_)) {
            return cursor;
        }
        self.pending.map_or(cursor, mouse::Cursor::Available)
    }
}

impl Widget<Message, Theme, Renderer> for Bar {
    fn tag(&self) -> tree::Tag {
        tree::Tag::of::<Pointer>()
    }

    fn state(&self) -> tree::State {
        tree::State::new(Pointer::default())
    }

    fn size(&self) -> Size<Length> {
        match self.1 {
            Meter::Volume { width, .. } => Size::new(width.into(), 22.into()),
            Meter::Seek { .. } => Size::new(Length::Fill, 20.into()),
        }
    }

    fn layout(&mut self, _: &mut Tree, _: &Renderer, limits: &layout::Limits) -> layout::Node {
        let size = self.size();
        layout::atomic(limits, size.width, size.height)
    }

    fn update(
        &mut self,
        tree: &mut Tree,
        event: &Event,
        layout: Layout<'_>,
        cursor: mouse::Cursor,
        _: &Renderer,
        _: &mut dyn Clipboard,
        shell: &mut Shell<'_, Message>,
        _: &Rectangle,
    ) {
        let pointer = tree.state.downcast_mut::<Pointer>();
        let cursor = pointer.cursor(event, cursor);
        let dragging = &mut pointer.dragging;
        let bounds = layout.bounds();
        if matches!(self.1, Meter::Seek { duration: 1.., .. })
            && matches!(event, Event::Mouse(mouse::Event::CursorMoved { .. }))
            && let Some(position) = cursor.position_in(bounds)
        {
            shell.publish(Message::HoverSeek(position.x / bounds.width));
        }
        let start = !*dragging;
        match event {
            Event::Mouse(mouse::Event::ButtonPressed(mouse::Button::Left))
            | Event::Touch(touch::Event::FingerPressed { .. }) => {
                if !cursor.is_over(bounds) {
                    if matches!(self.1, Meter::Volume { focused: true, .. }) {
                        shell.publish(Message::BlurVolume);
                    }
                    return;
                }
                *dragging = true;
            }
            Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left))
            | Event::Touch(touch::Event::FingerLifted { .. }) => {
                if std::mem::take(dragging) {
                    shell.publish(match self.1 {
                        Meter::Seek { .. } => Message::Seek,
                        Meter::Volume { .. } => Message::CommitVolume,
                    });
                }
                return;
            }
            Event::Window(iced::window::Event::Unfocused)
            | Event::Touch(touch::Event::FingerLost { .. }) => {
                if std::mem::take(dragging) && matches!(self.1, Meter::Seek { .. }) {
                    shell.publish(Message::CancelSeek);
                }
                return;
            }
            Event::Mouse(mouse::Event::CursorMoved { .. })
            | Event::Touch(touch::Event::FingerMoved { .. })
                if *dragging => {}
            Event::Mouse(mouse::Event::WheelScrolled { delta })
                if cursor.is_over(bounds) && matches!(self.1, Meter::Volume { .. }) =>
            {
                shell.publish(Message::VolumeWheel(*delta));
                shell.capture_event();
                return;
            }
            _ => return,
        }
        if let Some(p) = cursor.land().position() {
            let ratio = ((p.x - bounds.x) / bounds.width).clamp(0., 1.);
            shell.publish(match self.1 {
                Meter::Volume { .. } => Message::Volume((ratio * 100.) as u8),
                Meter::Seek { duration, .. } => Message::Slider {
                    value: ratio as f64 * duration as f64,
                    start,
                },
            });
            shell.capture_event();
        }
    }

    fn draw(
        &self,
        tree: &Tree,
        renderer: &mut Renderer,
        _: &Theme,
        _: &renderer::Style,
        layout: Layout<'_>,
        cursor: mouse::Cursor,
        _: &Rectangle,
    ) {
        let k = self.0;
        let bounds = layout.bounds();
        let mut paint = |bounds: Rectangle, radius, stroke: Color, background: Background| {
            renderer.fill_quad(
                renderer::Quad {
                    bounds,
                    border: border::rounded(radius)
                        .color(stroke)
                        .width(if stroke.a == 0. { 0. } else { 1. }),
                    ..Default::default()
                },
                background,
            );
        };
        let none = Color::TRANSPARENT;
        let mut bar = Rectangle {
            y: bounds.center_y() - 2.,
            height: 4.,
            ..bounds
        };
        let ratio = match self.1 {
            Meter::Volume { value, focused, .. } => {
                if focused {
                    paint(bounds, 3., k.accent, none.into());
                }
                bar.x += 1.;
                bar.width -= 2.;
                value as f32 / 100.
            }
            Meter::Seek { position, duration } => {
                (position / duration.max(1) as f64).clamp(0., 1.) as f32
            }
        };
        let volume = matches!(self.1, Meter::Volume { .. });
        let classic = k.classic && !volume;
        let xp = k.theme == SkinTheme::Xp;
        let (width, height) = if volume {
            (0., 0.)
        } else if classic {
            if xp { (10., 16.) } else { (14., 14.) }
        } else {
            (12., 12.)
        };
        let offset = (bar.width - width) * ratio;
        let handle = Rectangle {
            x: bar.x + offset,
            y: bounds.center_y() - height / 2.,
            width,
            height,
        };
        if classic {
            let hover = cursor.is_over(handle) || tree.state.downcast_ref::<Pointer>().dragging;
            let gradient = |a, b, c| {
                Linear::new(Radians::PI)
                    .add_stop(0., a)
                    .add_stop(0.5, b)
                    .add_stop(1., c)
                    .into()
            };
            bar.y -= 1.;
            bar.height = 6.;
            let fill = Rectangle {
                width: offset + width / 2.,
                ..bar
            };
            if xp {
                paint(bar, 0., color!(0x9d9a8b), Color::WHITE.into());
                paint(
                    fill,
                    0.,
                    color!(0x1e7a1e),
                    gradient(color!(0x8fe08f), color!(0x2fae2f), color!(0x1e8e1e)),
                );
                paint(
                    handle,
                    2.,
                    if hover {
                        color!(0xe59700)
                    } else {
                        color!(0x5b7a95)
                    },
                    gradient(Color::WHITE, color!(0xf5f4f1), color!(0xc9c3b5)),
                );
            } else {
                paint(
                    bar,
                    3.,
                    color!(0x9a9a9a),
                    gradient(color!(0xb4b4b4), color!(0xd2d2d2), color!(0xe2e2e2)),
                );
                paint(
                    fill,
                    3.,
                    color!(0x2e61a0),
                    gradient(color!(0xa9cff5), color!(0x5c9ae0), color!(0x3b78be)),
                );
                paint(
                    handle,
                    7.,
                    if hover {
                        color!(0x123a6e)
                    } else {
                        color!(0x2a5890)
                    },
                    gradient(color!(0x3e7fd0), color!(0x7db5f0), color!(0xe4f3ff)),
                );
            }
        } else {
            let rest = if k.theme == SkinTheme::Dark {
                color!(0x42464d)
            } else if volume {
                color!(0xcdcfd4)
            } else {
                color!(0xdadada)
            };
            paint(bar, 2., none, rest.into());
            bar.width = offset + width / 2.;
            paint(bar, 2., none, k.accent.into());
            if !volume {
                paint(handle, 6., none, k.accent.into());
            }
        }
    }
}
