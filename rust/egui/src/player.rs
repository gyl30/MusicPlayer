use crate::{
    App,
    skin::{self, Skin, area, label, rgb},
};
use eframe::egui::{self, Align2, Color32, Rect, Sense, Ui, pos2, vec2};
use player_core::{Command, Mode, Snapshot, Theme, clock};
use std::time::Duration;

impl App {
    pub fn controls(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin, w: f32) -> f32 {
        let compact = player_desktop::layout::compact(w, k.theme);
        let side = if compact { 104. } else { 160. };
        let top = k.top + if compact { 16. } else { 14. };
        let art = area(k.margin + 6., top, side, side);
        let radius = if k.classic { 0 } else { 12 };
        if let Some((_, tex, _)) = &self.cover {
            egui::Image::new(tex)
                .corner_radius(radius)
                .paint_at(ui, art);
        } else {
            ui.painter().rect_filled(
                art,
                radius,
                rgb(if k.theme == Theme::Dark {
                    0x26292e
                } else {
                    0xeceef1
                }),
            );
            k.icon(ui, "song", art.center(), if compact { 42 } else { 64 });
        }
        let track = s.current.as_ref();
        let left = art.right() + 14.;
        let right = w - k.margin - 6.;
        let title = track.map_or("欢迎使用", |t| &t.title);
        let artist = track.map_or("本地音乐", |t| &t.artist);
        let album = track.map_or("", |t| &t.album);
        let mut clip = ui.new_child(egui::UiBuilder::new().max_rect(area(
            left,
            top,
            right - left,
            side + 12.,
        )));
        clip.set_clip_rect(clip.max_rect());
        let size = if compact {
            19.
        } else if k.classic {
            24.
        } else {
            27.
        };
        let title_width = ui
            .painter()
            .layout_no_wrap(title.to_owned(), skin::font(size, true), k.fg)
            .size()
            .x;
        if self.title != title {
            self.title = title.into();
            self.title_start = ui.input(|i| i.time);
        }
        let overflow = (title_width - right + left).max(0.);
        let offset = if overflow > 0. {
            ui.ctx().request_repaint_after(Duration::from_millis(30));
            let t = ui.input(|i| (i.time - self.title_start) as f32) * 35.;
            let span = overflow + 50.;
            (span - (t % (2. * span) - span).abs() - 25.).clamp(0., overflow)
        } else {
            0.
        };
        label(
            &clip,
            pos2(left - offset, top + if compact { 12. } else { 21. }),
            Align2::LEFT_CENTER,
            title,
            size,
            if k.theme == Theme::Xp {
                rgb(0x062577)
            } else {
                k.fg
            },
            true,
        );
        label(
            &clip,
            pos2(
                left,
                top + if compact {
                    37.
                } else if k.classic {
                    49.
                } else {
                    54.
                },
            ),
            Align2::LEFT_CENTER,
            artist,
            if compact { 13. } else { 16. },
            k.muted,
            false,
        );
        label(
            &clip,
            pos2(
                left,
                top + if compact {
                    57.
                } else if k.classic {
                    71.
                } else {
                    77.
                },
            ),
            Align2::LEFT_CENTER,
            album,
            if compact { 12. } else { 13. },
            k.muted,
            false,
        );

        let progress_y = top
            + if compact {
                79.
            } else if k.classic {
                94.
            } else {
                99.
            };
        let time_y = progress_y + if compact { 20. } else { 0. };
        let duration = if s.duration_ms == 0 {
            "--:--".to_owned()
        } else {
            clock(s.duration_ms)
        };
        let pos = label(
            ui,
            pos2(left, time_y),
            Align2::LEFT_CENTER,
            &clock(s.position_ms),
            13.,
            k.muted,
            false,
        );
        let end = label(
            ui,
            pos2(right, time_y),
            Align2::RIGHT_CENTER,
            &duration,
            13.,
            k.muted,
            false,
        );
        let (a, b) = if compact {
            (left, right)
        } else {
            (pos.right() + 9., end.left() - 8.)
        };
        let rect = area(a, progress_y - 12., b - a, 24.);
        if let Some(value) = meter(
            ui,
            k,
            rect,
            s.position_ms as f32 / s.duration_ms.max(1) as f32,
            false,
        ) && s.duration_ms > 0
        {
            self.player
                .send(Command::Seek((value * s.duration_ms as f32) as u64));
        }
        let y = top
            + if compact {
                141.
            } else if k.classic {
                134.
            } else {
                136.
            };
        let xs = if compact {
            let center = w * 0.5;
            [
                center - 66.,
                center - 36.,
                center,
                center + 36.,
                center + 66.,
                right - 57.,
            ]
        } else {
            [
                left + 16.,
                left + 54.,
                left + 98.,
                left + 142.,
                left + 180.,
                right - 99.,
            ]
        };
        let t = player_desktop::transport::Transport::from(s);
        for (i, (name, hint, cmd)) in [
            (t.mode.icon, t.mode.label, Command::CycleMode),
            ("previous", "上一首", Command::Previous),
            (t.toggle.icon, t.toggle.label, Command::Toggle),
            ("next", "下一首", Command::Next),
            ("stop", "停止", Command::Stop),
            (t.mute.icon, t.mute.label, Command::Mute),
        ]
        .into_iter()
        .enumerate()
        {
            let size = if compact { 18 } else { 22 } + if i == 2 { 8 } else { 0 };
            let id = ("transport", std::mem::discriminant(&cmd));
            let r = k.button_with_id(ui, id, name, hint, pos2(xs[i], y), size);
            if r.clicked() {
                self.player.send(cmd);
            }
            if i == 0 {
                r.context_menu(|ui| {
                    for mode in [
                        Mode::ListLoop,
                        Mode::SingleLoop,
                        Mode::Shuffle,
                        Mode::Sequential,
                    ] {
                        if ui.selectable_label(mode == s.mode, mode.label()).clicked() {
                            self.player.send(Command::SetMode(mode));
                            ui.close();
                        }
                    }
                });
            }
        }
        let vol_width = if compact { 38. } else { 78. };
        if let Some(v) = meter(
            ui,
            k,
            area(right - vol_width - 1., y - 12., vol_width, 24.),
            s.volume as f32 / 100.,
            true,
        ) {
            self.player.send(Command::Volume((v * 100.).round() as u8));
        }
        y + if compact { 52. } else { 56. }
    }
}

fn meter(ui: &Ui, k: Skin, r: Rect, frac: f32, volume: bool) -> Option<f32> {
    let response = ui.interact(
        r,
        ui.id().with(("meter", volume)),
        Sense::CLICK | Sense::DRAG,
    );
    let change = if let Some(p) = response.interact_pointer_pos() {
        Some(((p.x - r.left()) / r.width()).clamp(0., 1.))
    } else if volume && response.hovered() {
        let delta = ui.input(|i| i.smooth_scroll_delta.y);
        (delta != 0.).then_some((frac + delta.signum() * 0.05).clamp(0., 1.))
    } else {
        None
    };
    let f = change.unwrap_or(frac).clamp(0., 1.);
    let bar = r.shrink2(vec2(0., 10.));
    let bg = if k.theme == Theme::Dark {
        0x42464d
    } else if volume {
        0xcdcfd4
    } else {
        0xdadada
    };
    ui.painter().rect_filled(bar, 2, rgb(bg));
    let filled = area(bar.left(), bar.top(), bar.width() * f, 4.);
    if volume || !k.classic {
        ui.painter().rect_filled(filled, 2, k.accent);
    }
    if volume {
        response.on_hover_text(format!("{}%", (f * 100.).round()));
    } else {
        let center = pos2(r.left() + 6. + (r.width() - 12.) * f, r.center().y);
        if k.theme == Theme::Xp {
            ui.painter().rect(
                Rect::from_center_size(center, vec2(10., 16.)),
                2,
                Color32::WHITE,
                (1., skin::rgb(0x4a80a1)),
                egui::StrokeKind::Inside,
            );
        } else {
            ui.painter().circle_filled(center, 6., k.accent);
        }
    }
    change
}
