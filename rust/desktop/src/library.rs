//! 供列表控件直接使用的可见行。选择以歌单和歌曲标识为准，折叠后不操作隐藏歌曲。
use player_core::{Command, Grouping, PlaylistId, Snapshot, Track, TrackId, TrackList, clock};
use std::{collections::HashSet, ops::Range, rc::Rc, sync::Arc};

#[derive(Clone, Default, PartialEq)]
pub struct Row {
    pub list: Option<PlaylistId>,
    content: RowContent,
    pub striped: bool,
    pub expanded: bool,
    pub expandable: bool,
}

#[derive(Clone, Default)]
enum RowContent {
    #[default]
    Empty,
    Song(Rc<TrackList>, usize),
    Header(Rc<Header>),
}

impl PartialEq for RowContent {
    fn eq(&self, other: &Self) -> bool {
        match (self, other) {
            (Self::Empty, Self::Empty) => true,
            (Self::Song(a, i), Self::Song(b, j)) => a[*i] == b[*j],
            (Self::Header(a), Self::Header(b)) => a == b,
            _ => false,
        }
    }
}

#[derive(PartialEq)]
struct Header {
    title: String,
    group: Option<(TrackId, String)>,
}

impl Row {
    fn songs(
        tracks: &Rc<TrackList>,
        range: Range<usize>,
        list: Option<PlaylistId>,
    ) -> impl Iterator<Item = Self> {
        range.enumerate().map(move |(i, index)| Self {
            list,
            content: RowContent::Song(tracks.clone(), index),
            striped: i % 2 == 1,
            ..Default::default()
        })
    }

    fn track(&self) -> Option<&Track> {
        match &self.content {
            RowContent::Song(tracks, index) => Some(&tracks[*index]),
            _ => None,
        }
    }

    fn group(&self) -> Option<&(TrackId, String)> {
        match &self.content {
            RowContent::Header(header) => header.group.as_ref(),
            _ => None,
        }
    }

    pub fn id(&self) -> Option<TrackId> {
        self.track().map(|song| song.id)
    }

    fn target(&self) -> Option<Target> {
        self.id()
            .map(Target::Track)
            .or_else(|| self.list.map(|_| Target::Playlist))
            .or_else(|| self.group().map(|(first, _)| Target::Group(*first)))
    }

    pub fn title(&self) -> &str {
        match &self.content {
            RowContent::Song(tracks, index) => &tracks[*index].title,
            RowContent::Header(header) => &header.title,
            RowContent::Empty => "",
        }
    }

    pub fn group_name(&self) -> Option<&str> {
        self.group().map(|(_, name)| name.as_str())
    }

    pub fn artist(&self) -> &str {
        self.track().map_or("", |song| &song.artist)
    }

    pub fn album(&self) -> &str {
        self.track().map_or("", |song| &song.album)
    }

    pub fn duration(&self) -> String {
        match self.track() {
            None => String::new(),
            Some(song) if song.unavailable => "失效".into(),
            Some(song) if song.duration_ms == 0 => "--:--".into(),
            Some(song) => clock(song.duration_ms),
        }
    }

    pub fn tooltip(&self) -> Option<String> {
        let song = self.track()?;
        let mut text = song.path.clone();
        for (label, value) in [
            ("标题", &song.title),
            ("歌手", &song.artist),
            ("专辑", &song.album),
        ] {
            if !value.is_empty() {
                text.push('\n');
                text.push_str(label);
                text.push('：');
                text.push_str(value);
            }
        }
        if self.list.is_none() {
            if let Some(names) = &song.playlist_names {
                text.push_str("\n所在歌单：");
                text.push_str(names);
            } else {
                text.push_str("\n未加入歌单");
            }
            if song.unavailable {
                text.push_str("\n文件不存在或无法访问");
            }
        }
        Some(text)
    }

    pub fn is_current(&self, state: &Snapshot) -> bool {
        (self.list.is_none() || self.list == state.playing_list)
            && state
                .current
                .as_ref()
                .is_some_and(|t| Some(t.id) == self.id())
    }

    pub fn play(&self) -> Option<Command> {
        let id = self.id()?;
        Some(match self.list {
            Some(list) => Command::PlayIn(list, id),
            None => Command::Play(id),
        })
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Target {
    Playlist,
    Group(TrackId),
    Track(TrackId),
}

#[derive(Clone, Copy)]
pub enum ListKey {
    PageUp(f32),
    PageDown(f32),
    Up,
    Down,
    Home,
    End,
}

#[derive(Clone, Copy)]
struct Cursor {
    target: Target,
    index: Option<usize>,
}

#[derive(Default)]
pub struct Library {
    pub rows: Rc<Vec<Row>>,
    expanded: HashSet<PlaylistId>,
    playing: Option<(PlaylistId, TrackId)>,
    collapsed: HashSet<String>,
    selected: HashSet<TrackId>,
    anchor: Option<Target>,
    cursor: Option<Cursor>,
    source: Option<PlaylistId>,
    grouping: Grouping,
    searching: bool,
    search_collapsed: HashSet<PlaylistId>,
}

#[derive(Default)]
pub struct RowUpdate {
    pub rebuilt: bool,
    pub reveal: Option<usize>,
}

impl Library {
    /// 切歌只在需要展开隐藏分支时改变行结构。返回值用于判断是否替换列表模型。
    pub fn sync(&mut self, previous: Option<&Snapshot>, state: &Snapshot) -> RowUpdate {
        let rebuilt = self.prepare(previous, state);
        if rebuilt {
            self.rebuild(state);
        }
        let reveal = previous
            .filter(|old| state.reveal_current(old))
            .and_then(|_| self.current_index(state));
        if let Some(i) = reveal {
            self.select(i, false, false);
        }
        RowUpdate { rebuilt, reveal }
    }

    fn prepare(&mut self, previous: Option<&Snapshot>, state: &Snapshot) -> bool {
        if previous.is_some_and(|old| old.query != state.query) {
            self.search_collapsed.clear();
        }
        if let Some(transfer) = previous.and_then(|old| state.new_transfer(old)) {
            self.source = Some(transfer.destination);
            self.selected = transfer.ids.iter().copied().collect();
            self.anchor = transfer.ids.first().copied().map(Target::Track);
            self.cursor = self.anchor.map(|target| Cursor {
                target,
                index: None,
            });
        }
        let locate = previous.is_some_and(|old| old.locate_request != state.locate_request);
        let expanded = self.follow_playback(state, locate);
        let changed = previous.is_none_or(|old| {
            old.playlist.is_some() != state.playlist.is_some()
                || old.grouping != state.grouping
                || old.query != state.query
                || if state.playlist.is_some() {
                    !Arc::ptr_eq(&old.tree, &state.tree)
                } else {
                    !Arc::ptr_eq(&old.tracks, &state.tracks)
                }
        });
        changed || expanded
    }

    fn follow_playback(&mut self, state: &Snapshot, locate: bool) -> bool {
        let playing = state.playing_list.zip(state.current.as_ref().map(|t| t.id));
        if !locate && self.playing == playing {
            return false;
        }
        self.playing = playing;
        if locate
            && state.playlist.is_none()
            && let Some(track) = &state.current
        {
            return self.collapsed.remove(state.grouping.group_name(track));
        }
        let Some((list, _)) = playing else {
            return false;
        };
        let opened = self.expanded.insert(list);
        let revealed = self.search_collapsed.remove(&list);
        state.playlist.is_some()
            && if state.query.is_empty() {
                opened
            } else {
                revealed
            }
    }

    fn rebuild(&mut self, state: &Snapshot) {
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
        let mut rows = Vec::new();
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
                rows.push(Row {
                    list: Some(branch.id),
                    content: RowContent::Header(Rc::new(Header {
                        title: format!("{} [{}]", branch.name, branch.total),
                        group: None,
                    })),
                    expanded,
                    expandable: !branch.tracks.is_empty(),
                    ..Default::default()
                });
                if expanded {
                    let tracks = Rc::new(branch.tracks.clone());
                    rows.extend(Row::songs(&tracks, 0..tracks.len(), Some(branch.id)));
                }
            }
        } else if state.grouping == Grouping::None {
            let tracks = Rc::new(state.tracks.clone());
            rows.extend(Row::songs(&tracks, 0..tracks.len(), None));
        } else {
            // 核心已按 Qt 的数字排序和语言规则排列分组，保留播放队列的顺序。
            let grouping = state.grouping;
            let library = Rc::new(state.tracks.clone());
            let mut start = 0;
            for tracks in state
                .tracks
                .chunk_by(|a, b| grouping.group_name(a) == grouping.group_name(b))
            {
                let name = grouping.group_name(&tracks[0]);
                let expanded = !self.collapsed.contains(name);
                let total = tracks[0].group_total.map_or(tracks.len(), usize::from);
                rows.push(Row {
                    content: RowContent::Header(Rc::new(Header {
                        title: format!("{name} [{total}]"),
                        group: Some((tracks[0].id, name.into())),
                    })),
                    expanded,
                    expandable: true,
                    ..Default::default()
                });
                let end = start + tracks.len();
                if expanded {
                    rows.extend(Row::songs(&library, start..end, None));
                }
                start = end;
            }
        }
        self.rows = Rc::new(rows);
        if !self.searching && !self.selected.is_empty() {
            let tracks = match self.source {
                Some(source) => state
                    .tree
                    .iter()
                    .find(|branch| branch.id == source)
                    .map_or(&[][..], |branch| branch.tracks.as_ref()),
                None => state.tracks.as_ref(),
            };
            self.selected = tracks
                .iter()
                .map(|track| track.id)
                .filter(|id| self.selected.contains(id))
                .collect();
            let retained = |target: &Target| match target {
                Target::Playlist | Target::Group(_) => true,
                Target::Track(id) => self.selected.contains(id),
            };
            self.cursor = self.cursor.filter(|c| retained(&c.target));
            self.anchor = self.anchor.filter(retained);
        }
        if let Some(cursor) = self.cursor {
            self.cursor = Some(Cursor {
                index: self.visible_index(cursor.target),
                ..cursor
            });
        }
    }

    fn visible_index(&self, target: Target) -> Option<usize> {
        self.rows
            .iter()
            .position(|row| row.list == self.source && row.target() == Some(target))
    }

    pub fn current_index(&self, state: &Snapshot) -> Option<usize> {
        state.current.as_ref()?;
        self.rows.iter().position(|row| row.is_current(state))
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
        } else if let Some((_, name)) = row.group() {
            toggle(&mut self.collapsed, name.clone())
        }
        self.rebuild(state);
    }

    pub fn source(&self) -> Option<PlaylistId> {
        self.source
    }

    pub fn drop_target(&self, index: Option<usize>) -> Option<PlaylistId> {
        index
            .and_then(|i| self.rows.get(i))
            .and_then(|r| r.list)
            .or(self.source)
    }

    pub fn selected(&self, index: usize) -> bool {
        self.rows.get(index).is_some_and(|r| {
            r.list == self.source
                && match r.target() {
                    Some(Target::Track(id)) => self.selected.contains(&id),
                    Some(Target::Playlist) => {
                        self.focused_header() == Some(index)
                            || self.anchor == Some(Target::Playlist)
                    }
                    Some(Target::Group(_)) => self.focused_header() == Some(index),
                    None => false,
                }
        })
    }

    pub fn focused_header(&self) -> Option<usize> {
        self.cursor
            .filter(|c| !matches!(c.target, Target::Track(_)))?
            .index
    }

    pub fn select(&mut self, index: usize, ctrl: bool, shift: bool) {
        let Some(row) = self.rows.get(index) else {
            return;
        };
        let (list, target) = (row.list, row.target());
        if list != self.source || target.is_none() {
            self.clear();
            self.source = list;
        }
        let Some(target) = target else { return };
        self.cursor = Some(Cursor {
            target,
            index: Some(index),
        });
        if !ctrl || !matches!(target, Target::Track(_)) {
            self.selected.clear();
        }
        if shift && let Some(start) = self.anchor.and_then(|a| self.visible_index(a)) {
            self.selected.extend(
                self.rows[start.min(index)..=start.max(index)]
                    .iter()
                    .filter(|r| r.list == list)
                    .filter_map(|r| r.id()),
            );
        } else {
            self.anchor = Some(target);
            if let Target::Track(id) = target {
                toggle(&mut self.selected, id);
            }
        }
    }

    /// 搜索回车时选中第一首匹配歌曲，包括折叠分组内的首曲。
    pub fn select_first(&mut self, state: &Snapshot) -> Option<usize> {
        let first = self
            .rows
            .iter()
            .position(|row| row.expandable || row.id().is_some())?;
        if self.rows[first].expandable && !self.rows[first].expanded {
            self.toggle(first, state);
        }
        let index = self.rows.iter().position(|row| row.id().is_some())?;
        self.select(index, false, false);
        Some(index)
    }

    /// 光标跟随方向键，Shift 扩选时起点不动。扩选不跨歌单，也不选中分组标题。
    pub fn navigate(&mut self, key: ListKey, extend: bool) -> Option<usize> {
        let cursor = self.cursor.and_then(|c| c.index);
        let edge = matches!(key, ListKey::Home | ListKey::End);
        let eligible = |row: &Row| {
            let same_list = cursor.is_some() && row.list == self.source;
            let focusable = match row.target() {
                Some(Target::Track(_)) => true,
                Some(Target::Playlist) => edge || same_list,
                Some(Target::Group(_)) => !extend,
                None => false,
            };
            focusable && (!extend || cursor.is_none() || same_list)
        };
        let index = match (key, cursor) {
            (ListKey::End, _) => self.rows.iter().rposition(eligible)?,
            (ListKey::Home, _) | (_, None) => self.rows.iter().position(eligible)?,
            (ListKey::PageUp(rows), Some(i)) => {
                let start = i.saturating_sub((rows.ceil() as usize).max(1));
                start + self.rows[start..i].iter().position(eligible)?
            }
            (ListKey::PageDown(rows), Some(i)) => {
                let end = i
                    .saturating_add((rows as usize).max(1))
                    .min(self.rows.len() - 1);
                i + 1 + self.rows[i + 1..=end].iter().rposition(eligible)?
            }
            (ListKey::Up, Some(i)) => self.rows[..i].iter().rposition(eligible)?,
            (ListKey::Down, Some(i)) => i + 1 + self.rows[i + 1..].iter().position(eligible)?,
        };
        self.select(index, false, extend);
        Some(index)
    }

    pub fn play_selected(&self) -> Option<Command> {
        let index = self
            .cursor
            .and_then(|c| c.index)
            .filter(|&i| self.selected(i))
            .or_else(|| (0..self.rows.len()).find(|&i| self.selected(i)))?;
        self.rows[index].play()
    }

    pub fn clear(&mut self) {
        self.cursor = None;
        self.selected.clear();
        self.anchor = None;
    }
    pub fn select_all(&mut self) {
        self.selected = self
            .rows
            .iter()
            .filter(|r| r.list == self.source)
            .filter_map(|r| r.id())
            .collect();
    }
    pub fn selection(&self) -> Vec<TrackId> {
        self.rows
            .iter()
            .filter(|r| r.list == self.source)
            .filter_map(|r| r.id())
            .filter(|id| self.selected.contains(id))
            .collect()
    }

    pub fn remove_selected(&self, state: &Snapshot) -> Option<Choice> {
        if state.review || self.source.is_some() != state.playlist.is_some() {
            return None;
        }
        let ids = self.selection();
        (!ids.is_empty()).then(|| Choice::remove(self.source, ids))
    }

    pub fn reorder(&self, from: usize, to: usize, after: bool) -> Option<Command> {
        let source = self.rows.get(from)?;
        let target = self.rows.get(to)?;
        let list = target.list?;
        let id = source.id()?;
        let ids = if self.selected(from) {
            self.selection()
        } else {
            vec![id]
        };
        let before = match target.id() {
            None => None,
            Some(_) if after => self
                .rows
                .get(to + 1)
                .filter(|r| r.list == target.list)
                .and_then(|r| r.id()),
            id => id,
        };
        if source.list == target.list && before.is_some_and(|id| ids.contains(&id)) {
            return None;
        }
        Some(Command::MoveTo {
            from: source.list?,
            to: list,
            ids,
            before,
        })
    }
}

fn toggle<T: Eq + std::hash::Hash>(set: &mut HashSet<T>, key: T) {
    if !set.remove(&key) {
        set.insert(key);
    }
}

pub fn cleanup_prompt(old: Option<&Snapshot>, state: &Snapshot) -> Option<(String, Command)> {
    let preview = state.cleanup.as_ref()?;
    if old.and_then(|s| s.cleanup.as_ref()) == Some(preview) {
        return None;
    }
    Some((preview.message.clone(), Command::ConfirmCleanup(preview.id)))
}

/// 歌单菜单只携带打开时的标识，切歌不改变操作对象。
#[derive(Clone, Debug)]
pub enum Choice {
    Submenu(Entries),
    Disabled,
    Separator,
    Send(Command),
    Files(Option<PlaylistId>),
    Folder(Option<PlaylistId>),
    Edit(Option<PlaylistId>),
    Confirm(String, Command),
}

impl Choice {
    fn remove(source: Option<PlaylistId>, ids: Vec<TrackId>) -> Self {
        let count = ids.len();
        let command = Command::Remove(source, ids);
        if source.is_some() {
            Self::Send(command)
        } else {
            Self::Confirm(
                format!(
                    "从音乐库移除所选的 {count} 首歌曲？\n这些歌曲也会从所有歌单中移除，磁盘文件会保留。"
                ),
                command,
            )
        }
    }

    pub fn enabled(&self) -> bool {
        match self {
            Self::Disabled | Self::Separator => false,
            Self::Submenu(entries) => !entries.is_empty(),
            _ => true,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub enum Menu {
    Theme,
    Import,
    Mode,
    Context(Option<usize>),
}

pub type Entries = Vec<(String, Choice)>;

pub fn playlist_name(state: &Snapshot, id: Option<PlaylistId>) -> &str {
    state
        .playlists
        .iter()
        .find(|p| Some(p.id) == id)
        .map_or("新建歌单", |p| p.name.as_str())
}

pub fn is_information(entries: &Entries) -> bool {
    !entries.is_empty()
        && entries
            .iter()
            .all(|(_, choice)| matches!(choice, Choice::Disabled))
}

pub fn confirmation_action(command: &Command) -> Option<&'static str> {
    match command {
        Command::ConfirmCleanup(_) | Command::Remove(..) => Some("移除"),
        Command::Delete(_) => Some("删除"),
        Command::Merge { .. } => Some("合并"),
        _ => None,
    }
}

pub fn confirmation(entries: &Entries) -> Option<&'static str> {
    match entries.as_slice() {
        [(_, Choice::Send(command))] => confirmation_action(command),
        _ => None,
    }
}

fn maintenance(selected: Vec<TrackId>) -> Choice {
    use Choice::Send;
    let mut items = Vec::new();
    if !selected.is_empty() {
        items.push(("更新所选歌曲信息".into(), Send(Command::Rescan(selected))));
    }
    items.push(("更新全部歌曲信息".into(), Send(Command::RescanLibrary)));
    items.push((
        "清理失效歌曲".into(),
        Send(Command::PreviewCleanup(player_core::CleanupScope::Library)),
    ));
    Choice::Submenu(items)
}

fn library_tools(state: &Snapshot, selected: Vec<TrackId>) -> Entries {
    use Choice::{Send, Submenu};
    use player_core::Normalization::*;
    let modes = [("关闭", Off), ("单曲均衡", Track), ("专辑均衡", Album)]
        .into_iter()
        .map(|(name, mode)| {
            let mark = if state.normalization == mode {
                "✓"
            } else {
                "　"
            };
            (format!("{mark}  {name}"), Send(Command::Normalize(mode)))
        })
        .collect();
    let mut entries = vec![("响度均衡".into(), Submenu(modes))];
    if !state.review {
        entries.push((String::new(), Choice::Separator));
        entries.push(("刷新音乐库 (F5)".into(), Send(Command::RefreshFolders)));
        entries.push(("音乐库维护".into(), maintenance(selected)));
    }
    if let Some((done, total)) = state.analysis_progress {
        entries.push((
            format!("取消分析 {done}/{total}"),
            Send(Command::CancelAnalysis),
        ));
    } else if state.review {
        entries.push(("返回音乐库".into(), Send(Command::Review(false))));
    } else {
        if state.duplicate_groups > 0 {
            entries.push((
                format!("查看重复歌曲 · {} 组", state.duplicate_groups),
                Send(Command::Review(true)),
            ));
        }
        entries.push(("智能去重".into(), Send(Command::Analyze)));
    }
    entries
}

fn review_menu(state: &Snapshot, selected: Option<TrackId>) -> Entries {
    use Choice::*;
    let mut entries = vec![];
    if let Some(t) = state.tracks.iter().find(|t| Some(t.id) == selected)
        && let Some(review) = &t.review
    {
        entries.push(("试听此版".into(), Send(Command::Play(t.id))));
        let details = review
            .quality
            .iter()
            .map(|field| (field.clone(), Disabled))
            .collect();
        entries.push(("音质信息".into(), Submenu(details)));
        for other in state
            .tracks
            .iter()
            .filter(|u| u.id != t.id && u.album == t.album)
        {
            let Some(version) = &other.review else {
                continue;
            };
            entries.push((
                format!("保留此版，合并版本 {}", version.number),
                Confirm(
                    format!(
                        "保留 {}\n合并 {} 的歌单引用？原文件均保留。",
                        t.path, other.path
                    ),
                    Command::Merge {
                        keep: t.id,
                        remove: other.id,
                    },
                ),
            ));
        }
        entries.push((String::new(), Separator));
    }
    entries.extend(library_tools(state, Vec::new()));
    entries
}

impl Library {
    pub fn menu(&self, state: &Snapshot, menu: Menu) -> Entries {
        use Choice::*;
        use player_core::{Mode, Theme};
        let check = |text: &str, active| {
            if active {
                format!("✓  {text}")
            } else {
                format!("     {text}")
            }
        };
        let files = |list: Option<PlaylistId>| {
            let action = |pick: fn(Option<PlaylistId>) -> Choice| {
                if !matches!(menu, Menu::Import) || list.is_none() || state.playlists.len() < 2 {
                    return pick(list);
                }
                Submenu(
                    state
                        .playlists
                        .iter()
                        .map(|p| (check(&p.name, list == Some(p.id)), pick(Some(p.id))))
                        .collect(),
                )
            };
            vec![
                ("添加文件".into(), action(Files)),
                ("添加文件夹".into(), action(Folder)),
            ]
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
            Menu::Import => return files(state.playlist),
            Menu::Context(i) => i.and_then(|i| self.rows.get(i)),
        };
        if state.review {
            return review_menu(state, row.and_then(Row::id));
        }
        let mut entries = Vec::new();
        let mut selected = Vec::new();
        if let Some(r) = row
            && let Some(track) = r.id()
            && let Some(play) = r.play()
        {
            entries.push(("播放".into(), Send(play)));
            let ids = if r.list == self.source && self.selected.contains(&track) {
                self.selection()
            } else {
                vec![track]
            };
            let targets = || state.playlists.iter().filter(|p| Some(p.id) != r.list);
            let copy = targets()
                .map(|list| {
                    (
                        list.name.clone(),
                        Send(Command::AddTo(list.id, ids.clone())),
                    )
                })
                .collect();
            entries.push(("添加到歌单".into(), Submenu(copy)));
            if let Some(from) = r.list {
                let moves = targets()
                    .map(|list| {
                        (
                            list.name.clone(),
                            Send(Command::MoveTo {
                                from,
                                to: list.id,
                                ids: ids.clone(),
                                before: None,
                            }),
                        )
                    })
                    .collect();
                entries.push(("移动到歌单".into(), Submenu(moves)));
                entries.push(("更新歌曲信息".into(), Send(Command::Rescan(ids.clone()))));
                entries.push((String::new(), Separator));
            } else {
                selected = ids.clone();
            }
            let remove = if r.list.is_some() {
                "从歌单移除"
            } else {
                "从音乐库移除"
            };
            entries.push((remove.into(), Choice::remove(r.list, ids)));
            if r.list.is_some() {
                return entries;
            }
            entries.push((String::new(), Separator));
        } else if let Some(id) = row.and_then(|r| r.list) {
            entries = files(Some(id));
            entries.push(("按歌名排序".into(), Send(Command::Sort(id))));
            entries.push((String::new(), Separator));
            entries.push(("重命名".into(), Edit(Some(id))));
            if state.playlists.len() > 1 {
                entries.push((
                    "删除歌单".into(),
                    Confirm(
                        format!(
                            "确定要删除歌单“{}”吗？此操作无法撤销，音乐文件不会被删除。",
                            playlist_name(state, Some(id))
                        ),
                        Command::Delete(id),
                    ),
                ));
            } else {
                entries.push(("删除歌单（至少保留一个）".into(), Disabled));
            }
            entries.push((String::new(), Separator));
        }
        if state.playlist.is_some() {
            entries.push(("新建歌单".into(), Edit(None)));
            entries.push((
                "清理失效歌曲".into(),
                Send(Command::PreviewCleanup(
                    player_core::CleanupScope::Playlists,
                )),
            ));
        } else {
            let grouping = [
                ("不分组", Grouping::None),
                ("按歌手", Grouping::Artist),
                ("按专辑", Grouping::Album),
            ]
            .into_iter()
            .map(|(name, group)| {
                (
                    check(name, state.grouping == group),
                    Send(Command::Group(group)),
                )
            })
            .collect();
            entries.push(("分组方式".into(), Submenu(grouping)));
            entries.extend(library_tools(state, selected));
        }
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

    fn song_row(track: Arc<Track>, list: Option<PlaylistId>) -> Row {
        let tracks = Rc::new(TrackList::from([track]));
        Row::songs(&tracks, 0..1, list).next().unwrap()
    }

    #[test]
    fn duration_distinguishes_headers_unavailable_and_unknown_tracks() {
        assert_eq!(Row::default().duration(), "");
        for (unavailable, duration_ms, expected) in [
            (true, 0, "失效"),
            (true, 62_000, "失效"),
            (false, 0, "--:--"),
            (false, 62_000, "1:02"),
            (false, 3_723_000, "1:02:03"),
        ] {
            let track = Arc::new(Track {
                details: Arc::new(player_core::TrackDetails {
                    unavailable,
                    ..Default::default()
                }),
                duration_ms,
                ..Default::default()
            });
            assert_eq!(song_row(track, None).duration(), expected);
        }
    }

    #[test]
    fn tooltips_show_only_the_metadata_available_in_each_view() {
        let mut song = Arc::new(Track {
            title: "甲".into(),
            artist: "乙".into(),
            path: "/音乐/a.wav".into(),
            ..Default::default()
        });
        let tip = |list, song: &Arc<Track>| song_row(song.clone(), list).tooltip().unwrap();
        let base = "/音乐/a.wav\n标题：甲\n歌手：乙";
        assert_eq!(tip(Some(1), &song), base);
        assert_eq!(tip(None, &song), format!("{base}\n未加入歌单"));
        let metadata = Arc::make_mut(&mut song);
        metadata.album = "丙".into();
        metadata.playlist_names = Some("一、二".into());
        metadata.unavailable = true;
        assert_eq!(
            tip(None, &song),
            format!("{base}\n专辑：丙\n所在歌单：一、二\n文件不存在或无法访问")
        );
        assert!(Row::default().tooltip().is_none());
    }

    #[test]
    fn transfer_selects_destination_once_and_keeps_hidden_songs_inactive() {
        let old = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &old);
        lib.toggle(0, &old);
        lib.select(1, false, false);
        let mut new = old.clone();
        new.transfer = Some(Arc::new(player_core::Transfer {
            destination: 2,
            ids: vec![1, 3],
        }));
        new.tree = Arc::new((*old.tree).clone());
        lib.sync(Some(&old), &new);
        assert!(!lib.selected(1));
        assert!(lib.selection().is_empty());
        lib.toggle(4, &new);
        assert_eq!(lib.selection(), [1, 3]);
        assert!(lib.selected(5) && lib.selected(7));
        lib.select(6, false, false);
        lib.sync(Some(&new), &new);
        assert_eq!(lib.selection(), [2]);
    }

    #[test]
    fn locating_reopens_only_the_current_branch_and_selects_once() {
        for playlist in [Some(2), None] {
            let mut state = snapshot();
            state.playlist = playlist;
            state.playing_list = playlist;
            state.grouping = Grouping::Artist;
            state.tracks = state.tree[1].tracks.clone();
            state.current = Some(state.tracks[1].as_ref().clone());
            assert_eq!(state.result_count(), if playlist.is_some() { 6 } else { 3 });
            let mut lib = Library::default();
            lib.sync(None, &state);
            let header = usize::from(playlist.is_some());
            for _ in 0..2 {
                lib.toggle(header, &state);
                assert_eq!(lib.current_index(&state), None);
                let old = state.clone();
                state.locate_request += 1;
                assert_eq!(lib.sync(Some(&old), &state).reveal, Some(header + 2));
                assert_eq!(lib.selection(), [2]);
                lib.select(header + 1, false, false);
                assert_eq!(lib.sync(Some(&state), &state).reveal, None);
                assert_eq!(lib.selection(), [1]);
            }
        }
    }

    #[test]
    fn restore_expands_only_the_playing_list_and_respects_manual_collapse() {
        let mut state = snapshot();
        state.current = Some(state.tree[1].tracks[0].as_ref().clone());
        state.playing_list = Some(2);
        let mut lib = Library::default();
        lib.sync(None, &state);
        assert!(!lib.rows[0].expanded);
        assert!(lib.rows[1].expanded);
        lib.toggle(1, &state);
        lib.sync(None, &state);
        assert!(!lib.rows[1].expanded);
        state.current = Some(state.tree[1].tracks[1].as_ref().clone());
        lib.sync(None, &state);
        assert!(lib.rows[1].expanded);
    }

    #[test]
    fn arrows_extend_and_shrink_from_the_original_anchor() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(1, &state);
        lib.toggle(0, &state);
        lib.select(1, false, false);
        assert_eq!(lib.navigate(ListKey::Down, true), Some(2));
        assert_eq!(lib.navigate(ListKey::Down, true), Some(3));
        assert_eq!(lib.navigate(ListKey::Down, true), None);
        assert_eq!(lib.selection(), [1, 2, 3]);
        assert_eq!(lib.navigate(ListKey::Up, true), Some(2));
        assert_eq!(lib.selection(), [1, 2]);
        assert!(matches!(lib.play_selected(), Some(Command::PlayIn(1, 2))));
        assert_eq!(lib.navigate(ListKey::Down, false), Some(3));
        assert_eq!(lib.navigate(ListKey::Down, false), Some(5));
        assert_eq!(lib.selection(), [1]);
        assert_eq!(lib.source(), Some(2));
    }

    #[test]
    fn up_from_first_song_focuses_its_playlist_without_playing() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(1, &state);
        assert_eq!(lib.navigate(ListKey::Down, false), Some(2));
        for extend in [false, true] {
            assert_eq!(lib.navigate(ListKey::Up, extend), Some(1));
            assert_eq!(lib.focused_header(), Some(1));
            assert!(lib.selected(1));
            assert_eq!(lib.selected(2), extend);
            assert!(lib.play_selected().is_none());
            assert_eq!(lib.navigate(ListKey::Down, extend), Some(2));
            assert_eq!(lib.focused_header(), None);
            assert!(!lib.selected(1));
            assert_eq!(lib.selection(), [1]);
            assert!(matches!(lib.play_selected(), Some(Command::PlayIn(2, 1))));
        }
    }

    #[test]
    fn playlist_edges_focus_headers_and_keep_ranges_in_one_playlist() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        assert_eq!(lib.navigate(ListKey::End, false), Some(1));
        assert_eq!(lib.source(), Some(2));
        assert_eq!(lib.focused_header(), Some(1));
        lib.toggle(0, &state);
        assert_eq!(lib.focused_header(), Some(4));
        assert!(lib.selected(4));
        assert!(lib.selection().is_empty());
        assert!(lib.play_selected().is_none());
        assert!(lib.reorder(4, 1, false).is_none());
        lib.toggle(4, &state);
        assert_eq!(lib.navigate(ListKey::End, false), Some(7));
        assert!(matches!(lib.play_selected(), Some(Command::PlayIn(2, 3))));
        assert_eq!(lib.navigate(ListKey::Home, false), Some(0));
        assert_eq!(lib.navigate(ListKey::Down, false), Some(1));
        assert_eq!(lib.focused_header(), None);
        assert_eq!(lib.navigate(ListKey::End, true), Some(3));
        assert_eq!(lib.selection(), [1, 2, 3]);
        assert_eq!(lib.navigate(ListKey::Home, true), Some(0));
        assert!(lib.selected(0));
        assert_eq!(lib.selection(), [1]);
        assert!(lib.play_selected().is_none());
    }

    #[test]
    fn pages_use_the_viewport_and_keep_the_selection_anchor() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(1, &state);
        lib.toggle(0, &state);
        lib.select(1, false, false);
        assert_eq!(lib.navigate(ListKey::PageDown(1.5), true), Some(2));
        assert_eq!(lib.selection(), [1, 2]);
        assert_eq!(lib.navigate(ListKey::PageDown(8.), true), Some(3));
        assert_eq!(lib.selection(), [1, 2, 3]);
        assert_eq!(lib.navigate(ListKey::PageUp(1.5), true), Some(1));
        assert_eq!(lib.selection(), [1]);
        assert_eq!(lib.navigate(ListKey::PageDown(8.), false), Some(7));
        assert_eq!(lib.navigate(ListKey::PageDown(8.), false), None);
        assert_eq!(lib.navigate(ListKey::PageUp(8.), false), Some(1));
    }

    #[test]
    fn library_headers_take_focus_but_are_excluded_from_range_selection() {
        let mut state = snapshot();
        state.playlist = None;
        state.grouping = Grouping::Artist;
        state.tracks = state.tree[0].tracks.clone();
        let mut lib = Library::default();
        lib.sync(None, &state);
        assert_eq!(lib.navigate(ListKey::End, false), Some(3));
        assert_eq!(lib.navigate(ListKey::Home, true), Some(1));
        assert_eq!(lib.selection(), [1, 2, 3]);
        assert!(matches!(lib.play_selected(), Some(Command::Play(1))));
        assert_eq!(lib.navigate(ListKey::Home, false), Some(0));
        assert!(lib.selection().is_empty());
        assert!(lib.play_selected().is_none());
        lib.toggle(lib.focused_header().unwrap(), &state);
        assert_eq!(lib.rows.len(), 1);
        assert_eq!(lib.focused_header(), Some(0));
        assert_eq!(lib.navigate(ListKey::Down, false), None);
        lib.toggle(lib.focused_header().unwrap(), &state);
        assert_eq!(lib.navigate(ListKey::Down, false), Some(1));
        assert_eq!(lib.selection(), [1]);
    }

    #[test]
    fn playback_only_rebuilds_when_opening_a_hidden_branch() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        let mut next = state.clone();
        next.playing_list = Some(1);
        next.current = Some((*state.tree[0].tracks[0]).clone());
        assert!(lib.sync(Some(&state), &next).rebuilt);
        lib.select(1, false, false);
        let old = next.clone();
        next.current = Some((*state.tree[0].tracks[1]).clone());
        assert!(!lib.sync(Some(&old), &next).rebuilt);
        assert_eq!(lib.current_index(&next), Some(2));
        assert_eq!(lib.selection(), [1]);
        let old = next.clone();
        next.manual_step = true;
        next.current = Some((*state.tree[0].tracks[2]).clone());
        let update = lib.sync(Some(&old), &next);
        assert!(!update.rebuilt);
        assert_eq!(update.reveal, Some(3));
        assert_eq!(lib.selection(), [3]);
        lib.select(1, false, false);
        assert!(lib.sync(Some(&next), &next).reveal.is_none());
        assert_eq!(lib.selection(), [1]);
    }

    #[test]
    fn range_selection_is_scoped_to_visible_branch() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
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

    fn first_track_only(state: &Snapshot) -> Snapshot {
        let mut filtered = state.clone();
        filtered.query = "甲".into();
        for branch in Arc::make_mut(&mut filtered.tree) {
            branch.tracks = branch.tracks[..1].into();
        }
        filtered
    }

    #[test]
    fn search_submission_reopens_first_match_and_resets_the_anchor() {
        let mut state = snapshot();
        state.query = "匹配".into();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.select(6, false, false);
        lib.toggle(0, &state);
        assert_eq!(lib.select_first(&state), Some(1));
        assert!(matches!(lib.play_selected(), Some(Command::PlayIn(1, 1))));
        lib.navigate(ListKey::Down, true);
        assert_eq!(lib.selection(), [1, 2]);

        let mut next = state.clone();
        Arc::make_mut(&mut next.tree)[0].tracks = Default::default();
        lib.sync(Some(&state), &next);
        lib.select_first(&next);
        assert!(matches!(lib.play_selected(), Some(Command::PlayIn(2, 1))));
    }

    #[test]
    fn search_submission_skips_group_headers_and_keeps_empty_results_idle() {
        let mut state = snapshot();
        state.playlist = None;
        state.grouping = Grouping::Artist;
        state.tracks = state.tree[0].tracks.clone();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(0, &state);
        assert_eq!(lib.select_first(&state), Some(1));
        assert!(matches!(lib.play_selected(), Some(Command::Play(1))));

        let mut empty = state.clone();
        empty.query = "不存在".into();
        empty.tracks = Default::default();
        lib.sync(Some(&state), &empty);
        assert_eq!(lib.select_first(&empty), None);
        assert!(lib.play_selected().is_none());
    }

    #[test]
    fn search_restores_selection_and_anchor_without_acting_on_hidden_tracks() {
        let state = snapshot();
        let filtered = first_track_only(&state);
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(0, &state);
        lib.select(3, false, false);
        lib.sync(Some(&state), &filtered);
        assert!(lib.selection().is_empty());
        assert!(lib.play_selected().is_none());
        lib.sync(Some(&filtered), &state);
        assert_eq!(lib.selection(), [3]);
        assert_eq!(lib.navigate(ListKey::Up, true), Some(2));
        assert_eq!(lib.selection(), [2, 3]);
        lib.sync(Some(&state), &filtered);
        lib.select(1, false, false);
        lib.sync(Some(&filtered), &state);
        assert_eq!(lib.selection(), [1]);
    }

    #[test]
    fn drop_uses_the_visible_branch_and_inserts_on_the_chosen_side() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(0, &state);
        lib.select(1, false, false);
        assert_eq!(lib.drop_target(Some(4)), Some(2));
        lib.toggle(4, &state);
        assert_eq!(lib.drop_target(Some(5)), Some(2));
        assert_eq!(lib.drop_target(None), Some(1));
        assert_eq!(lib.drop_target(Some(99)), Some(1));
        for (to, after, before) in [
            (4, true, None),
            (5, false, Some(1)),
            (5, true, Some(2)),
            (7, true, None),
        ] {
            assert!(matches!(lib.reorder(1, to, after),
                Some(Command::MoveTo { from: 1, to: 2, before: at, .. }) if at == before));
        }
    }

    #[test]
    fn review_menu_shows_quality_and_confirms_only_the_selected_pair_by_path() {
        let state = Snapshot {
            review: true,
            grouping: Grouping::Album,
            tracks: [(11, "甲", 1), (17, "甲", 2), (23, "乙", 1)]
                .into_iter()
                .map(|(id, group, number)| {
                    Arc::new(Track {
                        id,
                        album: group.into(),
                        path: format!("/目录 {id}/同名 · 歌曲.flac"),
                        details: Arc::new(player_core::TrackDetails {
                            review: Some(Box::new(player_core::ReviewVersion {
                                number,
                                quality: vec!["响度 -18 LUFS · 范围 3 LU".into()],
                            })),
                            ..Default::default()
                        }),
                        ..Default::default()
                    })
                })
                .collect(),
            ..Default::default()
        };
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.select(2, false, false);
        assert!(lib.remove_selected(&state).is_none());
        let menu = lib.menu(&state, Menu::Context(Some(2)));
        assert!(matches!(menu[0].1, Choice::Send(Command::Play(17))));
        assert!(matches!(&menu[1].1, Choice::Submenu(items)
            if is_information(items) && items.len() == 1 && items[0].0 == "响度 -18 LUFS · 范围 3 LU"));
        assert_eq!(menu[2].0, "保留此版，合并版本 1");
        assert!(matches!(&menu[2].1,
            Choice::Confirm(text, Command::Merge { keep: 17, remove: 11 })
            if text == "保留 /目录 17/同名 · 歌曲.flac\n合并 /目录 11/同名 · 歌曲.flac 的歌单引用？原文件均保留。"));
        assert!(matches!(menu[3].1, Choice::Separator));
    }

    #[test]
    fn library_menu_distinguishes_refresh_selection_and_maintenance() {
        let mut s = snapshot();
        s.playlist = None;
        s.tracks = s.tree[0].tracks.clone();
        let mut lib = Library::default();
        lib.sync(None, &s);
        let empty = lib.menu(&s, Menu::Context(None));
        assert_eq!(
            empty
                .iter()
                .map(|(label, _)| label.as_str())
                .collect::<Vec<_>>(),
            [
                "分组方式",
                "响度均衡",
                "",
                "刷新音乐库 (F5)",
                "音乐库维护",
                "智能去重"
            ]
        );
        assert!(matches!(&empty[3].1, Choice::Send(Command::RefreshFolders)));
        assert!(matches!(&empty[4].1, Choice::Submenu(tools) if tools.len() == 2));
        assert!(matches!(&empty[5].1, Choice::Send(Command::Analyze)));
        let i = lib.rows.iter().position(|row| row.id().is_some()).unwrap();
        let menu = lib.menu(&s, Menu::Context(Some(i)));
        assert!(matches!(&menu[0].1, Choice::Send(Command::Play(_))));
        assert!(matches!(
            &menu[2].1,
            Choice::Confirm(_, Command::Remove(None, _))
        ));
        let (_, Choice::Submenu(tools)) =
            menu.iter().find(|(name, _)| name == "音乐库维护").unwrap()
        else {
            panic!("缺少音乐库维护菜单");
        };
        assert!(
            matches!(&tools[0].1, Choice::Send(Command::Rescan(ids)) if ids == &[lib.rows[i].id().unwrap()])
        );
        assert!(matches!(&tools[1].1, Choice::Send(Command::RescanLibrary)));
        assert!(matches!(
            &tools[2].1,
            Choice::Send(Command::PreviewCleanup(player_core::CleanupScope::Library))
        ));
    }

    #[test]
    fn import_menu_only_asks_for_a_destination_when_needed() {
        let mut state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        let add = lib.menu(&state, Menu::Import);
        let Choice::Submenu(files) = &add[0].1 else {
            panic!("缺少文件导入目标")
        };
        assert!(files[0].0.starts_with('✓'));
        assert!(!files[1].0.starts_with('✓'));
        assert!(matches!(files[1].1, Choice::Files(Some(2))));
        let Choice::Submenu(folders) = &add[1].1 else {
            panic!("缺少文件夹导入目标")
        };
        assert!(matches!(folders[1].1, Choice::Folder(Some(2))));

        let header = lib.rows.iter().position(|r| r.list == Some(2)).unwrap();
        let context = lib.menu(&state, Menu::Context(Some(header)));
        assert!(matches!(context[0].1, Choice::Files(Some(2))));
        assert!(matches!(context[1].1, Choice::Folder(Some(2))));

        state.playlist = None;
        let library = lib.menu(&state, Menu::Import);
        assert!(matches!(library[0].1, Choice::Files(None)));
        assert!(matches!(library[1].1, Choice::Folder(None)));

        state.playlist = Some(1);
        Arc::make_mut(&mut state.playlists).truncate(1);
        let single = lib.menu(&state, Menu::Import);
        assert!(matches!(single[0].1, Choice::Files(Some(1))));
        assert!(matches!(single[1].1, Choice::Folder(Some(1))));
    }

    #[test]
    fn delete_uses_the_visible_selection_and_never_falls_back_to_the_library() {
        let state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        assert!(lib.remove_selected(&state).is_none());
        lib.toggle(0, &state);
        lib.select_all();
        assert!(matches!(lib.remove_selected(&state),
            Some(Choice::Send(Command::Remove(Some(1), ids))) if ids == [1,2,3]));
        let filtered = first_track_only(&state);
        lib.sync(Some(&state), &filtered);
        assert!(matches!(lib.remove_selected(&filtered),
            Some(Choice::Send(Command::Remove(Some(1), ids))) if ids == [1]));
        lib.toggle(0, &filtered);
        assert!(lib.remove_selected(&filtered).is_none());
        lib.toggle(0, &filtered);
        let library = Snapshot {
            playlist: None,
            tracks: state.tree[0].tracks.clone(),
            ..state.clone()
        };
        assert!(lib.remove_selected(&library).is_none());
        lib.sync(Some(&filtered), &library);
        assert!(lib.remove_selected(&library).is_none());
        lib.select_all();
        assert!(matches!(lib.remove_selected(&library),
            Some(Choice::Confirm(text, Command::Remove(None, ids)))
                if text.contains("3 首") && text.contains("磁盘文件会保留") && ids == [1,2,3]));
    }

    #[test]
    fn context_and_drag_only_target_visible_tracks_in_the_clicked_playlist() {
        let state = snapshot();
        let filtered = first_track_only(&state);
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(0, &state);
        lib.select_all();
        lib.sync(Some(&state), &filtered);
        assert_eq!(lib.selection(), [1]);
        assert!(matches!(lib.reorder(1, 2, false),
            Some(Command::MoveTo { from: 1, to: 2, ids, .. }) if ids == [1]));
        let menu = lib.menu(&filtered, Menu::Context(Some(1)));
        assert_eq!(
            menu.iter().map(|(s, _)| s.as_str()).collect::<Vec<_>>(),
            [
                "播放",
                "添加到歌单",
                "移动到歌单",
                "更新歌曲信息",
                "",
                "从歌单移除"
            ]
        );
        assert!(matches!(&menu[1].1, Choice::Submenu(entries)
            if matches!(&entries[0].1, Choice::Send(Command::AddTo(2, ids)) if ids == &[1])));
        assert!(matches!(&menu[2].1, Choice::Submenu(entries)
            if matches!(&entries[0].1, Choice::Send(Command::MoveTo { from: 1, to: 2, ids, .. }) if ids == &[1])));
        assert!(matches!(&menu[5].1, Choice::Send(Command::Remove(Some(1), ids)) if ids == &[1]));
        let mut single = filtered.clone();
        Arc::make_mut(&mut single.playlists).truncate(1);
        let menu = lib.menu(&single, Menu::Context(Some(1)));
        assert_eq!(
            menu.iter().map(|(_, c)| c.enabled()).collect::<Vec<_>>(),
            [true, false, false, true, false, true]
        );
        lib.sync(Some(&filtered), &state);
        assert_eq!(lib.selection(), [1, 2, 3]);
    }

    #[test]
    fn search_expansion_does_not_overwrite_normal_expansion() {
        let mut state = snapshot();
        let mut lib = Library::default();
        lib.sync(None, &state);
        lib.toggle(0, &state);
        state.query = "甲".into();
        lib.sync(None, &state);
        assert_eq!(lib.rows.len(), 8);
        lib.toggle(0, &state);
        let previous = state.clone();
        lib.sync(Some(&previous), &state);
        assert!(!lib.rows[0].expanded);
        state.query = "乙".into();
        lib.sync(Some(&previous), &state);
        assert!(lib.rows[0].expanded);
        assert!(lib.rows[4].expanded);
        state.query.clear();
        lib.sync(None, &state);
        assert!(lib.rows[0].expanded);
        assert!(!lib.rows[4].expanded);
        assert!(
            matches!(lib.reorder(1,4,false),Some(Command::MoveTo {from: 1, to: 2,ids,before: None}) if ids==[1])
        );
    }

    #[test]
    fn collapsing_a_group_keeps_the_next_groups_tracks_and_stripes() {
        let mut state = snapshot();
        state.playlist = None;
        state.grouping = Grouping::Artist;
        state.tracks = state.tree[0].tracks.clone();
        let tracks = Arc::make_mut(&mut state.tracks);
        Arc::make_mut(&mut tracks[0]).artist = "甲".into();
        let mut library = Library::default();
        library.sync(None, &state);
        library.toggle(0, &state);
        let rows = &library.rows;
        assert_eq!(rows.len(), 4);
        assert_eq!(rows[2].id(), Some(2));
        assert!(!rows[2].striped);
        assert_eq!(rows[3].id(), Some(3));
        assert!(rows[3].striped);
        library.select(2, false, false);
        assert_eq!(library.selection(), [2]);
    }

    #[test]
    fn missing_and_literal_unknown_tags_share_one_collapsible_group() {
        for (grouping, name) in [
            (Grouping::Artist, "未知歌手"),
            (Grouping::Album, "未知专辑"),
        ] {
            let tracks = ["", name]
                .into_iter()
                .enumerate()
                .map(|(i, tag)| {
                    Arc::new(Track {
                        id: i as i64 + 1,
                        artist: tag.into(),
                        album: tag.into(),
                        ..Default::default()
                    })
                })
                .collect();
            let state = Snapshot {
                grouping,
                tracks,
                ..Default::default()
            };
            let mut lib = Library::default();
            lib.sync(None, &state);
            assert_eq!(lib.rows[0].title(), format!("{name} [2]"));
            lib.toggle(0, &state);
            assert_eq!(lib.rows.len(), 1);
        }
    }
}
