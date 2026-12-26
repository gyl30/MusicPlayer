use crate::{
    View,
    editor::Purpose,
    widgets::{Palette, TrackDrag, row},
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
        self.menu = self.library.menu(&self.state, menu);
        self.menu_index = None;
        self.menu_origin = pos;
        cx.notify();
    }

    pub(super) fn apply(&mut self, choice: Choice) {
        self.menu.clear();
        self.menu_index = None;
        let command = match choice {
            Choice::Send(c) => Some(c),
            Choice::Files => rfd::FileDialog::new().pick_files().map(Command::Import),
            Choice::Folder => rfd::FileDialog::new()
                .pick_folder()
                .map(|p| Command::Import(vec![p])),
            Choice::Edit(id) => {
                self.start_edit(id.map_or(Purpose::Create, Purpose::Rename));
                None
            }
            Choice::Confirm(label, command) => {
                self.menu.push((label, Choice::Send(command)));
                None
            }
        };
        if let Some(c) = command {
            if matches!(
                c,
                Command::Import(_)
                    | Command::Sort
                    | Command::Remove(_)
                    | Command::MoveTo(..)
                    | Command::AddTo(..)
            ) {
                self.open_source();
            }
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
        let height = px(self.menu.len() as f32 * 32. + 10.).min(size.height - px(12.));
        let width = px(208.);
        let pos = self.menu_origin;
        div()
            .absolute()
            .inset_0()
            .occlude()
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|s, _, _, cx| {
                    s.menu.clear();
                    cx.notify()
                }),
            )
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(|s, _, _, cx| {
                    s.menu.clear();
                    cx.notify()
                }),
            )
            .child(
                div()
                    .id("menu")
                    .absolute()
                    .occlude()
                    .overflow_y_scroll()
                    .w(width)
                    .h(height)
                    .top(pos.y.min(size.height - height - px(6.)))
                    .left(pos.x.min(size.width - width - px(6.)))
                    .rounded_md()
                    .border_1()
                    .border_color(p.edge)
                    .shadow_md()
                    .p(px(4.))
                    .bg(p.surface)
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .children(self.menu.iter().enumerate().map(|(i, (text, choice))| {
                        let choice = choice.clone();
                        row()
                            .id(("option", i))
                            .when(self.menu_index == Some(i), |d| d.bg(p.tint))
                            .h(px(32.))
                            .w_full()
                            .rounded_md()
                            .px(px(8.))
                            .cursor_pointer()
                            .hover(move |d| d.bg(p.tint))
                            .child(div().truncate().child(text.clone()))
                            .on_click(cx.listener(move |s, _, _, cx| {
                                s.apply(choice.clone());
                                cx.notify()
                            }))
                    })),
            )
    }

    pub(super) fn field(&self, p: Palette, cx: &Context<Self>) -> impl IntoElement {
        let mut label = self.editor.text.clone();
        let empty = label.is_empty();
        if self.editing {
            label.insert(self.editor.cursor, '│');
        }
        if empty {
            label.push_str(self.editor.purpose.hint());
        }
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
                .border_color(if self.editing { p.accent } else { p.edge })
                .bg(p.ink.opacity(0.05))
                .px(px(9.))
                .text_size(px(13.))
                .cursor_text()
                .text_color(if empty { p.muted } else { p.ink })
                .child(div().flex_1().truncate().child(label))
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
                .on_click(cx.listener(|s, _, _, cx| {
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
        let tab = |label: &'static str, active: bool, width: f32| {
            row()
                .id(label)
                .tab_index(0)
                .focus_visible(move |d| d.border_2().border_color(p.lyric_text))
                .flex_none()
                .w(px(width))
                .h(px(28.))
                .rounded(px(if p.classic { 3. } else { 14. }))
                .cursor_pointer()
                .justify_center()
                .text_size(px(13.))
                .text_color(p.muted)
                .font_weight(FontWeight::BOLD)
                .when(p.classic, |d| {
                    d.border_1().border_color(p.muted).bg(p.surface)
                })
                .when(active, |d| {
                    d.bg(if p.mac { rgb(0x707a86).into() } else { p.tint })
                        .text_color(if p.mac {
                            white()
                        } else if p.xp {
                            p.ink
                        } else {
                            p.active
                        })
                })
                .hover(move |d| d.bg(p.tint).text_color(p.ink))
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
            .child(tab("音乐库", state.playlist.is_none(), 68.))
            .child(tab("歌单", state.playlist.is_some(), 54.))
            .child(div().flex_1())
            .child(
                p.icon("search", 20)
                    .on_click(cx.listener(|s, _, window, cx| {
                        if s.searching {
                            s.finish_edit(false)
                        } else {
                            if s.lyrics && window.viewport_size().width < px(700.) {
                                s.toggle_lyrics(window, cx)
                            }
                            s.start_edit(Purpose::Search)
                        }
                        cx.notify();
                    })),
            )
            .child(popup("add", Menu::Import))
            .child(
                p.icon_button(
                    "lyrics-button",
                    if state.lyrics.is_empty() {
                        "lyrics-unavailable"
                    } else if self.lyrics {
                        "lyrics-active"
                    } else {
                        "lyrics"
                    },
                    20,
                )
                .on_click(cx.listener(|s, _, win, cx| s.toggle_lyrics(win, cx))),
            )
            .child(popup("theme", Menu::Theme))
    }

    pub(super) fn songs(&self, p: Palette, width: Pixels, cx: &Context<Self>) -> impl IntoElement {
        let columns = width >= px(800.);
        let compact = width < px(460.);
        let height = if compact { 34. } else { 40. };
        let artist =
            self.state.playlist.is_some() || self.state.grouping != player_core::Grouping::Artist;
        let album = columns
            && (self.state.playlist.is_some()
                || self.state.grouping != player_core::Grouping::Album);
        let mut body = div()
            .relative()
            .flex_1()
            .min_h_0()
            .mx(px(10.))
            .mb(px(10.))
            .when(p.classic, |d| {
                d.border_1().border_color(p.edge).bg(p.surface)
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
                    cx.processor(move |s, range: std::ops::Range<usize>, _, cx| {
                        range
                            .map(|i| {
                                let item = &s.library.rows[i];
                                let header = item.track.is_none();
                                let current = !header
                                    && (item.list.is_none() || item.list == s.state.playing_list)
                                    && s.state
                                        .current
                                        .as_ref()
                                        .is_some_and(|t| Some(t.id) == item.track);
                                let active = current || s.library.selected(i);
                                let tone = if active {
                                    p.active
                                } else if header {
                                    p.muted
                                } else {
                                    p.ink
                                };
                                let mut line = row()
                                    .id(("song", i))
                                    .w_full()
                                    .h(px(height))
                                    .cursor_pointer()
                                    .text_size(px(if compact { 13. } else { 15. }))
                                    .when(p.mac && i % 2 == 0 && !header, |d| d.bg(rgb(0xf0f4f8)))
                                    .child(
                                        row()
                                            .w_full()
                                            .h(px(if p.classic { height } else { height - 3. }))
                                            .when(!p.classic, |d| d.mx(px(4.)).rounded_lg())
                                            .when(active, |d| d.bg(p.selection))
                                            .when(!active, |d| d.hover(move |d| d.bg(p.tint)))
                                            .pb(px(3.))
                                            .pr(px(8.))
                                            .text_color(tone)
                                            .when(header || current, |d| {
                                                d.font_weight(FontWeight::BOLD)
                                            })
                                            .when(header, |d| {
                                                d.child(row().w(px(18.)).flex_none().when(
                                                    item.expandable,
                                                    |d| {
                                                        d.child(p.image(
                                                            if item.expanded {
                                                                "chevron-down"
                                                            } else {
                                                                "chevron-right"
                                                            },
                                                            18,
                                                        ))
                                                    },
                                                ))
                                            })
                                            .when(!header, |d| {
                                                d.pl(px(
                                                    if item.list.is_some()
                                                        || s.state.grouping
                                                            != player_core::Grouping::None
                                                    {
                                                        30.
                                                    } else {
                                                        10.
                                                    },
                                                ))
                                            })
                                            .child(
                                                div()
                                                    .min_w_0()
                                                    .truncate()
                                                    .when(columns && !header, |d| {
                                                        d.w((width - px(104.)) * 0.5)
                                                    })
                                                    .child(item.title.clone()),
                                            )
                                            .when(!header, |d| {
                                                let detail = |text: String| {
                                                    div()
                                                        .ml(px(10.))
                                                        .truncate()
                                                        .min_w_0()
                                                        .when(columns, |d| d.flex_1())
                                                        .font_weight(FontWeight::NORMAL)
                                                        .text_color(if active && p.classic {
                                                            white()
                                                        } else {
                                                            p.muted
                                                        })
                                                        .child(text)
                                                };
                                                d.when(artist, |d| {
                                                    d.child(detail(item.artist.clone()))
                                                })
                                                .when(album, |d| {
                                                    d.child(detail(item.album.clone()))
                                                })
                                                .when(!columns, |d| {
                                                    d.child(div().flex_1().min_w(px(6.)))
                                                })
                                                .child(
                                                    div()
                                                        .flex_none()
                                                        .text_color(if active {
                                                            tone
                                                        } else {
                                                            p.muted
                                                        })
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
                                    .on_click(cx.listener(move |s, e: &ClickEvent, _, cx| {
                                        s.editing = false;
                                        let Some(r) = s.library.rows.get(i) else {
                                            return;
                                        };
                                        let double = e.click_count() == 2;
                                        if r.track.is_none() {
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
                                    line = line.on_drag(TrackDrag(i), |drag, _, _, cx| {
                                        cx.new(|_| drag.clone())
                                    });
                                }
                                if item.list.is_some() {
                                    line = line.on_drop(cx.listener(
                                        move |s, drag: &TrackDrag, _, _| {
                                            if let Some(cmd) = s.library.reorder(drag.0, i, false) {
                                                if let Some(source) = s.library.rows[drag.0].list {
                                                    s.player.send(Command::Open(Some(source)))
                                                }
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
                .size_full(),
            );
        }
        let field_height = if self.editing || self.searching {
            41.
        } else {
            0.
        };
        let available = f32::from(self.panel_height)
            - Self::transport_height(p, width + px(20.))
            - 48.
            - field_height
            - 10.;
        if let Some(text) = self.library.empty_hint(&self.state)
            && let Some(hint) = player_desktop::layout::Hint::fit(
                text,
                !self.state.query.is_empty(),
                self.library.rows.len() as f32 * height,
                available,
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
                                .border_color(p.edge)
                                .rounded_lg()
                                .cursor_pointer()
                                .text_color(p.ink)
                                .bg(p.surface)
                                .hover(move |d| d.bg(p.tint))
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
