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
    match Decoder::try_from(File::open(path)?) {
        Ok(source) => Ok(Box::new(source)),
        Err(_) => Ok(Box::new(
            crate::av::Audio::open(path).context("无法解码此文件")?,
        )),
    }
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

impl Format {
    pub fn render(
        self,
        mut input: Sound,
        control: Arc<Mutex<Control>>,
        position: u64,
    ) -> Result<Sound> {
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
        let period = Duration::from_millis(5);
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
            period,
            move |source| {
                if let Ok(state) = control.try_lock() {
                    source.set_factor(state.gain);
                }
            },
        )))
    }
}
