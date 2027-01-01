use crate::{
    Branch, Grouping, Playlist, PlaylistId, Snapshot, Track, TrackId, TrackList,
    library::{Library, SharedTracks},
};
use anyhow::{Context, Result};
use std::{collections::HashMap, sync::Arc};

#[derive(Default)]
pub struct Catalog {
    pub review: Option<TrackList>,
    lists: Arc<Vec<Branch>>,
    search: HashMap<Option<PlaylistId>, SearchIndex>,
    library: Option<(Grouping, TrackList)>,
}

impl Catalog {
    fn branch(
        db: &Library,
        id: PlaylistId,
        name: &str,
        shared: &mut SharedTracks,
    ) -> Result<Branch> {
        let tracks = db.playlist_tracks(id, shared)?;
        Ok(Branch {
            id,
            name: name.into(),
            total: tracks.len(),
            tracks,
        })
    }

    pub fn refresh(&mut self, db: &Library, lists: &[Playlist]) -> Result<()> {
        let mut shared = if lists.len() > 1 {
            db.shared_tracks()?
        } else {
            SharedTracks::new()
        };
        let tree = lists
            .iter()
            .map(|list| Self::branch(db, list.id, &list.name, &mut shared))
            .collect::<Result<_>>()?;
        self.lists = Arc::new(tree);
        self.library = None;
        self.search.clear();
        Ok(())
    }

    pub fn refresh_playlists(&mut self, db: &Library, changed: &[PlaylistId]) -> Result<()> {
        let mut tree = self.lists.as_ref().clone();
        for branch in &mut tree {
            if changed.contains(&branch.id) {
                *branch = Self::branch(db, branch.id, &branch.name, &mut SharedTracks::new())?;
            }
        }
        self.lists = Arc::new(tree);
        self.library = None;
        self.search
            .retain(|list, _| list.is_some_and(|id| !changed.contains(&id)));
        Ok(())
    }

    pub fn invalidate_library(&mut self) {
        self.library = None;
    }

    pub(crate) fn library(&mut self, db: &Library, grouping: Grouping) -> Result<&TrackList> {
        if self
            .library
            .as_ref()
            .is_none_or(|(group, _)| *group != grouping)
        {
            let mut names = HashMap::<TrackId, String>::new();
            for list in self.lists.iter() {
                for track in list.tracks.iter() {
                    let entry = names.entry(track.id).or_default();
                    if !entry.is_empty() {
                        entry.push('、');
                    }
                    entry.push_str(&list.name);
                }
            }
            let mut tracks = db.tracks(None, grouping)?;
            if grouping != Grouping::None {
                for group in
                    tracks.chunk_by_mut(|a, b| grouping.group_name(a) == grouping.group_name(b))
                {
                    let total = std::num::NonZeroUsize::new(group.len());
                    for track in group {
                        track.group_total = total;
                    }
                }
            }
            self.library = Some((
                grouping,
                tracks
                    .into_iter()
                    .map(|mut track| {
                        track.playlist_names = names.remove(&track.id).map(String::into_boxed_str);
                        track.unavailable = !std::path::Path::new(&track.path).is_file();
                        Arc::new(track)
                    })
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

    pub fn prepare_search(&mut self, playlist: Option<PlaylistId>) {
        if playlist.is_some() {
            for list in self.lists.iter() {
                SearchIndex::cached(&mut self.search, Some(list.id), &list.tracks);
            }
        } else if self.review.is_none()
            && let Some((_, tracks)) = &self.library
        {
            SearchIndex::cached(&mut self.search, None, tracks);
        }
    }

    pub fn display(&mut self, db: &Library, s: &mut Snapshot) -> Result<()> {
        let query = search_key(s.query.trim());
        let library = if s.playlist.is_none() {
            Some(self.library(db, s.grouping)?.clone())
        } else {
            None
        };
        let mut filter = |list, tracks: &TrackList| {
            SearchIndex::cached(&mut self.search, list, tracks).select(tracks, &query)
        };
        s.tree = if s.playlist.is_none() || query.is_empty() {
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
        if s.playlist.is_none()
            && let Some(review) = &self.review
        {
            s.tracks = review
                .chunk_by(|a, b| a.album == b.album)
                .filter(|g| {
                    query.is_empty()
                        || g.iter().any(|t| {
                            search_fields(t)
                                .iter()
                                .any(|field| search_key(field).contains(&query))
                        })
                })
                .flatten()
                .cloned()
                .collect();
            return Ok(());
        }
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

fn search_key(value: &str) -> String {
    let mut key = Vec::with_capacity(value.len());
    append_search_key(&mut key, value);
    String::from_utf8(key).expect("搜索键仅包含 UTF-8 字符")
}

// Qt 的不区分大小写匹配逐字符折叠，希腊字母 Σ 在词中和词尾使用相同的搜索键。
fn append_search_key(text: &mut Vec<u8>, value: &str) {
    if value.is_ascii() {
        let start = text.len();
        text.extend_from_slice(value.as_bytes());
        text[start..].make_ascii_lowercase();
        return;
    }
    let mapper = icu_casemap::CaseMapper::new();
    for c in value.chars() {
        let folded = mapper.simple_fold(c);
        text.extend_from_slice(folded.encode_utf8(&mut [0; 4]).as_bytes());
    }
}

/// 返回原文中的非重叠字节区间。简单折叠保留字符个数，但可能改变 UTF-8 字节长度。
pub fn match_ranges(text: &str, query: &str) -> Vec<std::ops::Range<usize>> {
    let query = query.trim();
    if query.is_empty() || text.is_empty() {
        return Vec::new();
    }
    let needle = search_key(query);
    let folded = search_key(text);
    let matches = folded.match_indices(&needle);
    if text.is_ascii() {
        return matches.map(|(at, m)| at..at + m.len()).collect();
    }
    let mut offsets = folded
        .char_indices()
        .zip(text.char_indices())
        .map(|((a, _), (b, _))| (a, b))
        .chain([(folded.len(), text.len())])
        .peekable();
    let mut original = |at| {
        while offsets.peek().unwrap().0 < at {
            offsets.next();
        }
        offsets.peek().unwrap().1
    };
    matches
        .map(|(at, m)| original(at)..original(at + m.len()))
        .collect()
}

fn search_fields(t: &Track) -> [&str; 4] {
    [&t.title, &t.artist, &t.album, t.file_name()]
}

struct SearchIndex {
    names: SearchKeys,
    tags: SearchKeys,
    tag_ids: Vec<[usize; 2]>,
}

/// 0xff 不可能出现在 UTF-8 查询中，匹配不能跨字段。
#[derive(Default)]
struct SearchKeys {
    text: Vec<u8>,
    ends: Vec<usize>,
}

impl SearchIndex {
    fn cached<'a>(
        cache: &'a mut HashMap<Option<PlaylistId>, Self>,
        list: Option<PlaylistId>,
        tracks: &TrackList,
    ) -> &'a Self {
        cache.entry(list).or_insert_with(|| Self::new(tracks))
    }

    fn new(tracks: &[Arc<Track>]) -> Self {
        let mut names = SearchKeys {
            ends: Vec::with_capacity(tracks.len()),
            ..Default::default()
        };
        let mut tags = SearchKeys::default();
        let mut tag_ids = Vec::with_capacity(tracks.len());
        let mut shared = HashMap::new();
        for t in tracks {
            let [title, artist, album, file] = search_fields(t);
            names.push([title, file]);
            if shared.len() >= 8192 {
                shared.clear();
            }
            tag_ids.push(
                [artist, album].map(|tag| *shared.entry(tag).or_insert_with(|| tags.push([tag]))),
            );
        }
        Self {
            names,
            tags,
            tag_ids,
        }
    }

    fn select(&self, tracks: &TrackList, query: &str) -> TrackList {
        debug_assert!(!query.is_empty());
        let finder = memchr::memmem::Finder::new(query.as_bytes());
        let mut rows = self.names.matches(&finder);
        let tags = self.tags.matches(&finder);
        for (hit, &[artist, album]) in rows.iter_mut().zip(&self.tag_ids) {
            *hit |= tags[artist] | tags[album];
        }
        if rows.iter().all(|&hit| hit) {
            return tracks.clone();
        }
        tracks
            .iter()
            .zip(rows)
            .filter(|(_, hit)| *hit)
            .map(|(track, _)| track.clone())
            .collect()
    }
}

impl SearchKeys {
    fn push<const N: usize>(&mut self, fields: [&str; N]) -> usize {
        for field in fields {
            append_search_key(&mut self.text, field);
            self.text.push(0xff);
        }
        self.ends.push(self.text.len());
        self.ends.len() - 1
    }

    fn matches(&self, finder: &memchr::memmem::Finder<'_>) -> Vec<bool> {
        let mut hits = vec![false; self.ends.len()];
        let mut offset = 0;
        let mut next = 0;
        while let Some(at) = finder.find(&self.text[offset..]) {
            let hit = offset + at;
            if hit >= self.ends[next] {
                let mut step = 1;
                while self.ends.get(next + step).is_some_and(|&end| end <= hit) {
                    next += step;
                    step *= 2;
                }
                let limit = (next + step).min(self.ends.len());
                next += 1;
                next += self.ends[next..limit].partition_point(|&end| end <= hit);
            }
            hits[next] = true;
            offset = self.ends[next];
            next += 1;
        }
        hits
    }
}

#[cfg(test)]
mod properties {
    use super::*;
    use proptest::prelude::*;

    #[test]
    fn refresh_keeps_playlist_order_and_reloads_shared_tags() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut db = Library::open(dir.path())?;
        let first = db.playlists()?[0].id;
        let empty = db.create("空")?;
        let second = db.create("倒序")?;
        let lists = db.playlists()?;
        let mut songs = ["甲", "乙"].map(|title| Track {
            path: format!("{title}.wav"),
            title: title.into(),
            ..Default::default()
        });
        db.import(Some(first), &songs)?;
        songs.reverse();
        db.import(Some(second), &songs)?;

        let mut catalog = Catalog::default();
        let mut view = Snapshot::default();
        for title in ["乙", "新标题"] {
            songs[0].title = title.into();
            db.import(None, &songs[..1])?;
            catalog.refresh(&db, &lists)?;
            for (id, expected) in [
                (first, vec!["甲", title]),
                (empty, vec![]),
                (second, vec![title, "甲"]),
            ] {
                view.playlist = Some(id);
                catalog.display(&db, &mut view)?;
                assert_eq!(
                    view.tracks
                        .iter()
                        .map(|t| t.title.as_str())
                        .collect::<Vec<_>>(),
                    expected
                );
            }
        }
        Ok(())
    }

    #[test]
    fn filtered_group_counts_include_hidden_songs() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut db = Library::open(dir.path())?;
        let songs = [
            ("a", "甲", "一"),
            ("b", "甲", "二"),
            ("c", "乙", "二"),
            ("d", "丙", "二"),
        ]
        .map(|(title, artist, album)| Track {
            title: title.into(),
            artist: artist.into(),
            album: album.into(),
            path: format!("{title}.wav"),
            ..Default::default()
        });
        db.import(None, &songs)?;
        let mut catalog = Catalog::default();
        let mut view = Snapshot {
            query: "b".into(),
            ..Default::default()
        };
        for (grouping, expected) in [
            (Grouping::Artist, Some(2)),
            (Grouping::Album, Some(3)),
            (Grouping::None, None),
        ] {
            view.grouping = grouping;
            catalog.display(&db, &mut view)?;
            assert_eq!(view.tracks.len(), 1);
            assert_eq!(view.tracks[0].group_total.map(usize::from), expected);
        }
        Ok(())
    }

    #[test]
    fn filtered_library_lists_each_membership_once_in_playlist_order() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut db = Library::open(dir.path())?;
        let first = db.playlists()?[0].id;
        db.rename(first, "乙")?;
        let second = db.create("甲")?;
        let song = Track {
            path: "one.wav".into(),
            ..Default::default()
        };
        for list in [second, first] {
            db.import(Some(list), std::slice::from_ref(&song))?;
        }
        let mut catalog = Catalog::default();
        let lists = db.playlists()?;
        let mut view = Snapshot {
            query: "one".into(),
            ..Default::default()
        };
        catalog.refresh(&db, &lists)?;
        catalog.display(&db, &mut view)?;
        assert_eq!(view.tracks[0].playlist_names.as_deref(), Some("乙、甲"));
        let id = view.tracks[0].id;
        db.remove(Some(first), &[id])?;
        db.remove(Some(second), &[id])?;
        catalog.refresh(&db, &lists)?;
        catalog.display(&db, &mut view)?;
        assert_eq!(view.tracks[0].playlist_names, None);
        Ok(())
    }

    #[test]
    fn highlights_preserve_original_offsets_after_case_folding() {
        for (text, query, expected) in [
            ("K你KkK", " k ", vec!["K", "K", "k", "K"]),
            ("Σςσ中ΣΣ", "σσ", vec!["Σς", "ΣΣ"]),
            ("🍎红红红", "红红", vec!["红红"]),
            ("abAB", "AB", vec!["ab", "AB"]),
            ("İi", "i", vec!["i"]),
            ("内容", " ", vec![]),
        ] {
            let hits: Vec<_> = match_ranges(text, query)
                .into_iter()
                .map(|range| &text[range])
                .collect();
            assert_eq!(hits, expected);
        }
    }

    #[test]
    fn searches_match_qt_simple_case_folding_in_both_views() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let mut db = Library::open(dir.path())?;
        let lists = db.playlists()?;
        let list = lists[0].id;
        db.import(
            Some(list),
            &[Track {
                path: "Ας.wav".into(),
                title: "ΟΣ".into(),
                artist: "İ".into(),
                album: "µ".into(),
                ..Default::default()
            }],
        )?;
        let mut catalog = Catalog::default();
        catalog.refresh(&db, &lists)?;
        let mut snapshot = Snapshot::default();
        for (query, matches) in [
            ("Σ", true),
            ("οσ", true),
            ("ΑΣ", true),
            ("μ", true),
            ("İ", true),
            ("i", false),
            ("ςİ", false),
            ("İμ", false),
            ("μα", false),
        ] {
            snapshot.query = query.into();
            for list in [Some(list), None] {
                snapshot.playlist = list;
                catalog.display(&db, &mut snapshot)?;
                assert_eq!(
                    snapshot.tracks.len(),
                    usize::from(matches),
                    "{list:?} {query}"
                );
            }
        }
        Ok(())
    }

    #[test]
    fn search_preserves_order_across_dense_and_sparse_hits() {
        let songs: TrackList = (0..8195)
            .map(|id| {
                Arc::new(Track {
                    id,
                    title: format!("曲目{id}").into(),
                    artist: format!("歌手{id}").into(),
                    album: if id % 3 == 0 { "合辑" } else { "歌手9" }.into(),
                    path: format!("{id}.wav"),
                    ..Default::default()
                })
            })
            .collect();
        let index = SearchIndex::new(&songs);
        for query in [
            "曲目",
            "曲目1",
            "7",
            "096.wav",
            "曲目4096",
            "歌手9",
            "合辑",
            "不存在",
        ] {
            let expected: Vec<_> = songs
                .iter()
                .filter(|t| {
                    [t.title.as_str(), &t.artist, &t.album, t.file_name()]
                        .iter()
                        .any(|field| field.contains(query))
                })
                .map(|t| t.id)
                .collect();
            let actual = index.select(&songs, query);
            assert_eq!(actual.iter().map(|t| t.id).collect::<Vec<_>>(), expected);
        }
    }

    proptest! {
        #[test]
        fn search_matches_independent_fields(
            fields in prop::collection::vec(("[aA中文ΣσςİiIßẞ0-9\\x00]{0,8}", "[aA中文0-9]{0,8}"), 0..32),
            needle in "[aA中文ΣσςİiIßẞ0-9\\x00]{1,3}"
        ) {
            let songs: TrackList = fields.into_iter().enumerate().map(|(id, (title, artist))| Track {
                id: id as i64,
                title: title.into(),
                artist: artist.into(),
                path: format!("dir/{id}.wav"),
                ..Default::default()
            }).map(Arc::new).collect();
            let q = search_key(&needle);
            let pattern = regex::RegexBuilder::new(&regex::escape(&needle))
                .case_insensitive(true).build().unwrap();
            let expected: Vec<_> = songs.iter().filter(|s| {
                [s.title.as_str(), &s.artist, &s.album, s.file_name()]
                    .iter().any(|v| pattern.is_match(v))
            }).map(|s| s.id).collect();
            let actual = SearchIndex::new(&songs).select(&songs, &q);
            prop_assert_eq!(actual.iter().map(|s| s.id).collect::<Vec<_>>(), expected);
        }
    }
}
