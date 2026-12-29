#[cfg(test)]
mod formats;

use super::source::{Control, Format, Sound, decode};
use crate::{TrackId, analysis::Stamp};
use crossbeam_channel::{Receiver, Sender, bounded};
use std::{
    iter,
    path::{Path, PathBuf},
    sync::{Arc, Mutex},
    thread,
};

struct Request {
    path: PathBuf,
    format: Format,
    control: Arc<Mutex<Control>>,
    result: Sender<Sound>,
}

pub(super) struct Loader {
    requests: Sender<Request>,
    pending: Receiver<Request>,
}

impl Loader {
    pub fn new() -> Option<Self> {
        let (requests, pending) = bounded::<Request>(1);
        let jobs = pending.clone();
        thread::Builder::new()
            .name("music-preload".into())
            .spawn(move || {
                for request in jobs {
                    if let Ok(input) = decode(&request.path)
                        && let Ok(source) = request.format.render(input, request.control, 0)
                    {
                        let _ = request.result.try_send(source);
                    }
                }
            })
            .ok()?;
        Some(Self { requests, pending })
    }

    pub fn cancel(&self) {
        let _ = self.pending.try_recv();
    }
}

enum Stage {
    Loading(Receiver<Sound>),
    Started(Option<u64>),
}

struct Next {
    id: TrackId,
    stamp: Stamp,
    path: PathBuf,
    control: Arc<Mutex<Control>>,
    stage: Stage,
}

impl Next {
    fn take(&mut self) -> Option<Sound> {
        let Stage::Loading(ready) = &self.stage else {
            return None;
        };
        let source = ready.try_recv().ok()?;
        self.stage = Stage::Started(source.total_duration().map(|d| d.as_millis() as u64));
        Some(source)
    }
}

pub(super) struct Handoff {
    slot: Mutex<Option<Next>>,
    notify: Sender<()>,
    pub ended: Receiver<()>,
}

impl Default for Handoff {
    fn default() -> Self {
        let (notify, ended) = bounded(2);
        Self {
            slot: Mutex::default(),
            notify,
            ended,
        }
    }
}

impl Handoff {
    pub fn chain(self: &Arc<Self>, first: Sound) -> impl rodio::Source + Send + use<> {
        let link = self.clone();
        let rest = iter::from_fn(move || {
            let next = link
                .slot
                .try_lock()
                .ok()
                .and_then(|mut slot| slot.as_mut()?.take());
            let _ = link.notify.try_send(());
            next
        });
        rodio::source::from_iter(iter::once(first).chain(rest.fuse()))
    }

    pub fn prepare(&self, loader: &Loader, format: Format, id: TrackId, path: &Path, gain: f32) {
        let Some(stamp) = Stamp::get(path) else {
            loader.cancel();
            self.cancel();
            return;
        };
        let mut slot = self.slot.lock().unwrap();
        if let Some(next) = slot.as_ref()
            && next.id == id
            && next.path == path
            && next.stamp == stamp
        {
            next.control.lock().unwrap().gain = gain;
            return;
        }
        let (result, ready) = bounded(1);
        let control = Control::new(0, gain);
        let request = Request {
            path: path.into(),
            format,
            control: control.clone(),
            result,
        };
        loader.cancel();
        *slot = loader.requests.try_send(request).ok().map(|()| Next {
            id,
            stamp,
            path: path.into(),
            control,
            stage: Stage::Loading(ready),
        });
    }

    pub fn cancel(&self) {
        self.slot.lock().unwrap().take();
    }

    pub fn promote(
        &self,
        id: TrackId,
        path: &Path,
        control: &mut Arc<Mutex<Control>>,
    ) -> Option<Option<u64>> {
        let stamp = Stamp::get(path)?;
        let mut slot = self.slot.lock().unwrap();
        let next = slot.as_ref()?;
        if next.id != id || next.path != path || next.stamp != stamp {
            return None;
        }
        let Stage::Started(duration) = next.stage else {
            return None;
        };
        *control = next.control.clone();
        slot.take();
        Some(duration)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::playback::source::Position;
    use rodio::{ChannelCount, SampleRate, buffer::SamplesBuffer};

    fn format() -> Format {
        Format {
            channels: ChannelCount::new(2).unwrap(),
            rate: SampleRate::new(16000).unwrap(),
        }
    }

    fn input(channels: u16, rate: u32, samples: Vec<f32>) -> Sound {
        Box::new(SamplesBuffer::new(
            ChannelCount::new(channels).unwrap(),
            SampleRate::new(rate).unwrap(),
            samples,
        ))
    }

    fn loader() -> Loader {
        let (requests, pending) = bounded(1);
        Loader { requests, pending }
    }

    #[test]
    fn handoff_keeps_every_frame_and_switches_gain_and_clock() {
        let loader = loader();
        let handoff = Arc::new(Handoff::default());
        let mut current = Control::new(0, 0.5);
        let first = format()
            .render(input(1, 8000, vec![0.5; 800]), current.clone(), 0)
            .unwrap();
        let mut stream = handoff.chain(first).peekable();
        let file = tempfile::NamedTempFile::new().unwrap();
        let path = file.path();
        handoff.prepare(&loader, format(), 2, path, 1.);
        let request = loader.pending.try_recv().unwrap();
        let original: Vec<_> = (0..6400).map(|n| -0.5 + (n % 4) as f32 / 16.).collect();
        let next = format()
            .render(input(2, 16000, original.clone()), request.control, 0)
            .unwrap();
        request.result.send(next).unwrap();
        handoff.prepare(&loader, format(), 2, path, 0.5);
        assert_eq!(handoff.promote(2, path, &mut current), None);
        let mut head = 0;
        while stream.next_if_eq(&0.25).is_some() {
            head += 1;
        }
        assert!((3196..=3200).contains(&head), "{head}");
        handoff.ended.try_recv().unwrap();
        assert_eq!(handoff.promote(1, path, &mut current), None);
        assert_eq!(handoff.promote(2, path, &mut current), Some(Some(200)));
        assert!(matches!(
            current.lock().unwrap().position,
            Position::Current(0)
        ));
        assert!(stream.eq(original.iter().map(|s| s * 0.5)));
        handoff.ended.try_recv().unwrap();
        assert!(handoff.ended.is_empty());
    }

    #[test]
    fn stale_and_unfinished_preloads_never_play() {
        let loader = loader();
        let handoff = Arc::new(Handoff::default());
        let mut control = Control::new(0, 1.);
        let first = format()
            .render(input(2, 16000, vec![0.25; 20]), control.clone(), 0)
            .unwrap();
        let stream = handoff.chain(first);
        let file = tempfile::NamedTempFile::new().unwrap();
        let path = file.path();
        for bytes in [1, 2] {
            file.as_file().set_len(bytes).unwrap();
            handoff.prepare(&loader, format(), 2, path, 1.);
            let req = loader.pending.try_recv().unwrap();
            req.result.send(input(2, 16000, vec![0.75; 40])).unwrap();
        }
        handoff.cancel();
        handoff.prepare(&loader, format(), 2, path, 1.);
        assert!(stream.eq([0.25; 20]));
        handoff.ended.try_recv().unwrap();
        assert_eq!(handoff.promote(2, path, &mut control), None);
        assert!(handoff.ended.is_empty());
    }

    #[test]
    fn replacing_file_at_same_path_prevents_promotion() {
        let loader = loader();
        let handoff = Arc::new(Handoff::default());
        let mut control = Control::new(0, 1.);
        let file = tempfile::NamedTempFile::new().unwrap();
        handoff.prepare(&loader, format(), 2, file.path(), 1.);
        let req = loader.pending.try_recv().unwrap();
        req.result.send(input(2, 16000, vec![0.75; 40])).unwrap();
        let mut stream = handoff.chain(input(2, 16000, vec![0.25; 20]));
        assert_eq!(stream.nth(20), Some(0.75));
        file.as_file().set_len(2).unwrap();
        assert_eq!(handoff.promote(2, file.path(), &mut control), None);
    }

    #[test]
    fn restored_track_resamples_from_the_requested_frame() {
        let control = Control::new(100, 1.);
        let samples = [vec![0.25; 800], vec![-0.5; 800]].concat();
        let sound = format()
            .render(input(1, 8000, samples), control.clone(), 100)
            .unwrap();
        assert!(sound.take(32).eq([-0.5; 32]));
        assert!(matches!(
            control.lock().unwrap().position,
            Position::Current(100)
        ));
    }

    #[test]
    fn changed_gain_applies_to_first_resampled_frame() {
        let control = Control::new(0, 1.);
        let mut sound = format()
            .render(input(1, 8000, vec![0.5; 800]), control.clone(), 0)
            .unwrap();
        control.lock().unwrap().gain = 0.5;
        assert_eq!(sound.next(), Some(0.25));
    }

    #[test]
    fn seeking_discards_the_prefetched_prefix() {
        let control = Control::new(0, 1.);
        let samples = [vec![0.25; 3200], vec![-0.5; 3200]].concat();
        let mut sound = format()
            .render(input(2, 16000, samples), control.clone(), 0)
            .unwrap();
        assert_eq!(sound.next(), Some(0.25));
        control.lock().unwrap().position = Position::Seek(100);
        let remaining = sound.skip(159).collect::<Vec<_>>();
        assert_eq!(remaining, vec![-0.5; 3200]);
    }
}
