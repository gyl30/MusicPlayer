use crate::{Line, Snapshot};
use regex::Regex;
use std::sync::{Arc, LazyLock};
use unicode_segmentation::UnicodeSegmentation;

static TIME: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"[\[<]([0-9]+):([0-9]{2})(?:[.:]([0-9]{2,3}))?[\]>]").unwrap());
static OFFSET: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?-u)^\s*\[(?iu:offset):\s*([+-]?[0-9]+)\s*\]").unwrap());

pub fn parse(text: &str) -> Vec<Line> {
    const MAX_MS: i64 = 60_000 * 60_000;
    let mut lines = Vec::new();
    let mut offset = 0;
    let mut budget = 4 * 1024 * 1024usize;
    for row in crate::tag_text::without_nuls(text).split(['\r', '\n']) {
        if let Some(caps) = OFFSET.captures(row) {
            offset = caps[1]
                .parse::<i64>()
                .unwrap_or_else(|_| {
                    if caps[1].starts_with('-') {
                        -MAX_MS
                    } else {
                        MAX_MS
                    }
                })
                .clamp(-MAX_MS, MAX_MS);
            continue;
        }
        let mut times = Vec::new();
        let mut cues = Vec::new();
        let mut end = 0;
        let mut words = String::new();
        for caps in TIME.captures_iter(row) {
            let tag = caps.get(0).unwrap();
            let inline = tag.as_str().starts_with('<');
            if inline != tag.as_str().ends_with('>') || inline && times.is_empty() {
                continue;
            }
            if end != 0 {
                let part = &row[end..tag.start()];
                words.push_str(if words.is_empty() {
                    part.trim_start()
                } else {
                    part
                });
            }
            end = tag.end();
            let minutes = caps[1].parse::<u64>().unwrap_or(60000).min(60000);
            let seconds = caps[2].parse::<u64>().unwrap();
            let fraction = caps.get(3).map_or(0, |part| {
                part.as_str().parse::<u64>().unwrap() * if part.len() == 2 { 10 } else { 1 }
            });
            let ms = minutes * 60000 + seconds * 1000 + fraction;
            if !inline && words.is_empty() {
                times.push(ms);
            } else if let Some(delta) = ms.checked_sub(times[0])
                && cues.last().is_none_or(|&(time, _)| time <= delta)
            {
                if cues.last().is_some_and(|&(_, at)| at == words.len()) {
                    cues.pop();
                }
                cues.push((delta, words.len()));
            }
        }
        if times.is_empty() {
            continue;
        }
        words.push_str(&row[end..]);
        let words = words.trim();
        // 一行可含多个重复时间戳，限制展开后的总内存。
        let size = times
            .len()
            .saturating_mul(words.len() + size_of::<Line>())
            .saturating_add(size_of_val(cues.as_slice()));
        if size > budget {
            break;
        }
        budget -= size;
        let cues: Arc<[_]> = cues.into();
        lines.extend(times.into_iter().map(|ms| Line {
            ms,
            text: words.into(),
            cues: cues.clone(),
            clipped_ms: 0,
        }));
    }
    for line in &mut lines {
        let start = line.ms as i64 - offset;
        line.ms = start.max(0) as u64;
        line.clipped_ms = (-start).max(0) as u64;
    }
    lines.sort_by_key(|l| l.ms);
    lines
}

const LEAD_MS: u64 = 250;

#[derive(Default)]
pub struct Follow {
    source: Arc<Vec<Line>>,
    lead_ms: u64,
    next: usize,
    highlights: Vec<(u64, usize)>,
}

impl Follow {
    pub fn update(&mut self, state: &mut Snapshot) {
        let position = state.position_ms;
        let changed = !Arc::ptr_eq(&self.source, &state.lyrics);
        if changed {
            self.source = state.lyrics.clone();
            // 提前滚动会截断逐字歌词的句尾。
            self.lead_ms = if self.source.iter().any(|l| !l.cues.is_empty()) {
                0
            } else {
                LEAD_MS
            };
        }
        let next = self
            .source
            .partition_point(|line| line.ms <= position.saturating_add(self.lead_ms));
        if changed || self.next != next {
            self.next = next;
            self.highlights.clear();
            state.line = self.source[..next].last().map(|last| {
                // 译文与原文同一时刻出现时，优先跟随逐字原文。
                let i = (0..next)
                    .rev()
                    .take_while(|&i| self.source[i].ms == last.ms)
                    .find(|&i| !self.source[i].cues.is_empty())
                    .unwrap_or(next - 1);
                let end = self
                    .source
                    .get(next)
                    .map_or(u64::MAX, |line| line.ms.saturating_sub(self.lead_ms));
                expand(&self.source[i], end, &mut self.highlights);
                i
            });
        }
        let count = self.highlights.partition_point(|&(ms, _)| ms <= position);
        state.sung = self.highlights[..count].last().map_or(0, |&(_, end)| end);
    }
}

// 仅展开当前行。缺少逐字标记时按字素均分时段，避免把长间奏也算进演唱时间。
fn expand(line: &Line, end: u64, out: &mut Vec<(u64, usize)>) {
    let mut chars = line.text.grapheme_indices(true).peekable();
    let mut start = line.ms;
    for i in 0..=line.cues.len() {
        let cue = line.cues.get(i);
        let limit = cue.map_or(line.text.len(), |&(_, at)| at);
        let first = out.len();
        while let Some((at, ch)) = chars.next_if(|&(at, _)| at < limit) {
            if !ch.trim().is_empty() {
                out.push((start, at + ch.len()));
            }
        }
        let count = (out.len() - first) as u64;
        let stop = cue.map_or_else(
            || end.saturating_add(line.clipped_ms).min(start + count * 420),
            |&(delta, _)| line.ms + delta,
        );
        for (n, (ms, _)) in out[first..].iter_mut().enumerate() {
            *ms = (start + stop.saturating_sub(start) * n as u64 / count)
                .saturating_sub(line.clipped_ms);
        }
        start = stop;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn timed_original_follows_seeks_and_repeated_lines() {
        let mut state = Snapshot {
            lyrics: Arc::new(parse(
                "[00:01][00:05]<00:01.20>甲[00:01.60]乙<00:02.00>\n[00:01]译文\n[00:01.75]下一行\n[offset:+100]",
            )),
            ..Default::default()
        };
        let mut follow = Follow::default();
        for (ms, index, sung) in [
            (1099, 0, ""),
            (1100, 0, "甲"),
            (1499, 0, "甲"),
            (1500, 0, "甲乙"),
            (1650, 2, "下"),
            (5100, 3, "甲"),
            (5500, 3, "甲乙"),
            (1100, 0, "甲"),
        ] {
            state.position_ms = ms;
            follow.update(&mut state);
            assert_eq!(state.line, Some(index));
            assert_eq!(&state.lyrics[index].text[..state.sung], sung);
        }
        state.position_ms = 0;
        follow.update(&mut state);
        assert_eq!((state.line, state.sung), (None, 0));
    }

    #[test]
    fn clipped_start_and_combining_characters() {
        let mut points = Vec::new();
        expand(
            &parse("[offset:+500]\n[00:00]甲<00:01>乙")[0],
            2000,
            &mut points,
        );
        assert_eq!(points, [(0, 3), (500, 6)]);
        points.clear();
        expand(&parse("[00:00]e\u{301} 👩‍💻 字")[0], 900, &mut points);
        assert_eq!(points, [(0, 3), (300, 15), (600, 19)]);
    }

    #[test]
    fn repeated_inline_and_bilingual() {
        let result = parse("[00:03.12][00:01:123]甲[00:01.23]乙\r[00:01.123]翻译\n[offset: +100]");
        assert_eq!(
            result
                .iter()
                .map(|l| (l.ms, l.text.as_str()))
                .collect::<Vec<_>>(),
            [(1023, "甲乙"), (1023, "翻译"), (3020, "甲乙")]
        );
    }

    #[test]
    fn offset_requires_ascii_spacing_like_qt() {
        assert_eq!(parse("[00:01]甲\n[off\u{17f}et:\u{b}+100]")[0].ms, 900);
        for tag in [
            "\u{3000}[offset:500]",
            "[offset:\u{a0}+500]",
            "[offset:500\u{2002}]",
        ] {
            let text = format!("[00:01]甲\n[OFFSET:\t+100 ]\n{tag}");
            assert_eq!(parse(&text)[0].ms, 900);
        }
    }

    #[test]
    fn clamps_times() {
        assert_eq!(
            parse("[00:00.01]甲\n[offset: 99999999999999999999999]")[0].ms,
            0
        );
        assert_eq!(parse("[9999999999999999999999:01]乙")[0].ms, 3_600_001_000);
        assert!(parse("纯文字").is_empty());
    }

    proptest::proptest! {
        #[test]
        fn repeated_timestamps_keep_bilingual_order(
            minute in 0u64..=60_000,
            second in 0u64..60,
            hundredth in 0u64..100,
            offset in -3000i64..=3000,
        ) {
            let dot = format!("[{minute}:{second:02}.{hundredth:02}]");
            let colon = format!("[{minute}:{second:02}:{hundredth:02}0]");
            let text = format!("{dot}{colon}原{dot}文\r\n{colon}{dot}译文\n[OFFSET:{offset:+}]");
            let ms = (minute * 60_000 + second * 1000 + hundredth * 10).saturating_add_signed(-offset);
            let lines = parse(&text);
            let actual = lines.iter().map(|l| (l.ms, l.text.as_str())).collect::<Vec<_>>();
            proptest::prop_assert_eq!(actual, [(ms,"原文"),(ms,"原文"),(ms,"译文"),(ms,"译文")]);
        }

        #[test]
        fn stable_timeline(
            stamps in proptest::collection::vec(0u32..=9999, 1..40),
            offset in -3000i64..=3000,
            newline in proptest::sample::select(vec!["\r", "\n", "\r\n"])
        ) {
            let mut text = format!("[offset:{offset:+}]{newline}");
            let mut expected = Vec::new();
            for (i, t) in stamps.into_iter().enumerate() {
                let tag = format!("[00:{:02}.{:03}]", t/1000, t%1000);
                text += &format!("{tag}原{tag}文{i}{newline}{tag}译文{i}{newline}");
                let ms = (i64::from(t) - offset).max(0) as u64;
                expected.extend([(ms,format!("原文{i}")), (ms,format!("译文{i}"))]);
            }
            expected.sort_by_key(|entry| entry.0);
            let actual = parse(&text).into_iter().map(|l| (l.ms,l.text)).collect::<Vec<_>>();
            proptest::prop_assert_eq!(actual,expected);
        }
    }
}
