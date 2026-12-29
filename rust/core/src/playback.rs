mod handoff;
mod source;
use crate::{Playback, Snapshot, TrackId};
use anyhow::{Context, Result};
use crossbeam_channel::{Receiver, bounded};
use handoff::{Handoff, Loader};
use rodio::{
    CpalError, CpalErrorKind, DeviceSinkBuilder, DeviceTrait, MixerDeviceSink, Source,
    cpal::{self, traits::HostTrait},
};
use source::{Control, Format, Position, decode};
use std::{
    path::Path,
    sync::{Arc, Mutex},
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

impl Device {
    fn open() -> Result<Self> {
        let connect = |builder: DeviceSinkBuilder| {
            let (errors, report) = DeviceErrors::channel();
            let mut stream = builder
                .with_buffer_size(cpal::BufferSize::Fixed(1024))
                .with_error_callback(report)
                .open_sink_or_fallback()?;
            stream.log_on_drop(false);
            Ok(Self { stream, errors })
        };
        DeviceSinkBuilder::from_default_device()
            .and_then(connect)
            .or_else(|original| {
                cpal::default_host()
                    .output_devices()
                    .ok()
                    .and_then(|mut devices| {
                        devices.find_map(|device| {
                            if device.description().ok()?.driver()? == "null" {
                                return None;
                            }
                            DeviceSinkBuilder::from_device(device)
                                .and_then(connect)
                                .ok()
                        })
                    })
                    .ok_or(original)
            })
            .context("无法打开音频设备")
    }
}

struct TrackOutput {
    player: rodio::Player,
    control: Arc<Mutex<Control>>,
    handoff: Arc<Handoff>,
    format: Format,
}

#[derive(Default)]
pub struct Output {
    gain: Option<f32>,
    sink: Option<TrackOutput>,
    device: Option<Device>,
    loader: Option<Loader>,
}

impl Output {
    pub fn start(
        &mut self,
        path: &Path,
        volume: u8,
        position: u64,
        paused: bool,
    ) -> Result<Option<u64>> {
        let decoder = decode(path)?;
        let duration = decoder.total_duration().map(|d| d.as_millis() as u64);
        if self.device.is_none() {
            self.device = Some(Device::open()?);
        }
        let stream = &self.device.as_ref().unwrap().stream;
        let format = Format {
            channels: stream.config().channel_count(),
            rate: stream.config().sample_rate(),
        };
        let control = Control::new(position, self.gain.unwrap_or(1.));
        let source = format.render(decoder, control.clone(), position)?;
        let player = rodio::Player::connect_new(stream.mixer());
        player.set_volume(volume as f32 / 100.);
        if paused {
            player.pause();
        }
        let handoff = Arc::new(Handoff::default());
        player.append(handoff.chain(source));
        self.sink = Some(TrackOutput {
            player,
            control,
            handoff,
            format,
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

    pub fn stop(&mut self) {
        self.cancel_preload();
        self.sink = None;
    }

    pub fn disconnect(&mut self) {
        self.stop();
        self.device = None;
    }

    pub fn pause(&self, paused: bool) {
        if let Some(sink) = &self.sink {
            if paused {
                sink.player.pause();
            } else {
                sink.player.play();
            }
        }
    }

    pub fn set_gain(&mut self, gain: f32, volume: u8) {
        self.gain = Some(gain);
        if let Some(sink) = &self.sink {
            sink.control.lock().unwrap().gain = gain;
        }
        self.volume(volume)
    }

    pub fn volume(&self, volume: u8) {
        if let Some(sink) = &self.sink {
            sink.player.set_volume(volume as f32 / 100.);
        }
    }

    pub fn seek(&self, ms: u64) {
        if let Some(sink) = &self.sink {
            sink.control.lock().unwrap().position = Position::Seek(ms);
        }
    }

    pub fn update(&mut self, state: &mut Snapshot) -> Result<()> {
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
