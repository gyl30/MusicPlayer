use crate::skin::{Skin, area, gradient, label, rgb};
use eframe::egui::{
    self, Align2, Color32, CursorIcon, Rect, ResizeDirection as D, Sense, StrokeKind, Ui,
    ViewportCommand as Win, pos2, vec2,
};
use player_core::Theme;

pub fn frame(ui: &Ui, skin: Skin, tint: Option<Color32>) {
    let r = ui.max_rect();
    let width = r.width();
    let xp = skin.theme == Theme::Xp;
    let mac = skin.theme == Theme::Mac;
    let maximized = ui.input(|i| i.viewport().maximized == Some(true));
    if let Some(color) = tint
        && !skin.classic
    {
        gradient(ui, area(0., 0., width, r.height() * 0.55), color, skin.bg);
    }
    if skin.classic {
        gradient(
            ui,
            area(0., 0., width, skin.top),
            if xp { rgb(0x307ff6) } else { rgb(0xdadada) },
            if xp { rgb(0x0452c4) } else { rgb(0xa6a6a6) },
        );
    }
    ui.painter().rect_stroke(
        r,
        0,
        (if xp { 3. } else { 1. }, skin.border),
        StrokeKind::Inside,
    );
    let y = if xp {
        19.
    } else if mac {
        16.
    } else {
        21.
    };
    let x = if mac {
        width / 2. - 38.
    } else if xp {
        26.
    } else {
        24.
    };
    skin.icon(ui, "app_icon", pos2(x, y), 22);
    label(
        ui,
        pos2(x + 16., y),
        Align2::LEFT_CENTER,
        "MusicPlayer",
        if xp { 15. } else { 13. },
        if xp { Color32::WHITE } else { skin.fg },
        !mac,
    );
    let (start, end) = if mac {
        (79., width - 6.)
    } else {
        (6., width - if xp { 102. } else { 147. })
    };
    let drag = ui.interact(
        area(start, 5., end - start, skin.top - 5.),
        "title".into(),
        Sense::CLICK | Sense::DRAG,
    );
    if drag.double_clicked() {
        ui.ctx().send_viewport_cmd(Win::Maximized(!maximized));
    } else if drag.drag_started() {
        ui.ctx().send_viewport_cmd(Win::StartDrag);
    }
    for (i, (name, cmd, hint)) in [
        ("close", Win::Close, "关闭"),
        (
            if maximized { "restore" } else { "maximize" },
            Win::Maximized(!maximized),
            if maximized { "还原" } else { "最大化" },
        ),
        ("minimize", Win::Minimized(true), "最小化"),
    ]
    .into_iter()
    .enumerate()
    {
        let center = pos2(
            if mac {
                [20., 62., 41.][i]
            } else if xp {
                width - 22. - 29. * i as f32
            } else {
                width - 29. - 47. * i as f32
            },
            y,
        );
        let rect = Rect::from_center_size(
            center,
            if mac {
                vec2(16., 16.)
            } else if xp {
                vec2(26., 24.)
            } else {
                vec2(44., 34.)
            },
        );
        let hit = ui
            .interact(rect, ui.id().with(name), Sense::CLICK)
            .on_hover_text(hint);
        if mac {
            ui.painter().circle(
                center,
                7.,
                rgb([0xe65942, 0x82c947, 0xffbb31][i]),
                (1., rgb(0x747474)),
            );
        } else {
            if xp {
                ui.painter().rect(
                    rect,
                    3,
                    rgb(if i == 0 { 0xcc4922 } else { 0x386ceb }),
                    (1., Color32::WHITE),
                    StrokeKind::Inside,
                );
            }
            if hit.hovered() {
                ui.painter().rect_filled(
                    rect,
                    4,
                    if i == 0 {
                        Color32::from_rgba_unmultiplied(240, 80, 80, 70)
                    } else {
                        skin.fg.gamma_multiply(0.1)
                    },
                );
            }
            skin.icon(ui, name, center, if xp { 16 } else { 24 });
        }
        if hit.clicked() {
            ui.ctx().send_viewport_cmd(cmd);
        }
    }
    if !maximized {
        resize(ui, r);
    }
}

fn resize(ui: &Ui, r: Rect) {
    let Some(p) = ui.input(|i| i.pointer.hover_pos()) else {
        return;
    };
    let west = p.x <= 6.;
    let east = p.x >= r.right() - 6.;
    let north = p.y <= 6.;
    let south = p.y >= r.bottom() - 6.;
    let (dir, icon) = match (west, east, north, south) {
        (true, _, true, _) => (D::NorthWest, CursorIcon::ResizeNwSe),
        (_, true, true, _) => (D::NorthEast, CursorIcon::ResizeNeSw),
        (true, _, _, true) => (D::SouthWest, CursorIcon::ResizeNeSw),
        (_, true, _, true) => (D::SouthEast, CursorIcon::ResizeNwSe),
        (true, _, _, _) => (D::West, CursorIcon::ResizeHorizontal),
        (_, true, _, _) => (D::East, CursorIcon::ResizeHorizontal),
        (_, _, true, _) => (D::North, CursorIcon::ResizeVertical),
        (_, _, _, true) => (D::South, CursorIcon::ResizeVertical),
        _ => return,
    };
    ui.ctx().set_cursor_icon(icon);
    if ui.input(|i| i.pointer.primary_pressed()) {
        ui.ctx()
            .send_viewport_cmd(egui::ViewportCommand::BeginResize(dir));
    }
}
