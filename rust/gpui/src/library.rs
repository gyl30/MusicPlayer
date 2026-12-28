use crate::{
    View,
    editor::Purpose,
    widgets::{Palette, Tooltip, TrackDrag, gradient, row},
};
use gpui::{prelude::*, *};
use player_core::Command;
use player_desktop::library::{Choice, Menu};

impl View {
    pub(super) fn popup(&mut self, menu: Menu, pos: Point<Pixels>, cx: &mut Context<Self>) {
        if let Menu::Context(Some(i)) = menu
            && !self.library.selected(i)
        {
            self.library.select(i, false, false);
        }
        self.parent_menu.clear();
        self.menu_scroll = ScrollHandle::new();
        self.menu = self.library.menu(&self.state, menu);
        self.menu_index = None;
        self.menu_origin = pos;
        cx.notify();
    }

    pub(super) fn menu_back(&mut self) {
        self.menu = std::mem::take(&mut self.parent_menu);
        self.menu_index = None;
        self.menu_scroll = ScrollHandle::new();
    }

    pub(super) fn apply(&mut self, choice: Choice, window: &mut Window, cx: &mut Context<Self>) {
        if !choice.enabled() {
            return;
        }
        self.menu_index = None;
        self.menu_scroll = ScrollHandle::new();
        if let Choice::Submenu(entries) = choice {
            self.parent_menu = std::mem::replace(&mut self.menu, entries);
            return;
        }
        self.menu.clear();
        self.parent_menu.clear();
        let command = match choice {
            Choice::Disabled | Choice::Separator | Choice::Submenu(_) => None,
            Choice::Send(c) => Some(c),
            Choice::Files(target) => rfd::FileDialog::new()
                .add_filter("音频文件", player_core::AUDIO_EXTENSIONS)
                .pick_files()
                .map(|paths| Command::ImportTo(target, paths)),
            Choice::Folder(target) => rfd::FileDialog::new()
                .pick_folder()
                .map(|p| Command::ImportTo(target, vec![p])),
            Choice::Edit(id) => {
                self.start_edit(id.map_or(Purpose::Create, Purpose::Rename), window, cx);
                None
            }
            Choice::Confirm(label, command) => {
                self.menu.push((label, Choice::Send(command)));
                None
            }
        };
        if let Some(c) = command {
            self.player.send(c);
        }
    }

    pub(super) fn open_source(&self) {
        if self.library.source() != self.state.playlist {
            self.player.send(Command::Open(self.library.source()));
        }
    }

    pub(super) fn popup_view(
        &self,
        p: Palette,
        size: Size<Pixels>,
        cx: &Context<Self>,
    ) -> impl IntoElement {
        let submenu = !self.parent_menu.is_empty();
        let song_menu = matches!(
            self.menu.first(),
            Some((
                _,
                Choice::Send(player_core::Command::PlayIn(..) | player_core::Command::Play(_))
            ))
        );
        let disabled = rgb(match p.theme {
            player_core::Theme::Dark => 0x8a9aae,
            player_core::Theme::Light => 0x8895a7,
            player_core::Theme::Xp => 0x8a877b,
            player_core::Theme::Mac => 0x8a8a8a,
        });
        let action = player_desktop::library::confirmation(&self.menu);
        let confirmation = action.is_some();
        let row_height = if confirmation {
            76.
        } else if song_menu {
            29.
        } else {
            32.
        };
        let height = px(self
            .menu
            .iter()
            .map(|(_, c)| {
                if matches!(c, Choice::Separator) {
                    3.
                } else {
                    row_height
                }
            })
            .sum::<f32>()
            + if submenu || confirmation { 42. } else { 10. })
        .min(size.height - px(12.));
        let width = if confirmation {
            px(410.).min(size.width - px(12.))
        } else if player_desktop::library::is_information(&self.menu) {
            px(310.).min(size.width - px(12.))
        } else if song_menu {
            px(176.)
        } else {
            px(208.)
        };
        let border = px(if p.xp { 3. } else { 1. });
        let pos = self.menu_origin - point(border, border);
        div()
            .absolute()
            .inset_0()
            .occlude()
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|s, _, _, cx| {
                    s.menu.clear();
                    s.parent_menu.clear();
                    cx.notify()
                }),
            )
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(|s, _, _, cx| {
                    s.menu.clear();
                    s.parent_menu.clear();
                    cx.notify()
                }),
            )
            .child(
                div()
                    .id("menu")
                    .absolute()
                    .occlude()
                    .flex()
                    .flex_col()
                    .w(width)
                    .h(height)
                    .top(pos.y.min(size.height - height - px(6.)).max(px(0.)))
                    .left(pos.x.min(size.width - width - px(6.)).max(px(0.)))
                    .when(!song_menu, |d| d.rounded_md().shadow_md())
                    .text_size(px(13.))
                    .border_1()
                    .border_color(p.border)
                    .p(px(4.))
                    .bg(p.surface)
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .when(submenu || confirmation, |d| {
                        let back = row()
                            .id("back")
                            .flex_1()
                            .h_full()
                            .px(px(8.))
                            .cursor_pointer()
                            .when(p.window_hovered, |d| d.hover(move |d| d.bg(p.tint)))
                            .child(if confirmation {
                                "取消"
                            } else {
                                "‹  返回"
                            })
                            .on_click(cx.listener(|s, _, _, cx| {
                                s.menu_back();
                                cx.notify()
                            }));
                        d.child(row().flex_none().h(px(32.)).w_full().child(back).when_some(
                            action,
                            |d, action| {
                                d.child(
                                    row()
                                        .id("accept")
                                        .flex_1()
                                        .h_full()
                                        .justify_center()
                                        .cursor_pointer()
                                        .when(self.menu_index == Some(0), |d| d.bg(p.tint))
                                        .when(p.window_hovered, |d| d.hover(move |d| d.bg(p.tint)))
                                        .child(action)
                                        .on_click(cx.listener(|s, _, window, cx| {
                                            if let Some((_, choice)) = s.menu.first() {
                                                s.apply(choice.clone(), window, cx);
                                                cx.notify();
                                            }
                                        })),
                                )
                            },
                        ))
                    })
                    .child(
                        div()
                            .id("options")
                            .flex_1()
                            .min_h_0()
                            .overflow_y_scroll()
                            .track_scroll(&self.menu_scroll)
                            .children(self.menu.iter().enumerate().map(|(i, (text, choice))| {
                                if matches!(choice, Choice::Separator) {
                                    return row()
                                        .id(("option", i))
                                        .h(px(3.))
                                        .child(div().h(px(1.)).w_full().bg(p.border));
                                }
                                let enabled = choice.enabled();
                                let submenu = matches!(choice, Choice::Submenu(_));
                                row()
                                    .id(("option", i))
                                    .role(Role::MenuItem)
                                    .aria_label(text.clone())
                                    .when(!confirmation && self.menu_index == Some(i), |d| {
                                        d.bg(p.tint)
                                    })
                                    .when(confirmation, |d| d.flex_none().min_h(px(row_height)))
                                    .when(!confirmation, |d| d.h(px(row_height)))
                                    .w_full()
                                    .rounded_md()
                                    .pl(px(if song_menu { 20. } else { 8. }))
                                    .pr(px(5.))
                                    .child(
                                        div()
                                            .flex_1()
                                            .min_w_0()
                                            .whitespace_normal()
                                            .when(!confirmation, |d| d.truncate())
                                            .child(text.clone()),
                                    )
                                    .when(submenu, |d| d.child("›"))
                                    .when(!enabled, |d| d.text_color(disabled))
                                    .when(enabled && !confirmation, |d| {
                                        d.cursor_pointer()
                                            .when(p.window_hovered, |d| {
                                                d.hover(move |d| d.bg(p.tint))
                                            })
                                            .on_click(cx.listener(move |s, _, window, cx| {
                                                if let Some((_, choice)) = s.menu.get(i) {
                                                    s.apply(choice.clone(), window, cx);
                                                    cx.notify()
                                                }
                                            }))
                                    })
                            })),
                    ),
            )
    }

    pub(super) fn field(&self, p: Palette, cx: &Context<Self>) -> impl IntoElement {
        let mut label = self.editor.text.clone();
        let empty = label.is_empty();
        let selection = self.editor.selection();
        if self.editing && selection.is_empty() {
            label.insert(self.editor.cursor, '│');
        }
        if empty {
            label.push_str(self.editor.purpose.hint());
        }
        let highlight = (self.editing && !selection.is_empty()).then_some((
            selection,
            HighlightStyle {
                color: Some(if p.classic { white() } else { p.fg }),
                background_color: Some(p.selected),
                ..Default::default()
            },
        ));
        let label = StyledText::new(label).with_highlights(highlight);
        let handle = self.focus.clone();
        let view = cx.entity();
        row().flex_none().h(px(41.)).px(px(10.)).pb(px(10.)).child(
            row()
                .id("edit")
                .w_full()
                .h_full()
                .relative()
                .rounded_lg()
                .border_1()
                .border_color(if self.editing { p.accent } else { p.border })
                .bg(p.fg.opacity(0.05))
                .px(px(9.))
                .text_size(px(13.))
                .cursor_text()
                .text_color(if empty { p.muted } else { p.fg })
                .child(div().flex_1().min_w_0().truncate().child(label))
                .when(
                    self.searching && !empty && !self.state.query.is_empty(),
                    |d| {
                        d.child(
                            div()
                                .mx(px(6.))
                                .flex_none()
                                .text_color(p.muted)
                                .child(format!("{} 首", self.state.result_count())),
                        )
                    },
                )
                .when(self.editing, |d| {
                    d.child(
                        canvas(
                            |_, _, _| (),
                            move |bounds, _, window, cx| {
                                window.handle_input(
                                    &handle,
                                    ElementInputHandler::new(bounds, view),
                                    cx,
                                );
                            },
                        )
                        .absolute()
                        .size_full(),
                    )
                })
                .on_click(cx.listener(|s, _, window, cx| {
                    window.focus(&s.focus, cx);
                    s.editing = true;
                    cx.notify()
                }))
                .when(!empty, |d| {
                    d.child(p.icon("clear", 14).on_click(cx.listener(|s, _, win, cx| {
                        s.editor = crate::Editor::new(s.editor.purpose, String::new());
                        s.edited(win, cx);
                    })))
                }),
        )
    }

    pub(super) fn toolbar(&self, p: Palette, cx: &Context<Self>) -> impl IntoElement {
        let state = &self.state;
        let view = cx.weak_entity();
        let available = !state.lyrics.is_empty();
        let lyrics = player_desktop::transport::lyrics_button(available, self.lyrics);
        let tip = player_desktop::transport::lyrics_tooltip(available, self.lyrics);
        let tab = |label: &'static str, active: bool, width: f32| {
            row()
                .id(label)
                .tab_index(0)
                .focus_visible(move |d| d.border_2().border_color(p.lyric_text))
                .flex_none()
                .w(px(width))
                .h(px(if p.xp {
                    30.
                } else if p.mac {
                    26.
                } else {
                    28.
                }))
                .cursor_pointer()
                .justify_center()
                .text_size(px(13.))
                .when(!p.classic, |d| {
                    d.rounded(px(14.))
                        .font_weight(FontWeight::BOLD)
                        .text_color(if active { p.active } else { p.muted })
                        .when(active, |d| d.bg(p.tint))
                })
                .when(p.classic, |d| d.relative().top(px(1.)).border_1())
                .when(p.mac, |d| {
                    let (top, bottom, border) = if active {
                        (0x676f7b, 0x727c88, 0x4a5058)
                    } else {
                        (0xfdfdfd, 0xd3d3d3, 0x8e8e8e)
                    };
                    d.rounded(px(4.))
                        .bg(gradient(180., top, bottom))
                        .border_color(rgb(border))
                        .when(active, |d| d.text_color(white()))
                })
                .when(p.xp, |d| {
                    d.rounded_t(px(3.))
                        .border_color(rgb(0x919b9c))
                        .bg(gradient(180., 0xffffff, 0xecebe5))
                        .when(active, |d| {
                            d.bg(rgb(0xfcfcfe)).child(
                                div()
                                    .absolute()
                                    .top_0()
                                    .w_full()
                                    .h(px(3.))
                                    .bg(rgb(0xe68b2c)),
                            )
                        })
                })
                .when(!active && p.window_hovered, |d| {
                    d.hover(move |d| d.bg(p.tint).text_color(p.fg))
                })
                .child(label)
                .on_click(cx.listener(move |s, _, w, cx| {
                    if s.lyrics && w.viewport_size().width < px(700.) {
                        s.toggle_lyrics(w, cx)
                    }
                    if !active {
                        s.player.send(Command::Open(if label == "音乐库" {
                            None
                        } else {
                            s.state.playlists.first().map(|p| p.id)
                        }));
                    }
                }))
        };
        let popup = |name, menu| {
            p.icon(name, 20).on_click(
                cx.listener(move |s, e: &ClickEvent, _, cx| s.popup(menu, e.position(), cx)),
            )
        };
        row()
            .flex_none()
            .w_full()
            .h(px(48.))
            .px(px(10.))
            .gap(px(6.))
            .child(tab(
                "音乐库",
                state.playlist.is_none(),
                if p.classic { 69. } else { 68. },
            ))
            .child(tab(
                "歌单",
                state.playlist.is_some(),
                if p.classic { 56. } else { 54. },
            ))
            .child(div().flex_1())
            .child(
                p.icon("search", 20)
                    .on_click(cx.listener(|s, _, window, cx| {
                        if s.searching {
                            s.finish_edit(false)
                        } else {
                            s.open_search(window, cx)
                        }
                        cx.notify();
                    })),
            )
            .child(popup("add", Menu::Import))
            .child(
                p.icon_button("lyrics-button", lyrics.icon, 20)
                    .role(Role::Button)
                    .aria_label(lyrics.label)
                    .aria_description(tip)
                    .tooltip(move |_, cx| cx.new(|_| Tooltip::Lyrics(view.clone(), p)).into())
                    .on_click(cx.listener(|s, _, win, cx| s.toggle_lyrics(win, cx))),
            )
            .child(popup("theme", Menu::Theme))
    }

    pub(super) fn songs(
        &self,
        p: Palette,
        width: Pixels,
        available: Pixels,
        cx: &Context<Self>,
    ) -> impl IntoElement {
        let columns = width >= px(800.);
        let compact = width < px(460.);
        let height = if compact { 34. } else { 40. };
        let artist =
            self.state.playlist.is_some() || self.state.grouping != player_core::Grouping::Artist;
        let album = columns
            && (self.state.playlist.is_some()
                || self.state.grouping != player_core::Grouping::Album);
        let viewport = available - px(if p.classic { 2. } else { 0. });
        let extent = px(self.library.rows.len() as f32 * height);
        let scrollbar = extent > viewport && viewport > px(34.);
        let inner = width
            - px(if p.classic { 2. } else { 0. })
            - if scrollbar {
                p.scrollbar_width()
            } else {
                px(0.)
            };
        let mut body = row()
            .relative()
            .flex_1()
            .min_h_0()
            .mx(px(10.))
            .mb(px(10.))
            .when(p.classic, |d| {
                d.border_1().border_color(p.list_border).bg(p.surface)
            })
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(|s, e: &MouseDownEvent, _, cx| {
                    s.popup(Menu::Context(None), e.position, cx)
                }),
            );
        if !self.library.rows.is_empty() {
            body = body.child(
                uniform_list(
                    "songs",
                    self.library.rows.len(),
                    cx.processor(move |s, range: std::ops::Range<usize>, window, cx| {
                        range
                            .map(|i| {
                                let item = &s.library.rows[i];
                                let header = item.id().is_none();
                                let current = item.is_current(&s.state);
                                let colors = p.song(current, s.library.selected(i));
                                let tone = if header { colors.detail } else { colors.title };
                                let matched = |text: &str| {
                                    let label = StyledText::new(text.to_owned());
                                    if s.state.query.is_empty() || (header && item.list.is_some()) {
                                        return label;
                                    }
                                    let style = HighlightStyle {
                                        color: Some(p.fg),
                                        background_color: Some(p.match_background),
                                        ..Default::default()
                                    };
                                    label.with_highlights(
                                        player_core::match_ranges(
                                            item.group_name().unwrap_or(text),
                                            &s.state.query,
                                        )
                                        .into_iter()
                                        .map(|range| (range, style)),
                                    )
                                };
                                let nested = item.list.is_some()
                                    || s.state.grouping != player_core::Grouping::None;
                                let left = px(if header {
                                    22.
                                } else if nested {
                                    34.
                                } else {
                                    10.
                                });
                                let font = px(if compact { 13. } else { 15. });
                                let space = (inner - left - px(76.)).max(px(0.));
                                let mut run = window.text_style().to_run(item.title().len());
                                if current || header {
                                    run.font.weight = FontWeight::BOLD;
                                }
                                let title_width = if columns && !header {
                                    space / 2. - px(16.)
                                } else {
                                    window
                                        .text_system()
                                        .layout_line(item.title(), font, &[run], None)
                                        .width
                                        .ceil()
                                        .min(space)
                                };
                                let details = if columns {
                                    space / 2.
                                } else {
                                    space - title_width - px(10.)
                                };
                                let inset = px(if p.classic { 0. } else { 4. });
                                let mut line = row()
                                    .id(("song", i))
                                    .w_full()
                                    .h(px(height))
                                    .cursor_pointer()
                                    .text_size(font)
                                    .when(p.mac && item.striped, |d| d.bg(rgb(0xf1f5fa)))
                                    .child(
                                        row()
                                            .w_full()
                                            .h(px(if p.classic { height } else { height - 3. }))
                                            .when(!p.classic, |d| d.mx(px(4.)).rounded_lg())
                                            .when_some(colors.background, |d, bg| d.bg(bg))
                                            .when(
                                                colors.background.is_none() && p.window_hovered,
                                                |d| d.hover(move |d| d.bg(p.row_hover)),
                                            )
                                            .pb(px(if p.classic { 1. } else { 3. }))
                                            .pr(px(12.) - inset)
                                            .text_color(tone)
                                            .when(header || current, |d| {
                                                d.font_weight(FontWeight::BOLD)
                                            })
                                            .when(header, |d| {
                                                d.child(
                                                    row()
                                                        .w(left - inset)
                                                        .justify_center()
                                                        .flex_none()
                                                        .when(item.expandable, |d| {
                                                            d.child(p.image(
                                                                if item.expanded {
                                                                    "chevron-down"
                                                                } else {
                                                                    "chevron-right"
                                                                },
                                                                18,
                                                            ))
                                                        }),
                                                )
                                            })
                                            .when(!header, |d| d.pl(left - inset))
                                            .child(
                                                div()
                                                    .w(title_width)
                                                    .flex_none()
                                                    .whitespace_nowrap()
                                                    .when(columns || title_width >= space, |d| {
                                                        d.truncate()
                                                    })
                                                    .child(matched(item.title())),
                                            )
                                            .when(!header, |d| {
                                                let detail =
                                                    |text: &str, gap: f32, width: Pixels| {
                                                        div()
                                                            .ml(px(gap))
                                                            .w(width)
                                                            .flex_none()
                                                            .truncate()
                                                            .font_weight(FontWeight::NORMAL)
                                                            .text_color(colors.detail)
                                                            .child(matched(text))
                                                    };
                                                let gap = if columns { 16. } else { 10. };
                                                let show_artist = artist
                                                    && (details >= font * 2.
                                                        || (details > px(0.)
                                                            && window
                                                                .text_system()
                                                                .layout_line(
                                                                    item.artist(),
                                                                    font,
                                                                    &[window.text_style().to_run(
                                                                        item.artist().len(),
                                                                    )],
                                                                    None,
                                                                )
                                                                .width
                                                                <= details));
                                                d.when(show_artist, |d| {
                                                    d.child(detail(
                                                        item.artist(),
                                                        gap,
                                                        if album {
                                                            details / 2. - px(16.)
                                                        } else {
                                                            details
                                                        },
                                                    ))
                                                })
                                                .when(album, |d| {
                                                    d.child(detail(
                                                        item.album(),
                                                        16.,
                                                        if artist { details / 2. } else { details },
                                                    ))
                                                })
                                                .child(div().flex_1())
                                                .child(
                                                    div()
                                                        .flex_none()
                                                        .when(!p.classic, |d| d.pt(px(3.)))
                                                        .text_color(colors.duration)
                                                        .child(item.duration.clone()),
                                                )
                                            }),
                                    )
                                    .on_mouse_down(
                                        MouseButton::Right,
                                        cx.listener(move |s, e: &MouseDownEvent, _, cx| {
                                            cx.stop_propagation();
                                            s.popup(Menu::Context(Some(i)), e.position, cx)
                                        }),
                                    )
                                    .on_click(cx.listener(move |s, e: &ClickEvent, window, cx| {
                                        window.focus(&s.focus, cx);
                                        s.editing = false;
                                        let Some(r) = s.library.rows.get(i) else {
                                            return;
                                        };
                                        let double = e.click_count() == 2;
                                        if r.id().is_none() {
                                            let expand = if r.list.is_some() {
                                                if e.position().x <= px(33.) {
                                                    !double
                                                } else {
                                                    double
                                                }
                                            } else {
                                                !double
                                            };
                                            s.library.select(i, false, false);
                                            s.open_source();
                                            if expand {
                                                s.library.toggle(i, &s.state)
                                            }
                                        } else {
                                            let play = r.play();
                                            s.library.select(
                                                i,
                                                e.modifiers().control,
                                                e.modifiers().shift,
                                            );
                                            if double && let Some(cmd) = play {
                                                s.player.send(cmd);
                                            }
                                        }
                                        cx.notify()
                                    }));
                                if !header {
                                    let view = cx.weak_entity();
                                    line = line
                                        .tooltip(move |_, cx| {
                                            cx.new(|_| Tooltip::Song(view.clone(), p, i)).into()
                                        })
                                        .on_drag(TrackDrag(i), |drag, _, _, cx| {
                                            cx.new(|_| drag.clone())
                                        });
                                }
                                if let Some(id) = item.list {
                                    line = line
                                        .on_drop(cx.listener(
                                            move |s, paths: &ExternalPaths, _, _| {
                                                player_desktop::drop_files::import(
                                                    &s.player,
                                                    Some(id),
                                                    paths.paths().to_vec(),
                                                );
                                            },
                                        ))
                                        .on_drop(cx.listener(
                                            move |s, drag: &TrackDrag, window, _| {
                                                let scroll = &s.songs.0.borrow().base_handle;
                                                let center = scroll.bounds().top()
                                                    + scroll.offset().y
                                                    + px((i as f32 + 0.5) * height);
                                                let after = window.mouse_position().y > center;
                                                if let Some(cmd) =
                                                    s.library.reorder(drag.0, i, after)
                                                {
                                                    s.player.send(cmd)
                                                }
                                            },
                                        ));
                                }
                                line
                            })
                            .collect()
                    }),
                )
                .track_scroll(&self.songs)
                .h_full()
                .flex_1()
                .min_w_0(),
            );
            if scrollbar {
                body = body.child(self.scroll_bar(p, viewport, px(height), extent, cx));
            }
        }
        if let Some(text) = self.library.empty_hint(&self.state)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                text,
                !self.state.query.is_empty(),
                self.library.rows.len() as f32 * height,
                available.into(),
            )
        {
            body = body.child(
                div()
                    .absolute()
                    .inset_0()
                    .flex()
                    .flex_col()
                    .items_center()
                    .justify_center()
                    .gap(px(12.))
                    .text_size(px(13.))
                    .text_color(p.muted)
                    .pt(px(hint.top))
                    .child(hint.text)
                    .when(hint.button, |d| {
                        d.child(
                            row()
                                .id("empty-add")
                                .justify_center()
                                .w(px(74.))
                                .h(px(36.))
                                .border_1()
                                .border_color(p.border)
                                .rounded_lg()
                                .cursor_pointer()
                                .text_color(p.fg)
                                .bg(p.surface)
                                .when(p.window_hovered, |d| d.hover(move |d| d.bg(p.tint)))
                                .child(if self.state.query.is_empty() {
                                    "添加音乐"
                                } else {
                                    "清空搜索"
                                })
                                .on_click(cx.listener(|s, e: &ClickEvent, _, cx| {
                                    if s.state.query.is_empty() {
                                        s.popup(Menu::Import, e.position(), cx)
                                    } else {
                                        s.finish_edit(false);
                                        cx.notify();
                                    }
                                })),
                        )
                    }),
            );
        }
        body
    }
}
