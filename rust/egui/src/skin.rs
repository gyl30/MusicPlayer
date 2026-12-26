use eframe::egui::{self, Color32, Context};
use player_core::Theme;

pub fn configure_fonts(ctx: &Context) {
    let mut db = fontdb::Database::new();
    db.load_system_fonts();
    let names = [
        "Noto Sans CJK SC",
        "Noto Sans SC",
        "Microsoft YaHei",
        "PingFang SC",
        "WenQuanYi Micro Hei",
        "SimHei",
        "Source Han Sans SC",
    ];
    let mut fonts = egui::FontDefinitions::default();
    let fallback = fonts.families[&egui::FontFamily::Proportional].clone();
    for bold in [false, true] {
        let mut families = Vec::new();
        let latin = ["DejaVu Sans", "Segoe UI", "Helvetica Neue", "Arial"];
        for (kind, names) in [("latin", latin.as_slice()), ("cjk", names.as_slice())] {
            let names = names
                .iter()
                .copied()
                .map(fontdb::Family::Name)
                .collect::<Vec<_>>();
            let Some(id) = db.query(&fontdb::Query {
                families: &names,
                weight: if bold {
                    fontdb::Weight::BOLD
                } else {
                    fontdb::Weight::NORMAL
                },
                ..Default::default()
            }) else {
                continue;
            };
            let Some(data) = db.with_face_data(id, |bytes, index| {
                let mut font = egui::FontData::from_owned(bytes.to_vec());
                font.index = index;
                font
            }) else {
                continue;
            };
            let name = format!("{kind}-{bold}");
            fonts.font_data.insert(name.clone(), data.into());
            families.push(name);
        }
        families.extend_from_slice(&fallback);
        fonts.families.insert(font(14., bold).family, families);
    }
    ctx.set_fonts(fonts);
}

pub fn font(size: f32, bold: bool) -> FontId {
    if bold {
        FontId::new(size, egui::FontFamily::Name("bold".into()))
    } else {
        FontId::proportional(size)
    }
}

use egui::{Align2, FontId, Pos2, Rect, Sense, Ui, Vec2, pos2, vec2};
use player_desktop::icon_png;

pub fn rgb(n: u32) -> Color32 {
    Color32::from_rgb((n >> 16) as u8, (n >> 8) as u8, n as u8)
}

#[derive(Clone, Copy)]
pub struct Skin(player_desktop::theme::Palette<Color32>);
impl std::ops::Deref for Skin {
    type Target = player_desktop::theme::Palette<Color32>;
    fn deref(&self) -> &Self::Target {
        &self.0
    }
}
impl Skin {
    pub fn new(theme: Theme) -> Self {
        Self(player_desktop::theme::Palette::new(theme, rgb))
    }

    pub fn apply(self, ctx: &Context) {
        let mut visuals = if self.theme == Theme::Dark {
            egui::Visuals::dark()
        } else {
            egui::Visuals::light()
        };
        visuals.panel_fill = self.bg;
        visuals.widgets.noninteractive.fg_stroke.color = self.fg;
        visuals.widgets.inactive.weak_bg_fill = if self.theme == Theme::Dark {
            rgb(0x212327)
        } else {
            Color32::WHITE
        };
        visuals.widgets.inactive.bg_stroke = (1., self.border).into();
        visuals.widgets.inactive.corner_radius =
            egui::CornerRadius::same(if self.classic { 2 } else { 8 });
        visuals.selection.stroke.color = self.accent;
        visuals.selection.bg_fill = self.selected;
        ctx.set_visuals(visuals);
    }

    pub fn icon(self, ui: &Ui, name: &str, center: Pos2, size: u32) {
        let key = egui::Id::new((self.theme as u8, name, size));
        let tex = ui
            .ctx()
            .data_mut(|d| d.get_temp::<egui::TextureHandle>(key))
            .or_else(|| {
                let handle = texture(ui.ctx(), name, &icon_png(self.theme, name, size * 2))?;
                ui.ctx().data_mut(|d| d.insert_temp(key, handle.clone()));
                Some(handle)
            });
        if let Some(t) = tex {
            egui::Image::new(&t)
                .paint_at(ui, Rect::from_center_size(center, Vec2::splat(size as f32)));
        }
    }

    pub fn focus(self, ui: &Ui, response: &egui::Response, name: &str) {
        response.widget_info(|| {
            egui::WidgetInfo::labeled(egui::WidgetType::Button, response.enabled(), name)
        });
        if response.has_focus() {
            ui.painter().rect_stroke(
                response.rect,
                5,
                (2., self.lyric_text),
                egui::StrokeKind::Inside,
            );
        }
    }

    pub fn button(
        self,
        ui: &Ui,
        name: &str,
        hint: &str,
        center: Pos2,
        size: u32,
    ) -> egui::Response {
        self.button_with_id(ui, name, name, hint, center, size)
    }

    pub fn button_with_id(
        self,
        ui: &Ui,
        id: impl egui::AsIdSalt,
        icon: &str,
        hint: &str,
        center: Pos2,
        size: u32,
    ) -> egui::Response {
        let rect = Rect::from_center_size(center, Vec2::splat((size as f32 + 10.).max(24.)));
        let response = ui
            .interact(rect, ui.id().with(id), Sense::click())
            .on_hover_text(hint)
            .on_hover_cursor(egui::CursorIcon::PointingHand);
        if response.hovered() {
            ui.painter()
                .rect_filled(rect, 7, self.fg.gamma_multiply(0.09));
        }
        self.icon(ui, icon, center, size);
        self.focus(ui, &response, hint);
        response
    }
}

pub fn texture(ctx: &Context, name: &str, data: &[u8]) -> Option<egui::TextureHandle> {
    let pixels = image::load_from_memory(data).ok()?.into_rgba8();
    let image = egui::ColorImage::from_rgba_unmultiplied(
        [pixels.width() as usize, pixels.height() as usize],
        &pixels,
    );
    Some(ctx.load_texture(name, image, Default::default()))
}

pub fn area(x: f32, y: f32, width: f32, height: f32) -> Rect {
    Rect::from_min_size(pos2(x, y), vec2(width, height))
}

pub fn gradient(ui: &Ui, r: Rect, top: Color32, bottom: Color32) {
    let mut mesh = egui::Mesh::default();
    for (pos, color) in [
        (r.left_top(), top),
        (r.right_top(), top),
        (r.right_bottom(), bottom),
        (r.left_bottom(), bottom),
    ] {
        mesh.colored_vertex(pos, color);
    }
    mesh.add_triangle(0, 1, 2);
    mesh.add_triangle(2, 3, 0);
    ui.painter().add(mesh);
}

pub fn label(
    ui: &Ui,
    pos: Pos2,
    align: Align2,
    text: &str,
    size: f32,
    color: Color32,
    bold: bool,
) -> Rect {
    let galley = ui
        .painter()
        .layout_no_wrap(text.to_owned(), font(size, bold), color);
    let rect = align.anchor_size(pos, galley.size());
    ui.painter().galley(rect.min, galley, color);
    rect
}
