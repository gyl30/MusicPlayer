use crate::Track;
use anyhow::{Context, Result, ensure};
use ffmpeg::{
    ChannelLayout, Error, Packet, Rational, Rescale, codec, format, frame, media::Type,
    software::resampling,
};
use ffmpeg_next as ffmpeg;
use rodio::{ChannelCount, SampleRate, Source, source::SeekError};
use std::{
    ffi::CStr,
    fs::File,
    path::Path,
    sync::{Arc, OnceLock},
    time::Duration,
};

const MICROS: Rational = Rational(1, 1_000_000);

struct Input {
    file: format::context::Input,
    audio: usize,
    time_base: Rational,
    duration: Option<Duration>,
}

impl Input {
    fn open(path: &Path) -> Result<Self> {
        static INIT: OnceLock<Result<(), Error>> = OnceLock::new();
        (*INIT.get_or_init(ffmpeg::init))?;
        let io = format::context::StreamIo::from_read_seek(File::open(path)?)?;
        let mut options = ffmpeg::Dictionary::new();
        options.set("protocol_whitelist", "none");
        options.set(
            "format_whitelist",
            "mp3,flac,wav,mov,mp4,m4a,3gp,3g2,mj2,ogg,matroska,webm,aac",
        );
        let file = format::input_from_stream(io, None, Some(options))?;
        let stream = file.streams().best(Type::Audio).context("找不到音轨")?;
        let time_base = stream.time_base();
        let micros = if file.duration() > 0 {
            file.duration()
        } else if stream.duration() > 0 {
            stream.duration().rescale(time_base, MICROS)
        } else {
            0
        };
        let duration = (micros > 0).then(|| Duration::from_micros(micros as u64));
        Ok(Self {
            audio: stream.index(),
            time_base,
            duration,
            file,
        })
    }

    fn tag(&self, key: &CStr) -> Option<String> {
        let stream = self.file.stream(self.audio)?;
        let value = |dict: ffmpeg::DictionaryRef<'_>| {
            // FFmpeg 的标签可能不是 UTF-8。只在所属字典存活时读取，返回独立字符串。
            unsafe {
                let entry =
                    ffmpeg::ffi::av_dict_get(dict.as_ptr(), key.as_ptr(), std::ptr::null(), 0)
                        .as_ref()?;
                let bytes = CStr::from_ptr(entry.value).to_bytes();
                (!bytes.is_empty() && bytes.len() <= 1024 * 1024)
                    .then(|| crate::tag_text::text_file(bytes).into_owned())
            }
        };
        value(self.file.metadata()).or_else(|| value(stream.metadata()))
    }
}

pub fn inspect(path: &Path, track: &mut Track) -> Result<()> {
    let input = Input::open(path)?;
    track.duration_ms = input.duration.unwrap_or_default().as_millis() as u64;
    if let Some(title) = input.tag(c"title").filter(|t| !t.trim().is_empty()) {
        track.title = title;
    }
    track.artist = input.tag(c"artist").unwrap_or_default();
    track.album = input.tag(c"album").unwrap_or_default();
    Ok(())
}

pub fn lyrics(path: &Path) -> Option<String> {
    let input = Input::open(path).ok()?;
    [c"lyrics", c"uslt", c"comment"]
        .iter()
        .find_map(|key| input.tag(key))
}

pub struct Audio {
    input: Input,
    decoder: codec::decoder::Audio,
    converter: Option<resampling::Context>,
    rate: SampleRate,
    samples: Vec<f32>,
    offset: usize,
    origin_us: Option<i64>,
    target_us: Option<i64>,
    draining: bool,
}

impl Audio {
    pub fn open(path: &Path) -> Result<Self> {
        let input = Input::open(path)?;
        let stream = input.file.stream(input.audio).context("音轨不存在")?;
        let mut context = codec::context::Context::from_parameters(stream.parameters())?.decoder();
        context.set_packet_time_base(input.time_base);
        let decoder = context.audio()?;
        let rate = SampleRate::new(decoder.rate()).context("无效采样率")?;
        let mut audio = Self {
            input,
            decoder,
            rate,
            converter: None,
            samples: Vec::new(),
            offset: 0,
            origin_us: None,
            target_us: None,
            draining: false,
        };
        audio.refill()?;
        Ok(audio)
    }

    fn decode(&mut self) -> Result<frame::Audio, Error> {
        let mut decoded = frame::Audio::empty();
        loop {
            match self.decoder.receive_frame(&mut decoded) {
                Ok(()) => return Ok(decoded),
                Err(Error::Other {
                    errno: ffmpeg::error::EAGAIN,
                }) if !self.draining => (),
                Err(e) => return Err(e),
            }
            let mut packet = Packet::empty();
            match packet.read(&mut self.input.file) {
                Ok(()) if packet.stream() == self.input.audio => {
                    self.decoder.send_packet(&packet)?
                }
                Ok(()) => (),
                Err(Error::Eof) => {
                    self.decoder.send_eof()?;
                    self.draining = true;
                }
                Err(e) => return Err(e),
            }
        }
    }

    fn refill(&mut self) -> Result<()> {
        loop {
            let mut decoded = self.decode()?;
            let rate = self.rate.get();
            ensure!(
                decoded.rate() == rate && decoded.channels() > 0,
                "音频格式发生变化"
            );
            if decoded.channel_layout().channels() == 0 {
                decoded.set_channel_layout(ChannelLayout::default(decoded.channels().into()));
            }
            let mut skip = 0;
            let timestamp = decoded
                .timestamp()
                .map(|pts| pts.rescale(self.input.time_base, MICROS));
            self.origin_us.get_or_insert(timestamp.unwrap_or_default());
            if let (Some(target), Some(pts)) = (self.target_us, timestamp) {
                let delta = target.saturating_sub(pts).max(0);
                skip = delta.rescale(MICROS, Rational(1, rate as i32)) as usize;
                if skip >= decoded.samples() {
                    continue;
                }
            }
            self.target_us = None;
            if self.converter.is_none() {
                self.converter = Some(resampling::Context::get(
                    decoded.format(),
                    decoded.channel_layout(),
                    rate,
                    format::Sample::F32(format::sample::Type::Packed),
                    ChannelLayout::STEREO,
                    rate,
                )?);
            }
            let mut output = frame::Audio::empty();
            self.converter
                .as_mut()
                .unwrap()
                .run(&decoded, &mut output)?;
            if output.samples() > skip {
                self.samples.clear();
                self.samples
                    .extend_from_slice(&output.plane::<f32>(0)[skip * 2..]);
                self.offset = 0;
                return Ok(());
            }
        }
    }
}

impl Iterator for Audio {
    type Item = f32;
    fn next(&mut self) -> Option<f32> {
        if self.offset == self.samples.len() {
            self.refill().ok()?;
        }
        let sample = self.samples[self.offset];
        self.offset += 1;
        Some(sample)
    }
}

impl Source for Audio {
    fn channels(&self) -> ChannelCount {
        ChannelCount::new(2).unwrap()
    }
    fn sample_rate(&self) -> SampleRate {
        self.rate
    }
    fn current_span_len(&self) -> Option<usize> {
        None
    }
    fn total_duration(&self) -> Option<Duration> {
        self.input.duration
    }
    fn try_seek(&mut self, pos: Duration) -> Result<(), SeekError> {
        let relative = pos.as_micros().min(i64::MAX as u128) as i64;
        let target = relative.saturating_add(self.origin_us.unwrap_or_default());
        self.input
            .file
            .seek(target, ..target)
            .map_err(|e| SeekError::Other(Arc::new(e)))?;
        self.decoder.flush();
        self.draining = false;
        self.offset = self.samples.len();
        self.converter = None;
        self.target_us = Some(target);
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[ignore = "需要 FFmpeg 生成 Opus 静音样本"]
    fn seek_discards_preceding_samples_and_drains_the_end() -> Result<()> {
        let dir = tempfile::tempdir()?;
        for (ext, offset) in [("ogg", "0"), ("webm", "0"), ("webm", "3")] {
            let path = dir.path().join(format!("静音{offset}.{ext}"));
            let result = std::process::Command::new("ffmpeg")
                .args([
                    "-nostdin",
                    "-v",
                    "error",
                    "-f",
                    "lavfi",
                    "-i",
                    "anullsrc=r=48000:cl=stereo",
                    "-t",
                    "2",
                    "-c:a",
                    "libopus",
                    "-output_ts_offset",
                    offset,
                ])
                .arg(&path)
                .status()?;
            assert!(result.success());
            let mut source = Audio::open(&path)?;
            let rate = source.sample_rate().get() as usize * source.channels().get() as usize;
            for start in [0, 1455, 215] {
                if start != 0 {
                    source.try_seek(Duration::from_millis(start))?;
                }
                let expected = rate * (2000 - start as usize) / 1000;
                let actual = source.by_ref().count();
                assert!(
                    actual.abs_diff(expected) <= rate / 100,
                    "{ext} 从 {start} 毫秒跳转，剩余样本 {actual}，预期 {expected}"
                );
            }
        }
        Ok(())
    }
}
