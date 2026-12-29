use cosmic_text::{Attrs, Buffer, Family, FontSystem, Metrics, Shaping, Weight, Wrap};
use player_core::{Line, Snapshot, Theme};
use std::{
    cell::RefCell,
    ops::Range,
    sync::Arc,
    time::{Duration, Instant},
};

pub const HOLD: Duration = Duration::from_secs(3);

/// 仅记住展开时增加的宽度和左移量，收起时保留用户后续的移动和缩放。
#[derive(Clone, Copy, Debug, Default)]
pub struct Expansion {
    pub growth: f32,
    shift: f32,
}

impl Expansion {
    /// 收起歌词或保存窗口尺寸时，只扣除展开歌词自动增加的宽度。
    pub fn normal_width(&self, width: f32) -> f32 {
        if width >= 700. {
            width - self.growth
        } else {
            width
        }
    }

    /// GTK4、GPUI 不能直接设置窗口位置。X11 可用时通过原生窗口操作。
    #[cfg(target_os = "linux")]
    pub fn resize_x11(
        &mut self,
        open: bool,
        width: f32,
        screen: Range<f32>,
        xid: Option<u32>,
        scale: f32,
    ) -> f32 {
        use x11rb::{
            connection::Connection,
            protocol::xproto::{ConfigureWindowAux, ConnectionExt},
        };
        let position = xid.and_then(|id| {
            let (conn, screen) = x11rb::connect(None).ok()?;
            let root = conn.setup().roots[screen].root;
            let pos = conn
                .translate_coordinates(id, root, 0, 0)
                .ok()?
                .reply()
                .ok()?;
            pos.same_screen
                .then_some((conn, id, f32::from(pos.dst_x) / scale))
        });
        let x = position.as_ref().map(|(_, _, x)| *x);
        let (target, moved) = self.resize(open, width, x, screen);
        if let (Some((conn, id, _)), Some(x)) = (position, moved) {
            let config = ConfigureWindowAux::new().x((x * scale).round() as i32);
            if conn
                .configure_window(id, &config)
                .ok()
                .and_then(|cookie| cookie.check().ok())
                .is_none()
            {
                self.shift = 0.;
            }
        }
        target
    }

    /// 输入和输出均为逻辑像素。窗口系统不提供坐标时只调整宽度。
    pub fn resize(
        &mut self,
        open: bool,
        width: f32,
        x: Option<f32>,
        screen: Range<f32>,
    ) -> (f32, Option<f32>) {
        if !open {
            let previous = std::mem::take(self);
            return if width >= 700. {
                (
                    previous.normal_width(width),
                    x.filter(|_| previous.shift > 0.)
                        .map(|x| x + previous.shift),
                )
            } else {
                (width, None)
            };
        }
        let available = screen.end - screen.start;
        if available < 700. || self.growth > 0. || self.shift > 0. {
            return (width, None);
        }
        self.growth = (available - width).clamp(0., 360.);
        let target = width + self.growth;
        if let Some(x) = x.filter(|x| screen.contains(x)) {
            self.shift = (x + target - screen.end).clamp(0., x - screen.start);
            if self.shift > 0. {
                return (target, Some(x - self.shift));
            }
        }
        (target, None)
    }
}

#[derive(Clone, Debug)]
pub struct Row {
    pub top: f32,
    pub height: f32,
    normal: Caption,
    active: Caption,
}

#[derive(Clone, Debug)]
struct Caption {
    text: Arc<str>,
    line_height: f32,
    height: f32,
}

impl Row {
    fn caption(&self, active: bool) -> &Caption {
        if active { &self.active } else { &self.normal }
    }

    pub fn text(&self, active: bool) -> &str {
        &self.caption(active).text
    }

    /// 排版时会把行末空格替换成换行，原文的字节下标不能直接用于换行后的字符串。
    pub fn sung_end(&self, line: &Line, sung: usize) -> usize {
        let text = self.text(true);
        if !text.contains('\n') {
            return sung;
        }
        let count = line.text[..sung]
            .chars()
            .filter(|c| !c.is_whitespace())
            .count();
        text.char_indices()
            .filter(|(_, c)| !c.is_whitespace())
            .nth(count)
            .map_or(text.len(), |(at, _)| at)
    }

    pub fn line_height(&self, active: bool) -> f32 {
        self.caption(active).line_height
    }

    fn center(&self) -> f32 {
        self.top + self.height / 2.
    }
}

#[derive(Clone, Debug, Default)]
pub struct Layout {
    pub rows: Vec<Row>,
    source: Arc<Vec<Line>>,
    width: f32,
    compact: bool,
    theme: Theme,
}

impl Layout {
    pub fn font(&self, active: bool) -> f32 {
        match (self.compact, active) {
            (true, false) => 13.,
            (false, true) => 20.,
            _ => 16.,
        }
    }

    pub fn update(&mut self, state: &Snapshot, width: f32, height: f32) -> bool {
        let width = (width - 40.).floor().max(1.);
        let compact = height <= 180.;
        if Arc::ptr_eq(&self.source, &state.lyrics)
            && self.width == width
            && self.compact == compact
            && self.theme == state.theme
        {
            return false;
        }
        self.source = state.lyrics.clone();
        self.width = width;
        self.compact = compact;
        self.theme = state.theme;
        self.rows.clear();
        if self.source.is_empty() {
            return true;
        }

        thread_local! { static FONTS: RefCell<FontSystem> = RefCell::new(FontSystem::new()); }
        FONTS.with_borrow_mut(|fonts| {
            let family = match self.theme {
                Theme::Xp | Theme::Mac => Family::Name("Noto Sans"),
                _ => Family::Name("DejaVu Sans"),
            };
            let mut normal =
                Typesetter::new(fonts, family, self.font(false), width, Weight::NORMAL);
            let mut active = Typesetter::new(fonts, family, self.font(true), width, Weight::BOLD);
            let gap = if compact { 8. } else { 16. };
            let mut top = 0.;
            for line in self.source.iter() {
                let bold = active.wrap(fonts, &line.text);
                let mut regular = normal.wrap(fonts, &line.text);
                if regular.text == bold.text {
                    regular.text = bold.text.clone();
                }
                let height = bold.height.max(regular.height) + gap;
                self.rows.push(Row {
                    top,
                    height,
                    active: bold,
                    normal: regular,
                });
                top += height;
            }
        });
        true
    }

    pub fn leading(&self, height: f32) -> f32 {
        (height - self.rows.first().map_or(0., |row| row.height)) / 2.
    }

    pub fn trailing(&self, height: f32) -> f32 {
        (height - self.rows.last().map_or(0., |row| row.height)) / 2.
    }

    pub fn target(&self, line: Option<usize>) -> f32 {
        self.rows
            .get(line.unwrap_or_default())
            .map_or(0., |r| r.center() - self.rows[0].center())
    }

    // 用相邻两行中心之间的比例记录阅读位置，换行和字号变化后仍停在同一句。
    fn anchor(&self, offset: f32) -> (usize, f32) {
        let first = self.rows.first().map_or(0., Row::center);
        let i = self
            .rows
            .partition_point(|row| row.center() <= first + offset)
            .saturating_sub(1);
        let start = self.target(Some(i));
        let span = self.target(Some(i + 1)) - start;
        (
            i,
            if span > 0. {
                (offset - start) / span
            } else {
                0.
            },
        )
    }

    fn anchored_offset(&self, (i, fraction): (usize, f32)) -> f32 {
        let start = self.target(Some(i));
        start + (self.target(Some(i + 1)) - start) * fraction
    }

    pub fn max_offset(&self) -> f32 {
        self.target(self.rows.len().checked_sub(1))
    }

    pub fn visible(&self, height: f32, offset: f32) -> Range<usize> {
        let top = offset - self.leading(height);
        let start = self.rows.partition_point(|row| row.top + row.height <= top);
        let end = self.rows.partition_point(|row| row.top < top + height);
        start..end
    }
}

struct Typesetter<'a> {
    buffer: Buffer,
    attrs: Attrs<'a>,
}

impl<'a> Typesetter<'a> {
    fn new(
        fonts: &mut FontSystem,
        family: Family<'a>,
        size: f32,
        width: f32,
        weight: Weight,
    ) -> Self {
        let mut buffer = Buffer::new(fonts, Metrics::new(size, size * 1.5));
        buffer.set_size(fonts, Some(width), None);
        buffer.set_wrap(fonts, Wrap::WordOrGlyph);
        Self {
            buffer,
            attrs: Attrs::new().family(family).weight(weight),
        }
    }

    fn wrap(&mut self, fonts: &mut FontSystem, text: &str) -> Caption {
        self.buffer
            .set_text(fonts, text, &self.attrs, Shaping::Advanced, None);
        let mut output = String::with_capacity(text.len());
        let mut start = 0;
        let mut breaks = 0;
        for run in self.buffer.layout_runs().skip(1) {
            if let Some(at) = run.glyphs.iter().map(|g| g.start).min()
                && at > start
                && at < text.len()
            {
                output.push_str(text[start..at].trim_end());
                output.push('\n');
                start = at;
                breaks += 1;
            }
        }
        output.push_str(&text[start..]);
        let line_height = self
            .buffer
            .lines
            .iter()
            .filter_map(|line| line.layout_opt())
            .flatten()
            .map(|line| line.max_ascent + line.max_descent)
            .fold(self.buffer.metrics().font_size, f32::max)
            .ceil();
        let height = (line_height * (breaks + 1) as f32 / 2.).ceil() * 2.;
        Caption {
            text: output.into(),
            line_height,
            height,
        }
    }
}

#[derive(Default, Clone, Debug)]
pub struct Scroll {
    pub layout: Layout,
    offset: f32,
    resume: Option<Instant>,
    motion: Option<Motion>,
}

impl Scroll {
    pub fn reflow(&mut self, state: &Snapshot, width: f32, height: f32) -> bool {
        let holding = self.resume.is_some() && Arc::ptr_eq(&self.layout.source, &state.lyrics);
        let anchor = holding.then(|| self.layout.anchor(self.offset));
        if !self.layout.update(state, width, height) {
            return false;
        }
        if let Some(anchor) = anchor {
            self.offset = self.layout.anchored_offset(anchor);
        } else {
            self.reset(state.line);
        }
        true
    }

    pub fn holding(&self) -> bool {
        self.resume.is_some()
    }

    pub fn resume_at(&self) -> Option<Instant> {
        self.resume
    }

    pub fn offset(&self) -> f32 {
        self.offset
    }

    pub fn reset(&mut self, line: Option<usize>) {
        self.offset = self.layout.target(line);
        self.resume = None;
        self.motion = None;
    }

    pub fn wheel(&mut self, delta: f32, now: Instant) {
        self.offset = (self.offset + delta).clamp(0., self.layout.max_offset());
        self.motion = None;
        self.resume = Some(now + HOLD);
    }

    /// 仅在动画进行中请求下一帧。手动滚动后由界面在 resume_at 唤醒。
    pub fn step(&mut self, line: Option<usize>, now: Instant) -> bool {
        if self.resume.is_some_and(|deadline| now < deadline) {
            return false;
        }
        let target = self.layout.target(line);
        let distance = target - self.offset;
        if distance.abs() <= 0.5 {
            self.reset(line);
            return false;
        }
        let start = self.resume.take().unwrap_or(now);
        self.offset = Motion::step(&mut self.motion, self.offset, target, start, now);
        true
    }
}

#[derive(Clone, Debug)]
pub struct Motion {
    from: f32,
    to: f32,
    start: Instant,
}

impl Motion {
    pub fn step(
        motion: &mut Option<Self>,
        from: f32,
        to: f32,
        start: Instant,
        now: Instant,
    ) -> f32 {
        if motion.as_ref().is_none_or(|m| m.to != to) {
            *motion = Some(Self { from, to, start });
        }
        let m = motion.as_ref().unwrap();
        let t = (now.saturating_duration_since(m.start).as_secs_f32() / 0.38).min(1.);
        m.from + (to - m.from) * t * t * (3. - 2. * t)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn expansion_preserves_user_changes_and_respects_each_monitor() {
        let mut panel = Expansion::default();
        for left in [-1600., 0., 1920.] {
            let screen = left..left + 1300.;
            for offset in 0..=760 {
                let x = left + offset as f32;
                let (width, moved) = panel.resize(true, 540., Some(x), screen.clone());
                let expanded_x = moved.unwrap_or(x);
                assert_eq!(expanded_x, x.min(screen.end - 900.));
                let (width, restored) =
                    panel.resize(false, width + 40., Some(expanded_x - 10.), screen.clone());
                assert_eq!(width, 580.);
                assert_eq!(restored.unwrap_or(expanded_x - 10.), x - 10.);
            }
        }
        assert_eq!(
            panel.resize(true, 540., Some(120.), 0.0..699.),
            (540., None)
        );
        assert_eq!(
            panel.resize(true, 540., Some(120.), 0.0..700.),
            (700., Some(0.))
        );
        assert_eq!(panel.normal_width(700.), 540.);
        assert_eq!(panel.normal_width(699.), 699.);
        assert_eq!(panel.resize(false, 699., Some(0.), 0.0..700.), (699., None));
        assert_eq!(panel.resize(true, 540., None, 0.0..1300.), (900., None));
        assert_eq!(panel.normal_width(980.), 620.);
        assert_eq!(panel.resize(false, 980., None, 0.0..1300.), (620., None));
        assert_eq!(panel.normal_width(980.), 980.);
    }

    fn lyrics(lines: &[&str]) -> Snapshot {
        Snapshot {
            lyrics: Arc::new(
                lines
                    .iter()
                    .enumerate()
                    .map(|(i, text)| Line {
                        ms: i as u64 * 1000,
                        text: (*text).into(),
                        cues: Arc::default(),
                        clipped_ms: 0,
                    })
                    .collect(),
            ),
            ..Default::default()
        }
    }

    #[test]
    fn wraps_recenter_and_keep_one_row_per_timestamp() {
        let mut state = lyrics(&[
            "first",
            "a journey through the hills and valleys following the river at dawn",
            "last",
        ]);
        let mut scroll = Scroll::default();
        assert!(scroll.reflow(&state, 200., 240.));
        let layout = &scroll.layout;
        assert_eq!(layout.rows.len(), 3);
        assert!(layout.rows[1].height > layout.rows[0].height);
        for (i, row) in layout.rows.iter().enumerate() {
            let offset = layout.target(Some(i));
            assert_eq!(layout.leading(240.) + row.center() - offset, 120.);
            assert!(layout.visible(240., offset).contains(&i));
            for active in [false, true] {
                assert_eq!(
                    row.text(active).split_whitespace().collect::<String>(),
                    state.lyrics[i].text.split_whitespace().collect::<String>()
                );
            }
        }
        state.line = Some(2);
        assert!(!scroll.reflow(&state, 200., 240.));
        assert!(scroll.reflow(&state, 1000., 180.));
        assert_eq!(scroll.layout.font(true), 16.);
        assert_eq!(scroll.offset(), scroll.layout.max_offset());
        assert_eq!(scroll.layout.rows[1].height, scroll.layout.rows[0].height);
        assert!(scroll.reflow(&Snapshot::default(), 1000., 180.));
        assert_eq!(scroll.layout.visible(180., scroll.offset()), 0..0);
    }

    #[test]
    fn visible_rows_intersect_the_viewport_even_when_a_sentence_is_taller() {
        let mut state = lyrics(&[
            "海岸と山道 • a long road through the hills",
            "",
            "small",
            "last",
        ]);
        let mut scroll = Scroll::default();
        for (width, height) in [(115., 48.), (115., 181.), (400., 180.), (700., 240.)] {
            assert!(scroll.reflow(&state, width, height));
            let layout = &scroll.layout;
            if height == 48. {
                assert!(layout.leading(height) < 0.);
            }
            for (i, row) in layout.rows.iter().enumerate() {
                let offset = layout.target(Some(i));
                let visible = layout.visible(height, offset);
                assert!(visible.contains(&i));
                assert!(row.height > 0.);
                for (j, other) in layout.rows.iter().enumerate() {
                    let y = layout.leading(height) + other.top - offset;
                    assert_eq!(visible.contains(&j), y < height && y + other.height > 0.);
                }
            }
            state.line = Some(3);
            assert!(!scroll.reflow(&state, width, height));
            state.theme = if state.theme == Theme::Xp {
                Theme::Mac
            } else {
                Theme::Xp
            };
            assert!(scroll.reflow(&state, width, height));
            assert_eq!(scroll.offset(), scroll.layout.max_offset());
        }
    }

    #[test]
    fn scroll_reverses_from_current_position_and_settles() {
        let mut motion = None;
        let start = Instant::now();
        let mid = start + Duration::from_millis(190);
        let end = mid + Duration::from_millis(380);
        let halfway = Motion::step(&mut motion, 0., 100., start, mid);
        assert_eq!(halfway, 50.);
        assert_eq!(Motion::step(&mut motion, halfway, 0., mid, mid), halfway);
        assert_eq!(Motion::step(&mut motion, halfway, 0., mid, end), 0.);
    }

    #[test]
    fn manual_scroll_survives_reflow_until_the_deadline_or_song_change() {
        let mut state = lyrics(&["a"; 10]);
        state.line = Some(0);
        let mut scroll = Scroll::default();
        scroll.reflow(&state, 350., 480.);
        let start = Instant::now();
        scroll.wheel(90., start);
        state.line = Some(1);
        assert!(scroll.reflow(&state, 420., 480.));
        assert!(!scroll.step(state.line, start + Duration::from_secs(1)));
        assert_eq!(scroll.offset(), 90.);
        state.theme = Theme::Xp;
        assert!(scroll.reflow(&state, 420., 480.));
        assert!(!scroll.step(state.line, start + Duration::from_secs(2)));
        assert_eq!(scroll.offset(), 90.);
        scroll.step(state.line, start + HOLD + Duration::from_millis(16));
        assert!(scroll.offset() < 90.);

        scroll.wheel(90., start + HOLD);
        let next = lyrics(&["new", "song"]);
        assert!(scroll.reflow(&next, 420., 480.));
        assert_eq!(scroll.offset(), 0.);
        assert!(!scroll.step(next.line, start + HOLD));
    }

    #[test]
    fn manual_scroll_keeps_reading_position_across_wrapping_and_font_changes() {
        let state = lyrics(&[
            "start",
            "长句换行后依然保持正在阅读的这一句",
            "next",
            "last",
        ]);
        let mut scroll = Scroll::default();
        scroll.reflow(&state, 640., 400.);
        let start = Instant::now();
        let offset =
            |layout: &Layout| layout.target(Some(1)) * 0.75 + layout.target(Some(2)) * 0.25;
        scroll.wheel(offset(&scroll.layout), start);
        for (width, height) in [(136., 400.), (136., 150.), (640., 400.)] {
            assert!(scroll.reflow(&state, width, height));
            assert!((scroll.offset() - offset(&scroll.layout)).abs() < 0.01);
            assert_eq!(scroll.resume_at(), Some(start + HOLD));
        }
    }

    #[test]
    fn manual_scroll_holds_from_last_input_then_follows_latest_line() {
        let mut scroll = Scroll::default();
        scroll.reflow(&lyrics(&["a"; 6]), 350., 480.);
        let start = Instant::now();
        let step = scroll.layout.rows[0].height;
        scroll.wheel(10. * step, start);
        assert_eq!(scroll.offset(), 5. * step);
        let last = start + Duration::from_secs(2);
        scroll.wheel(-step, last);
        assert!(!scroll.step(Some(1), start + HOLD));
        assert_eq!(scroll.resume_at(), Some(last + HOLD));
        assert_eq!(scroll.offset(), 4. * step);
        let resume = last + HOLD;
        assert!(scroll.step(Some(2), resume + Duration::from_millis(16)));
        assert!((2. * step..4. * step).contains(&scroll.offset()));
        for n in 2..100 {
            scroll.step(Some(2), resume + Duration::from_millis(n * 16));
        }
        assert_eq!(scroll.offset(), 2. * step);
        scroll.wheel(100., start);
        scroll.reset(None);
        assert!(!scroll.step(None, start));
        assert_eq!(scroll.offset(), 0.);
    }
}
