use crate::View;
use gpui::{Bounds, Context, EntityInputHandler, Pixels, Point, UTF16Selection, Window};
use player_core::{Command, PlaylistId};
use std::ops::Range;

#[derive(Clone, Copy)]
pub enum Purpose {
    Search,
    Create,
    Rename(PlaylistId),
}

impl Purpose {
    pub fn hint(self) -> &'static str {
        match self {
            Self::Search => "搜索歌曲（Esc 关闭）",
            Self::Create => "新歌单名称",
            Self::Rename(_) => "修改歌单名称",
        }
    }
}

pub struct Editor {
    pub purpose: Purpose,
    pub text: String,
    pub cursor: usize,
    marked: Option<Range<usize>>,
}

impl Editor {
    pub fn new(purpose: Purpose, text: String) -> Self {
        Self {
            purpose,
            cursor: text.len(),
            text,
            marked: None,
        }
    }

    pub fn backspace(&mut self) {
        if self.cursor > 0 {
            let previous = self.text.floor_char_boundary(self.cursor - 1);
            self.text.drain(previous..self.cursor);
            self.cursor = previous;
            self.marked = None;
        }
    }

    fn utf16(&self, range: Range<usize>) -> Range<usize> {
        let offset = |pos| self.text[..pos].encode_utf16().count();
        offset(range.start)..offset(range.end)
    }

    fn utf8(&self, range: Range<usize>) -> Range<usize> {
        let offset = |target| {
            let mut n = 0;
            for (i, ch) in self.text.char_indices() {
                n += ch.len_utf16();
                if n > target {
                    return i;
                }
            }
            self.text.len()
        };
        offset(range.start)..offset(range.start.max(range.end))
    }

    fn replace(&mut self, range: Option<Range<usize>>, text: &str, composing: bool) {
        let range = range
            .map(|r| self.utf8(r))
            .or(self.marked.take())
            .unwrap_or(self.cursor..self.cursor);
        let text = text.replace(['\n', '\r'], "");
        self.cursor = range.start + text.len();
        self.marked = (composing && !text.is_empty()).then_some(range.start..self.cursor);
        self.text.replace_range(range, &text);
    }
}

impl View {
    pub fn edited(&self, window: &mut Window, cx: &mut Context<Self>) {
        if matches!(self.editor.purpose, Purpose::Search) && self.editor.marked.is_none() {
            self.player.send(Command::Search(self.editor.text.clone()));
        }
        window.notify_text_input_changed(&self.focus);
        cx.notify();
    }
}

// GPUI 的输入法接口用 UTF-16 偏移，内部光标始终指向 UTF-8 字符边界。
impl EntityInputHandler for View {
    fn text_for_range(
        &mut self,
        range: Range<usize>,
        actual: &mut Option<Range<usize>>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<String> {
        let bytes = self.editor.utf8(range);
        *actual = Some(self.editor.utf16(bytes.clone()));
        Some(self.editor.text[bytes].to_owned())
    }

    fn selected_text_range(
        &mut self,
        _: bool,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<UTF16Selection> {
        let pos = self.editor.cursor;
        Some(UTF16Selection {
            range: self.editor.utf16(pos..pos),
            reversed: false,
        })
    }

    fn marked_text_range(&self, _: &mut Window, _: &mut Context<Self>) -> Option<Range<usize>> {
        self.editor.marked.clone().map(|r| self.editor.utf16(r))
    }

    fn unmark_text(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.editor.marked = None;
        self.edited(window, cx);
    }

    fn replace_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        text: &str,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.editor.replace(range, text, false);
        self.edited(window, cx);
    }

    fn replace_and_mark_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        text: &str,
        _: Option<Range<usize>>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.editor.replace(range, text, true);
        self.edited(window, cx);
    }

    fn bounds_for_range(
        &mut self,
        _: Range<usize>,
        bounds: Bounds<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<Bounds<Pixels>> {
        Some(bounds)
    }

    fn character_index_for_point(
        &mut self,
        _: Point<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<usize> {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ime_replaces_composition_after_non_bmp_characters() {
        let mut edit = Editor::new(Purpose::Search, "🎵歌".into());
        edit.replace(Some(2..3), "ci", true);
        edit.replace(None, "词", false);
        assert_eq!(edit.text, "🎵词");
        edit.backspace();
        assert_eq!(edit.text, "🎵");
    }
}
