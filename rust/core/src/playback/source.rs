mod resample;

use anyhow::{Context, Result, ensure};
use rodio::{
    ChannelCount, Decoder, SampleRate, Source,
    source::{SeekError, UniformSourceIterator},
};
use std::{
    fs::File,
    path::Path,
    sync::{Arc, Mutex},
    time::Duration,
};

pub(super) type Sound = Box<dyn Source + Send>;

pub(super) enum Position {
    Current(u64),
    Seek(u64),
    Failed(SeekError),
}

pub(super) struct Control {
    pub position: Position,
    pub gain: f32,
}

impl Control {
    pub fn new(position: u64, gain: f32) -> Arc<Mutex<Self>> {
        Arc::new(Mutex::new(Self {
            position: Position::Current(position),
            gain,
        }))
    }
}

pub(super) fn decode(path: &Path) -> Result<Sound> {
    ensure!(path.is_file(), "找不到音频文件");
    let rodio = || -> Result<Sound> { Ok(Box::new(Decoder::try_from(File::open(path)?)?)) };
    let ffmpeg = || -> Result<Sound> { Ok(Box::new(crate::av::Audio::open(path)?)) };
    // MP4 的编辑列表记录了 AAC 编码器预卷，交给 FFmpeg 跳过。
    if path
        .extension()
        .is_some_and(|ext| ext.eq_ignore_ascii_case("m4a") || ext.eq_ignore_ascii_case("mp4"))
    {
        ffmpeg().or_else(|_| rodio())
    } else {
        rodio().or_else(|_| ffmpeg())
    }
    .context("无法解码此文件")
}

struct Primed {
    prefix: std::vec::IntoIter<f32>,
    tail: Sound,
}

impl Iterator for Primed {
    type Item = f32;

    fn next(&mut self) -> Option<f32> {
        self.prefix.next().or_else(|| self.tail.next())
    }
}

impl Source for Primed {
    fn channels(&self) -> ChannelCount {
        self.tail.channels()
    }

    fn sample_rate(&self) -> SampleRate {
        self.tail.sample_rate()
    }

    fn current_span_len(&self) -> Option<usize> {
        None
    }

    fn total_duration(&self) -> Option<Duration> {
        self.tail.total_duration()
    }

    fn try_seek(&mut self, pos: Duration) -> Result<(), SeekError> {
        self.tail.try_seek(pos)?;
        self.prefix = Default::default();
        Ok(())
    }
}

#[derive(Clone, Copy)]
pub(super) struct Format {
    pub channels: ChannelCount,
    pub rate: SampleRate,
}

// Rodio 向下取整到采样数。保留半个采样的舍入余量，确保 44.1 kHz 等频率下的更新落在帧边界。
fn control_period(rate: SampleRate, channels: ChannelCount, hz: u32) -> Duration {
    let frames = (rate.get() / hz).max(1) as f64;
    Duration::from_secs_f64((frames + 0.5 / f64::from(channels.get())) / f64::from(rate.get()))
}

impl Format {
    pub fn render(
        self,
        input: Sound,
        control: Arc<Mutex<Control>>,
        position: u64,
    ) -> Result<Sound> {
        let mut input = resample::convert(input, self.rate)?;
        let mut prefix = Vec::new();
        if position == 0 {
            let count = (1024 * input.channels().get() as usize).min(32768);
            prefix.extend(input.by_ref().take(count));
            ensure!(!prefix.is_empty(), "音频没有可播放的采样");
        }
        let mut source = Primed {
            prefix: prefix.into_iter(),
            tail: input,
        }
        .track_position();
        if position > 0 {
            source.try_seek(Duration::from_millis(position))?;
        }
        let clock = control.clone();
        let period = control_period(source.sample_rate(), source.channels(), 1000);
        // 设备断开后可能再无音频回调，控制线程不能同步等待 Player::try_seek。
        let controlled = source.periodic_access(period, move |track| {
            let Ok(mut state) = clock.try_lock() else {
                return;
            };
            if let Position::Seek(ms) = state.position {
                drop(state);
                let result = track.try_seek(Duration::from_millis(ms));
                let Ok(resumed) = clock.try_lock() else {
                    return;
                };
                state = resumed;
                if !matches!(state.position, Position::Seek(target) if target == ms) {
                    return;
                }
                if let Err(err) = result {
                    state.position = Position::Failed(err);
                    return;
                }
            }
            if !matches!(state.position, Position::Failed(_)) {
                state.position = Position::Current(track.get_pos().as_millis() as u64);
            }
        });
        let converted = UniformSourceIterator::new(controlled, self.channels, self.rate);
        let gain = control.lock().unwrap().gain;
        Ok(Box::new(converted.amplify(gain).periodic_access(
            control_period(self.rate, self.channels, 200),
            move |source| {
                if let Ok(state) = control.try_lock() {
                    source.set_factor(state.gain);
                }
            },
        )))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[ignore = "需要 FFmpeg 生成带编码填充的 AAC 样本"]
    fn aac_respects_audio_end_after_seeking() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let path = dir.path().join("mono.m4a");
        let status = std::process::Command::new("ffmpeg")
            .args([
                "-nostdin",
                "-v",
                "error",
                "-f",
                "lavfi",
                "-i",
                "sine=f=440:r=44100:d=1",
                "-c:a",
                "aac",
            ])
            .arg(&path)
            .status()?;
        assert!(status.success());
        let mut source = decode(&path)?;
        let channels = source.channels().get() as usize;
        let original: Vec<_> = source.by_ref().collect();
        assert_eq!(original.len(), 44100 * channels);
        for start in [900, 200, 0] {
            source.try_seek(Duration::from_millis(start))?;
            let offset = start as usize * 44100 / 1000 * channels;
            let expected = &original[offset..];
            let pcm: Vec<_> = source.by_ref().collect();
            assert_eq!(pcm.len(), expected.len(), "从 {start} ms 开始");
            let error = pcm
                .iter()
                .zip(expected)
                .take(1024 * channels)
                .map(|(a, b)| (a - b).abs())
                .fold(0.0_f32, f32::max);
            assert!(error < 0.005, "从 {start} ms 跳转后波形偏差 {error}");
        }
        Ok(())
    }

    #[test]
    fn downsampling_preserves_audible_tones_and_rejects_aliasing() {
        use rodio::buffer::SamplesBuffer;
        for target in [44100, 48000] {
            let rms = |hz: f64| {
                let mono = ChannelCount::new(1).unwrap();
                let samples = (0..9600)
                    .map(|i| (std::f64::consts::TAU * hz * i as f64 / 96000.).sin() as f32 * 0.5)
                    .collect::<Vec<_>>();
                let input = SamplesBuffer::new(mono, SampleRate::new(96000).unwrap(), samples);
                let format = Format {
                    channels: mono,
                    rate: SampleRate::new(target).unwrap(),
                };
                let pcm: Vec<_> = format
                    .render(Box::new(input), Control::new(0, 1.), 0)
                    .unwrap()
                    .collect();
                assert_eq!(pcm.len(), target as usize / 10);
                let middle = &pcm[pcm.len() / 10..pcm.len() * 9 / 10];
                (middle.iter().map(|&s| f64::from(s).powi(2)).sum::<f64>() / middle.len() as f64)
                    .sqrt()
            };
            let pass = rms(1000.);
            let stop = rms(30000.);
            eprintln!("{target} Hz 通带 {pass} 阻带 {stop}");
            assert!((pass - 0.5 / 2_f64.sqrt()).abs() < 0.001);
            assert!(stop < 0.001 * pass, "{target} Hz 输出发生混叠，RMS {stop}");
        }
    }
}
