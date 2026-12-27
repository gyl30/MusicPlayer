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
        for classic in [false, true] {
            let mut order = families.clone();
            if classic {
                order.reverse();
            }
            order.extend_from_slice(&fallback);
            fonts.families.insert(family(classic, bold), order);
        }
    }
    ctx.set_fonts(fonts);
}

fn family(classic: bool, bold: bool) -> egui::FontFamily {
    match (classic, bold) {
        (false, false) => egui::FontFamily::Proportional,
        (false, true) => egui::FontFamily::Name("bold".into()),
        (true, false) => egui::FontFamily::Name("classic".into()),
        (true, true) => egui::FontFamily::Name("classic-bold".into()),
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

    pub fn font(self, size: f32, bold: bool) -> FontId {
        FontId::new(size, family(self.classic, bold))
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

    pub fn panel(self, ui: &Ui) -> Rect {
        let bounds = ui.max_rect();
        if !self.classic {
            return bounds;
        }
        let edge = if self.theme == Theme::Xp {
            0x7f9db9
        } else {
            0xa5a5a5
        };
        ui.painter().rect(
            bounds,
            0,
            Color32::WHITE,
            (1., rgb(edge)),
            egui::StrokeKind::Inside,
        );
        bounds.shrink(1.)
    }

    pub fn scroll_style(self, ui: &mut Ui) {
        let (width, radius, track, handle, hover) = match self.theme {
            Theme::Xp => (16., 2, 0xf7f7f2, 0xc1d3fb, 0xd5e2fd),
            Theme::Mac => (15., 6, 0xf6f6f6, 0x6faaec, 0x82b7f1),
            Theme::Dark => (8., 3, 0x141518, 0x454a52, 0x636973),
            Theme::Light => (8., 3, 0xfbfbfc, 0xcdd1d7, 0xa9afb8),
        };
        let scroll = &mut ui.spacing_mut().scroll;
        scroll.floating = false;
        scroll.fade.strength = 0.;
        scroll.foreground_color = false;
        scroll.bar_width = width - 2.;
        scroll.bar_inner_margin = 1.;
        scroll.bar_outer_margin = 1.;
        scroll.handle_min_length = if self.classic { 28. } else { 36. };
        let visuals = ui.visuals_mut();
        visuals.extreme_bg_color = rgb(track);
        for (state, color) in [
            (&mut visuals.widgets.inactive, handle),
            (&mut visuals.widgets.hovered, hover),
            (&mut visuals.widgets.active, hover),
        ] {
            state.bg_fill = rgb(color);
            state.corner_radius = egui::CornerRadius::same(radius);
        }
    }

    pub fn scroll_track(self, bounds: Rect) -> Rect {
        match self.theme {
            Theme::Xp if bounds.height() >= 64. => bounds.shrink2(vec2(0., 16.)),
            Theme::Mac if bounds.height() >= 64. => bounds.with_max_y(bounds.bottom() - 34.),
            _ => bounds,
        }
    }

    pub fn classic_scrollbar(
        self,
        ui: &Ui,
        bounds: Rect,
        body: &mut egui::scroll_area::ScrollAreaOutput<()>,
        step: f32,
    ) {
        let limit = body.content_size.y - body.inner_rect.height();
        let track = self.scroll_track(bounds);
        if limit <= 0. || track == bounds {
            return;
        }
        let mac = self.theme == Theme::Mac;
        let width = if mac { 15. } else { 16. };
        let rail = track.with_min_x(bounds.right() - width);
        let len = (rail.height() * body.inner_rect.height() / body.content_size.y).max(28.);
        let top = rail.top() + body.state.offset.y / limit * (rail.height() - len);
        let handle = area(rail.left() + 1., top, width - 2., len);
        if mac {
            ramp(
                ui,
                rail,
                true,
                &[
                    (0., rgb(0xd6d6d6)),
                    (0.3, rgb(0xf6f6f6)),
                    (1., Color32::WHITE),
                ],
            );
        }
        let hover = ui.rect_contains_pointer(handle);
        let edge = if mac { rgb(0x3767a8) } else { rgb(0x9ab0e8) };
        let radius = if mac { 6 } else { 2 };
        ui.painter()
            .rect_filled(handle, radius, rgb(if mac { 0x6faaec } else { 0xc1d3fb }));
        let inner = handle.shrink2(vec2(1., radius as f32));
        if mac {
            ramp(
                ui,
                inner,
                true,
                &[
                    (0., rgb(0x6ba5e8)),
                    (0.3, rgb(0xb9d8f8)),
                    (0.55, rgb(0x6faaec)),
                    (1., rgb(0x3e7fd0)),
                ],
            );
        } else {
            ramp(
                ui,
                inner,
                true,
                &[
                    (0., rgb(0xd2defc)),
                    (0.5, rgb(0xc1d3fb)),
                    (1., rgb(0xadc3f4)),
                ],
            );
        }
        if hover {
            ui.painter()
                .rect_filled(handle, radius, Color32::from_white_alpha(42));
        }
        ui.painter()
            .rect_stroke(handle, radius, (1., edge), egui::StrokeKind::Inside);
        let size = if mac { 17. } else { 16. };
        let up = if mac { rail.bottom() } else { bounds.top() };
        for (name, y, delta) in [
            ("scroll-up", up, -step),
            ("scroll-down", bounds.bottom() - size, step),
        ] {
            let rect = area(rail.left(), y, width, size);
            let hit = ui.interact(rect, body.id.with(name), Sense::click_and_drag());
            let (from, to, border) = if mac {
                (0xffffff, 0xd9d9d9, 0xb0b0b0)
            } else {
                (0xd2defc, 0xadc3f4, 0x9ab0e8)
            };
            ramp(ui, rect, true, &[(0., rgb(from)), (1., rgb(to))]);
            if hit.hovered() {
                ui.painter()
                    .rect_filled(rect, 0, Color32::from_white_alpha(48));
            }
            ui.painter().rect_stroke(
                rect,
                if mac { 0 } else { 2 },
                (1., rgb(border)),
                egui::StrokeKind::Inside,
            );
            self.icon(ui, name, rect.center(), 9);
            self.focus(
                ui,
                &hit,
                if delta < 0. {
                    "向上滚动"
                } else {
                    "向下滚动"
                },
            );
            if hit.clicked() {
                body.state.offset.y = (body.state.offset.y + delta).clamp(0., limit);
                body.state.store(ui.ctx(), body.id);
                ui.ctx().request_repaint();
            }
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
            .on_hover_text(hint)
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
    ramp(ui, r, false, &[(0., top), (1., bottom)]);
}

pub fn ramp(ui: &Ui, r: Rect, horizontal: bool, stops: &[(f32, Color32)]) {
    let mut mesh = egui::Mesh::default();
    for &(at, color) in stops {
        let (a, b) = if horizontal {
            let x = r.left() + at * r.width();
            (pos2(x, r.top()), pos2(x, r.bottom()))
        } else {
            let y = r.top() + at * r.height();
            (pos2(r.left(), y), pos2(r.right(), y))
        };
        let i = mesh.vertices.len() as u32;
        mesh.colored_vertex(a, color);
        mesh.colored_vertex(b, color);
        if i > 0 {
            mesh.add_triangle(i - 2, i - 1, i);
            mesh.add_triangle(i, i - 1, i + 1);
        }
    }
    ui.painter().add(mesh);
}

pub fn label(ui: &Ui, pos: Pos2, align: Align2, text: &str, font: FontId, color: Color32) -> Rect {
    let galley = ui.painter().layout_no_wrap(text.to_owned(), font, color);
    let rect = align.anchor_size(pos, galley.size());
    ui.painter().galley(rect.min, galley, color);
    rect
}
