use super::*;
use crate::{CleanupPreview, CleanupScope};

struct Missing {
    id: TrackId,
    path: String,
    lists: Vec<PlaylistId>,
}

pub(crate) struct CleanupPlan {
    scope: CleanupScope,
    missing: Vec<Missing>,
}

fn missing(path: &str) -> bool {
    match std::fs::metadata(path) {
        Ok(metadata) => !metadata.is_file(),
        Err(error) => matches!(
            error.kind(),
            std::io::ErrorKind::NotFound | std::io::ErrorKind::NotADirectory
        ),
    }
}

fn memberships(db: &Connection, id: TrackId) -> Result<Vec<PlaylistId>> {
    let mut query = db.prepare_cached("SELECT list FROM entries WHERE track=? ORDER BY list")?;
    Ok(query
        .query_map([id], |r| r.get(0))?
        .collect::<rusqlite::Result<_>>()?)
}

impl Library {
    pub fn plan_cleanup(&self, scope: CleanupScope) -> Result<CleanupPlan> {
        let mut query = self.0.prepare(
            "SELECT id,path FROM tracks WHERE ? OR EXISTS(SELECT 1 FROM entries WHERE track=tracks.id)"
        )?;
        let mut rows = query.query([scope == CleanupScope::Library])?;
        let mut targets = Vec::new();
        while let Some(row) = rows.next()? {
            let path: String = row.get(1)?;
            if missing(&path) {
                let id = row.get(0)?;
                targets.push(Missing {
                    id,
                    path,
                    lists: memberships(&self.0, id)?,
                });
            }
        }
        Ok(CleanupPlan {
            scope,
            missing: targets,
        })
    }

    pub fn cleanup(&mut self, plan: CleanupPlan) -> Result<usize> {
        let tx = self
            .0
            .transaction_with_behavior(TransactionBehavior::Immediate)?;
        let mut removed = 0;
        for target in plan.missing {
            if !missing(&target.path) {
                continue;
            }
            match plan.scope {
                CleanupScope::Playlists => {
                    let mut remove = tx.prepare_cached(
                        "DELETE FROM entries WHERE list=? AND track=? AND EXISTS(
                         SELECT 1 FROM tracks WHERE id=entries.track AND path=?)",
                    )?;
                    for list in target.lists {
                        removed += remove.execute(params![list, target.id, target.path])?;
                    }
                }
                CleanupScope::Library => {
                    if memberships(&tx, target.id)? == target.lists {
                        removed += tx
                            .prepare_cached("DELETE FROM tracks WHERE id=? AND path=?")?
                            .execute(params![target.id, target.path])?;
                    }
                }
            }
        }
        tx.commit()?;
        Ok(removed)
    }
}

impl CleanupPlan {
    pub fn contains(&self, id: TrackId) -> bool {
        self.missing.iter().any(|track| track.id == id)
    }

    pub fn preview(&self, id: u64) -> Option<CleanupPreview> {
        if self.missing.is_empty() {
            return None;
        }
        let message = match self.scope {
            CleanupScope::Playlists => {
                let count: usize = self.missing.iter().map(|t| t.lists.len()).sum();
                format!("仅从所有歌单移除 {count} 条失效记录？")
            }
            CleanupScope::Library => {
                let count = self.missing.len();
                format!("从音乐库及所有歌单移除 {count} 个失效条目？")
            }
        };
        Some(CleanupPreview { id, message })
    }
}
