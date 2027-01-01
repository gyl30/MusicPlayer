use super::*;

pub(super) enum Start {
    PlayAt(TrackId, u64),
    Finished(TrackId),
}

#[derive(Default)]
pub(super) struct Preload {
    pub(super) refresh: bool,
    pub(super) planned: Option<TrackId>,
}

impl Preload {
    pub(super) fn revoke_if(&mut self, audio: &mut Output, affected: impl FnOnce(TrackId) -> bool) {
        if self.planned.is_some_and(affected) {
            audio.cancel_preload();
            self.planned = None;
            self.refresh = true;
        }
    }
}

impl Engine {
    pub(super) fn start(&mut self, start: Start, audio: &mut Output) -> Result<()> {
        let finished = matches!(start, Start::Finished(_));
        let paused = finished && self.state.playback == Playback::Paused;
        let (id, ms) = match start {
            Start::PlayAt(id, ms) => (id, ms),
            Start::Finished(id) => (id, 0),
        };
        let track = if finished && self.state.mode == Mode::SingleLoop {
            self.state.current.clone().context("没有当前歌曲")?
        } else {
            let track = self.db.get(id)?.context("曲目已不存在")?;
            if let Err(err) = self.db.increment_play_count(id) {
                eprintln!("更新播放次数失败 {err}");
            }
            track
        };
        let path = Path::new(&track.path);
        let promoted = if finished {
            audio.promote(id, path)
        } else {
            None
        };
        self.retry = crossbeam_channel::never();
        self.state.playback = Playback::Stopped;
        self.state.position_ms = 0;
        self.state.manual_step = false;
        self.seeking = false;
        self.state.current = Some(track.clone());
        self.state.duration_ms = track.duration_ms;
        self.preload.refresh = true;
        let gain = self.track_gain(&track);
        let started = match promoted {
            Some(duration) => {
                audio.set_gain(gain, self.state.volume);
                Ok(duration)
            }
            None => audio.start(&track, self.state.volume, ms, paused, gain),
        };
        self.load_artwork();
        let duration = match started {
            Ok(duration) => duration,
            Err(err) => return self.failed(audio, err),
        };
        if self.retries == 0 {
            self.set_status(String::new());
        }
        self.state.duration_ms = duration.unwrap_or(track.duration_ms);
        self.state.position_ms = ms;
        self.state.playback = if paused {
            Playback::Paused
        } else {
            Playback::Playing
        };
        self.save()
    }

    pub(super) fn finished(&mut self, audio: &mut Output) -> Result<()> {
        self.retries = 0;
        let result = self.maintain(audio).and_then(|_| {
            if self.state.playback == Playback::Stopped {
                return Ok(());
            }
            self.advance(Advance::Finished, audio)
        });
        if result.is_err() && self.state.playback != Playback::Stopped {
            self.stop(audio);
        }
        result
    }

    pub(super) fn resume(&mut self, audio: &mut Output) -> Result<()> {
        if audio.active() {
            audio.pause(false);
        } else {
            let s = &self.state;
            let track = s.current.as_ref().context("没有当前歌曲")?;
            audio
                .start(
                    track,
                    s.volume,
                    s.position_ms,
                    false,
                    self.track_gain(track),
                )
                .inspect_err(|_| audio.disconnect())?;
            self.preload.refresh = true;
        }
        self.state.playback = Playback::Playing;
        self.save()
    }

    pub(super) fn progress(&mut self, audio: &mut Output) -> Result<()> {
        let previous = self.state.position_ms;
        match audio.update(&mut self.state) {
            Err(err) if self.state.playback == Playback::Paused => {
                audio.disconnect();
                Err(err)
            }
            Err(err) => self.failed(audio, err),
            Ok(()) => {
                if self.state.position_ms > previous {
                    self.retries = 0;
                }
                Ok(())
            }
        }
    }

    fn failed(&mut self, audio: &mut Output, err: anyhow::Error) -> Result<()> {
        let Some(track) = &self.state.current else {
            self.stop(audio);
            return Err(err);
        };
        let err = err.context(format!("无法播放 {}", track.path));
        self.retries += 1;
        if self.retries >= 5 {
            self.stop(audio);
            return Err(err.context("连续 5 首歌曲播放失败，已停止播放"));
        }
        audio.disconnect();
        self.state.playback = Playback::Stopped;
        self.retry = crossbeam_channel::after(Duration::from_millis(200));
        Err(err)
    }

    pub(super) fn stop(&mut self, audio: &mut Output) {
        audio.disconnect();
        self.retry = crossbeam_channel::never();
        self.retries = 0;
        self.state.playing_list = None;
        self.order = Order::default();
        let s = &mut self.state;
        s.playback = Playback::Stopped;
        self.seeking = false;
        s.current = None;
        s.manual_step = false;
        s.position_ms = 0;
        s.duration_ms = 0;
        s.lyrics = Arc::default();
        s.cover = None;
        s.album_label.clear();
        if let Err(err) = self.save() {
            self.set_status(format!("{err:#}"));
        }
    }

    pub(super) fn reset_order(&mut self) -> Result<()> {
        self.preload.refresh = true;
        self.order.reset(self.catalog.queue(
            &self.db,
            self.state.playing_list,
            self.state.grouping,
        )?);
        Ok(())
    }

    fn update_library_order(&mut self, current: TrackId) -> Result<()> {
        if self.state.playing_list.is_none() {
            self.order.update_library(
                self.catalog.queue(&self.db, None, self.state.grouping)?,
                current,
                self.state.mode,
            );
        }
        Ok(())
    }

    pub(super) fn prepare_next(&mut self, audio: &mut Output) {
        self.preload = Preload::default();
        let Some(current) = self.state.current.as_ref().map(|t| t.id) else {
            return;
        };
        if self.state.playback == Playback::Stopped {
            return;
        }
        if self.update_library_order(current).is_ok()
            && let Some(id) = self.order.upcoming(current, self.state.mode)
            && let Ok(Some(track)) = self.db.get(id)
        {
            self.preload.planned = Some(id);
            audio.prepare(id, Path::new(&track.path), self.track_gain(&track));
        } else {
            audio.cancel_preload();
        }
    }

    pub(super) fn play_first(&mut self, audio: &mut Output) -> Result<()> {
        self.state.playing_list = self.catalog.first_list();
        let ids = self
            .catalog
            .queue(&self.db, self.state.playing_list, self.state.grouping)?;
        if let Some(&id) = ids.first() {
            self.order.reset(ids);
            return self.start(Start::PlayAt(id, 0), audio);
        }
        self.set_status("请先添加歌曲。".into());
        Ok(())
    }

    pub(super) fn advance(&mut self, action: Advance, audio: &mut Output) -> Result<()> {
        let Some(current) = self.state.current.as_ref().map(|t| t.id) else {
            return self.play_first(audio);
        };
        self.follow_steps(current, action, std::iter::empty(), audio)
    }

    pub(super) fn follow_steps(
        &mut self,
        current: TrackId,
        action: Advance,
        rest: impl Iterator<Item = Advance>,
        audio: &mut Output,
    ) -> Result<()> {
        self.update_library_order(current)?;
        let mut target = None;
        for step in std::iter::once(action).chain(rest) {
            if let Some(next) =
                self.order
                    .adjacent(target.unwrap_or(current), self.state.mode, step)
            {
                target = Some(next);
            }
        }
        if let Some(next) = target {
            let start = if action == Advance::Finished {
                Start::Finished(next)
            } else {
                Start::PlayAt(next, 0)
            };
            self.start(start, audio)?;
        } else if action == Advance::Finished || self.retries > 0 {
            self.stop(audio);
        }
        Ok(())
    }
}
