use crate::{Line, Track, lyrics, tag_text};
use anyhow::{Context, Result, ensure};
use image::{ImageFormat, ImageReader, Limits};
use lofty::{
    config::ParseOptions,
    file::{AudioFile, TaggedFileExt},
    probe::Probe,
    tag::{Accessor, ItemKey},
};
use std::{
    collections::VecDeque,
    fs::File,
    io::{Cursor, Read},
    path::{Path, PathBuf},
    sync::Arc,
};

pub const AUDIO_EXTENSIONS: &[&str] = &["mp3", "flac", "wav", "m4a", "ogg", "mp4", "webm", "aac"];

pub fn supported(path: &Path) -> bool {
    path.extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| AUDIO_EXTENSIONS.iter().any(|s| ext.eq_ignore_ascii_case(s)))
}

pub fn file_track(path: &Path) -> Result<Track> {
    let path = match path.canonicalize() {
        Ok(path) => {
            ensure!(path.is_file(), "请选择普通文件");
            path
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            let absolute = std::path::absolute(path)?;
            ensure!(!path.is_symlink(), "链接目标不存在");
            absolute
                .parent()
                .context("缺少上级目录")?
                .canonicalize()?
                .join(absolute.file_name().context("缺少文件名")?)
        }
        Err(e) => return Err(e.into()),
    };
    Ok(Track {
        path: path
            .to_str()
            .context("文件名不是有效的 Unicode")?
            .to_owned(),
        title: path
            .file_stem()
            .unwrap_or_default()
            .to_string_lossy()
            .into(),
        ..Default::default()
    })
}

pub fn inspect(track: &mut Track) -> Result<()> {
    let path = Path::new(&track.path);
    ensure!(path.is_file(), "请选择普通文件");
    if let Ok(audio) = Probe::open(path)?
        .options(ParseOptions::new().read_cover_art(false))
        .read()
    {
        track.duration_ms = audio.properties().duration().as_millis() as u64;
        if let Some(tag) = audio.primary_tag().or_else(|| audio.first_tag()) {
            let decode = |text: &str| tag_text::decode_tag(text, tag.tag_type()).into();
            if let Some(title) = tag
                .title()
                .filter(|s| !tag_text::without_nuls(s).trim().is_empty())
            {
                track.title = decode(&title);
            }
            track.artist = decode(&tag.artist().unwrap_or_default());
            track.album = decode(&tag.album().unwrap_or_default());
        }
    } else {
        crate::av::inspect(track)?;
    }
    track.title = display_text(&track.title).into();
    track.artist = display_text(&track.artist).into();
    track.album = display_text(&track.album).into();
    Ok(())
}

fn display_text(raw: &str) -> String {
    tag_text::without_nuls(raw)
        .replace("&amp;", "&")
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

#[derive(Default)]
pub struct CoverCache {
    last_image: Option<(Vec<u8>, Arc<Vec<u8>>)>,
    generated: VecDeque<(PathBuf, Arc<Vec<u8>>)>,
}

impl CoverCache {
    fn image(&mut self, bytes: &[u8]) -> Option<Arc<Vec<u8>>> {
        if let Some((original, image)) = &self.last_image
            && original == bytes
        {
            return Some(image.clone());
        }
        let image = Arc::new(thumbnail(bytes)?);
        // 仅留一张常见大小的原图，按内容命中，同路径换图也能立即生效。
        if bytes.len() <= 2 * 1024 * 1024 {
            self.last_image = Some((bytes.to_vec(), image.clone()));
        }
        Some(image)
    }

    fn fallback(&mut self, path: &Path) -> Arc<Vec<u8>> {
        if let Some((_, image)) = self.generated.iter().find(|(key, _)| key == path) {
            return image.clone();
        }
        let image = Arc::new(crate::cover::generate(&path.to_string_lossy()));
        self.generated.push_front((path.to_owned(), image.clone()));
        self.generated.truncate(8);
        image
    }
}

fn folder_cover(path: &Path, cache: &mut CoverCache) -> Option<Arc<Vec<u8>>> {
    let mut files = path
        .parent()?
        .read_dir()
        .ok()?
        .filter_map(|entry| {
            let file = entry.ok()?.path();
            let stem = file.file_stem()?.to_str()?;
            let ext = file.extension()?.to_str()?;
            let name = ["cover", "folder", "front", "album"]
                .iter()
                .position(|s| stem.eq_ignore_ascii_case(s))?;
            let format = ["jpeg", "jpg", "png"]
                .iter()
                .position(|s| ext.eq_ignore_ascii_case(s))?;
            Some((name, format, file))
        })
        .collect::<Vec<_>>();
    files.sort_unstable();
    files
        .into_iter()
        .find_map(|(_, _, file)| read_small(&file, 16 * 1024 * 1024).and_then(|v| cache.image(&v)))
}

pub struct Artwork {
    pub lines: Vec<Line>,
    pub cover: Arc<Vec<u8>>,
    pub date: String,
}

pub fn artwork(path: &Path, cache: &mut CoverCache) -> Artwork {
    let mut date = String::new();
    let mut lines = external_lyrics(path);
    let mut cover = None;
    let available = path.is_file();
    if available && let Ok(input) = crate::av::Input::open(path) {
        date = input
            .tag(c"date")
            .map_or_else(String::new, |s| display_text(&s));
        cover = input.cover().and_then(|data| cache.image(data));
        if lines.is_empty()
            && let Some(lyrics) = input.lyrics()
        {
            lines = lyrics::parse(&lyrics);
        }
    } else if available && let Ok(file) = lofty::read_from_path(path) {
        for tag in file.tags() {
            if date.is_empty()
                && let Some(value) = tag.get_string(ItemKey::RecordingDate)
            {
                date = display_text(value);
            }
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
                cover = tag.pictures().first().and_then(|p| cache.image(p.data()));
            }
        }
    }
    Artwork {
        lines,
        cover: cover
            .or_else(|| folder_cover(path, cache))
            .unwrap_or_else(|| cache.fallback(path)),
        date,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn artwork(path: &Path) -> Artwork {
        super::artwork(path, &mut CoverCache::default())
    }

    #[test]
    fn album_cover_reuse_keeps_lyrics_and_image_changes_visible() {
        let dir = tempfile::tempdir().unwrap();
        let first = dir.path().join("1.wav");
        let next = dir.path().join("2.wav");
        let cover = dir.path().join("cover.png");
        let mut cache = CoverCache::default();
        let fallback = super::artwork(&first, &mut cache);
        assert!(Arc::ptr_eq(
            &fallback.cover,
            &super::artwork(&first, &mut cache).cover
        ));
        let write = |v| {
            image::GrayImage::from_pixel(16, 16, image::Luma([v]))
                .save(&cover)
                .unwrap()
        };
        write(20);
        let a = super::artwork(&first, &mut cache);
        fs::write(next.with_extension("lrc"), "[00:00]第二首").unwrap();
        let b = super::artwork(&next, &mut cache);
        assert!(Arc::ptr_eq(&a.cover, &b.cover));
        assert_eq!(b.lines[0].text, "第二首");
        write(60);
        let changed = super::artwork(&next, &mut cache);
        assert_ne!(a.cover, changed.cover);
        fs::remove_file(cover).unwrap();
        assert_eq!(super::artwork(&first, &mut cache).cover, fallback.cover);
    }

    #[test]
    fn external_lyrics_keep_complete_characters_and_tied_lines() {
        let dir = tempfile::tempdir().unwrap();
        let audio = dir.path().join("例子.live.wav");
        let text = "[offset:100]\r\n[00:00.10]原文\r\n[00:00.05]译文\r\n[00:01.23]尾句";
        for bom in [b"".as_slice(), b"\xef\xbb\xbf"] {
            for cut in 1..=2 {
                let truncated = &text.as_bytes()[..text.len() - cut];
                fs::write(audio.with_extension("LRC"), [bom, truncated].concat()).unwrap();
                let lines = artwork(&audio).lines;
                assert_eq!(
                    lines
                        .iter()
                        .map(|l| (l.ms, l.text.as_str()))
                        .collect::<Vec<_>>(),
                    [(0, "原文"), (0, "译文"), (1130, "尾")]
                );
            }
        }
    }

    #[test]
    fn folder_covers_follow_name_then_filename_order() {
        let dir = tempfile::tempdir().unwrap();
        let audio = dir.path().join("曲目.wav");
        let write = |name: &str, color: [u8; 3]| {
            image::RgbImage::from_pixel(2, 2, image::Rgb(color))
                .save(dir.path().join(name))
                .unwrap();
        };
        let pixel = || {
            let cover = artwork(&audio).cover;
            image::load_from_memory(&cover)
                .unwrap()
                .to_rgb8()
                .get_pixel(0, 0)
                .0
        };
        write("Folder.PNG", [0, 0, 255]);
        fs::write(dir.path().join("cover.jpg"), b"").unwrap();
        assert_eq!(pixel(), [0, 0, 255]);
        write("cover.jpeg", [255, 0, 0]);
        assert!(pixel()[0] > 240);
        write("cover.png", [0, 255, 0]);
        assert!(pixel()[0] > 240);
    }

    fn tagged_audio(audio: &Path, cover: Option<&Path>) {
        let mut command = std::process::Command::new("ffmpeg");
        command.args([
            "-nostdin",
            "-v",
            "error",
            "-f",
            "lavfi",
            "-i",
            "anullsrc",
            "-t",
            "0.1",
            "-metadata",
            "lyrics-eng=[00:00]English",
            "-metadata",
            "lyrics-chi=[00:00]容器歌词",
            "-metadata",
            "comment=[00:00]备注",
        ]);
        if let Some(art) = cover {
            command.arg("-attach").arg(art).args([
                "-metadata:s:t",
                "mimetype=image/png",
                "-metadata:s:t",
                "filename=cover.png",
                "-metadata:s:a",
                "lyrics-chi=[00:00]音轨歌词",
                "-c:a",
                "libopus",
                "-f",
                "matroska",
            ]);
        }
        assert!(command.arg(audio).status().unwrap().success());
    }

    #[test]
    #[ignore = "需要 FFmpeg 生成带多语言歌词的 FLAC"]
    fn localized_lyrics_precede_comments() {
        let dir = tempfile::tempdir().unwrap();
        let audio = dir.path().join("曲目.flac");
        tagged_audio(&audio, None);
        let lines = artwork(&audio).lines;
        assert_eq!(lines.first().map(|l| l.text.as_str()), Some("容器歌词"));
    }

    #[test]
    #[ignore = "需要 FFmpeg 生成带附件和多语言歌词的 Matroska"]
    fn stream_overrides_container_and_external_lyrics_keep_attached_cover() {
        let dir = tempfile::tempdir().unwrap();
        let art = dir.path().join("front.png");
        let audio = dir.path().join("曲目.webm");
        image::RgbImage::from_pixel(2, 2, image::Rgb([0, 0, 255]))
            .save(&art)
            .unwrap();
        tagged_audio(&audio, Some(&art));
        let embedded = artwork(&audio).lines;
        image::RgbImage::from_pixel(2, 2, image::Rgb([255, 0, 0]))
            .save(&art)
            .unwrap();
        fs::write(audio.with_extension("lrc"), "[00:01]外置歌词").unwrap();
        let Artwork { lines, cover, .. } = artwork(&audio);
        assert_eq!(lines[0].text, "外置歌词");
        let pixel = image::load_from_memory(&cover).unwrap().to_rgb8();
        assert_eq!(pixel.get_pixel(0, 0).0, [0, 0, 255]);
        assert_eq!(embedded.first().map(|l| l.text.as_str()), Some("音轨歌词"));
    }

    #[test]
    #[ignore = "需要 FFmpeg 生成无标签的静音 MP3"]
    fn id3v1_decodes_utf8_and_truncated_utf8_without_damaging_latin1() {
        use std::io::Write;
        let dir = tempfile::tempdir().unwrap();
        let audio = dir.path().join("例子.mp3");
        assert!(
            std::process::Command::new("ffmpeg")
                .args([
                    "-loglevel",
                    "error",
                    "-nostdin",
                    "-f",
                    "lavfi",
                    "-i",
                    "anullsrc",
                    "-t",
                    "0.3",
                    "-id3v2_version",
                    "0",
                    "-write_xing",
                    "0"
                ])
                .arg(&audio)
                .status()
                .unwrap()
                .success()
        );
        let mut fields = [0; 128];
        fields[..3].copy_from_slice(b"TAG");
        fields[3..33].copy_from_slice(&"A测试歌曲名称比较长的".as_bytes()[..30]);
        fields[33..39].copy_from_slice("歌手".as_bytes());
        fields[63..67].copy_from_slice(b"Caf\xe9");
        fs::OpenOptions::new()
            .append(true)
            .open(&audio)
            .unwrap()
            .write_all(&fields)
            .unwrap();
        let mut track = file_track(&audio).unwrap();
        inspect(&mut track).unwrap();
        assert_eq!(
            (
                track.title.as_str(),
                track.artist.as_str(),
                track.album.as_str()
            ),
            ("A测试歌曲名称比较长", "歌手", "Café")
        );
    }
}
