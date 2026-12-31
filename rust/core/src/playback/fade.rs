use rodio::{ChannelCount, SampleRate, Source};
use std::{
    sync::{
        Arc,
        atomic::{AtomicBool, AtomicU8, Ordering::Relaxed},
    },
    time::Duration,
};

pub(super) struct Level {
    pub paused: AtomicBool,
    pub volume: AtomicU8,
    pub retired: AtomicBool,
}

impl Level {
    pub fn new(volume: u8, paused: bool) -> Arc<Self> {
        Arc::new(Self {
            paused: AtomicBool::new(paused),
            volume: AtomicU8::new(volume),
            retired: AtomicBool::new(false),
        })
    }

    pub fn apply<S: Source>(self: &Arc<Self>, input: S) -> impl Source + use<S> {
        // 同一个包络跨过自然换曲点，只有手动切换才会重新淡入。
        let frames = (input.sample_rate().get() / 250).max(1);
        let volume = self.volume.load(Relaxed);
        Fade {
            channels: input.channels(),
            input,
            level: self.clone(),
            frames,
            progress: 0,
            remaining: 0,
            gain: 0.,
            target: volume,
            volume: f32::from(volume),
            ramp_left: 0,
        }
    }
}

struct Fade<S> {
    input: S,
    channels: ChannelCount,
    level: Arc<Level>,
    frames: u32,
    progress: u32,
    remaining: u16,
    gain: f32,
    target: u8,
    volume: f32,
    ramp_left: u32,
}

impl<S: Source> Iterator for Fade<S> {
    type Item = f32;

    fn next(&mut self) -> Option<f32> {
        if self.remaining == 0 {
            self.remaining = self.channels.get();
            let previous = self.progress;
            let retired = self.level.retired.load(Relaxed);
            if retired || self.level.paused.load(Relaxed) {
                if retired && self.progress == 0 {
                    return None;
                }
                self.progress = self.progress.saturating_sub(1);
            } else {
                self.progress = (self.progress + 1).min(self.frames);
            }
            // 每个采样帧只读一次目标音量。连滚时从当前电平继续，声道间共享增益。
            let target = self.level.volume.load(Relaxed);
            if target != self.target {
                self.target = target;
                self.ramp_left = self.frames;
            }
            let ramping = self.ramp_left > 0;
            if ramping {
                self.volume += (f32::from(target) - self.volume) / self.ramp_left as f32;
                self.ramp_left -= 1;
            }
            if ramping || self.progress != previous {
                self.gain = self.volume / 100. * self.progress as f32 / self.frames as f32;
            }
        }
        self.remaining -= 1;
        if self.progress == 0 {
            return Some(0.);
        }
        self.input.next().map(|v| v * self.gain)
    }
}

impl<S: Source> Source for Fade<S> {
    fn channels(&self) -> ChannelCount {
        self.channels
    }
    fn sample_rate(&self) -> SampleRate {
        self.input.sample_rate()
    }
    fn current_span_len(&self) -> Option<usize> {
        None
    }
    fn total_duration(&self) -> Option<Duration> {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rodio::buffer::SamplesBuffer;

    #[test]
    fn volume_ramp_can_reverse_midway_and_never_splits_a_frame() {
        let data = SamplesBuffer::new(
            ChannelCount::new(2).unwrap(),
            SampleRate::new(1000).unwrap(),
            vec![1.; 40],
        );
        let level = Level::new(100, false);
        let mut audio = level.apply(data).skip(8);
        assert_eq!(audio.next(), Some(1.));
        level.volume.store(0, Relaxed);
        assert_eq!(audio.next(), Some(1.));
        for (target, expected) in [
            (0, 0.75),
            (0, 0.5),
            (100, 0.625),
            (100, 0.75),
            (100, 0.875),
            (100, 1.),
            (0, 0.75),
            (0, 0.5),
            (0, 0.25),
            (0, 0.),
            (0, 0.),
        ] {
            level.volume.store(target, Relaxed);
            assert_eq!(audio.next(), Some(expected));
            assert_eq!(audio.next(), Some(expected));
        }
    }

    #[test]
    fn six_channel_handoff_preserves_gain_and_applies_volume_at_the_next_frame() {
        let track = |frames: usize, sample: f32| {
            SamplesBuffer::new(
                ChannelCount::new(6).unwrap(),
                SampleRate::new(1000).unwrap(),
                vec![sample; frames * 6],
            )
        };
        let level = Level::new(100, false);
        let source = rodio::source::from_iter([track(4, 1.), track(6, 0.5)]);
        let mut audio = level.apply(source).skip(24);
        assert_eq!(audio.next(), Some(0.5));
        level.volume.store(50, Relaxed);
        for _ in 1..6 {
            assert_eq!(audio.next(), Some(0.5));
        }
        for sample in [0.4375, 0.375, 0.3125, 0.25, 0.25] {
            for _ in 0..6 {
                assert_eq!(audio.next(), Some(sample));
            }
        }
        assert_eq!(audio.next(), None);
    }

    #[test]
    fn pause_and_resume_ramp_both_channels_without_consuming_paused_frames() {
        let data = SamplesBuffer::new(
            ChannelCount::new(2).unwrap(),
            SampleRate::new(1000).unwrap(),
            (1..=20)
                .flat_map(|n| [n as f32, -(n as f32)])
                .collect::<Vec<_>>(),
        );
        let level = Level::new(100, false);
        let mut audio = level.apply(data);
        let mut frame = |expected: f32| {
            assert_eq!(audio.next(), Some(expected));
            assert_eq!(audio.next(), Some(-expected));
        };
        for v in [0.25, 1., 2.25, 4.] {
            frame(v);
        }
        level.paused.store(true, Relaxed);
        for v in [3.75, 3., 1.75, 0., 0., 0.] {
            frame(v);
        }
        level.paused.store(false, Relaxed);
        frame(2.);
        frame(4.5);
        level.retired.store(true, Relaxed);
        frame(2.5);
        frame(0.);
        assert_eq!(audio.next(), None);
    }
}
