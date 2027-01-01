use super::*;
use crate::folders::{Changes, MonitoredPaths};

impl Library {
    pub fn monitored_id(&self, path: &Path) -> Result<Option<TrackId>> {
        let Some(path) = path.to_str() else {
            return Ok(None);
        };
        Ok(self
            .0
            .query_row("SELECT id FROM tracks WHERE path=?", [path], |row| {
                row.get(0)
            })
            .optional()?)
    }

    pub fn monitored_paths(&self) -> Result<MonitoredPaths> {
        let mut stmt = self.0.prepare("SELECT path,id FROM tracks ORDER BY id")?;
        let mut rows = stmt.query([])?;
        let mut paths = MonitoredPaths::default();
        while let Some(row) = rows.next()? {
            paths.push(row.get_ref(0)?.as_str()?, row.get(1)?);
        }
        Ok(paths)
    }

    pub fn folder_state(&self) -> Result<String> {
        Ok(self
            .0
            .query_row("SELECT snapshot FROM folder_state WHERE id=1", [], |r| {
                r.get(0)
            })?)
    }

    pub fn apply_folders(&mut self, diff: &Changes) -> Result<bool> {
        if diff.before == diff.after {
            return Ok(true);
        }
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        // 另一个窗口已经提交了新快照，旧结果不能覆盖它。
        if tx.execute(
            "UPDATE folder_state SET snapshot=? WHERE id=1 AND snapshot=?",
            params![diff.after, diff.before],
        )? == 0
        {
            return Ok(false);
        }
        for (old, new) in &diff.renamed {
            if !diff.confirmed_missing(old) || !new.is_file() {
                return Ok(false);
            }
            tx.prepare_cached("UPDATE tracks SET path=?,duration=-1 WHERE path=?")?
                .execute(params![new.to_str(), old.to_str()])?;
        }
        for path in &diff.removed {
            if !diff.confirmed_missing(path) {
                return Ok(false);
            }
            tx.prepare_cached("DELETE FROM tracks WHERE path=?")?
                .execute([path.to_str()])?;
        }
        for path in &diff.added {
            if !path.is_file() {
                return Ok(false);
            }
            let title = path
                .file_stem()
                .and_then(|s| s.to_str())
                .unwrap_or_default();
            tx.prepare_cached("INSERT INTO tracks(path,title,artist,album,duration) VALUES (?,?,'','',-1) ON CONFLICT(path) DO NOTHING")?.execute(params![path.to_str(),title])?;
        }
        for path in &diff.modified {
            tx.prepare_cached("UPDATE tracks SET duration=-1 WHERE path=?")?
                .execute([path.to_str()])?;
            tx.prepare_cached(
                "DELETE FROM measurements WHERE track=(SELECT id FROM tracks WHERE path=?)",
            )?
            .execute([path.to_str()])?;
        }
        tx.commit()?;
        Ok(true)
    }
}
