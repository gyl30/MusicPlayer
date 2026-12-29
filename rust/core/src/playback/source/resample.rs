use super::{ChannelCount, SampleRate, SeekError, Sound, Source};
use ffmpeg_next::{ChannelLayout, format, frame, software::resampling::Context};
use std::{sync::Arc, time::Duration};

const FLOAT: format::Sample = format::Sample::F32(format::sample::Type::Packed);

pub(super) fn convert(source: Sound, rate: SampleRate) -> anyhow::Result<Sound> {
    let hz = source.sample_rate().get() as usize;
    let target = rate.get() as usize;
    let channels = source.channels();
    // 其他布局和极端采样率继续交给 Rodio，限制滤波器及缓冲区的大小。
    if hz == target
        || hz.max(target) > 768000
        || hz.max(target) > 16 * hz.min(target)
        || channels.get() > 2
    {
        return Ok(source);
    }
    let layout = if channels.get() == 1 {
        ChannelLayout::MONO
    } else {
        ChannelLayout::STEREO
    };
    let context = Context::get(FLOAT, layout, hz as u32, FLOAT, layout, rate.get())?;
    // 一个普通块取 256 帧，降采样至少保留 128 帧输出，另留空间刷出滤波器尾部。
    let block = 256.max((128 * hz).div_ceil(target));
    let capacity = (block * target).div_ceil(hz) + 512;
    let mut input = frame::Audio::new(FLOAT, block, layout);
    input.set_rate(hz as u32);
    let output = frame::Audio::new(FLOAT, capacity, layout);
    anyhow::ensure!(
        input.planes() == 1 && output.planes() == 1,
        "无法分配重采样缓冲区"
    );
    Ok(Box::new(Resampled {
        source,
        rate,
        channels,
        context,
        input,
        output,
        block,
        capacity,
        samples: Vec::with_capacity(capacity * channels.get() as usize),
        offset: 0,
        pending: 0,
        done: false,
    }))
}

struct Resampled {
    source: Sound,
    rate: SampleRate,
    channels: ChannelCount,
    context: Context,
    input: frame::Audio,
    output: frame::Audio,
    block: usize,
    capacity: usize,
    samples: Vec<f32>,
    offset: usize,
    // 仍在滤波器中的输出帧数，以输入采样率为分母，保留分块之间的余数。
    pending: usize,
    done: bool,
}

impl Resampled {
    fn refill(&mut self) -> Result<(), ffmpeg_next::Error> {
        let channels = self.channels.get() as usize;
        let hz = self.input.rate() as usize;
        self.samples.clear();
        self.offset = 0;
        self.input.set_samples(self.block);
        let data = self.input.plane_mut::<f32>(0);
        let mut count = 0;
        for (place, value) in data.iter_mut().zip(self.source.by_ref()) {
            *place = value;
            count += 1;
        }
        if self.source.channels() != self.channels || self.source.sample_rate().get() as usize != hz
        {
            return Err(ffmpeg_next::Error::InputChanged);
        }
        let frames = count / channels;
        self.output.set_samples(self.capacity);
        if frames == 0 {
            self.context.flush(&mut self.output)?;
            self.done = true;
        } else {
            // 不足一个滤波窗口的整段音频须延展尾帧，输出仍只保留原始时长。
            let first = self.pending == 0;
            self.pending += frames * self.rate.get() as usize;
            if first && frames.min(self.pending.div_ceil(hz)) < 64 {
                for i in frames * channels..data.len() {
                    data[i] = data[i - channels];
                }
                self.done = true;
            } else {
                self.input.set_samples(frames);
            }
            self.context.run(&self.input, &mut self.output)?;
        }
        let expected = self.pending.div_ceil(hz);
        let actual = self.output.samples().min(expected);
        self.samples
            .extend_from_slice(&self.output.plane::<f32>(0)[..actual * channels]);
        if self.done {
            // swr 刷出时可能将末尾不足一帧的部分舍去，沿用末帧补齐到目标时间。
            if actual > 0 && expected == actual + 1 {
                self.samples.extend_from_within((actual - 1) * channels..);
            }
        } else {
            self.pending = self.pending.saturating_sub(actual * hz);
        }
        Ok(())
    }
}

impl Iterator for Resampled {
    type Item = f32;

    fn next(&mut self) -> Option<f32> {
        while self.offset == self.samples.len() {
            if self.done || self.refill().is_err() {
                self.done = true;
                return None;
            }
        }
        let value = self.samples[self.offset];
        self.offset += 1;
        Some(value)
    }
}

impl Source for Resampled {
    fn sample_rate(&self) -> SampleRate {
        self.rate
    }
    fn channels(&self) -> ChannelCount {
        self.channels
    }
    fn current_span_len(&self) -> Option<usize> {
        None
    }
    fn total_duration(&self) -> Option<Duration> {
        self.source.total_duration()
    }

    fn try_seek(&mut self, pos: Duration) -> Result<(), SeekError> {
        let layout = self.input.channel_layout();
        let context = Context::get(
            FLOAT,
            layout,
            self.input.rate(),
            FLOAT,
            layout,
            self.rate.get(),
        )
        .map_err(|err| SeekError::Other(Arc::new(err)))?;
        self.source.try_seek(pos)?;
        self.context = context;
        self.samples.clear();
        self.offset = 0;
        self.pending = 0;
        self.done = false;
        Ok(())
    }
}
