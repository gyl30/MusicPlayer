use super::*;
use crate::analysis::{Cache, Measurement, Stamp};
use std::sync::Arc;

impl Library {
    pub fn measurements(&self) -> Result<Cache> {
        let mut stmt=self.0.prepare("SELECT track,bytes,modified,info,fp FROM measurements WHERE length(fp)<=4194304 AND length(info)<4096")?;
        let mut rows = stmt.query([])?;
        let mut results = Cache::new();
        while let Some(row) = rows.next()? {
            if let Ok(info) = serde_json::from_str(&row.get::<_, String>(3)?) {
                let stamp = Stamp {
                    bytes: row.get(1)?,
                    modified: row.get(2)?,
                };
                results.insert(
                    row.get(0)?,
                    Arc::new(Measurement {
                        stamp,
                        info,
                        raw: row.get(4)?,
                    }),
                );
            }
        }
        Ok(results)
    }

    pub fn store_measurement(&self, id: TrackId, m: &Measurement) -> Result<()> {
        self.0.execute(
            "INSERT OR REPLACE INTO measurements SELECT id,?2,?3,?4,?5 FROM tracks WHERE id=?1",
            params![
                id,
                m.stamp.bytes,
                m.stamp.modified,
                serde_json::to_string(&m.info)?,
                m.raw
            ],
        )?;
        Ok(())
    }

    // 保留两份记录在各歌单中最靠前的位置。只改引用，绝不操作磁盘上的音乐。
    pub fn merge_recordings(
        &mut self,
        keep: TrackId,
        remove: TrackId,
        cache: &Cache,
    ) -> Result<()> {
        ensure!(keep != remove, "请选择两个不同的版本");
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        for id in [keep, remove] {
            let path: String =
                tx.query_row("SELECT path FROM tracks WHERE id=?", [id], |row| row.get(0))?;
            let m = cache.get(&id).context("分析结果已失效")?;
            ensure!(
                Stamp::get(Path::new(&path)) == Some(m.stamp),
                "文件已变化，请重新分析"
            );
        }
        tx.execute(
            "INSERT INTO entries(list,track,position)
            SELECT list,?1,position FROM entries WHERE track=?2
            ON CONFLICT(list,track) DO UPDATE SET position=min(entries.position,excluded.position)",
            params![keep, remove],
        )?;
        tx.execute("UPDATE tracks SET play_count=play_count+(SELECT play_count FROM tracks WHERE id=?2) WHERE id=?1",params![keep,remove])?;
        tx.execute("DELETE FROM tracks WHERE id=?", [remove])?;
        tx.commit()?;
        Ok(())
    }
}
