use super::*;

const CLEAR: &str = "
    DROP TABLE IF EXISTS temp.removed_entries;
    DROP TABLE IF EXISTS temp.removed_tracks;
    DROP TABLE IF EXISTS temp.removed_measurements;";

impl Library {
    pub fn remove(&mut self, list: Option<PlaylistId>, ids: &[TrackId]) -> Result<usize> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        tx.execute_batch(CLEAR)?;
        tx.execute_batch("CREATE TEMP TABLE selection(id INTEGER PRIMARY KEY)")?;
        {
            let mut select = tx.prepare("INSERT OR IGNORE INTO selection VALUES(?)")?;
            for id in ids {
                select.execute([id])?;
            }
        }
        tx.execute(
            "CREATE TEMP TABLE removed_entries AS
             SELECT * FROM entries WHERE track IN selection AND (?1 IS NULL OR list=?1)",
            [list],
        )?;
        let count = if let Some(list) = list {
            tx.execute(
                "DELETE FROM entries WHERE list=? AND track IN selection",
                [list],
            )?
        } else {
            tx.execute_batch(
                "CREATE TEMP TABLE removed_tracks AS SELECT * FROM tracks WHERE id IN selection;
                 CREATE TEMP TABLE removed_measurements AS SELECT * FROM measurements WHERE track IN selection;"
            )?;
            tx.execute("DELETE FROM tracks WHERE id IN selection", [])?
        };
        if count > 0 {
            tx.execute_batch("DROP TABLE temp.selection")?;
            tx.commit()?;
        }
        Ok(count)
    }

    pub fn undo_remove(&mut self) -> Result<()> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        ensure!(
            !tx.prepare("SELECT 1 FROM removed_entries r JOIN entries e USING(list,position)")?
                .exists([])?,
            "歌单位置已被占用，无法撤销移除"
        );
        if tx.table_exists(Some("temp"), "removed_tracks")? {
            tx.execute_batch(
                "INSERT INTO tracks SELECT * FROM removed_tracks;
                 INSERT INTO measurements SELECT * FROM removed_measurements;",
            )?;
        }
        tx.execute_batch("INSERT INTO entries SELECT * FROM removed_entries;")?;
        tx.execute_batch(CLEAR)?;
        Ok(tx.commit()?)
    }

    pub fn forget_removal(&self) -> Result<()> {
        Ok(self.0.execute_batch(CLEAR)?)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    fn songs() -> Vec<Track> {
        (1..=6)
            .map(|id| Track {
                path: format!("{id}.wav"),
                ..Track::default()
            })
            .collect()
    }

    proptest! {
        #![proptest_config(ProptestConfig::with_cases(32))]
        #[test]
        fn undo_restores_original_positions_and_measurements(
            library in any::<bool>(), ids in prop::collection::vec(1i64..7, 1..12)
        ) {
            let dir = tempfile::tempdir().unwrap();
            let mut db = Library::open(dir.path()).unwrap();
            let first = db.playlists().unwrap()[0].id;
            let second = db.create("逆序").unwrap();
            let mut tracks = songs();
            db.import(Some(first), &tracks).unwrap();
            tracks.reverse();
            db.import(Some(second), &tracks).unwrap();
            db.0.execute_batch("UPDATE tracks SET play_count=id;
                INSERT INTO measurements SELECT id,1,2,'{}',x'0102' FROM tracks;").unwrap();
            let order = |db: &Library, list| db.tracks(Some(list), Grouping::None).unwrap()
                .iter().map(|t| t.id).collect::<Vec<_>>();
            let before = [order(&db, first), order(&db, second)];
            let n = db.remove((!library).then_some(first), &ids).unwrap();
            prop_assert_eq!(n, ids.iter().collect::<HashSet<_>>().len());
            prop_assert_eq!(order(&db, first).len(), 6-n);
            prop_assert_eq!(order(&db, second).len(), if library {6-n} else {6});
            db.undo_remove().unwrap();
            prop_assert_eq!([order(&db, first), order(&db, second)], before);
            let restored: i64 = db.0.query_row("SELECT COUNT(*) FROM tracks JOIN measurements
                ON id=track WHERE play_count=id AND fp=x'0102'", [], |r| r.get(0)).unwrap();
            prop_assert_eq!(restored, 6);
        }
    }

    #[test]
    fn undo_never_overwrites_a_concurrent_reimport_or_partially_restores() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut db = Library::open(dir.path())?;
        let first = db.playlists()?[0].id;
        let tracks = songs();
        db.import(Some(first), &tracks)?;
        db.remove(None, &[1, 2])?;
        let mut other = Library::open(dir.path())?;
        other.import(None, &tracks[1..2])?;
        assert!(db.undo_remove().is_err());
        assert!(db.get(1)?.is_none() && db.get(2)?.is_none());
        assert_eq!(other.tracks(Some(first), Grouping::None)?.len(), 4);
        assert_eq!(other.tracks(None, Grouping::None)?.len(), 5);
        db.remove(Some(first), &[6])?;
        other.append(first, vec![7])?;
        assert!(db.undo_remove().is_err());
        assert!(db.contains(first, 7)? && !db.contains(first, 6)?);
        Ok(())
    }
}
