use super::{Device, DeviceErrors, Format, Sound};
use rodio::{
    DeviceSinkError, DeviceTrait,
    cpal::{self, FromSample, Sample, SampleFormat, traits::StreamTrait},
};
use std::num::NonZero;
use std::sync::{Arc, Mutex};

struct Mixer {
    pending: Arc<Mutex<Option<Sound>>>,
    current: Vec<Sound>,
    block: Vec<f32>,
}

impl Mixer {
    fn new(pending: Arc<Mutex<Option<Sound>>>, format: Format) -> Self {
        let frames_per_block = (format.rate.get() / 1000).max(1);
        Self {
            pending,
            current: Vec::with_capacity(8),
            block: vec![0.; frames_per_block as usize * usize::from(format.channels.get())],
        }
    }

    fn fill<T: Sample + FromSample<f32>>(&mut self, output: &mut [T]) {
        for chunk in output.chunks_mut(self.block.len()) {
            if self.current.len() < self.current.capacity()
                && let Ok(mut pending) = self.pending.try_lock()
                && let Some(source) = pending.take()
            {
                self.current.push(source);
            }
            let mix = &mut self.block[..chunk.len()];
            mix.fill(0.);
            self.current.retain_mut(|source| {
                for sample in &mut *mix {
                    let Some(value) = source.next() else {
                        return false;
                    };
                    *sample += value;
                }
                true
            });
            for (sample, &value) in chunk.iter_mut().zip(mix.iter()) {
                *sample = T::from_sample(value);
            }
        }
    }
}

impl Device {
    pub(super) fn stream(
        device: &cpal::Device,
        config: &cpal::SupportedStreamConfig,
        buffer_size: cpal::BufferSize,
    ) -> Result<Self, DeviceSinkError> {
        let format = Format {
            channels: NonZero::new(config.channels())
                .ok_or(DeviceSinkError::UnsupportedSampleFormat)?,
            rate: NonZero::new(config.sample_rate())
                .ok_or(DeviceSinkError::UnsupportedSampleFormat)?,
        };
        let pending = Arc::default();
        let mut mixer = Mixer::new(Arc::clone(&pending), format);
        let (errors, report) = DeviceErrors::channel();
        let params = cpal::StreamConfig {
            buffer_size,
            ..config.config()
        };
        macro_rules! open {
            ($sample:ty) => {
                device.build_output_stream::<$sample, _, _>(
                    params,
                    move |output, _| mixer.fill(output),
                    report,
                    None,
                )
            };
        }
        let stream = match config.sample_format() {
            SampleFormat::F32 => open!(f32),
            SampleFormat::F64 => open!(f64),
            SampleFormat::I8 => open!(i8),
            SampleFormat::I16 => open!(i16),
            SampleFormat::I24 => open!(cpal::I24),
            SampleFormat::I32 => open!(i32),
            SampleFormat::I64 => open!(i64),
            SampleFormat::U8 => open!(u8),
            SampleFormat::U16 => open!(u16),
            SampleFormat::U24 => open!(cpal::U24),
            SampleFormat::U32 => open!(u32),
            SampleFormat::U64 => open!(u64),
            _ => return Err(DeviceSinkError::UnsupportedSampleFormat),
        }
        .map_err(DeviceSinkError::BuildError)?;
        stream.play().map_err(DeviceSinkError::PlayError)?;
        Ok(Self {
            _stream: stream,
            format,
            pending,
            errors,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rodio::buffer::SamplesBuffer;

    fn stereo() -> Format {
        Format {
            channels: NonZero::new(2).unwrap(),
            rate: NonZero::new(44100).unwrap(),
        }
    }

    fn clip(frames: usize, value: f32) -> Sound {
        let format = stereo();
        Box::new(SamplesBuffer::new(
            format.channels,
            format.rate,
            [value, -value].repeat(frames),
        ))
    }

    #[test]
    fn overlapping_tracks_keep_stereo_alignment_across_short_blocks() {
        let pending = Arc::new(Mutex::new(Some(clip(48, 0.25))));
        let mut mixer = Mixer::new(pending.clone(), stereo());
        let mut first = [0.; 90];
        mixer.fill(&mut first);
        assert_eq!(first.as_slice(), [0.25, -0.25].repeat(45));

        *pending.lock().unwrap() = Some(clip(46, 0.5));
        let mut next = [1.; 96];
        mixer.fill(&mut next);
        assert_eq!(&next[..6], [0.75, -0.75].repeat(3));
        assert_eq!(&next[6..92], [0.5, -0.5].repeat(43));
        assert_eq!(&next[92..], &[0.; 4]);
    }

    #[test]
    fn busy_control_keeps_current_audio_and_the_next_track_starts_intact() {
        let pending = Arc::new(Mutex::new(Some(clip(2, 0.25))));
        let mut mixer = Mixer::new(pending.clone(), stereo());
        let mut out = [0i16; 2];
        mixer.fill(&mut out);
        let mut publishing = pending.lock().unwrap();
        *publishing = Some(clip(1, 0.5));
        mixer.fill(&mut out);
        assert_eq!(out, [8192, -8192]);
        drop(publishing);
        mixer.fill(&mut out);
        assert_eq!(out, [16384, -16384]);

        let mut silence = [0u16; 90];
        mixer.fill(&mut silence);
        assert_eq!(silence, [32768; 90]);
    }
}
