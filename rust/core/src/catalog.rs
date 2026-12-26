//! 未过滤的歌单与音乐库。搜索、切换页面和播放时只访问内存，写入后统一失效。
use crate::{Branch, Grouping, Playlist, PlaylistId, Snapshot, Track, TrackId, library::Library};
use anyhow::Result;
use std::sync::Arc;

#[derive(Default)]
pub struct Catalog {
    lists: Arc<Vec<Branch>>,
    library: Option<(Grouping, Arc<Vec<Track>>)>,
}

impl Catalog {
    pub fn refresh(&mut self, db: &Library, lists: &[Playlist]) -> Result<()> {
        let mut tree = Vec::with_capacity(lists.len());
        for list in lists {
            let tracks = db.tracks(Some(list.id), Grouping::None)?;
            tree.push(Branch {
                id: list.id,
                name: list.name.clone(),
                total: tracks.len(),
                tracks,
            });
        }
        self.lists = Arc::new(tree);
        self.library = None;
        Ok(())
    }

    fn library(&mut self, db: &Library, grouping: Grouping) -> Result<&Arc<Vec<Track>>> {
        if self
            .library
            .as_ref()
            .is_none_or(|(group, _)| *group != grouping)
        {
            self.library = Some((grouping, Arc::new(db.tracks(None, grouping)?)));
        }
        Ok(&self.library.as_ref().unwrap().1)
    }

    pub fn queue(
        &mut self,
        db: &Library,
        list: Option<PlaylistId>,
        grouping: Grouping,
    ) -> Result<Vec<TrackId>> {
        let tracks: &[Track] = match list {
            Some(id) => self
                .lists
                .iter()
                .find(|p| p.id == id)
                .map_or(&[], |p| p.tracks.as_slice()),
            None => self.library(db, grouping)?,
        };
        Ok(tracks.iter().map(|t| t.id).collect())
    }

    pub fn first_list(&self) -> Option<PlaylistId> {
        self.lists
            .iter()
            .find(|list| list.total > 0)
            .map(|list| list.id)
    }

    pub fn display(&mut self, db: &Library, s: &mut Snapshot) -> Result<()> {
        let query = s.query.trim().to_lowercase();
        let matches = |t: &&Track| {
            [t.title.as_str(), &t.artist, &t.album, t.file_name()]
                .iter()
                .any(|v| v.to_lowercase().contains(&query))
        };
        s.tree = if query.is_empty() {
            self.lists.clone()
        } else {
            Arc::new(
                self.lists
                    .iter()
                    .map(|list| Branch {
                        id: list.id,
                        name: list.name.clone(),
                        total: list.total,
                        tracks: list.tracks.iter().filter(matches).cloned().collect(),
                    })
                    .collect(),
            )
        };
        s.tracks = if let Some(branch) = s.tree.iter().find(|b| Some(b.id) == s.playlist) {
            Arc::new(branch.tracks.clone())
        } else {
            let lib = self.library(db, s.grouping)?;
            if query.is_empty() {
                lib.clone()
            } else {
                Arc::new(lib.iter().filter(matches).cloned().collect())
            }
        };
        Ok(())
    }
}
