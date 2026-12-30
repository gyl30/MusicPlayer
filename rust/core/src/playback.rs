mod fade;
mod handoff;
mod source;
use crate::{Playback, Snapshot, Track, TrackId};
use anyhow::{Context, Result};
use crossbeam_channel::{Receiver, bounded};
use handoff::{Handoff, Loader};
use rodio::{
    CpalError, CpalErrorKind, DeviceSinkBuilder, DeviceSinkError, DeviceTrait, MixerDeviceSink,
    Source,
    cpal::{self, traits::HostTrait},
};
use source::{Control, Format, Position, Sound, decode};
use std::{
    path::Path,
    sync::{Arc, Mutex, atomic::Ordering::Relaxed},
    time::{Duration, Instant},
};

struct Device {
    stream: MixerDeviceSink,
    errors: DeviceErrors,
}

struct DeviceErrors {
    lost: Receiver<CpalError>,
    transient: Receiver<CpalError>,
    interrupted: Option<Instant>,
}

impl DeviceErrors {
    fn channel() -> (Self, impl Fn(CpalError) + Clone + Send + 'static) {
        let (fatal, lost) = bounded(1);
        let (other, transient) = bounded(1);
        let report = move |err: CpalError| {
            let tx = match err.kind() {
                CpalErrorKind::Xrun
                | CpalErrorKind::RealtimeDenied
                | CpalErrorKind::DeviceChanged => return,
                CpalErrorKind::DeviceNotAvailable
                | CpalErrorKind::StreamInvalidated
                | CpalErrorKind::HostUnavailable => &fatal,
                _ => &other,
            };
            let _ = tx.try_send(err);
        };
        (
            Self {
                lost,
                transient,
                interrupted: None,
            },
            report,
        )
    }

    fn check(&mut self, advanced: bool, now: Instant) -> Result<()> {
        if let Ok(err) = self.lost.try_recv() {
            return Err(err).context("音频设备中断");
        }
        // ALSA 偶尔无法查询延迟。只有持续报错且播放停滞才重建输出。
        match self.transient.try_recv() {
            Ok(err) if !advanced => {
                let since = self.interrupted.get_or_insert(now);
                if now.duration_since(*since) >= Duration::from_secs(1) {
                    return Err(err).context("音频设备中断");
                }
            }
            _ => self.interrupted = None,
        }
        Ok(())
    }
}

fn short_periods(config: &cpal::SupportedStreamConfig) -> &'static [cpal::FrameCount] {
    let cpal::SupportedBufferSize::Range { min, max } = *config.buffer_size() else {
        return &[];
    };
    let rate = config.sample_rate();
    if rate > cpal::SAMPLE_RATE_48K || !(min..=max).contains(&768) {
        return &[];
    }
    if cfg!(target_os = "linux") && rate == cpal::SAMPLE_RATE_48K {
        if min <= 384 {
            return &[384, 480, 576, 768];
        }
        if min <= 480 {
            return &[480, 576, 768];
        }
        if min <= 576 {
            return &[576, 768];
        }
    }
    &[768]
}

impl Device {
    fn format(&self) -> Format {
        Format {
            channels: self.stream.config().channel_count(),
            rate: self.stream.config().sample_rate(),
        }
    }

    fn connect(device: cpal::Device) -> Result<Self, DeviceSinkError> {
        let config = device
            .default_output_config()
            .map_err(DeviceSinkError::DefaultSinkConfigError)?;
        let (errors, report) = DeviceErrors::channel();
        let builder = |frames| {
            DeviceSinkBuilder::default()
                .with_device(device.clone())
                .with_supported_config(&config)
                .with_buffer_size(cpal::BufferSize::Fixed(frames))
                .with_error_callback(report.clone())
        };
        let mut stream = short_periods(&config)
            .iter()
            .find_map(|&frames| builder(frames).open_stream().ok())
            .map_or_else(|| builder(1024).open_sink_or_fallback(), Ok)?;
        stream.log_on_drop(false);
        Ok(Self { stream, errors })
    }

    fn open() -> Result<Self> {
        let host = cpal::default_host();
        host.default_output_device()
            .ok_or(DeviceSinkError::NoDevice)
            .and_then(Self::connect)
            .or_else(|original| {
                host.output_devices()
                    .ok()
                    .and_then(|mut devices| {
                        devices.find_map(|device| {
                            if device.description().ok()?.driver()? == "null" {
                                return None;
                            }
                            Self::connect(device).ok()
                        })
                    })
                    .ok_or(original)
            })
            .context("无法打开音频设备")
    }
}

struct Prepared {
    source: Sound,
    control: Arc<Mutex<Control>>,
}

struct TrackOutput {
    level: Arc<fade::Level>,
    control: Arc<Mutex<Control>>,
    handoff: Arc<Handoff>,
    format: Format,
    paused_since: Option<Instant>,
}

#[derive(Default)]
pub struct Output {
    sink: Option<TrackOutput>,
    device: Option<Device>,
    loader: Option<Loader>,
}

impl Output {
    pub fn start(
        &mut self,
        track: &Track,
        volume: u8,
        position: u64,
        paused: bool,
        gain: f32,
    ) -> Result<Option<u64>> {
        let path = Path::new(&track.path);
        let prepared = match &self.sink {
            Some(sink) if position == 0 => sink.handoff.take_prepared(track.id, path),
            _ => None,
        };
        self.stop();
        let Prepared { source, control } = if let Some(ready) = prepared {
            ready.control.lock().unwrap().gain = gain;
            ready
        } else {
            let decoder = decode(path)?;
            if self.device.is_none() {
                self.device = Some(Device::open()?);
            }
            let format = self.device.as_ref().unwrap().format();
            let control = Control::new(position, gain);
            let source = format.render(decoder, control.clone(), position)?;
            Prepared { source, control }
        };
        let device = self.device.as_ref().unwrap();
        let duration = source.total_duration().map(|d| d.as_millis() as u64);
        let level = fade::Level::new(volume, paused);
        let handoff = Arc::new(Handoff::default());
        device
            .stream
            .mixer()
            .add(level.apply(handoff.chain(source)));
        self.sink = Some(TrackOutput {
            level,
            control,
            handoff,
            format: device.format(),
            paused_since: paused.then(Instant::now),
        });
        Ok(duration)
    }

    pub fn ended(&self) -> &Receiver<()> {
        static IDLE: std::sync::LazyLock<Receiver<()>> =
            std::sync::LazyLock::new(crossbeam_channel::never);
        self.sink.as_ref().map_or(&IDLE, |sink| &sink.handoff.ended)
    }

    pub fn prepare(&mut self, id: TrackId, path: &Path, gain: f32) {
        let Some(sink) = &self.sink else { return };
        if self.loader.is_none() {
            self.loader = Loader::new();
        }
        if let Some(loader) = &self.loader {
            sink.handoff.prepare(loader, sink.format, id, path, gain);
        }
    }

    pub fn cancel_preload(&mut self) {
        if let Some(loader) = &self.loader {
            loader.cancel();
        }
        if let Some(sink) = &self.sink {
            sink.handoff.cancel();
        }
    }

    pub fn promote(&mut self, id: TrackId, path: &Path) -> Option<Option<u64>> {
        let sink = self.sink.as_mut()?;
        sink.handoff.promote(id, path, &mut sink.control)
    }

    fn stop(&mut self) {
        self.cancel_preload();
        if let Some(sink) = self.sink.take() {
            sink.level.retired.store(true, Relaxed);
        }
    }

    pub fn disconnect(&mut self) {
        self.stop();
        self.device = None;
    }

    pub fn active(&self) -> bool {
        self.sink.is_some()
    }

    pub fn pause(&mut self, paused: bool) {
        if let Some(sink) = &mut self.sink {
            sink.level.paused.store(paused, Relaxed);
            sink.paused_since = paused.then(Instant::now);
        }
    }

    pub fn set_gain(&self, gain: f32, volume: u8) {
        if let Some(sink) = &self.sink {
            sink.control.lock().unwrap().gain = gain;
        }
        self.volume(volume)
    }

    pub fn volume(&self, volume: u8) {
        if let Some(sink) = &self.sink {
            sink.level.volume.store(volume, Relaxed);
        }
    }

    pub fn seek(&self, ms: u64) {
        if let Some(sink) = &self.sink {
            sink.control.lock().unwrap().position = Position::Seek(ms);
        }
    }

    pub fn update(&mut self, state: &mut Snapshot) -> Result<()> {
        if let Some(since) = self.sink.as_ref().and_then(|s| s.paused_since)
            && since.elapsed() >= Duration::from_secs(3)
        {
            self.disconnect();
            return Ok(());
        }
        let previous = state.position_ms;
        if state.playback == Playback::Playing
            && let Some(sink) = &self.sink
        {
            match &sink.control.lock().unwrap().position {
                Position::Failed(err) => anyhow::bail!("跳转失败：{err}"),
                Position::Current(ms) => state.position_ms = *ms,
                Position::Seek(_) => (),
            }
        }
        if let Some(device) = &mut self.device {
            device
                .errors
                .check(previous != state.position_ms, Instant::now())?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_periods_preserve_device_fallbacks() {
        use cpal::SupportedBufferSize::{Range, Unknown};
        let periods = |rate, sizes| {
            short_periods(&cpal::SupportedStreamConfig::new(
                2,
                rate,
                sizes,
                cpal::SampleFormat::F32,
            ))
        };
        let supported = Range { min: 576, max: 768 };
        #[cfg(target_os = "linux")]
        {
            assert_eq!(
                periods(48000, Range { min: 384, max: 768 }),
                &[384, 480, 576, 768]
            );
            assert_eq!(
                periods(48000, Range { min: 385, max: 768 }),
                &[480, 576, 768]
            );
            assert_eq!(
                periods(48000, Range { min: 480, max: 768 }),
                &[480, 576, 768]
            );
            assert_eq!(periods(48000, Range { min: 481, max: 768 }), &[576, 768]);
            assert_eq!(periods(48000, supported), &[576, 768]);
        }
        #[cfg(not(target_os = "linux"))]
        assert_eq!(periods(48000, supported), &[768]);
        assert_eq!(periods(44100, supported), &[768]);
        assert_eq!(periods(48000, Range { min: 577, max: 768 }), &[768]);
        assert!(periods(48000, Range { min: 576, max: 767 }).is_empty());
        let large = Range {
            min: 769,
            max: 2048,
        };
        assert!(periods(48000, large).is_empty());
        assert!(periods(96000, supported).is_empty());
        assert!(periods(48000, Unknown).is_empty());
    }

    #[test]
    fn transient_error_does_not_mask_a_single_disconnect() {
        let (mut errors, report) = DeviceErrors::channel();
        report(CpalError::new(CpalErrorKind::BackendError));
        report(CpalError::new(CpalErrorKind::DeviceNotAvailable));
        assert!(errors.check(true, Instant::now()).is_err());
    }

    #[test]
    fn intermittent_errors_and_progress_reset_the_stall_timer() {
        let (mut errors, report) = DeviceErrors::channel();
        let start = Instant::now();
        let at = |ms| start + Duration::from_millis(ms);
        let error = || report(CpalError::new(CpalErrorKind::BackendError));
        error();
        errors.check(false, at(0)).unwrap();
        errors.check(false, at(100)).unwrap();
        error();
        errors.check(false, at(1000)).unwrap();
        error();
        errors.check(true, at(2000)).unwrap();
        for ms in (2100..3100).step_by(100) {
            error();
            errors.check(false, at(ms)).unwrap();
        }
        error();
        assert!(errors.check(false, at(3100)).is_err());
    }
}
