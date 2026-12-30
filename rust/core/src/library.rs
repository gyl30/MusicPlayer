mod analysis;
mod cleanup;
mod folders;
mod removal;
pub(crate) use cleanup::CleanupPlan;

use crate::{Grouping, Playlist, PlaylistId, Track, TrackId, TrackList, Transfer};
use anyhow::{Context, Result, ensure};
use icu_collator::{
    Collator,
    options::{CollatorOptions, Strength},
};
use icu_locale_core::locale;
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use smol_str::SmolStr;
use std::{
    collections::{HashMap, HashSet},
    path::Path,
    sync::Arc,
    time::Duration,
};

pub(crate) struct Library(Connection);

pub(crate) type SharedTracks = HashMap<TrackId, Option<Arc<Track>>>;

const APPEND_TRACK: &str = "INSERT INTO entries SELECT ?1,?2,COALESCE(MAX(position),-1)+1
    FROM entries WHERE list=?1 ON CONFLICT(list,track) DO NOTHING";

fn track_reader() -> impl FnMut(&rusqlite::Row<'_>) -> rusqlite::Result<Track> {
    const MAX_SHARED_TAGS: usize = 8192;
    let mut tags = HashSet::<SmolStr>::new();
    move |row| {
        let tag = |index: usize| -> rusqlite::Result<_> {
            Ok(crate::tag_text::without_nuls(row.get_ref(index)?.as_str()?))
        };
        let mut shared = |index: usize| -> rusqlite::Result<SmolStr> {
            let text = tag(index)?;
            if text.len() <= SmolStr::INLINE_CAP {
                return Ok(text.into());
            }
            if let Some(value) = tags.get(text.as_ref()) {
                return Ok(value.clone());
            }
            if tags.len() >= MAX_SHARED_TAGS {
                tags.clear();
            }
            let value = SmolStr::from(text);
            tags.insert(value.clone());
            Ok(value)
        };
        Ok(Track {
            id: row.get(0)?,
            path: row.get(1)?,
            playlist_names: None,
            group_total: None,
            review: None,
            unavailable: false,
            title: tag(2)?.into(),
            artist: shared(3)?,
            album: shared(4)?,
            duration_ms: row.get::<_, i64>(5)?.max(0) as u64,
        })
    }
}

impl Grouping {
    fn unknown_name(self) -> &'static str {
        match self {
            Self::Artist => "未知歌手",
            Self::Album => "未知专辑",
            Self::None => "",
        }
    }

    /// 排序和分组共用显示名，保留原始标签供搜索使用。
    pub fn group_name(self, track: &Track) -> &str {
        let tag = match self {
            Self::Artist => track.artist.trim(),
            Self::Album => track.album.trim(),
            Self::None => return "",
        };
        if tag.is_empty() {
            self.unknown_name()
        } else {
            tag
        }
    }
}

/// 与 Qt 的中文 QCollator 一致，忽略大小写，按数值比较歌名中的数字。
pub(crate) fn natural_order() -> icu_collator::CollatorBorrowed<'static> {
    let mut options = CollatorOptions::default();
    options.strength = Some(Strength::Secondary);
    Collator::try_new(locale!("zh-u-kn").into(), options).expect("缺少内置中文排序数据")
}

fn sort_tracks(tracks: &mut [Track], grouping: Grouping) {
    let collator = natural_order();
    let unknown = grouping.unknown_name();
    tracks.sort_by(|a, b| {
        let left = grouping.group_name(a);
        let right = grouping.group_name(b);
        if left != right {
            return (left == unknown)
                .cmp(&(right == unknown))
                .then_with(|| collator.compare(left, right))
                .then_with(|| left.cmp(right));
        }
        collator
            .compare(&a.title, &b.title)
            .then_with(|| collator.compare(&a.artist, &b.artist))
            .then_with(|| collator.compare(a.file_name(), b.file_name()))
    });
}

impl Library {
    pub fn open(dir: &Path) -> Result<Self> {
        std::fs::create_dir_all(dir)?;
        let mut db = Connection::open(dir.join("library.sqlite3"))?;
        db.busy_timeout(Duration::from_secs(3))?;
        db.execute_batch("
            PRAGMA foreign_keys=OFF;
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS tracks(
                id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE NOT NULL,
                title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL, duration INTEGER NOT NULL,
                play_count INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS pending_tracks ON tracks(path) WHERE duration < 0;
            CREATE TABLE IF NOT EXISTS lists(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS entries(
                list INTEGER NOT NULL REFERENCES lists(id) ON DELETE CASCADE,
                track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
                position INTEGER NOT NULL, PRIMARY KEY(list, track)
            );
            CREATE INDEX IF NOT EXISTS ordered_entries ON entries(list, position);
            CREATE INDEX IF NOT EXISTS by_track ON entries(track);
            CREATE TABLE IF NOT EXISTS measurements(
                track INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
                bytes INTEGER NOT NULL, modified INTEGER NOT NULL, info TEXT NOT NULL, fp BLOB NOT NULL
            );
            CREATE TABLE IF NOT EXISTS folder_state(id INTEGER PRIMARY KEY,snapshot TEXT NOT NULL);
            INSERT OR IGNORE INTO folder_state VALUES(1,'{}');
            CREATE TABLE IF NOT EXISTS sessions(ui TEXT PRIMARY KEY, state TEXT NOT NULL);
            INSERT INTO lists(name) SELECT '默认列表' WHERE NOT EXISTS (SELECT 1 FROM lists);
        ")?;
        let tx = db.transaction_with_behavior(TransactionBehavior::Immediate)?;
        let unique_names: bool = tx.query_row(
            "SELECT EXISTS(SELECT 1 FROM pragma_index_list('lists') WHERE origin='u')",
            [],
            |row| row.get(0),
        )?;
        if unique_names {
            // 保留删除过的最高编号，旧会话中的歌单 ID 不能指向新歌单。
            tx.execute_batch("
                CREATE TABLE new_lists(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL);
                INSERT INTO new_lists SELECT id, name FROM lists;
                UPDATE sqlite_sequence SET seq=MAX(seq, (SELECT seq FROM sqlite_sequence WHERE name='lists'))
                    WHERE name='new_lists';
                DROP TABLE lists;
                ALTER TABLE new_lists RENAME TO lists;
            ")?;
            ensure!(
                !tx.prepare("PRAGMA foreign_key_check")?.exists([])?,
                "歌单升级后存在无效关联"
            );
        }
        let has_count: bool = tx.query_row(
            "SELECT EXISTS(SELECT 1 FROM pragma_table_info('tracks') WHERE name='play_count')",
            [],
            |r| r.get(0),
        )?;
        if !has_count {
            tx.execute(
                "ALTER TABLE tracks ADD COLUMN play_count INTEGER NOT NULL DEFAULT 0",
                [],
            )?;
        }
        tx.commit()?;
        db.pragma_update(None, "foreign_keys", true)?;
        Ok(Self(db))
    }

    pub fn version(&self) -> Result<i64> {
        Ok(self.0.query_row("PRAGMA data_version", [], |r| r.get(0))?)
    }

    pub fn load(&self, ui: &str) -> Result<Option<String>> {
        Ok(self
            .0
            .query_row("SELECT state FROM sessions WHERE ui=?", [ui], |row| {
                row.get(0)
            })
            .optional()?)
    }

    pub fn save(&self, ui: &str, state: &str) -> Result<()> {
        self.0.execute(
            "INSERT INTO sessions VALUES(?,?)
             ON CONFLICT(ui) DO UPDATE SET state=excluded.state WHERE state!=excluded.state",
            [ui, state],
        )?;
        Ok(())
    }

    pub fn playlists(&self) -> Result<Vec<Playlist>> {
        let mut stmt = self.0.prepare("SELECT id,name FROM lists ORDER BY id")?;
        Ok(stmt
            .query_map([], |row| {
                Ok(Playlist {
                    id: row.get(0)?,
                    name: row.get(1)?,
                })
            })?
            .collect::<rusqlite::Result<_>>()?)
    }

    fn playlist_rows<T>(
        &self,
        id: PlaylistId,
        read: impl FnMut(&rusqlite::Row<'_>) -> rusqlite::Result<T>,
    ) -> Result<Vec<T>> {
        let mut stmt = self.0.prepare_cached(
            "SELECT t.* FROM entries e JOIN tracks t ON t.id=e.track
             WHERE e.list=? ORDER BY e.position",
        )?;
        Ok(stmt
            .query_map([id], read)?
            .collect::<rusqlite::Result<_>>()?)
    }

    pub fn shared_tracks(&self) -> Result<SharedTracks> {
        let mut stmt = self
            .0
            .prepare_cached("SELECT track FROM entries GROUP BY track HAVING COUNT(*) > 1")?;
        Ok(stmt
            .query_map([], |row| Ok((row.get(0)?, None)))?
            .collect::<rusqlite::Result<_>>()?)
    }

    pub fn playlist_tracks(&self, id: PlaylistId, shared: &mut SharedTracks) -> Result<TrackList> {
        let mut track = track_reader();
        let tracks = self.playlist_rows(id, |row| {
            if !shared.is_empty()
                && let Some(slot) = shared.get_mut(&row.get::<_, TrackId>(0)?)
            {
                if let Some(song) = slot {
                    return Ok(song.clone());
                }
                let song = Arc::new(track(row)?);
                *slot = Some(song.clone());
                return Ok(song);
            }
            track(row).map(Arc::new)
        })?;
        Ok(tracks.into())
    }

    pub fn tracks(&self, list: Option<PlaylistId>, grouping: Grouping) -> Result<Vec<Track>> {
        if let Some(id) = list {
            return self.playlist_rows(id, track_reader());
        }
        let mut stmt = self.0.prepare("SELECT * FROM tracks ORDER BY id")?;
        let mut rows = stmt
            .query_map([], track_reader())?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        sort_tracks(&mut rows, grouping);
        Ok(rows)
    }

    pub fn contains(&self, list: PlaylistId, track: TrackId) -> Result<bool> {
        Ok(self.0.query_row(
            "SELECT EXISTS(SELECT 1 FROM entries WHERE list=? AND track=?)",
            params![list, track],
            |row| row.get(0),
        )?)
    }

    pub fn containing_list(
        &self,
        track: TrackId,
        preferred: Option<PlaylistId>,
    ) -> Result<Option<PlaylistId>> {
        Ok(self
            .0
            .query_row(
                "SELECT list FROM entries WHERE track=? ORDER BY list=? DESC, list LIMIT 1",
                params![track, preferred],
                |r| r.get(0),
            )
            .optional()?)
    }

    pub fn get(&self, id: TrackId) -> Result<Option<Track>> {
        Ok(self
            .0
            .query_row("SELECT * FROM tracks WHERE id=?", [id], track_reader())
            .optional()?)
    }

    pub fn increment_play_count(&self, id: TrackId) -> Result<()> {
        self.0
            .execute("UPDATE tracks SET play_count=play_count+1 WHERE id=?", [id])?;
        Ok(())
    }

    pub fn create(&self, name: &str) -> Result<PlaylistId> {
        ensure!(!name.trim().is_empty(), "歌单名称不能为空");
        self.0
            .execute("INSERT INTO lists(name) VALUES(?)", [name.trim()])?;
        Ok(self.0.last_insert_rowid())
    }

    pub fn rename(&self, id: PlaylistId, name: &str) -> Result<()> {
        ensure!(!name.trim().is_empty(), "歌单名称不能为空");
        ensure!(
            self.0.execute(
                "UPDATE lists SET name=? WHERE id=?",
                params![name.trim(), id]
            )? == 1,
            "歌单已不存在"
        );
        Ok(())
    }

    pub fn delete(&self, id: PlaylistId) -> Result<()> {
        ensure!(
            self.0.execute(
                "DELETE FROM lists WHERE id=? AND (SELECT COUNT(*) FROM lists)>1",
                [id]
            )? == 1,
            "请至少保留一个歌单"
        );
        Ok(())
    }

    pub fn import(&mut self, list: Option<PlaylistId>, tracks: &[Track]) -> Result<usize> {
        let tx = self.0.transaction()?;
        let mut duplicates = 0;
        {
            let mut upsert = tx.prepare(
                "INSERT INTO tracks(path,title,artist,album,duration) VALUES(?,?,?,?,?)
                 ON CONFLICT(path) DO UPDATE SET title=excluded.title,artist=excluded.artist,
                 album=excluded.album,duration=excluded.duration WHERE excluded.duration >= 0 RETURNING id",
            )?;
            let mut append = tx.prepare(APPEND_TRACK)?;
            for t in tracks {
                // 负数表示等待重试，不能用零时长的占位项覆盖已读取的标签。
                let duration = if t.unavailable {
                    -1
                } else {
                    i64::try_from(t.duration_ms)?
                };
                let id: TrackId = match upsert
                    .query_row(
                        params![
                            t.path,
                            t.title.as_str(),
                            t.artist.as_str(),
                            t.album.as_str(),
                            duration
                        ],
                        |r| r.get(0),
                    )
                    .optional()?
                {
                    Some(id) => id,
                    None => tx.query_row("SELECT id FROM tracks WHERE path=?", [&t.path], |r| {
                        r.get(0)
                    })?,
                };
                if let Some(list) = list
                    && append.execute([list, id])? == 0
                {
                    duplicates += 1;
                }
            }
        }
        tx.commit()?;
        Ok(duplicates)
    }

    pub fn has_tracks(&self) -> Result<bool> {
        Ok(self
            .0
            .query_row("SELECT EXISTS(SELECT 1 FROM tracks)", [], |row| row.get(0))?)
    }

    pub fn paths(&self) -> Result<Vec<std::path::PathBuf>> {
        self.track_paths("SELECT path FROM tracks ORDER BY id")
    }

    pub fn pending_paths(&self) -> Result<Vec<std::path::PathBuf>> {
        self.track_paths("SELECT path FROM tracks WHERE duration < 0")
    }

    fn track_paths(&self, sql: &str) -> Result<Vec<std::path::PathBuf>> {
        let mut stmt = self.0.prepare(sql)?;
        Ok(stmt
            .query_map([], |row| {
                row.get::<_, String>(0).map(std::path::PathBuf::from)
            })?
            .collect::<rusqlite::Result<_>>()?)
    }

    pub fn rescan(&mut self, tracks: &[Track]) -> Result<()> {
        let tx = self.0.transaction()?;
        for t in tracks {
            tx.prepare_cached(
                "UPDATE tracks SET title=?,artist=?,album=?,duration=? WHERE path=?",
            )?
            .execute(params![
                t.title.as_str(),
                t.artist.as_str(),
                t.album.as_str(),
                i64::try_from(t.duration_ms)?,
                t.path
            ])?;
        }
        Ok(tx.commit()?)
    }

    /// 按选择顺序追加，返回去重后的选区和实际新增数。重复项保留原位置。
    pub fn append(&mut self, to: PlaylistId, mut ids: Vec<TrackId>) -> Result<(Transfer, usize)> {
        let tx = self.0.transaction()?;
        let mut seen = HashSet::new();
        ids.retain(|id| seen.insert(*id));
        let mut added = 0;
        {
            let mut append = tx.prepare(APPEND_TRACK)?;
            for &id in &ids {
                added += append.execute([to, id])?;
            }
        }
        tx.commit()?;
        Ok((
            Transfer {
                destination: to,
                ids,
            },
            added,
        ))
    }

    pub fn move_tracks(
        &mut self,
        from: PlaylistId,
        to: PlaylistId,
        ids: Vec<TrackId>,
        before: Option<TrackId>,
    ) -> Result<Transfer> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        let mut order = tx
            .prepare("SELECT track FROM entries WHERE list=? ORDER BY position")?
            .query_map([to], |row| row.get(0))?
            .collect::<rusqlite::Result<Vec<i64>>>()?;
        let mut seen = HashSet::new();
        let unique: Vec<_> = ids.into_iter().filter(|id| seen.insert(*id)).collect();
        let transfer = Transfer {
            destination: to,
            ids: unique,
        };
        if from == to {
            if before.is_some_and(|id| seen.contains(&id)) {
                return Ok(transfer);
            }
            order.retain(|id| !seen.contains(id));
        }
        let at = match before {
            Some(id) => order
                .iter()
                .position(|i| *i == id)
                .context("目标歌曲已不存在")?,
            None => order.len(),
        };
        let present: HashSet<_> = order.iter().copied().collect();
        {
            let mut remove = tx.prepare("DELETE FROM entries WHERE list=? AND track=?")?;
            for &id in &transfer.ids {
                ensure!(remove.execute([from, id])? == 1, "歌曲已不在源歌单");
            }
        }
        order.splice(
            at..at,
            transfer
                .ids
                .iter()
                .copied()
                .filter(|id| !present.contains(id)),
        );
        replace_order(&tx, to, &order)?;
        tx.commit()?;
        Ok(transfer)
    }

    pub fn sort(&mut self, list: PlaylistId) -> Result<()> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        let mut tracks = tx.prepare("SELECT t.* FROM entries e JOIN tracks t ON e.track=t.id WHERE list=? ORDER BY e.position")?
            .query_map([list],track_reader())?.collect::<rusqlite::Result<Vec<_>>>()?;
        sort_tracks(&mut tracks, Grouping::None);
        let ids: Vec<_> = tracks.into_iter().map(|t| t.id).collect();
        replace_order(&tx, list, &ids)?;
        Ok(tx.commit()?)
    }
}

fn replace_order(
    tx: &rusqlite::Transaction<'_>,
    list: PlaylistId,
    order: &[TrackId],
) -> Result<()> {
    tx.execute("DELETE FROM entries WHERE list=?", [list])?;
    let mut insert = tx.prepare("INSERT INTO entries VALUES(?,?,?)")?;
    for (index, id) in order.iter().enumerate() {
        insert.execute(params![list, id, index as i64])?;
    }
    Ok(())
}

#[test]
fn old_library_keeps_play_counts_across_import_and_rescan() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let legacy = Connection::open(dir.path().join("library.sqlite3"))?;
    legacy.execute_batch(
        "CREATE TABLE tracks(id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE NOT NULL,
         title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL, duration INTEGER NOT NULL);
         INSERT INTO tracks VALUES(1,'a.wav','旧歌名','','',5000);",
    )?;
    drop(legacy);
    let mut db = Library::open(dir.path())?;
    let mut song = db.get(1)?.unwrap();
    db.increment_play_count(1)?;
    db.increment_play_count(42)?;
    db.import(None, std::slice::from_ref(&song))?;
    song.title = "新歌名".into();
    db.rescan(&[song])?;
    drop(db);
    let mut db = Library::open(dir.path())?;
    let counts: (i64, i64) =
        db.0.query_row("SELECT count(*),sum(play_count) FROM tracks", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })?;
    assert_eq!(counts, (1, 1));
    assert_eq!(db.get(1)?.unwrap().title, "新歌名");
    db.remove(None, &[1])?;
    db.increment_play_count(1)?;
    assert!(db.get(1)?.is_none());
    Ok(())
}

#[test]
fn track_tags_round_trip_as_text_after_rescan() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let mut db = Library::open(dir.path())?;
    let title = "在潮汐尽头等你 🎵（现场录音）";
    let mut song = Track {
        path: "song.wav".into(),
        title: title.into(),
        artist: "甲".into(),
        ..Default::default()
    };
    db.import(None, std::slice::from_ref(&song))?;
    let before = db.get(1)?.unwrap();
    song.title = "海".into();
    song.album = title.into();
    db.rescan(&[song])?;
    assert_eq!(before.title, title);
    let after = serde_json::to_value(db.get(1)?.unwrap())?;
    assert_eq!(after["title"], "海");
    assert_eq!(after["artist"], "甲");
    assert_eq!(after["album"], title);
    Ok(())
}

#[test]
fn repeated_tags_keep_each_path_and_survive_removing_one_song() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let mut db = Library::open(dir.path())?;
    let artist = "同名歌曲测试 · 合作演唱组合";
    let songs = ["甲/song.wav", "乙/song.wav"].map(|path| Track {
        path: path.into(),
        artist: artist.into(),
        album: artist.into(),
        ..Default::default()
    });
    assert!(!db.has_tracks()?);
    db.import(None, &songs)?;
    let rows = db.tracks(None, Grouping::None)?;
    assert_eq!(rows.len(), 2);
    for row in &rows {
        assert_eq!(row.artist, artist);
        assert_eq!(row.album, artist);
        assert_eq!(db.monitored_id(Path::new(&row.path))?, Some(row.id));
    }
    db.remove(None, &[rows[0].id])?;
    assert!(db.has_tracks()?);
    assert_eq!(db.monitored_id(Path::new(&rows[0].path))?, None);
    assert_eq!(
        db.monitored_paths()?,
        [(std::path::PathBuf::from(&rows[1].path), rows[1].id)]
    );
    Ok(())
}

#[test]
fn natural_song_order_uses_artist_to_break_ties() {
    let mut songs =
        [("Song 10", "甲"), ("song 2", "Zed"), ("Song 2", "Beta")].map(|(title, artist)| Track {
            title: title.into(),
            artist: artist.into(),
            ..Default::default()
        });
    sort_tracks(&mut songs, Grouping::None);
    assert_eq!(songs.map(|t| t.artist), ["Beta", "Zed", "甲"]);
}

#[test]
fn missing_and_literal_unknown_tags_sort_together_at_the_end() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let mut db = Library::open(dir.path())?;
    let songs = [
        ("1", "", ""),
        ("2", "未知歌手", "未知专辑"),
        ("3", "张", "张"),
    ]
    .map(|(title, artist, album)| Track {
        path: format!("{title}.wav"),
        title: title.into(),
        artist: artist.into(),
        album: album.into(),
        ..Default::default()
    });
    db.import(None, &songs)?;
    for grouping in [Grouping::Artist, Grouping::Album] {
        let tracks = db.tracks(None, grouping)?;
        assert_eq!(
            tracks.iter().map(|t| t.title.as_str()).collect::<Vec<_>>(),
            ["3", "1", "2"]
        );
        assert_eq!(tracks[1].artist, "");
        assert_eq!(tracks[2].artist, "未知歌手");
    }
    Ok(())
}

#[cfg(test)]
mod properties {
    use super::*;
    use proptest::prelude::*;

    proptest! {
        #[test]
        fn bulk_move_preserves_existing_entries_and_rolls_back_stale_destinations(
            overlap in prop::collection::vec(any::<bool>(), 1..12)
        ) {
            let dir = tempfile::tempdir().unwrap();
            let mut db = Library::open(dir.path()).unwrap();
            let from = db.playlists().unwrap()[0].id;
            let to = db.create("通勤").unwrap();
            let songs: Vec<_> = (0..=overlap.len()).map(|i| Track {
                path: format!("{i}.wav"), ..Default::default()
            }).collect();
            db.import(Some(from), &songs).unwrap();
            let ids = |db: &Library, list| db.tracks(Some(list), Grouping::None).unwrap()
                .into_iter().map(|s| s.id).collect::<Vec<_>>();
            let original = ids(&db, from);
            let (&anchor, moved) = original.split_last().unwrap();
            let mut existing = vec![anchor];
            let mut added = Vec::new();
            for (&id, already_present) in moved.iter().zip(overlap) {
                if already_present { existing.push(id); } else { added.push(id); }
            }
            let (_, count) = db.append(to, existing.clone()).unwrap();
            prop_assert_eq!(count, existing.len());
            let changes = db.0.total_changes();
            let (selection, repeated) = db.append(to, existing.repeat(2)).unwrap();
            prop_assert_eq!(repeated, 0);
            prop_assert_eq!(db.0.total_changes(), changes);
            prop_assert_eq!(selection.ids, existing.as_slice());

            let stale = db.create("刚被另一窗口删除").unwrap();
            let mut other = Library::open(dir.path()).unwrap();
            other.delete(stale).unwrap();
            prop_assert!(db.move_tracks(from, stale, moved.to_vec(), None).is_err());
            prop_assert_eq!(ids(&db, from), original.as_slice());

            other.remove(Some(to), &[anchor]).unwrap();
            prop_assert!(db.move_tracks(from, to, moved.to_vec(), Some(anchor)).is_err());
            prop_assert_eq!(ids(&db, from), original.as_slice());
            prop_assert_eq!(ids(&db, to), &existing[1..]);
            other.append(to, vec![anchor]).unwrap();
            other.move_tracks(to, to, vec![anchor], existing.get(1).copied()).unwrap();
            drop(other);

            db.move_tracks(from, to, moved.repeat(2), Some(anchor)).unwrap();
            drop(db);
            let db = Library::open(dir.path()).unwrap();
            added.extend(existing);
            prop_assert_eq!(ids(&db, from), vec![anchor]);
            prop_assert_eq!(ids(&db, to), added);
        }
    }
}
