//! 未过滤的歌单与音乐库。搜索、切换页面和播放时只访问内存，写入后统一失效。
use crate::{
    Branch, Grouping, Playlist, PlaylistId, Snapshot, Track, TrackId, TrackList, library::Library,
};
use anyhow::{Context, Result};
use std::{collections::HashMap, sync::Arc};

#[derive(Default)]
pub struct Catalog {
    lists: Arc<Vec<Branch>>,
    search: HashMap<Option<PlaylistId>, SearchIndex>,
    library: Option<(Grouping, TrackList)>,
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
                tracks: tracks.into_iter().map(Arc::new).collect(),
            });
        }
        self.lists = Arc::new(tree);
        self.library = None;
        self.search.clear();
        Ok(())
    }

    fn library(&mut self, db: &Library, grouping: Grouping) -> Result<&TrackList> {
        if self
            .library
            .as_ref()
            .is_none_or(|(group, _)| *group != grouping)
        {
            self.library = Some((
                grouping,
                db.tracks(None, grouping)?
                    .into_iter()
                    .map(Arc::new)
                    .collect(),
            ));
            self.search.remove(&None);
        }
        Ok(&self.library.as_ref().unwrap().1)
    }

    pub fn queue(
        &mut self,
        db: &Library,
        list: Option<PlaylistId>,
        grouping: Grouping,
    ) -> Result<Vec<TrackId>> {
        let tracks: &[Arc<Track>] = match list {
            Some(id) => self
                .lists
                .iter()
                .find(|p| p.id == id)
                .map_or(&[], |p| p.tracks.as_ref()),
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
        let library = if s.playlist.is_none() {
            Some(self.library(db, s.grouping)?.clone())
        } else {
            None
        };
        let mut filter = |list, tracks: &[Arc<Track>]| {
            self.search
                .entry(list)
                .or_insert_with(|| SearchIndex::new(tracks))
                .select(tracks, &query)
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
                        tracks: filter(Some(list.id), &list.tracks),
                    })
                    .collect(),
            )
        };
        s.tracks = match library {
            Some(lib) if query.is_empty() => lib,
            Some(lib) => filter(None, &lib),
            None => s
                .tree
                .iter()
                .find(|b| Some(b.id) == s.playlist)
                .map(|b| b.tracks.clone())
                .context("找不到歌单")?,
        };
        Ok(())
    }
}

/// 按原顺序连续存储小写字段。0xff 不可能出现在 UTF-8 查询中，匹配不能跨字段。
struct SearchIndex {
    text: Vec<u8>,
    ends: Vec<usize>,
}

impl SearchIndex {
    fn new(tracks: &[Arc<Track>]) -> Self {
        let mut text = Vec::new();
        let mut ends = Vec::with_capacity(tracks.len());
        for t in tracks {
            for field in [t.title.as_str(), &t.artist, &t.album, t.file_name()] {
                text.extend_from_slice(field.to_lowercase().as_bytes());
                text.push(0xff);
            }
            ends.push(text.len());
        }
        Self { text, ends }
    }

    fn select(&self, tracks: &[Arc<Track>], query: &str) -> TrackList {
        debug_assert!(!query.is_empty());
        let finder = memchr::memmem::Finder::new(query.as_bytes());
        let mut offset = 0;
        let mut result = Vec::new();
        while let Some(at) = finder.find(&self.text[offset..]) {
            let row = self.ends.partition_point(|&end| end <= offset + at);
            result.push(tracks[row].clone());
            offset = self.ends[row];
        }
        result.into()
    }
}

#[cfg(test)]
mod properties {
    use super::*;
    use proptest::prelude::*;

    proptest! {
        #[test]
        fn search_matches_independent_fields(
            fields in prop::collection::vec(("[aA中文Σİß0-9\\x00]{0,8}", "[aA中文0-9]{0,8}"), 0..32),
            needle in "[aA中文Σİß0-9\\x00]{1,3}"
        ) {
            let songs: Vec<_> = fields.into_iter().enumerate().map(|(id, (title, artist))| Track {
                id: id as i64, title, artist, path: format!("dir/{id}.wav"), ..Default::default()
            }).map(Arc::new).collect();
            let q = needle.to_lowercase();
            let expected: Vec<_> = songs.iter().filter(|s| {
                [s.title.as_str(), &s.artist, &s.album, s.file_name()]
                    .iter().any(|v| v.to_lowercase().contains(&q))
            }).map(|s| s.id).collect();
            let actual = SearchIndex::new(&songs).select(&songs, &q);
            prop_assert_eq!(actual.iter().map(|s| s.id).collect::<Vec<_>>(), expected);
        }
    }
}
