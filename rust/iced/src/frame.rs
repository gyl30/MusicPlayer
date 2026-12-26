use super::{
    App, Message,
    skin::{flat, font},
};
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
        let title = row![
            self.art.icon("app_icon", 22),
            text("MusicPlayer")
                .font(font(!mac))
                .size(if xp { 15 } else { 13 })
                .color(if xp { Color::WHITE } else { k.fg })
        ]
        .spacing(6)
        .align_y(Center);
        let title = container(title).width(Fill).height(Fill).align_y(Center);
        let title = if mac {
            title.align_x(Center)
        } else {
            title.padding(padding::left(if xp { 15 } else { 13 }))
        };
        let drag = mouse_area(title)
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
                .padding(padding::right(if xp { 9 } else { 7 }));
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
                                    color!(0xcc4922)
                                } else {
                                    color!(0x386ceb)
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
        container(bar.height(k.top).align_y(Center))
            .style(move |_| {
                let colors = if xp {
                    (color!(0x307ff6), color!(0x0452c4))
                } else {
                    (color!(0xdadada), color!(0xa6a6a6))
                };
                if k.classic {
                    container::background(
                        Linear::new(Radians::PI)
                            .add_stop(0., colors.0)
                            .add_stop(1., colors.1),
                    )
                } else {
                    container::Style::default()
                }
            })
            .into()
    }
}

pub fn edges() -> Element<'static, Message> {
    let corner = |d: D| {
        let cursor = if matches!(d, D::NorthEast | D::SouthWest) {
            I::ResizingDiagonallyUp
        } else {
            I::ResizingDiagonallyDown
        };
        grip(d, 8.into(), 6.into(), cursor)
    };
    let line = |a, d, b| {
        row![
            corner(a),
            grip(d, Fill, 6.into(), I::ResizingVertically),
            corner(b)
        ]
    };
    column![
        line(D::NorthWest, D::North, D::NorthEast),
        row![
            grip(D::West, 6.into(), Fill, I::ResizingHorizontally),
            space().width(Fill),
            grip(D::East, 6.into(), Fill, I::ResizingHorizontally)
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
