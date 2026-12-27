use crate::{Playback, Snapshot};
use anyhow::{Context, Result, ensure};
use rodio::{Decoder, DeviceSinkBuilder, MixerDeviceSink, Source};
use std::{fs::File, path::Path, time::Duration};

#[derive(Default)]
pub struct Output {
    sink: Option<rodio::Player>,
    device: Option<MixerDeviceSink>,
}

impl Output {
    pub fn start(&mut self, path: &Path, volume: u8, position: u64) -> Result<Option<u64>> {
        ensure!(path.is_file(), "找不到音频文件");
        let decoder: Box<dyn Source + Send> = match Decoder::try_from(File::open(path)?) {
            Ok(source) => Box::new(source),
            Err(_) => Box::new(crate::av::Audio::open(path).context("无法解码此文件")?),
        };
        let duration = decoder.total_duration().map(|d| d.as_millis() as u64);
        if self.device.is_none() {
            let mut device = DeviceSinkBuilder::open_default_sink().context("无法打开音频设备")?;
            device.log_on_drop(false);
            self.device = Some(device);
        }
        let player = rodio::Player::connect_new(self.device.as_ref().unwrap().mixer());
        player.set_volume(volume as f32 / 100.);
        player.pause();
        player.append(decoder);
        if position > 0 {
            player.try_seek(Duration::from_millis(position))?;
        }
        player.play();
        self.sink = Some(player);
        Ok(duration)
    }

    pub fn stop(&mut self) {
        self.sink = None;
    }

    pub fn pause(&self, paused: bool) {
        if let Some(player) = &self.sink {
            if paused {
                player.pause();
            } else {
                player.play();
            }
        }
    }

    pub fn volume(&self, volume: u8) {
        if let Some(player) = &self.sink {
            player.set_volume(volume as f32 / 100.);
        }
    }

    pub fn seek(&self, ms: u64) -> Result<()> {
        if let Some(player) = &self.sink {
            player.try_seek(Duration::from_millis(ms))?;
        }
        Ok(())
    }

    pub fn update(&self, state: &mut Snapshot) -> bool {
        if state.playback == Playback::Playing
            && let Some(player) = &self.sink
        {
            if player.empty() {
                return true;
            }
            state.position_ms = player.get_pos().as_millis() as u64;
        }
        false
    }
}
