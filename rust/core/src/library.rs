use crate::{Grouping, Playlist, PlaylistId, Track, TrackId};
use anyhow::{Context, Result, ensure};
use icu_collator::{
    Collator,
    options::{CollatorOptions, Strength},
};
use icu_locale_core::locale;
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use std::{collections::HashSet, path::Path, time::Duration};

pub(crate) struct Library(Connection);

fn track(row: &rusqlite::Row<'_>) -> rusqlite::Result<Track> {
    Ok(Track {
        id: row.get(0)?,
        path: row.get(1)?,
        title: row.get(2)?,
        artist: row.get(3)?,
        album: row.get(4)?,
        duration_ms: row.get::<_, i64>(5)?.max(0) as u64,
    })
}

/// 与 Qt 的中文 QCollator 一致，忽略大小写，按数值比较歌名中的数字。
fn sort_tracks(tracks: &mut [Track], grouping: Grouping) {
    let mut options = CollatorOptions::default();
    options.strength = Some(Strength::Secondary);
    let collator =
        Collator::try_new(locale!("zh-u-kn").into(), options).expect("缺少内置中文排序数据");
    let compare_group = |left: &str, right: &str| {
        left.is_empty()
            .cmp(&right.is_empty())
            .then_with(|| collator.compare(left, right))
            .then_with(|| left.cmp(right))
    };
    tracks.sort_by(|a, b| {
        match grouping {
            Grouping::Artist => compare_group(&a.artist, &b.artist),
            Grouping::Album => compare_group(&a.album, &b.album),
            Grouping::None => std::cmp::Ordering::Equal,
        }
        .then_with(|| collator.compare(&a.title, &b.title))
        .then_with(|| collator.compare(&a.artist, &b.artist))
        .then_with(|| collator.compare(a.file_name(), b.file_name()))
    });
}

impl Library {
    pub fn open(dir: &Path) -> Result<Self> {
        std::fs::create_dir_all(dir)?;
        let db = Connection::open(dir.join("library.sqlite3"))?;
        db.busy_timeout(Duration::from_secs(3))?;
        db.execute_batch("
            PRAGMA foreign_keys=ON;
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS tracks(
                id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE NOT NULL,
                title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL, duration INTEGER NOT NULL
            );
            CREATE TABLE IF NOT EXISTS lists(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE NOT NULL);
            CREATE TABLE IF NOT EXISTS entries(
                list INTEGER NOT NULL REFERENCES lists(id) ON DELETE CASCADE,
                track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
                position INTEGER NOT NULL, PRIMARY KEY(list, track)
            );
            CREATE INDEX IF NOT EXISTS ordered_entries ON entries(list, position);
            CREATE INDEX IF NOT EXISTS by_track ON entries(track);
            CREATE TABLE IF NOT EXISTS sessions(ui TEXT PRIMARY KEY, state TEXT NOT NULL);
            INSERT INTO lists(name) SELECT '默认列表' WHERE NOT EXISTS (SELECT 1 FROM lists);
        ")?;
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

    pub fn tracks(&self, list: Option<PlaylistId>, grouping: Grouping) -> Result<Vec<Track>> {
        let mut rows: Vec<Track> = if let Some(id) = list {
            let mut stmt = self.0.prepare(
                "SELECT t.* FROM entries e JOIN tracks t ON t.id=e.track
                 WHERE e.list=? ORDER BY e.position",
            )?;
            stmt.query_map([id], track)?
                .collect::<rusqlite::Result<_>>()?
        } else {
            let mut stmt = self.0.prepare("SELECT * FROM tracks ORDER BY id")?;
            stmt.query_map([], track)?
                .collect::<rusqlite::Result<_>>()?
        };
        if list.is_none() {
            sort_tracks(&mut rows, grouping);
        }
        Ok(rows)
    }

    pub fn contains(&self, list: PlaylistId, track: TrackId) -> Result<bool> {
        Ok(self.0.query_row(
            "SELECT EXISTS(SELECT 1 FROM entries WHERE list=? AND track=?)",
            params![list, track],
            |row| row.get(0),
        )?)
    }

    pub fn get(&self, id: TrackId) -> Result<Option<Track>> {
        Ok(self
            .0
            .query_row("SELECT * FROM tracks WHERE id=?", [id], track)
            .optional()?)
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

    pub fn import(&mut self, list: Option<PlaylistId>, tracks: &[Track]) -> Result<()> {
        let tx = self.0.transaction()?;
        {
            let mut upsert = tx.prepare(
                "INSERT INTO tracks(path,title,artist,album,duration) VALUES(?,?,?,?,?)
                 ON CONFLICT(path) DO UPDATE SET title=excluded.title,artist=excluded.artist,
                 album=excluded.album,duration=excluded.duration RETURNING id",
            )?;
            let mut append = tx.prepare(
                "INSERT INTO entries SELECT ?1,?2,COALESCE(MAX(position),-1)+1
                 FROM entries WHERE list=?1 ON CONFLICT(list,track) DO NOTHING",
            )?;
            for t in tracks {
                let duration = i64::try_from(t.duration_ms)?;
                let id: TrackId = upsert
                    .query_row(params![t.path, t.title, t.artist, t.album, duration], |r| {
                        r.get(0)
                    })?;
                if let Some(list) = list {
                    append.execute([list, id])?;
                }
            }
        }
        Ok(tx.commit()?)
    }

    pub fn paths(&self) -> Result<Vec<std::path::PathBuf>> {
        let mut stmt = self.0.prepare("SELECT path FROM tracks ORDER BY id")?;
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
                t.title,
                t.artist,
                t.album,
                i64::try_from(t.duration_ms)?,
                t.path
            ])?;
        }
        Ok(tx.commit()?)
    }

    pub fn remove(&mut self, list: Option<PlaylistId>, ids: &[TrackId]) -> Result<()> {
        let tx = self.0.transaction()?;
        for &id in ids {
            if let Some(list) = list {
                tx.prepare_cached("DELETE FROM entries WHERE list=? AND track=?")?
                    .execute([list, id])?;
            } else {
                tx.prepare_cached("DELETE FROM tracks WHERE id=?")?
                    .execute([id])?;
            }
        }
        Ok(tx.commit()?)
    }

    pub fn transfer(
        &mut self,
        from: Option<PlaylistId>,
        to: PlaylistId,
        ids: Vec<TrackId>,
        before: Option<TrackId>,
    ) -> Result<()> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        let mut order = tx
            .prepare("SELECT track FROM entries WHERE list=? ORDER BY position")?
            .query_map([to], |row| row.get(0))?
            .collect::<rusqlite::Result<Vec<i64>>>()?;
        let mut seen = HashSet::new();
        let unique: Vec<_> = ids.into_iter().filter(|id| seen.insert(*id)).collect();
        if from == Some(to) {
            if before.is_some_and(|id| seen.contains(&id)) {
                return Ok(());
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
        if let Some(from) = from {
            let mut remove = tx.prepare("DELETE FROM entries WHERE list=? AND track=?")?;
            for &id in &unique {
                ensure!(remove.execute([from, id])? == 1, "歌曲已不在源歌单");
            }
        }
        order.splice(
            at..at,
            unique.into_iter().filter(|id| !present.contains(id)),
        );
        replace_order(&tx, to, &order)?;
        Ok(tx.commit()?)
    }

    pub fn sort(&mut self, list: PlaylistId) -> Result<()> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        let mut tracks = tx.prepare("SELECT t.* FROM entries e JOIN tracks t ON e.track=t.id WHERE list=? ORDER BY e.position")?
            .query_map([list],track)?.collect::<rusqlite::Result<Vec<_>>>()?;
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
