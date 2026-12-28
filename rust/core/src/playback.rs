use crate::{Playback, Snapshot};
use anyhow::{Context, Result, ensure};
use crossbeam_channel::{Receiver, bounded};
use rodio::{
    CpalError, CpalErrorKind, Decoder, DeviceSinkBuilder, DeviceTrait, MixerDeviceSink, Source,
    cpal::{self, traits::HostTrait},
};
use std::{
    fs::File,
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

enum Position {
    Current(u64),
    Seek(u64),
    Failed(rodio::source::SeekError),
}

struct TrackOutput {
    player: rodio::Player,
    position: Arc<Mutex<Position>>,
}

#[derive(Default)]
pub struct Output {
    gain: Option<f32>,
    sink: Option<TrackOutput>,
    device: Option<Device>,
}

impl Output {
    pub fn start(&mut self, path: &Path, volume: u8, position: u64) -> Result<Option<u64>> {
        ensure!(path.is_file(), "找不到音频文件");
        let decoder: Box<dyn Source + Send> = match Decoder::try_from(File::open(path)?) {
            Ok(source) => Box::new(source),
            Err(_) => Box::new(crate::av::Audio::open(path).context("无法解码此文件")?),
        };
        let duration = decoder.total_duration().map(|d| d.as_millis() as u64);
        let mut source = decoder.track_position();
        if position > 0 {
            source.try_seek(Duration::from_millis(position))?;
        }
        if self.device.is_none() {
            self.device = Some(Device::open()?);
        }
        let player = rodio::Player::connect_new(self.device.as_ref().unwrap().stream.mixer());
        player.set_volume(self.gain.unwrap_or(1.) * volume as f32 / 100.);
        let position = Arc::new(Mutex::new(Position::Current(position)));
        let clock = position.clone();
        // 设备断开后可能再无音频回调，控制线程不能同步等待 Player::try_seek。
        player.append(
            source.periodic_access(Duration::from_millis(5), move |source| {
                let mut state = clock.lock().unwrap();
                if let Position::Seek(ms) = *state {
                    drop(state);
                    let result = source.try_seek(Duration::from_millis(ms));
                    state = clock.lock().unwrap();
                    if !matches!(*state, Position::Seek(target) if target == ms) {
                        return;
                    }
                    if let Err(err) = result {
                        *state = Position::Failed(err);
                        return;
                    }
                }
                if !matches!(*state, Position::Failed(_)) {
                    *state = Position::Current(source.get_pos().as_millis() as u64);
                }
            }),
        );
        self.sink = Some(TrackOutput { player, position });
        Ok(duration)
    }

    pub fn stop(&mut self) {
        self.sink = None;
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
        self.volume(volume)
    }

    pub fn volume(&self, volume: u8) {
        if let Some(sink) = &self.sink {
            sink.player
                .set_volume(self.gain.unwrap_or(1.) * volume as f32 / 100.);
        }
    }

    pub fn seek(&self, ms: u64) {
        if let Some(sink) = &self.sink {
            *sink.position.lock().unwrap() = Position::Seek(ms);
        }
    }

    pub fn update(&mut self, state: &mut Snapshot) -> Result<bool> {
        let previous = state.position_ms;
        if state.playback == Playback::Playing
            && let Some(sink) = &self.sink
        {
            match &*sink.position.lock().unwrap() {
                Position::Failed(err) => anyhow::bail!("跳转失败：{err}"),
                Position::Current(ms) => state.position_ms = *ms,
                Position::Seek(_) => (),
            }
            if sink.player.empty() {
                return Ok(true);
            }
        }
        if let Some(device) = &mut self.device {
            device
                .errors
                .check(previous != state.position_ms, Instant::now())?;
        }
        Ok(false)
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
