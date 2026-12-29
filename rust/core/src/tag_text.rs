//! 老 ID3 常将 GBK 字节存入 Latin-1 帧。只对可能使用 ID3 的容器尝试修复。
use encoding_rs::GB18030;
use lofty::tag::TagType;
use regex::Regex;
use std::{borrow::Cow, sync::LazyLock};

// GTK 的字符串不能包含 NUL。换成等长的空格，保留分隔和歌词字节偏移。
pub fn without_nuls(text: &str) -> Cow<'_, str> {
    if text.contains('\0') {
        Cow::Owned(text.replace('\0', " "))
    } else {
        Cow::Borrowed(text)
    }
}

fn decode_utf8_prefix(bytes: &[u8], field_size: Option<usize>) -> Option<&str> {
    let text = match str::from_utf8(bytes) {
        Ok(text) => text,
        Err(e) if e.error_len().is_none() => {
            let end = e.valid_up_to();
            let prefix = str::from_utf8(&bytes[..end]).ok()?;
            let clipped = field_size == Some(bytes.len()) && bytes.len() - end > 1;
            (!prefix.is_ascii() || clipped).then_some(prefix)?
        }
        Err(_) => return None,
    };
    Some(text.trim_start_matches('\u{feff}'))
}

pub fn text_file(bytes: &[u8]) -> Cow<'_, str> {
    if let Some(text) = decode_utf8_prefix(bytes, None) {
        return Cow::Borrowed(text);
    }
    if let Some((encoding, bom)) = encoding_rs::Encoding::for_bom(bytes) {
        return encoding.decode_without_bom_handling(&bytes[bom..]).0;
    }
    if let Some(text) = GB18030.decode_without_bom_handling_and_without_replacement(bytes) {
        return Cow::Owned(text.trim_start_matches('\u{feff}').to_owned());
    }
    Cow::Owned(bytes.iter().map(|b| char::from(*b)).collect())
}

fn western_word(bytes: &[u8]) -> bool {
    let mut iter = bytes.iter().copied();
    while let Some(b) = iter.next() {
        if b.is_ascii() {
            continue;
        }
        let lead = char::from(b);
        let Some(trail) = iter.next() else {
            return lead.is_alphabetic();
        };
        if b >= 0xa0 && trail.is_ascii_digit() {
            iter.nth(1);
            continue;
        }
        if b < 0xc0
            || !lead.is_alphabetic()
            || !char::from(trail).is_alphabetic()
            || (0x80..0xc0).contains(&trail)
        {
            return false;
        }
    }
    true
}

fn gbk_tag(bytes: &[u8]) -> Option<String> {
    static WORD: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"[a-z][^\x00-\x7f]|[^\x00-\x7f][a-z]|[A-Z][^\x00-\x7f]+[A-Z]").unwrap()
    });
    static ISOLATED: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(^|[\x00-\x7f])[^\x00-\x7f]($|[\x00-\x7f])|[a-zA-Z][^\x00-\x7f]|[^\x00-\x7f][a-zA-Z]",
        )
        .unwrap()
    });
    let Some(text) = GB18030.decode_without_bom_handling_and_without_replacement(bytes) else {
        // ID3v1 的字段固定为 30 字节，最后一个汉字可能被截断。
        return if bytes.len() == 30 && !bytes[29].is_ascii() {
            gbk_tag(&bytes[..29]).filter(|s| !s.is_ascii())
        } else {
            None
        };
    };
    let paired = bytes
        .split(u8::is_ascii)
        .all(|run| run.len().is_multiple_of(2));
    let likely = if western_word(bytes) {
        paired && !WORD.is_match(&text)
    } else {
        paired || !ISOLATED.is_match(&text)
    };
    likely.then(|| text.trim_start_matches('\u{feff}').to_owned())
}

pub fn decode_tag(text: &str, kind: TagType) -> Cow<'_, str> {
    if matches!(kind, TagType::Id3v1 | TagType::Id3v2)
        && !text.is_ascii()
        && let Some(bytes) = text
            .chars()
            .map(|ch| u8::try_from(ch).ok())
            .collect::<Option<Vec<_>>>()
    {
        if kind == TagType::Id3v1
            && let Some(decoded) = decode_utf8_prefix(&bytes, Some(30))
        {
            return Cow::Owned(decoded.to_owned());
        }
        if let Some(decoded) = gbk_tag(&bytes) {
            return Cow::Owned(decoded);
        }
    }
    Cow::Borrowed(text)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn legacy_id3_and_latin_letters() {
        for text in ["测试标题", "T恤", "周杰伦Jay", "東風破 (Live)", "風繼續吹"] {
            let bytes = GB18030.encode(text).0;
            let tag: String = bytes.iter().copied().map(char::from).collect();
            for kind in [TagType::Id3v1, TagType::Id3v2] {
                assert_eq!(decode_tag(&tag, kind), text);
            }
            assert_eq!(text_file(&bytes), text);
        }
        for text in [
            "Björk",
            "Café",
            "Été",
            "Sigur Rós",
            "Mötley Crüe",
            "Canção",
            "CORAÇÃO",
            "Größenwahn",
            "Ólöf Arnalds",
            "É1È2",
        ] {
            for kind in [TagType::Id3v1, TagType::Id3v2] {
                assert_eq!(decode_tag(text, kind), text);
            }
        }
    }

    #[test]
    fn high_bytes_are_not_automatically_truncated_utf8() {
        assert_eq!(text_file(b"[00:01]\xe1\xb0"), "[00:01]岚");
        assert_eq!(text_file(b"Caf\xe9"), "Café");
        assert_eq!(decode_tag("Þórr", TagType::VorbisComments), "Þórr");
        assert_eq!(
            decode_tag("Une chanson pour un autre café", TagType::Id3v1),
            "Une chanson pour un autre café"
        );
    }

    proptest::proptest! {
        #[test]
        fn clipped_utf8_preserves_complete_characters(
            prefix in "[a-zA-Z0-9]{1,16}",
            tail in proptest::sample::select(vec!['é','字','𠀀'])
        ) {
            for keep in 1..tail.len_utf8() {
                let title = format!("{prefix: <width$}曲", width = 30 - keep - '曲'.len_utf8());
                let full = format!("{title}{tail}");
                let clipped = &full.as_bytes()[..30];
                let tag: String = clipped.iter().copied().map(char::from).collect();
                proptest::prop_assert_eq!(text_file(clipped), title.as_str());
                proptest::prop_assert_eq!(decode_tag(&tag, TagType::Id3v1), title.as_str());
            }
        }

        #[test]
        fn tag_encoding_round_trip(prefix in "[a-zA-Z0-9]{1,12}", number in 0u16..10000) {
            let latin = format!("{prefix}é{number}");
            for kind in [TagType::Id3v1, TagType::Id3v2] {
                proptest::prop_assert_eq!(decode_tag(&latin, kind), latin.as_str());
            }
            let mixed = format!("测试标题{prefix}{number}");
            let encoded = GB18030.encode(&mixed).0;
            proptest::prop_assert_eq!(text_file(&encoded), mixed.as_str());
            proptest::prop_assert_eq!(text_file(mixed.as_bytes()), mixed.as_str());
        }
    }
}
