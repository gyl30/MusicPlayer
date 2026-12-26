use crate::Line;
use regex::Regex;
use std::sync::LazyLock;

static TIME: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\[([0-9]+):([0-9]{2})(?:[.:]([0-9]{2,3}))?\]").unwrap());
static OFFSET: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i)^\s*\[offset:\s*([+-]?[0-9]+)\s*\]").unwrap());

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
    fn clamps_times() {
        assert_eq!(
            parse("[00:00.01]甲\n[offset: 99999999999999999999999]")[0].ms,
            0
        );
        assert_eq!(parse("[9999999999999999999999:01]乙")[0].ms, 3_600_001_000);
        assert!(parse("纯文字").is_empty());
    }
}
