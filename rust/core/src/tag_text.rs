//! 老 ID3 常将 GBK 字节存入 Latin-1 帧。只对可能使用 ID3 的容器尝试修复。
use encoding_rs::GB18030;
use regex::Regex;
use std::{borrow::Cow, sync::LazyLock};

pub fn text_file(bytes: &[u8]) -> Cow<'_, str> {
    if let Some((encoding, bom)) = encoding_rs::Encoding::for_bom(bytes) {
        return encoding.decode_without_bom_handling(&bytes[bom..]).0;
    }
    if let Ok(text) = str::from_utf8(bytes) {
        return Cow::Borrowed(text);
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

pub fn id3(text: &str) -> Cow<'_, str> {
    if !text.is_ascii()
        && let Some(bytes) = text
            .chars()
            .map(|ch| u8::try_from(ch).ok())
            .collect::<Option<Vec<_>>>()
        && let Some(decoded) = gbk_tag(&bytes)
    {
        return Cow::Owned(decoded);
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
            assert_eq!(id3(&tag), text);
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
            assert_eq!(id3(text), text);
        }
    }

    proptest::proptest! {
        #[test]
        fn tag_encoding_round_trip(prefix in "[a-zA-Z0-9]{1,12}", number in 0u16..10000) {
            let latin = format!("{prefix}é{number}");
            proptest::prop_assert_eq!(id3(&latin), latin.as_str());
            let mixed = format!("测试标题{prefix}{number}");
            let encoded = GB18030.encode(&mixed).0;
            proptest::prop_assert_eq!(text_file(&encoded), mixed.as_str());
            proptest::prop_assert_eq!(text_file(mixed.as_bytes()), mixed.as_str());
        }
    }
}
