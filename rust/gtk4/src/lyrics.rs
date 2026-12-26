use super::gtk;
use gtk::{glib, pango, prelude::*};
use player_core::{Command, Player, Snapshot};
use std::sync::Arc;

pub fn mount(
    content: &gtk::Box,
    stack: &gtk::Stack,
    lyrics_toggle: &gtk::ToggleButton,
    player: &Player,
) -> impl FnMut(&gtk::ApplicationWindow, &Snapshot, Option<&Snapshot>) -> i32 + use<> {
    let lyrics_toggle = lyrics_toggle.clone();
    let lyrics = gtk::ListBox::new();
    lyrics.add_css_class("lyrics");
    lyrics.set_selection_mode(gtk::SelectionMode::None);
    let controller = player.clone();
    lyrics.connect_row_activated(move |_, row| {
        if let Some(line) = controller.snapshot().lyrics.get(row.index() as usize) {
            controller.send(Command::Seek(line.ms));
        }
    });
    let right = gtk::ScrolledWindow::builder()
        .child(&lyrics)
        .hexpand(false)
        .hscrollbar_policy(gtk::PolicyType::Never)
        .visible(false)
        .build();
    let content = content.clone();
    let stack = stack.clone();
    content.append(&right);
    right.add_css_class("lyric-panel");
    let mut beside = true;
    let mut show_lyrics = false;
    let mut growth = 0;
    move |window, state, last| {
        let opening = show_lyrics != lyrics_toggle.is_active();
        if opening {
            show_lyrics = lyrics_toggle.is_active();
            if !window.is_maximized() && !window.is_fullscreen() {
                let width = window.width();
                if show_lyrics {
                    let space = window
                        .surface()
                        .and_then(|s| s.display().monitor_at_surface(&s))
                        .map_or(width, |m| m.geometry().width());
                    growth = if space >= 700 {
                        360.min((space - width).max(0))
                    } else {
                        0
                    };
                    window.set_default_size(width + growth, window.height());
                } else {
                    // 用户已缩到单栏时保留现有宽度，同时更新下次展开的起点。
                    let target = if width >= 700 { width - growth } else { width };
                    window.set_default_size(target, window.height());
                    growth = 0;
                }
            }
        }
        let wide = !show_lyrics || window.width() >= 700 || (opening && growth > 0);
        if beside != wide {
            if wide {
                stack.set_visible_child_name("list");
                stack.remove(&right);
                content.append(&right);
            } else {
                content.remove(&right);
                stack.add_named(&right, Some("lyrics"));
                right.show();
                stack.set_visible_child(&right);
            }
            beside = wide;
        }
        right.set_width_request(if wide { 360 } else { -1 });
        right.set_visible(show_lyrics);
        let height = if wide {
            window.height() - 42
        } else {
            stack.height()
        };
        let padding = (height - 78).max(0) / 2;
        let adjusted = lyrics.margin_top() != padding;
        lyrics.set_margin_top(padding);
        lyrics.set_margin_bottom(padding);
        let changed = last.is_none_or(|old| !Arc::ptr_eq(&old.lyrics, &state.lyrics));
        if changed {
            while let Some(child) = lyrics.first_child() {
                lyrics.remove(&child);
            }
            if state.lyrics.is_empty() {
                lyrics.append(&gtk::Label::new(Some("暂无歌词")));
            }
            for line in state.lyrics.iter() {
                let text = gtk::Label::builder()
                    .label(&line.text)
                    .wrap(true)
                    .wrap_mode(pango::WrapMode::WordChar)
                    .justify(gtk::Justification::Center)
                    .build();
                text.add_css_class("line");
                lyrics.append(&text);
            }
        }
        if adjusted || opening || changed || last.is_some_and(|old| old.line != state.line) {
            if let Some(old) = last
                .and_then(|s| s.line)
                .and_then(|n| lyrics.row_at_index(n as i32))
            {
                old.remove_css_class("active");
            }
            if let Some(row) = state.line.and_then(|n| lyrics.row_at_index(n as i32)) {
                row.add_css_class("active");
                if show_lyrics {
                    let adjustment = right.vadjustment();
                    glib::idle_add_local_once(move || {
                        adjustment.set_value(f64::from(row.allocation().y()));
                    });
                }
            }
        }
        if window.width() >= 700 { growth } else { 0 }
    }
}
