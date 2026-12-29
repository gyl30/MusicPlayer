use crate::{
    App,
    skin::{self, Skin, area, label, rgb},
};
use eframe::egui::{self, Align2, Color32, Rect, Sense, Ui, pos2, vec2};
use player_core::{Command, Mode, Snapshot, Theme, clock};
use player_desktop::transport::VolumeKey;
use std::time::Duration;

impl App {
    pub fn controls(&mut self, ui: &mut Ui, s: &Snapshot, k: Skin, w: f32) -> f32 {
        let compact = player_desktop::layout::compact(w, k.theme);
        let side = if compact { 104. } else { 160. };
        let top = k.top + if compact { 16. } else { 14. };
        let art = area(k.margin + 6., top, side, side);
        let radius = if k.classic { 0 } else { 12 };
        if let Some(cover) = &self.cover {
            egui::Image::new(cover)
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
        let artist = s.artist_label();
        let album = s.album_label.as_str();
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
            .layout_no_wrap(title.to_owned(), k.font(size, true), k.fg)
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
            pos2(
                left - offset,
                top + if compact {
                    12.
                } else if k.classic {
                    17.
                } else {
                    20.
                },
            ),
            Align2::LEFT_CENTER,
            title,
            k.font(size, true),
            if k.theme == Theme::Xp {
                rgb(0x0a246a)
            } else {
                k.fg
            },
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
                    53.
                },
            ),
            Align2::LEFT_CENTER,
            artist,
            k.font(if compact { 13. } else { 16. }, false),
            k.muted,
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
                    76.
                },
            ),
            Align2::LEFT_CENTER,
            album,
            k.font(if compact { 12. } else { 13. }, false),
            k.muted,
        );

        if let Some(track) = track {
            let heights = if compact {
                [27., 21., 18.]
            } else if k.classic {
                [37., 25., 20.]
            } else {
                [42., 25., 20.]
            };
            let heading = ui
                .allocate_rect(area(left, top, right - left, heights[0]), Sense::click())
                .on_hover_cursor(egui::CursorIcon::PointingHand)
                .on_hover_ui(|ui| {
                    ui.label(title);
                    ui.small("双击定位当前歌曲");
                });
            if heading.double_clicked() {
                self.player.send(Command::LocateCurrent);
            }
            let mut y = top + heights[0];
            for (text, height) in [(track.artist.as_str(), heights[1]), (album, heights[2])] {
                if !text.is_empty() {
                    ui.allocate_rect(area(left, y, right - left, height), Sense::hover())
                        .on_hover_text(text);
                }
                y += height;
            }
        }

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
        let seek_id = ui.id().with("seek");
        let preview = ui.data(|data| data.get_temp::<f32>(seek_id));
        let elapsed = preview.map_or(s.position_ms, |value| (value * s.duration_ms as f32) as u64);
        let pos = label(
            ui,
            pos2(left, time_y),
            Align2::LEFT_CENTER,
            &clock(elapsed),
            k.font(13., false),
            k.muted,
        );
        let end = label(
            ui,
            pos2(right, time_y),
            Align2::RIGHT_CENTER,
            &duration,
            k.font(13., false),
            k.muted,
        );
        let (a, b) = if compact {
            (left, right)
        } else {
            (pos.right() + 9., end.left() - 8.)
        };
        let rect = area(a, progress_y - 12., b - a, 24.);
        if let Some(value) = self.meter(
            ui,
            k,
            rect,
            s.position_ms as f32 / s.duration_ms.max(1) as f32,
            Some(s.duration_ms),
            seek_id,
        ) && s.duration_ms > 0
        {
            self.player.send(Command::CommitSeek(value.into()));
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
                right - 56.,
            ]
        } else {
            [
                left + 16.,
                left + 54.,
                left + 98.,
                left + 142.,
                left + 180.,
                right - 98.,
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
            let r = k
                .button_with_id(ui, id, name, hint, pos2(xs[i], y), size)
                .on_hover_text(hint);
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
        if let Some(v) = self.meter(
            ui,
            k,
            area(right - vol_width - 1., y - 12., vol_width, 24.),
            s.volume as f32 / 100.,
            None,
            ui.id().with("volume"),
        ) {
            self.player.send(Command::Volume((v * 100.).round() as u8));
        }
        y + if compact { 52. } else { 56. }
    }

    fn meter(
        &mut self,
        ui: &Ui,
        k: Skin,
        r: Rect,
        frac: f32,
        duration: Option<u64>,
        id: egui::Id,
    ) -> Option<f32> {
        let volume = duration.is_none();
        let sense = if volume {
            Sense::click_and_drag()
        } else {
            Sense::CLICK | Sense::DRAG
        };
        let response = ui.interact(r, id, sense);
        let fraction = |p: egui::Pos2| ((p.x - r.left()) / r.width()).clamp(0., 1.);
        if let Some(ms) = duration.filter(|&ms| ms > 0)
            && let Some(p) = response.hover_pos()
        {
            egui::Tooltip::for_widget(&response)
                .at_pointer()
                .show(|ui| {
                    ui.label(clock((fraction(p) * ms as f32) as u64));
                });
        }
        let change = if let Some(p) = response.interact_pointer_pos() {
            if volume {
                response.request_focus();
            }
            Some(fraction(p))
        } else if volume {
            let current = (frac * 100.).round() as u8;
            let focused = response.has_focus();
            let value = ui.input(|i| {
                let mut value = current;
                for event in &i.events {
                    use egui::Key;
                    let adjustment = match event {
                        egui::Event::Key {
                            key,
                            pressed: true,
                            modifiers,
                            ..
                        } if focused && modifiers.is_none() => match key {
                            Key::ArrowUp | Key::ArrowRight => VolumeKey::Up,
                            Key::ArrowDown | Key::ArrowLeft => VolumeKey::Down,
                            Key::Home => VolumeKey::Home,
                            Key::End => VolumeKey::End,
                            _ => continue,
                        },
                        egui::Event::MouseWheel { delta, unit, .. }
                            if response.hovered()
                                && delta.y != 0.
                                && (*unit != egui::MouseWheelUnit::Line
                                    || self.wheel.accept(delta.y)) =>
                        {
                            if delta.y > 0. {
                                VolumeKey::Up
                            } else {
                                VolumeKey::Down
                            }
                        }
                        _ => continue,
                    };
                    value = adjustment.apply(value);
                }
                value
            });
            (value != current).then_some(value as f32 / 100.)
        } else {
            None
        };
        if volume && response.has_focus() {
            ui.memory_mut(|m| {
                m.set_focus_lock_filter(
                    response.id,
                    egui::EventFilter {
                        horizontal_arrows: true,
                        vertical_arrows: true,
                        ..Default::default()
                    },
                )
            });
            ui.painter()
                .rect_stroke(r, 3, (1., k.accent), egui::StrokeKind::Inside);
        }
        if !volume
            && change.is_some()
            && ui.data(|data| data.get_temp::<f32>(response.id)).is_none()
        {
            self.player.send(Command::BeginSeek);
        }
        let f = change.unwrap_or(frac).clamp(0., 1.);
        let change = if volume {
            if response.is_pointer_button_down_on() {
                if let Some(value) = change {
                    self.player
                        .send(Command::PreviewVolume((value * 100.).round() as u8));
                }
                None
            } else {
                change
            }
        } else if response.clicked() || response.drag_stopped() {
            ui.data_mut(|data| data.remove::<f32>(response.id));
            change
        } else {
            let old = ui.data(|data| data.get_temp::<f32>(response.id));
            if old != change {
                ui.data_mut(|data| match change {
                    Some(value) => {
                        data.insert_temp(response.id, value);
                    }
                    None => data.remove::<f32>(response.id),
                });
                ui.ctx().request_repaint();
            }
            None
        };
        if !volume && k.classic {
            classic_seek(ui, k, r, f, response.hovered() || response.dragged());
            return change;
        }
        let bar = r.shrink2(vec2(if volume { 1. } else { 0. }, 10.));
        let bg = if k.theme == Theme::Dark {
            0x42464d
        } else if volume {
            0xcdcfd4
        } else {
            0xdadada
        };
        ui.painter().rect_filled(bar, 2, rgb(bg));
        let filled = area(bar.left(), bar.top(), bar.width() * f, 4.);
        ui.painter().rect_filled(filled, 2, k.accent);
        if volume {
            response
                .widget_info(|| egui::WidgetInfo::slider(true, (f * 100.).round() as f64, "音量"));
            response.on_hover_text(format!("{}%", (f * 100.).round()));
        } else {
            let center = pos2(r.left() + 6. + (r.width() - 12.) * f, r.center().y);
            ui.painter().circle_filled(center, 6., k.accent);
        }
        change
    }
}

fn classic_seek(ui: &Ui, k: Skin, r: Rect, f: f32, hovered: bool) {
    let xp = k.theme == Theme::Xp;
    let size = if xp { vec2(10., 16.) } else { vec2(14., 14.) };
    let center = pos2(
        r.left() + size.x / 2. + (r.width() - size.x) * f,
        r.center().y,
    );
    let rest = area(center.x, center.y - 3., r.right() - center.x, 6.);
    let fill = area(r.left(), center.y - 3., center.x - r.left(), 6.);
    let radius = if xp { 0 } else { 3 };
    let paint = ui.painter();
    let stroke = egui::StrokeKind::Inside;
    if xp {
        paint.rect_filled(rest, 0, Color32::WHITE);
        skin::gradient(ui, fill, rgb(0x8fe08f), rgb(0x1e8e1e));
    } else {
        skin::gradient(ui, rest, rgb(0xb4b4b4), rgb(0xe2e2e2));
        skin::gradient(ui, fill, rgb(0xa9cff5), rgb(0x3b78be));
    }
    paint.rect_stroke(
        rest,
        radius,
        (1., rgb(if xp { 0x9d9a8b } else { 0x9a9a9a })),
        stroke,
    );
    paint.rect_stroke(
        fill,
        radius,
        (1., rgb(if xp { 0x1e7a1e } else { 0x2e61a0 })),
        stroke,
    );
    if xp {
        let handle = Rect::from_center_size(center, size);
        skin::gradient(ui, handle, Color32::WHITE, rgb(0xecebe6));
        paint.rect_stroke(
            handle,
            2,
            (1., rgb(if hovered { 0xe59700 } else { 0x5b7a95 })),
            stroke,
        );
    } else {
        paint.circle(
            center,
            6.5,
            rgb(0x5796dd),
            (1., rgb(if hovered { 0x123a6e } else { 0x2a5890 })),
        );
        paint.circle_filled(center + vec2(0., 1.5), 4.5, rgb(0x7db5f0));
        paint.circle_filled(center + vec2(0., 3.), 2.5, rgb(0xcce6ff));
    }
}
