//! 供列表控件直接使用的可见行。选择以歌单和歌曲标识为准，折叠后不操作隐藏歌曲。
use player_core::{Command, Grouping, PlaylistId, Snapshot, Track, TrackId, clock};
use std::collections::HashSet;

#[derive(Clone, Default)]
pub struct Row {
    pub list: Option<PlaylistId>,
    pub track: Option<TrackId>,
    pub title: String,
    pub artist: String,
    pub album: String,
    pub duration: String,
    pub expanded: bool,
    pub expandable: bool,
    group: String,
}

impl Row {
    fn song(t: &Track, list: Option<PlaylistId>) -> Self {
        Self {
            list,
            track: Some(t.id),
            title: t.title.clone(),
            artist: t.artist.clone(),
            album: t.album.clone(),
            duration: if t.duration_ms == 0 {
                "--:--".into()
            } else {
                clock(t.duration_ms)
            },
            ..Default::default()
        }
    }

    pub fn play(&self) -> Option<Command> {
        let id = self.track?;
        Some(match self.list {
            Some(list) => Command::PlayIn(list, id),
            None => Command::Play(id),
        })
    }
}

#[derive(Default)]
pub struct Library {
    pub rows: Vec<Row>,
    expanded: HashSet<PlaylistId>,
    playing: Option<(PlaylistId, TrackId)>,
    collapsed: HashSet<String>,
    selected: HashSet<TrackId>,
    anchor: Option<TrackId>,
    source: Option<PlaylistId>,
    grouping: Grouping,
    searching: bool,
    search_collapsed: HashSet<PlaylistId>,
}

impl Library {
    pub fn rebuild(&mut self, state: &Snapshot) {
        self.rows.clear();
        let playing = state.playing_list.zip(state.current.as_ref().map(|t| t.id));
        if self.playing != playing {
            if let Some((list, _)) = playing {
                self.expanded.insert(list);
                self.search_collapsed.remove(&list);
            }
            self.playing = playing;
        }
        if self.grouping != state.grouping {
            self.collapsed.clear();
            self.grouping = state.grouping;
        }
        self.searching = !state.query.is_empty();
        if !self.searching {
            self.search_collapsed.clear();
        }
        if self.source.is_some() != state.playlist.is_some()
            || self
                .source
                .is_some_and(|id| !state.playlists.iter().any(|p| p.id == id))
        {
            self.clear();
            self.source = state.playlist;
        }
        if state.playlist.is_some() {
            for branch in state.tree.iter() {
                if self.searching && branch.tracks.is_empty() {
                    continue;
                }
                let expanded = if self.searching {
                    !self.search_collapsed.contains(&branch.id)
                } else {
                    self.expanded.contains(&branch.id)
                };
                self.rows.push(Row {
                    list: Some(branch.id),
                    title: format!("{} [{}]", branch.name, branch.total),
                    expanded,
                    expandable: !branch.tracks.is_empty(),
                    ..Default::default()
                });
                if expanded {
                    self.rows
                        .extend(branch.tracks.iter().map(|t| Row::song(t, Some(branch.id))));
                }
            }
        } else if state.grouping == Grouping::None {
            self.rows
                .extend(state.tracks.iter().map(|t| Row::song(t, None)));
        } else {
            // 核心已按 Qt 的数字排序和语言规则排列分组，保留播放队列的顺序。
            let (key, unknown): (fn(&Track) -> &str, &str) = match state.grouping {
                Grouping::Artist => (|t| t.artist.trim(), "未知歌手"),
                Grouping::Album => (|t| t.album.trim(), "未知专辑"),
                Grouping::None => unreachable!(),
            };
            for tracks in state.tracks.chunk_by(|a, b| key(a) == key(b)) {
                let name = match key(&tracks[0]) {
                    "" => unknown,
                    value => value,
                };
                let expanded = !self.collapsed.contains(name);
                self.rows.push(Row {
                    title: format!("{name} [{}]", tracks.len()),
                    group: name.into(),
                    expanded,
                    expandable: true,
                    ..Default::default()
                });
                if expanded {
                    self.rows.extend(tracks.iter().map(|t| Row::song(t, None)));
                }
            }
        }
        self.selected = self.selection().into_iter().collect();
    }

    pub fn toggle(&mut self, index: usize, state: &Snapshot) {
        let Some(row) = self.rows.get(index).filter(|r| r.expandable) else {
            return;
        };
        if let Some(list) = row.list {
            if self.searching {
                toggle(&mut self.search_collapsed, list)
            } else {
                toggle(&mut self.expanded, list)
            }
        } else {
            toggle(&mut self.collapsed, row.group.clone())
        }
        self.rebuild(state);
    }

    pub fn source(&self) -> Option<PlaylistId> {
        self.source
    }

    pub fn selected(&self, index: usize) -> bool {
        self.rows.get(index).is_some_and(|r| {
            r.list == self.source && r.track.is_some_and(|id| self.selected.contains(&id))
        })
    }

    pub fn select(&mut self, index: usize, ctrl: bool, shift: bool) {
        let Some(row) = self.rows.get(index) else {
            return;
        };
        let (list, track) = (row.list, row.track);
        if list != self.source || track.is_none() {
            self.clear();
            self.source = list;
        }
        let Some(id) = track else { return };
        if !ctrl {
            self.selected.clear();
        }
        if shift
            && let Some(start) = self
                .rows
                .iter()
                .position(|r| r.list == list && r.track == self.anchor && r.track.is_some())
        {
            self.selected.extend(
                self.rows[start.min(index)..=start.max(index)]
                    .iter()
                    .filter(|r| r.list == list)
                    .filter_map(|r| r.track),
            );
        } else {
            self.anchor = Some(id);
            toggle(&mut self.selected, id);
        }
    }

    pub fn clear(&mut self) {
        self.selected.clear();
        self.anchor = None;
    }
    pub fn select_all(&mut self) {
        self.selected = self
            .rows
            .iter()
            .filter(|r| r.list == self.source)
            .filter_map(|r| r.track)
            .collect();
    }
    pub fn selection(&self) -> Vec<TrackId> {
        self.rows
            .iter()
            .filter(|r| r.list == self.source)
            .filter_map(|r| r.track)
            .filter(|id| self.selected.contains(id))
            .collect()
    }

    pub fn reorder(&self, from: usize, to: usize, after: bool) -> Option<Command> {
        let source = self.rows.get(from)?;
        let target = self.rows.get(to)?;
        let list = target.list?;
        let ids = if self.selected(from) {
            self.selection()
        } else {
            vec![source.track?]
        };
        let before = match target.track {
            None => None,
            Some(_) if after => self
                .rows
                .get(to + 1)
                .filter(|r| r.list == target.list)
                .and_then(|r| r.track),
            id => id,
        };
        if source.list == target.list && before.is_some_and(|id| ids.contains(&id)) {
            return None;
        }
        Some(Command::MoveTo(list, ids, before))
    }
}

fn toggle<T: Eq + std::hash::Hash>(set: &mut HashSet<T>, key: T) {
    if !set.remove(&key) {
        set.insert(key);
    }
}

/// 歌单菜单只携带打开时的标识，切歌不改变操作对象。
#[derive(Clone, Debug)]
pub enum Choice {
    Send(Command),
    Files,
    Folder,
    Edit(Option<PlaylistId>),
    Confirm(String, Command),
}

#[derive(Clone, Copy, Debug)]
pub enum Menu {
    Theme,
    Import,
    Mode,
    Context(Option<usize>),
}

pub type Entries = Vec<(String, Choice)>;

impl Library {
    pub fn menu(&self, state: &Snapshot, menu: Menu) -> Entries {
        use Choice::*;
        use player_core::{Mode, Theme};
        let files = || vec![("添加文件…".into(), Files), ("添加文件夹…".into(), Folder)];
        let check = |text: &str, active| {
            if active {
                format!("✓  {text}")
            } else {
                format!("     {text}")
            }
        };
        let row = match menu {
            Menu::Theme => {
                return [Theme::Light, Theme::Dark, Theme::Xp, Theme::Mac]
                    .into_iter()
                    .map(|t| {
                        (
                            check(t.label(), state.theme == t),
                            Send(Command::SetTheme(t)),
                        )
                    })
                    .collect();
            }
            Menu::Mode => {
                return [
                    Mode::ListLoop,
                    Mode::SingleLoop,
                    Mode::Shuffle,
                    Mode::Sequential,
                ]
                .into_iter()
                .map(|m| (check(m.label(), state.mode == m), Send(Command::SetMode(m))))
                .collect();
            }
            Menu::Import => return files(),
            Menu::Context(i) => i.and_then(|i| self.rows.get(i)),
        };
        let mut entries = Vec::new();
        if let Some(r) = row
            && r.track.is_some()
        {
            let ids = self.selection();
            for list in state.playlists.iter().filter(|p| Some(p.id) != r.list) {
                entries.push((
                    format!("添加到歌单 · {}", list.name),
                    Send(Command::AddTo(list.id, ids.clone())),
                ));
                if r.list.is_some() {
                    entries.push((
                        format!("移动到歌单 · {}", list.name),
                        Send(Command::MoveTo(list.id, ids.clone(), None)),
                    ));
                }
            }
            let remove = if r.list.is_some() {
                "从歌单移除"
            } else {
                "从音乐库删除"
            };
            entries.push((
                remove.into(),
                Confirm(
                    format!("确认{remove} {} 首歌曲", ids.len()),
                    Command::Remove(ids),
                ),
            ));
            if r.list.is_some() {
                return entries;
            }
        } else if let Some(id) = row.and_then(|r| r.list) {
            entries = files();
            entries.push(("排序歌单".into(), Send(Command::Sort)));
            entries.push(("重命名".into(), Edit(Some(id))));
            if state.playlists.len() > 1 {
                entries.push((
                    "删除歌单".into(),
                    Confirm("确认删除该歌单".into(), Command::Delete(id)),
                ));
            }
        }
        if state.playlist.is_some() {
            entries.push(("新建歌单".into(), Edit(None)));
        } else {
            for (name, group) in [
                ("不分组", Grouping::None),
                ("按歌手", Grouping::Artist),
                ("按专辑", Grouping::Album),
            ] {
                entries.push((
                    check(name, state.grouping == group),
                    Send(Command::Group(group)),
                ));
            }
            entries.push(("重新读取歌曲信息".into(), Send(Command::RescanLibrary)));
        }
        entries.push((
            "清理失效文件".into(),
            Confirm("确认清理失效文件".into(), Command::Cleanup),
        ));
        entries
    }

    pub fn empty_hint(&self, state: &Snapshot) -> Option<&'static str> {
        if !state.query.is_empty() {
            return self.rows.is_empty().then_some("没有匹配的歌曲");
        }
        if state.playlist.is_some() {
            state
                .tree
                .iter()
                .all(|p| p.total == 0)
                .then_some("歌单还是空的，添加或拖入音乐后会显示在这里")
        } else {
            self.rows
                .is_empty()
                .then_some("音乐库还是空的，添加音乐后会显示在这里")
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use player_core::{Branch, Playlist};
    use std::sync::Arc;

    fn snapshot() -> Snapshot {
        let tracks = (1..=3)
            .map(|id| Track {
                id,
                ..Default::default()
            })
            .collect::<Vec<_>>();
        let lists = vec![
            Playlist {
                id: 1,
                name: "甲".into(),
            },
            Playlist {
                id: 2,
                name: "乙".into(),
            },
        ];
        let tree = lists
            .iter()
            .map(|p| Branch {
                id: p.id,
                name: p.name.clone(),
                total: 3,
                tracks: tracks.iter().cloned().map(Arc::new).collect(),
            })
            .collect();
        Snapshot {
            playlist: Some(1),
            tree: Arc::new(tree),
            playlists: Arc::new(lists),
            ..Default::default()
        }
    }

    #[test]
    fn restore_expands_only_the_playing_list_and_respects_manual_collapse() {
        let mut state = snapshot();
        state.current = Some(state.tree[1].tracks[0].as_ref().clone());
        state.playing_list = Some(2);
        let mut lib = Library::default();
        lib.rebuild(&state);
        assert!(!lib.rows[0].expanded);
        assert!(lib.rows[1].expanded);
        lib.toggle(1, &state);
        lib.rebuild(&state);
        assert!(!lib.rows[1].expanded);
        state.current = Some(state.tree[1].tracks[1].as_ref().clone());
        lib.rebuild(&state);
        assert!(lib.rows[1].expanded);
    }

    #[test]
    fn range_selection_is_scoped_to_visible_branch() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.rebuild(&state);
        assert_eq!(lib.rows.len(), 2);
        lib.toggle(1, &state);
        lib.toggle(0, &state);
        lib.select(1, false, false);
        lib.select(3, false, true);
        assert_eq!(lib.selection(), [1, 2, 3]);
        assert!(!lib.selected(5));
        lib.select(2, true, false);
        assert_eq!(lib.selection(), [1, 3]);
        lib.toggle(0, &state);
        assert!(lib.selection().is_empty());
    }

    #[test]
    fn search_expansion_does_not_overwrite_normal_expansion() {
        let mut state = snapshot();
        let mut lib = Library::default();
        lib.rebuild(&state);
        lib.toggle(0, &state);
        state.query = "甲".into();
        lib.rebuild(&state);
        assert_eq!(lib.rows.len(), 8);
        lib.toggle(0, &state);
        state.query.clear();
        lib.rebuild(&state);
        assert!(lib.rows[0].expanded);
        assert!(!lib.rows[4].expanded);
        assert!(matches!(lib.reorder(1,4,false),Some(Command::MoveTo(2,ids,None)) if ids==[1]));
    }
}
