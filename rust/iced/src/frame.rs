use super::{App, Message, skin::flat};
use iced::{
    Center, Color, Element, Fill, Length, Radians, border, color,
    gradient::Linear,
    mouse::Interaction as I,
    padding,
    widget::{button, column, container, mouse_area, row, space, text},
    window::Direction as D,
};
use player_core::Theme;

impl App {
    pub fn title_bar(&self) -> Element<'_, Message> {
        let k = self.art.skin;
        let xp = k.theme == Theme::Xp;
        let mac = k.theme == Theme::Mac;
        let title = text("MusicPlayer")
            .font(k.caption_font(!mac))
            .size(if xp { 15 } else { 13 })
            .color(if xp { Color::WHITE } else { k.fg });
        let title = container(title).width(Fill).height(Fill).align_y(Center);
        let title = if mac {
            title.align_x(Center)
        } else {
            title.padding(padding::left(if xp { 12 } else { 13 }))
        };
        let drag = mouse_area(super::player::detail(
            title.into(),
            &self.state.analysis_hint,
        ))
        .on_press(Message::Drag)
        .on_double_click(Message::Maximize);
        let buttons = [
            ("minimize", Message::Minimize),
            (
                if self.maximized {
                    "restore"
                } else {
                    "maximize"
                },
                Message::Maximize,
            ),
            ("close", Message::Close),
        ];
        let bar = if mac {
            let mut lights = row![].align_y(Center).spacing(7).padding(padding::left(13));
            for (color, msg) in [
                (color!(0xe65942), Message::Close),
                (color!(0xffbb31), Message::Minimize),
                (color!(0x82c947), Message::Maximize),
            ] {
                lights = lights.push(
                    button(space().width(14).height(14))
                        .padding(0)
                        .on_press(msg)
                        .style(move |theme, status| {
                            let mut style = flat(theme, status);
                            style.background = Some(color.into());
                            style.border = border::rounded(7).width(1).color(color!(0x777777));
                            style
                        }),
                );
            }
            row![lights, drag, space().width(69)]
        } else {
            let mut controls = row![]
                .spacing(3)
                .padding(padding::right(if xp { 6 } else { 7 }));
            for (icon, cmd) in buttons {
                let control = container(self.art.icon(icon, if xp { 16 } else { 24 }))
                    .center_x(if xp { 26 } else { 44 })
                    .center_y(if xp { 24 } else { 34 });
                controls = controls.push(button(control).on_press(cmd).padding(0).style(
                    move |theme, status| {
                        let mut style = flat(theme, status);
                        if xp {
                            style.background = Some(
                                if icon == "close" {
                                    Linear::new(Radians::PI)
                                        .add_stop(0., color!(0xee9c80))
                                        .add_stop(0.45, color!(0xd9572f))
                                        .add_stop(1., color!(0xb53a13))
                                } else {
                                    Linear::new(Radians::PI)
                                        .add_stop(0., color!(0x7daaf8))
                                        .add_stop(0.45, color!(0x3a72e6))
                                        .add_stop(1., color!(0x1c4fc9))
                                }
                                .into(),
                            );
                            style.border = border::rounded(3).width(1).color(Color::WHITE);
                        }
                        style
                    },
                ));
            }
            row![drag, controls]
        };
        let top = if xp { 3. } else { 1. };
        let caption = container(bar.height(k.top - top).align_y(Center)).style(move |_| {
            let gradient = Linear::new(Radians::PI);
            if xp {
                container::background(
                    gradient
                        .add_stop(0., color!(0x3c8cf6))
                        .add_stop(0.08, color!(0x2d74ea))
                        .add_stop(0.18, color!(0x1462dd))
                        .add_stop(0.55, color!(0x0a5ad8))
                        .add_stop(0.88, color!(0x0853cf))
                        .add_stop(1., color!(0x0640ae)),
                )
            } else if mac {
                container::background(
                    gradient
                        .add_stop(0., color!(0xe4e4e4))
                        .add_stop(0.05, color!(0xcfcfcf))
                        .add_stop(0.966, color!(0xa7a7a7))
                        .add_stop(0.967, color!(0x515151)),
                )
            } else {
                container::Style::default()
            }
        });
        let edge = if k.classic { top } else { 0. };
        container(caption)
            .padding(padding::top(top).left(edge).right(edge))
            .style(move |_| {
                if k.classic {
                    container::background(k.border)
                } else {
                    container::Style::default()
                }
            })
            .into()
    }
}

pub fn edges() -> Element<'static, Message> {
    let edge = Length::Fixed(player_desktop::layout::RESIZE_BORDER);
    let corner = |d: D| {
        let cursor = if matches!(d, D::NorthEast | D::SouthWest) {
            I::ResizingDiagonallyUp
        } else {
            I::ResizingDiagonallyDown
        };
        grip(d, edge, edge, cursor)
    };
    let line = |a, d, b| {
        row![
            corner(a),
            grip(d, Fill, edge, I::ResizingVertically),
            corner(b)
        ]
    };
    column![
        line(D::NorthWest, D::North, D::NorthEast),
        row![
            grip(D::West, edge, Fill, I::ResizingHorizontally),
            space().width(Fill),
            grip(D::East, edge, Fill, I::ResizingHorizontally)
        ]
        .height(Fill),
        line(D::SouthWest, D::South, D::SouthEast)
    ]
    .into()
}
fn grip(dir: D, w: Length, h: Length, cursor: I) -> Element<'static, Message> {
    mouse_area(space().width(w).height(h))
        .interaction(cursor)
        .on_press(Message::Edge(dir))
        .into()
}
