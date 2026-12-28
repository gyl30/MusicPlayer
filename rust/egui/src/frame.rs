use crate::skin::{Skin, area, label, ramp, rgb};
use eframe::egui::{
    self, Align2, Color32, CursorIcon, Rect, ResizeDirection as D, Sense, StrokeKind, Ui,
    ViewportCommand as Win, pos2, vec2,
};
use player_core::Theme;

pub fn frame(ui: &Ui, skin: Skin, analysis_hint: &str, tint: Option<&egui::TextureHandle>) {
    let r = ui.max_rect();
    let width = r.width();
    let xp = skin.theme == Theme::Xp;
    let mac = skin.theme == Theme::Mac;
    let (maximized, fullscreen) = ui.input(|i| {
        (
            i.viewport().maximized == Some(true),
            i.viewport().fullscreen == Some(true),
        )
    });
    let border = if maximized || fullscreen {
        0.
    } else {
        player_desktop::layout::RESIZE_BORDER
    };
    if let Some(gradient) = tint {
        egui::Image::new(gradient).paint_at(ui, area(0., 0., width, r.height() * 0.55));
    }
    if xp {
        ramp(
            ui,
            area(3., 3., width - 6., skin.top - 3.),
            false,
            &[
                (0., rgb(0x3c8cf6)),
                (0.08, rgb(0x2d74ea)),
                (0.18, rgb(0x1462dd)),
                (0.55, rgb(0x0a5ad8)),
                (0.88, rgb(0x0853cf)),
                (1., rgb(0x0640ae)),
            ],
        );
    } else if mac {
        ramp(
            ui,
            area(1., 1., width - 2., skin.top - 2.),
            false,
            &[
                (0., rgb(0xe4e4e4)),
                (0.05, rgb(0xcfcfcf)),
                (1., rgb(0xa7a7a7)),
            ],
        );
        ui.painter()
            .hline(1. ..=width - 1., skin.top - 0.5, (1., rgb(0x515151)));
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
    let x = if mac { width / 2. } else { 13. };
    label(
        ui,
        pos2(x, if skin.classic { y + 1. } else { y }),
        if mac {
            Align2::CENTER_CENTER
        } else {
            Align2::LEFT_CENTER
        },
        "MusicPlayer",
        skin.font(if xp { 15. } else { 13. }, !mac),
        if xp { Color32::WHITE } else { skin.fg },
    );
    let (start, end) = if mac {
        (79., width - 6.)
    } else {
        (6., width - if xp { 102. } else { 147. })
    };
    let title = area(start, 0., end - start, skin.top);
    let interior = r.shrink(border);
    let drag = ui.interact(title.intersect(interior), "title".into(), Sense::CLICK);
    if drag.contains_pointer()
        && ui.input(|i| i.pointer.primary_pressed())
        && let Some(p) = ui.input(|i| i.pointer.interact_pos())
    {
        let double = ui.data_mut(|data| {
            data.get_temp_mut_or_default::<player_desktop::layout::TitlePress>(drag.id)
                .double_click(p.x, p.y)
        });
        ui.ctx().send_viewport_cmd(if double {
            Win::Maximized(!maximized)
        } else {
            Win::StartDrag
        });
    }
    if !analysis_hint.is_empty() {
        drag.on_hover_text(analysis_hint);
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
            .interact(rect.intersect(interior), ui.id().with(name), Sense::CLICK)
            .on_hover_text(hint);
        if mac {
            ui.painter().circle(
                center,
                6.5,
                rgb([0xee5b4e, 0x7cc853, 0xf7b93c][i]),
                (1., rgb([0x8c2a22, 0x3e7429, 0x94661a][i])),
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
    if border > 0. {
        resize(ui, interior);
    }
}

fn resize(ui: &Ui, interior: Rect) {
    let Some(p) = ui.input(|i| i.pointer.hover_pos()) else {
        return;
    };
    let west = p.x < interior.left();
    let east = p.x >= interior.right();
    let north = p.y < interior.top();
    let south = p.y >= interior.bottom();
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
