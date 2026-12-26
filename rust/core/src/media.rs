use crate::{Line, Track, lyrics, tag_text};
use anyhow::{Context, Result, ensure};
use image::{ImageFormat, ImageReader, Limits};
use lofty::{
    config::ParseOptions,
    file::{AudioFile, TaggedFileExt},
    probe::Probe,
    tag::{Accessor, ItemKey},
};
use rodio::{Decoder, Source};
use std::{
    fs::File,
    io::{Cursor, Read},
    path::{Path, PathBuf},
    sync::Arc,
};

pub fn supported(path: &Path) -> bool {
    path.extension()
        .and_then(|s| s.to_str())
        .is_some_and(|ext| {
            matches!(
                ext.to_ascii_lowercase().as_str(),
                "mp3" | "flac" | "wav" | "m4a" | "mp4" | "ogg" | "webm" | "aac"
            )
        })
}

pub fn inspect(path: &Path) -> Result<Track> {
    let path = path.canonicalize()?;
    ensure!(path.is_file(), "请选择普通文件");
    let mut track = Track {
        path: path
            .to_str()
            .context("文件名不是有效的 Unicode")?
            .to_owned(),
        title: path
            .file_stem()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        ..Default::default()
    };
    if let Ok(audio) = Probe::open(&path)?
        .options(ParseOptions::new().read_cover_art(false))
        .read()
    {
        track.duration_ms = audio.properties().duration().as_millis() as u64;
        if let Some(tag) = audio.primary_tag().or_else(|| audio.first_tag()) {
            let id3 = matches!(
                tag.tag_type(),
                lofty::tag::TagType::Id3v1 | lofty::tag::TagType::Id3v2
            );
            let decode = |text: &str| {
                if id3 {
                    tag_text::id3(text).into_owned()
                } else {
                    text.to_owned()
                }
            };
            if let Some(title) = tag.title().filter(|s| !s.trim().is_empty()) {
                track.title = decode(title.trim());
            }
            track.artist = decode(&tag.artist().unwrap_or_default());
            track.album = decode(&tag.album().unwrap_or_default());
        }
    } else {
        let source = Decoder::try_from(File::open(&path)?)?;
        track.duration_ms = source.total_duration().unwrap_or_default().as_millis() as u64;
    }
    track.title = display_text(&track.title);
    track.artist = display_text(&track.artist);
    track.album = display_text(&track.album);
    Ok(track)
}

fn display_text(raw: &str) -> String {
    raw.replace("&amp;", "&")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

fn read_small(path: &Path, limit: u64) -> Option<Vec<u8>> {
    if !path.is_file() {
        return None;
    }
    let mut bytes = Vec::new();
    File::open(path)
        .ok()?
        .take(limit + 1)
        .read_to_end(&mut bytes)
        .ok()?;
    (bytes.len() as u64 <= limit).then_some(bytes)
}

fn external_lyrics(path: &Path) -> Vec<Line> {
    for ext in ["lrc", "LRC"] {
        if let Some(bytes) = read_small(&path.with_extension(ext), 1024 * 1024) {
            let text = tag_text::text_file(&bytes);
            let lines = lyrics::parse(&text);
            if !lines.is_empty() {
                return lines;
            }
        }
    }
    vec![]
}

fn thumbnail(data: &[u8]) -> Option<Vec<u8>> {
    let mut reader = ImageReader::new(Cursor::new(data))
        .with_guessed_format()
        .ok()?;
    let mut limits = Limits::default();
    limits.max_image_width = Some(8192);
    limits.max_image_height = Some(8192);
    limits.max_alloc = Some(96 * 1024 * 1024);
    reader.limits(limits);
    let image = reader.decode().ok()?.thumbnail(384, 384);
    let mut bytes = Cursor::new(Vec::new());
    image.write_to(&mut bytes, ImageFormat::Png).ok()?;
    Some(bytes.into_inner())
}

fn folder_cover(path: &Path) -> Option<Vec<u8>> {
    let files: Vec<PathBuf> = path
        .parent()?
        .read_dir()
        .ok()?
        .flatten()
        .map(|e| e.path())
        .filter(|p| {
            p.extension().is_some_and(|s| {
                matches!(
                    s.to_ascii_lowercase().to_str(),
                    Some("jpg" | "jpeg" | "png")
                )
            })
        })
        .collect();
    for name in ["cover", "folder", "front", "album"] {
        for file in &files {
            if file
                .file_stem()
                .and_then(|s| s.to_str())
                .is_some_and(|s| s.eq_ignore_ascii_case(name))
                && let Some(cover) = read_small(file, 16 * 1024 * 1024).and_then(|v| thumbnail(&v))
            {
                return Some(cover);
            }
        }
    }
    None
}

pub fn artwork(path: &Path) -> (Arc<Vec<Line>>, Option<Arc<Vec<u8>>>) {
    let mut lines = external_lyrics(path);
    let mut cover = None;
    if path.is_file()
        && let Ok(file) = lofty::read_from_path(path)
    {
        for tag in file.tags() {
            if lines.is_empty() {
                for key in [ItemKey::Lyrics, ItemKey::UnsyncLyrics, ItemKey::Comment] {
                    if let Some(s) = tag.get_string(key).filter(|s| s.len() <= 1024 * 1024) {
                        lines = lyrics::parse(s);
                        if !lines.is_empty() {
                            break;
                        }
                    }
                }
            }
            if cover.is_none() {
                cover = tag.pictures().first().and_then(|p| thumbnail(p.data()));
            }
        }
    }
    (
        Arc::new(lines),
        Some(Arc::new(
            cover
                .or_else(|| folder_cover(path))
                .unwrap_or_else(|| crate::cover::generate(&path.to_string_lossy())),
        )),
    )
}
