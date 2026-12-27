use crate::Line;
use regex::Regex;
use std::sync::LazyLock;

static TIME: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\[([0-9]+):([0-9]{2})(?:[.:]([0-9]{2,3}))?\]").unwrap());
static OFFSET: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?-u)^\s*\[(?iu:offset):\s*([+-]?[0-9]+)\s*\]").unwrap());

pub fn parse(text: &str) -> Vec<Line> {
    const MAX_MS: i64 = 60_000 * 60_000;
    let mut lines = Vec::new();
    let mut offset = 0;
    let mut budget = 4 * 1024 * 1024usize;
    for row in text.split(['\r', '\n']) {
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
        let mut end = 0;
        let mut words = String::new();
        for caps in TIME.captures_iter(row) {
            let tag = caps.get(0).unwrap();
            if end != 0 {
                words.push_str(&row[end..tag.start()]);
            }
            end = tag.end();
            if !words.trim().is_empty() {
                continue;
            }
            let minutes = caps[1].parse::<u64>().unwrap_or(60000).min(60000);
            let seconds = caps[2].parse::<u64>().unwrap();
            let fraction = caps.get(3).map_or(0, |part| {
                part.as_str().parse::<u64>().unwrap() * if part.len() == 2 { 10 } else { 1 }
            });
            times.push(minutes * 60000 + seconds * 1000 + fraction);
        }
        if times.is_empty() {
            continue;
        }
        words.push_str(&row[end..]);
        let words = words.trim();
        // 一行可含多个重复时间戳，限制展开后的总内存。
        let size = times.len().saturating_mul(words.len() + size_of::<Line>());
        if size > budget {
            break;
        }
        budget -= size;
        lines.extend(times.into_iter().map(|ms| Line {
            ms,
            text: words.into(),
        }));
    }
    for line in &mut lines {
        line.ms = line.ms.saturating_add_signed(-offset);
    }
    lines.sort_by_key(|l| l.ms);
    lines
}

#[cfg(test)]
mod tests {
    use super::*;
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
