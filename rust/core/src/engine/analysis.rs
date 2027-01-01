use super::*;
use crate::analysis::{Event, gain};
use smol_str::format_smolstr;
use std::sync::Arc;

impl Engine {
    pub(super) fn invalidate_analysis(&mut self) -> Result<()> {
        let restart_review = self.want_review && self.state.analysis_progress.is_some();
        if self.state.review {
            self.review(false)?;
        }
        self.analysis.stop();
        self.analysis.groups.clear();
        self.state.duplicate_groups = 0;
        self.state.analysis_progress = None;
        if (restart_review || self.state.normalization != Normalization::Off)
            && self.db.has_tracks()?
        {
            self.analyze(restart_review)?;
        }
        Ok(())
    }

    pub(super) fn analyze(&mut self, review: bool) -> Result<()> {
        let mut tracks = self.db.tracks(None, Grouping::None)?;
        ensure!(!tracks.is_empty(), "音乐库里还没有歌曲");
        if let Some(t) = &self.state.current {
            tracks.sort_by_key(|a| a.id != t.id);
        }
        if self.state.review {
            self.review(false)?;
        }
        self.analysis.run(tracks, self.db.measurements()?, review)?;
        self.state.analysis_progress = Some((0, self.analysis.tracks.len()));
        self.state.duplicate_groups = 0;
        self.want_review = review;
        self.analysis_failed = 0;
        Ok(())
    }

    pub(super) fn track_gain(&self, track: &Track) -> f32 {
        gain(
            self.state.normalization,
            track,
            &self.analysis.tracks,
            &self.analysis.cache,
        )
    }

    pub(super) fn update_gain(&mut self, audio: &mut Output) {
        let scale = self
            .state
            .current
            .as_ref()
            .map_or(1., |t| self.track_gain(t));
        audio.set_gain(scale, self.state.volume);
        self.preload.refresh = true;
    }

    pub(super) fn analysis_event(&mut self, event: Event, audio: &mut Output) -> Result<()> {
        match event {
            Event::Item(id, item) => {
                if let Some(m) = item {
                    self.db.store_measurement(id, &m)?;
                    self.analysis.cache.insert(id, m);
                } else {
                    self.analysis.cache.remove(&id);
                    self.analysis_failed += 1;
                }
                if self.preload.planned == Some(id) {
                    self.preload.refresh = true;
                }
                if let Some(t) = &self.state.current
                    && (id == t.id || self.state.normalization == Normalization::Album)
                {
                    self.update_gain(audio);
                }
                if let Some((done, _)) = self.state.analysis_progress.as_mut() {
                    *done += 1
                }
            }
            Event::Cached(ids) => {
                self.analysis.cache.retain(|id, _| ids.contains(id));
                if let Some((done, _)) = self.state.analysis_progress.as_mut() {
                    *done = ids.len()
                }
                self.update_gain(audio);
            }
            Event::Missing => {
                self.analysis.stop();
                self.state.analysis_progress = None;
                self.set_status("未找到 ffmpeg，请安装支持 Chromaprint 的 FFmpeg".into());
            }
            Event::Done(groups) => {
                self.analysis.stop();
                self.state.analysis_progress = None;
                self.state.duplicate_groups = groups.len();
                self.analysis.groups = groups;
                self.update_gain(audio);
                let mut status = format!("已分析 {} 首", self.analysis.cache.len());
                if self.want_review {
                    status += &format!("，疑似重复 {} 组", self.state.duplicate_groups);
                    if self.state.playlist.is_none() && self.state.duplicate_groups > 0 {
                        self.review(true)?;
                    }
                }
                if self.analysis_failed > 0 {
                    status += &format!(
                        "，失败 {} 首，请检查文件及 FFmpeg 的 Chromaprint 支持",
                        self.analysis_failed
                    );
                }
                self.set_status(status);
            }
        }
        Ok(())
    }

    pub(super) fn review(&mut self, on: bool) -> Result<()> {
        let s = &mut self.state;
        if on {
            ensure!(s.playlist.is_none(), "请打开音乐库");
            let mut tracks = Vec::new();
            let all = self
                .catalog
                .library(&self.db, Grouping::None)?
                .iter()
                .map(|t| (t.id, t.as_ref()))
                .collect::<std::collections::HashMap<_, _>>();
            for (i, ids) in self.analysis.groups.iter().enumerate() {
                let members = ids
                    .iter()
                    .filter_map(|id| Some((*all.get(id)?, &self.analysis.cache.get(id)?.info)))
                    .collect::<Vec<_>>();
                if members.len() < 2 {
                    continue;
                }
                let exact = members.iter().all(|(_, m)| m.hash == members[0].1.hash);
                let group = if exact {
                    format_smolstr!("第 {} 组 · 音频包相同", i + 1)
                } else {
                    let (min, max) = members
                        .iter()
                        .fold((f64::INFINITY, f64::NEG_INFINITY), |(lo, hi), (_, m)| {
                            (lo.min(m.loudness), hi.max(m.loudness))
                        });
                    format_smolstr!(
                        "第 {} 组 · 指纹相似 · 相差 {:.1} LU · 请试听",
                        i + 1,
                        max - min
                    )
                };
                let total = std::num::NonZeroUsize::new(members.len());
                for (j, (t, m)) in members.into_iter().enumerate() {
                    let mut track = t.clone();
                    track.album = group.clone();
                    let number = j + 1;
                    track.title = format_smolstr!("{number} · {}", t.file_name());
                    track.review = Some(Box::new(ReviewVersion {
                        number,
                        quality: m.quality(),
                    }));
                    track.artist = m.label().into();
                    track.group_total = total;
                    tracks.push(Arc::new(track));
                }
            }
            if !tracks.is_empty() {
                if !s.review {
                    self.original_grouping = s.grouping;
                }
                self.catalog.review = Some(tracks.into());
                s.review = true;
                s.grouping = Grouping::Album;
            } else {
                self.state.duplicate_groups = 0;
                return self.review(false);
            }
        } else if s.review {
            self.catalog.review = None;
            s.review = false;
            s.grouping = self.original_grouping;
        }
        self.catalog.display(&self.db, s)
    }

    pub(super) fn merge(
        &mut self,
        keep: TrackId,
        remove: TrackId,
        audio: &mut Output,
    ) -> Result<()> {
        ensure!(
            self.state.review
                && self
                    .analysis
                    .groups
                    .iter()
                    .any(|g| g.contains(&keep) && g.contains(&remove)),
            "候选组已变化，请重新分析"
        );
        self.preload.revoke_if(audio, |id| id == remove);
        self.db
            .merge_recordings(keep, remove, &self.analysis.cache)?;
        if self.state.current.as_ref().is_some_and(|t| t.id == remove) {
            self.stop(audio);
        }
        self.analysis.cache.remove(&remove);
        for g in &mut self.analysis.groups {
            g.retain(|id| *id != remove);
        }
        self.analysis.groups.retain(|g| g.len() > 1);
        self.state.duplicate_groups = self.analysis.groups.len();
        self.review(self.state.duplicate_groups > 0)?;
        self.reload(audio)?;
        self.update_gain(audio);
        self.set_status("已合并歌单引用，原文件已保留".into());
        self.save()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::tempdir;

    fn finish(engine: &mut Engine, audio: &mut Output) -> Result<()> {
        while engine.state.analysis_progress.is_some() {
            let event = engine
                .analysis
                .events
                .recv_timeout(Duration::from_secs(15))?;
            engine.analysis_event(event, audio)?;
        }
        Ok(())
    }

    #[test]
    fn review_search_matches_displayed_fields_and_keeps_the_whole_group() -> Result<()> {
        use crate::analysis::{Info, Measurement, Stamp};
        let root = tempdir()?;
        let mut db = Library::open(root.path())?;
        let tracks = ["甲.wav", "乙.wav", "丙.wav", "丁.wav"].map(|name| Track {
            path: format!("目录/{name}"),
            ..Default::default()
        });
        db.import(None, &tracks)?;
        let mut engine = Engine::new(db, "test".into())?;
        let mut audio = Output::default();
        engine.apply(Command::Open(None), &mut audio)?;
        let ids = engine.state.tracks.iter().map(|t| t.id).collect::<Vec<_>>();
        engine.analysis.groups = vec![ids[..2].to_vec(), ids[2..].to_vec()];
        for (index, id) in ids.iter().enumerate() {
            let info = Info {
                loudness: -18.3,
                range: 3.5,
                peak: if index == 0 { 0.2 } else { -2. },
                high: -45.6,
                bitrate: if index == 0 { 320 } else { 0 },
                errors: index == 0,
                hash: "相同".into(),
            };
            engine.analysis.cache.insert(
                *id,
                Arc::new(Measurement {
                    stamp: Stamp {
                        bytes: 1,
                        modified: 0,
                    },
                    info,
                    raw: Vec::new(),
                }),
            );
        }
        engine.apply(Command::Review(true), &mut audio)?;
        let first = &engine.state.tracks[0];
        assert!(first.artist.ends_with(" · 解码提示 · 峰值超限"));
        let review = first.review.as_ref().unwrap();
        assert_eq!(review.number, 1);
        assert_eq!(
            review.quality,
            [
                "响度 -18.3 LUFS · 范围 3.5 LU",
                "峰值 0.2 dBFS · 高频 -45.6 dBFS",
                "320 kbps",
                "峰值超限",
                "解码有提示，请检查首尾",
            ]
        );
        assert_eq!(
            engine.state.tracks[1]
                .review
                .as_ref()
                .unwrap()
                .quality
                .len(),
            2
        );
        let filename = first.file_name().to_owned();
        for query in ["峰值超限", "第 1 组", "320K", "解码提示", &filename] {
            engine.apply(Command::Search(query.into()), &mut audio)?;
            assert_eq!(
                engine.state.tracks.iter().map(|t| t.id).collect::<Vec<_>>(),
                ids[..2],
                "{query}"
            );
        }
        engine.apply(Command::Search("目录".into()), &mut audio)?;
        assert!(engine.state.tracks.is_empty());
        Ok(())
    }

    #[test]
    #[ignore = "需要支持 Chromaprint 的 FFmpeg"]
    fn analyze_cache_and_merge_only_the_confirmed_files() -> Result<()> {
        let root = tempdir()?;
        let first = root.path().join("first.wav");
        let second = root.path().join("second.wav");
        assert!(
            std::process::Command::new("ffmpeg")
                .args([
                    "-v",
                    "error",
                    "-f",
                    "lavfi",
                    "-i",
                    "sine=frequency=440:duration=8"
                ])
                .arg(&first)
                .status()?
                .success()
        );
        std::fs::copy(&first, &second)?;
        let mut db = Library::open(root.path())?;
        let a = db.playlists()?[0].id;
        let b = db.create("乙")?;
        let samples = [&first, &second].map(|p| Track {
            path: p.to_str().unwrap().to_owned(),
            album: "专辑".into(),
            duration_ms: 8000,
            ..Default::default()
        });
        db.import(Some(a), &samples)?;
        db.import(Some(b), &samples[..1])?;
        let list = db.tracks(Some(a), Grouping::None)?;
        let (remove, keep) = (list[0].id, list[1].id);
        let mut engine = Engine::new(db, "test".into())?;
        let mut audio = Output::default();
        engine.apply(Command::Open(None), &mut audio)?;
        engine.apply(Command::Group(Grouping::Artist), &mut audio)?;
        engine.apply(Command::Analyze, &mut audio)?;
        finish(&mut engine, &mut audio)?;
        assert!(engine.state.review);
        assert_eq!(engine.state.tracks.len(), 2);
        assert_eq!(engine.db.measurements()?.len(), 2);
        assert!(engine.state.tracks[0].album.contains("音频包相同"));
        engine.apply(Command::Normalize(Normalization::Album), &mut audio)?;
        let cache = &engine.analysis.cache;
        assert!(gain(Normalization::Album, &list[0], &list, cache) > 1.);
        assert_eq!(gain(Normalization::Off, &list[0], &list, cache), 1.);
        let cmd = Command::Merge { keep, remove };
        std::fs::write(&first, b"changed")?;
        assert!(engine.apply(cmd.clone(), &mut audio).is_err());
        assert_eq!(engine.db.tracks(Some(a), Grouping::None)?.len(), 2);
        std::fs::copy(&second, &first)?;
        engine.apply(Command::Analyze, &mut audio)?;
        finish(&mut engine, &mut audio)?;
        engine.apply(cmd.clone(), &mut audio)?;
        assert!(engine.apply(cmd, &mut audio).is_err());
        assert!(!engine.state.review);
        assert_eq!(engine.state.grouping, Grouping::Artist);
        for id in [a, b] {
            let songs = engine.db.tracks(Some(id), Grouping::None)?;
            assert_eq!(songs.len(), 1);
            assert_eq!(songs[0].id, keep);
        }
        assert_eq!(engine.db.measurements()?.len(), 1);
        assert_eq!(std::fs::read(first)?, std::fs::read(second)?);
        let saved: Session = serde_json::from_str(&engine.db.load("test")?.unwrap())?;
        assert_eq!(saved.normalization, Normalization::Album);
        Ok(())
    }
}
