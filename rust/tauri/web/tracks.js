"use strict";
const list = $("tracks"), panel = $("panel");
const selected = new Set(), expanded = new Set(), collapsed = new Set(), searchClosed = new Set();
let tree = [], tracks = [], rows = [], source = null, anchor = null, cursor = null, drag, searchTimer, lastList;
const ids = () => rows.filter(r => r.list === source && r.track && selected.has(r.track.id)).map(r => r.track.id);
const selectedRow = row => row.list === source && (row.track
  ? selected.has(row.track.id)
  : row === rows[cursor] || row.list !== null && row === rows[anchor]);

const isPlaying = row => row.track && row.track.id === state.current?.id && (row.list === null || row.list === state.playing_list);
const groupName = t => state.grouping === "Artist" ? t.artist.trim() || "未知歌手" : t.album.trim() || "未知专辑";

function dropPlaylist(x, y) {
  const el = document.elementFromPoint(x / devicePixelRatio, y / devicePixelRatio)?.closest("[data-index]");
  return rows[el?.dataset.index]?.list ?? source;
}

function rebuild() {
  const oldCursor = rows[cursor], oldAnchor = rows[anchor];
  rows = [];
  function branch(list, name, songs, total, open) {
    rows.push({ list, name, total, open, expandable: songs.length > 0 });
    if (open) songs.forEach((track, i) => rows.push({ list, track, striped: i % 2 === 1 }));
  }
  if (state.playlist !== null) {
    for (const b of tree) {
      if (state.query && !b.tracks.length) continue;
      branch(b.id, b.name, b.tracks, b.total, state.query ? !searchClosed.has(b.id) : expanded.has(b.id));
    }
  } else if (state.grouping === "None") {
    rows = tracks.map((track, i) => ({ list: null, track, striped: i % 2 === 1 }));
  } else {
    const groups = new Map();
    for (const t of tracks) {
      const name = groupName(t);
      if (!groups.has(name)) groups.set(name, []);
      groups.get(name).push(t);
    }
    for (const [name, songs] of groups) branch(null, name, songs, songs[0].group_total, !collapsed.has(name));
  }
  if (!state.query) {
    const songs = source === null ? tracks : tree.find(b => b.id === source)?.tracks ?? [];
    const visible = new Set(songs.map(t => t.id));
    for (const id of selected) if (!visible.has(id)) selected.delete(id);
  }
  const restore = (row, id = row?.track?.id) => {
    if (!selected.has(id) && !(row && !row.track && row.list === source)) return null;
    const i = rows.findIndex(r => r.list === source && r.track?.id === id &&
      (id !== undefined || source !== null || r.name === row.name));
    return i < 0 ? null : i;
  };
  cursor = restore(oldCursor) ?? restore(null, selected.values().next().value);
  anchor = restore(oldAnchor) ?? cursor;
  drag = null;
  renderList();
}

function toggle(row) {
  if (!row.expandable) return;
  const set = row.list === null ? collapsed : state.query ? searchClosed : expanded;
  const key = row.list ?? row.name;
  if (!set.delete(key)) set.add(key);
  rebuild();
}

function rowHeight() { return panel.offsetWidth < 460 ? 34 : 40; }

const scrollbar = $("scrollbar");
const scrollPosition = $("scroll-position");
scrollPosition.oninput = () => { list.scrollTop = scrollPosition.valueAsNumber; };
scrollPosition.onkeydown = event => {
  if (event.key !== "ArrowUp" && event.key !== "ArrowDown") return;
  event.preventDefault();
  list.scrollTop += event.key === "ArrowUp" ? -rowHeight() : rowHeight();
};
$("scroll-up").onclick = () => { list.scrollTop -= rowHeight(); };
$("scroll-down").onclick = () => { list.scrollTop += rowHeight(); };
scrollbar.onwheel = event => {
  event.preventDefault();
  list.scrollTop += wheelDelta(event, rowHeight());
};

function updateScrollbar(rowSize) {
  const total = rows.length * rowSize;
  const height = list.clientHeight;
  scrollbar.hidden = total <= height;
  list.classList.toggle("scrollable", !scrollbar.hidden);
  if (scrollbar.hidden) return;
  scrollPosition.max = total - height;
  scrollPosition.value = list.scrollTop;
  const length = $("rail").clientHeight;
  scrollPosition.style.width = length + "px";
  const page = Math.floor(height / rowSize);
  scrollPosition.style.setProperty("--thumb", Math.round(length * page / rows.length) - 2 + "px");
}

function updateHint(height) {
  const hint = $("hint");
  const library = state.playlist === null;
  const offset = rows.length * height;
  const free = list.clientHeight - offset;
  hint.hidden = free < 24 || (state.query ? rows.length !== 0 : library ? tracks.length !== 0 : tree.some(b => b.total > 0));
  if (hint.hidden) return;
  hint.style.top = offset + "px";
  const short = !state.query && free < 96;
  hint.querySelector("p").textContent = short ? "拖入音乐，或点上方＋添加" :
    state.query ? "没有匹配的歌曲" : library ? "音乐库还是空的，添加音乐后会显示在这里" : "歌单还是空的，添加或拖入音乐后会显示在这里";
  const button = hint.querySelector("button");
  button.hidden = short || free < 72;
  button.textContent = state.query ? "清空搜索" : "添加音乐";
}

const above = element("div"), below = element("div");
let pattern;

function field(text) {
  if (!pattern || !text) return element("span", text);
  const span = element("span");
  let offset = 0;
  for (const match of text.matchAll(pattern)) {
    span.append(text.slice(offset, match.index), element("mark", match[0]));
    offset = match.index + match[0].length;
  }
  span.append(text.slice(offset));
  return span;
}

function renderList(scrolling = false) {
  if (!state) return;
  hideTrackTip();
  const height = rowHeight();
  const columns = panel.offsetWidth >= 800;
  const first = Math.max(0, Math.floor(list.scrollTop / height) - 5);
  const end = Math.min(rows.length, first + Math.ceil(list.clientHeight / height) + 10);
  if (scrolling) {
    clearMarker();
    scrollPosition.value = list.scrollTop;
    for (const el of list.querySelectorAll("[data-index]")) {
      const index = Number(el.dataset.index);
      if (index < first || index >= end) el.remove();
    }
  } else {
    updateHint(height);
    updateScrollbar(height);
    list.classList.toggle("columns", columns);
    list.style.setProperty("--row-height", height + "px");
    list.replaceChildren(above, below);
  }
  above.style.height = first * height + "px";
  below.style.height = (rows.length - end) * height + "px";
  let next = above.nextElementSibling;
  for (let i = first; i < end; i++) {
    if (next !== below && Number(next.dataset.index) === i) {
      next = next.nextElementSibling;
      continue;
    }
    const row = rows[i];
    const el = element("div");
    el.dataset.index = i;
    el.setAttribute("role", "treeitem");
    el.setAttribute("aria-selected", selectedRow(row));
    if (!row.track) {
      el.className = "branch";
      const arrow = element("img");
      if (row.expandable) {
        arrow.src = icons[row.open ? "chevron-down" : "chevron-right"];
        el.setAttribute("aria-expanded", row.open);
      } else arrow.style.visibility = "hidden";
      const name = row.list === null ? field(row.name) : element("span", row.name);
      name.append(" [" + row.total + "]");
      el.append(arrow, name);
    } else {
      const track = row.track;
      el.className = "row";
      el.classList.toggle("striped", row.striped);
      el.classList.toggle("active", isPlaying(row));
      el.classList.toggle("child", row.list !== null || state.grouping !== "None");
      const hint = [track.path];
      if (track.title) hint.push("标题：" + track.title);
      if (track.artist) hint.push("歌手：" + track.artist);
      if (track.album) hint.push("专辑：" + track.album);
      if (row.list === null) {
        hint.push(track.playlist_names ? "所在歌单：" + track.playlist_names : "未加入歌单");
        if (track.unavailable) hint.push("文件不存在或无法访问");
      }
      el.dataset.hint = hint.join("\n");
      const fields = element("div");
      fields.className = "fields";
      fields.append(field(track.title));
      const details = element("div");
      if (row.list !== null || state.grouping !== "Artist") details.append(field(track.artist));
      if (columns && (row.list !== null || state.grouping !== "Album")) details.append(field(track.album));
      fields.append(details);
      el.append(fields, element("time", track.unavailable ? "失效" : track.duration_ms ? clock(track.duration_ms) : "--:--"));
    }
    list.insertBefore(el, next);
  }
}
function updateTracks(previous, frame) {
  if (frame.tree_changed) tree = state.tree;
  if (frame.tracks_changed) tracks = state.tracks;
  const library = state.playlist === null;
  $("library").setAttribute("aria-selected", library);
  $("playlists").setAttribute("aria-selected", !library);
  if (!library) lastList = state.playlist;
  if (previous?.grouping !== state.grouping) collapsed.clear();
  const reset = !previous || (previous.playlist !== state.playlist && source !== state.playlist);
  if (reset) {
    selected.clear();
    source = state.playlist;
    anchor = cursor = null;
  }
  if (state.transfer) {
    source = state.transfer.destination;
    selected.clear();
    for (const id of state.transfer.ids) selected.add(id);
    anchor = cursor = null;
  }
  const filterChanged = previous?.query !== state.query;
  if (filterChanged) {
    searchClosed.clear();
    pattern = state.query ? new RegExp(state.query.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"), "giu") : null;
  }
  if (filterChanged || frame.tracks_changed || frame.tree_changed) {
    const count = library ? tracks.length : tree.reduce((n, b) => n + b.tracks.length, 0);
    $("results").textContent = state.query ? count + " 首" : "";
  }
  if (reset || filterChanged) list.scrollTop = 0;
  const changedSong = previous?.current?.id !== state.current?.id || previous?.playing_list !== state.playing_list;
  let opened = false;
  const locate = previous && previous.locate_request !== state.locate_request;
  if (locate) {
    uncoverList();
    $("filter").hidden = true;
    search.value = "";
    list.focus();
    if (library && state.current && state.grouping !== "None") opened = collapsed.delete(groupName(state.current));
  }
  if ((changedSong || locate) && state.current && state.playing_list !== null) {
    opened ||= !library && (state.query ? searchClosed.has(state.playing_list) : !expanded.has(state.playing_list));
    expanded.add(state.playing_list);
    searchClosed.delete(state.playing_list);
  }
  if (reset || filterChanged || opened || (library ? frame.tracks_changed : frame.tree_changed) || previous.grouping !== state.grouping) {
    rebuild();
  } else if (frame.icons || state.transfer) {
    renderList();
  } else if (changedSong) {
    for (const el of list.querySelectorAll(".row[data-index]")) {
      el.classList.toggle("active", isPlaying(rows[el.dataset.index]));
    }
  }
  if (locate || changedSong && !library && state.manual_step && state.playing_list !== null) {
    const index = rows.findIndex(isPlaying);
    if (index >= 0) {
      select(index, {});
      reveal(index);
    }
  }
  if (state.cleanup && state.cleanup.id !== previous?.cleanup?.id) {
    const { message, id } = state.cleanup;
    ask(message, null, () => send({ ConfirmCleanup: id }), "移除");
  }
  if (submittedSearch === state.query) focusFirstMatch();
}

function reveal(index) {
  const top = index * rowHeight();
  if (top < list.scrollTop) list.scrollTop = top;
  else if (top + rowHeight() > list.scrollTop + list.clientHeight) list.scrollTop = top + rowHeight() - list.clientHeight;
}

function select(index, event) {
  const row = rows[index];
  cursor = index;
  const extend = event.ctrlKey || event.metaKey;
  if (source !== row.list || row.list === null && !row.track) {
    selected.clear();
    anchor = null;
    source = row.list;
  }
  if (source !== state.playlist) send({ Open: source });
  if (!extend || !row.track) selected.clear();
  if (event.shiftKey && anchor !== null) {
    for (const r of rows.slice(Math.min(anchor, index), Math.max(anchor, index) + 1)) {
      if (r.list === source && r.track) selected.add(r.track.id);
    }
  } else {
    if (row.track) {
      if (extend && selected.has(row.track.id)) selected.delete(row.track.id);
      else selected.add(row.track.id);
    }
    anchor = index;
  }
  for (const el of list.querySelectorAll("[data-index]")) {
    const row = rows[el.dataset.index];
    el.setAttribute("aria-selected", selectedRow(row));
  }
}
function activate(row) {
  if (!row.track) toggle(row);
  else send(row.list === null ? { Play: row.track.id } : { PlayIn: [row.list, row.track.id] });
}

list.onscroll = () => renderList(true);
new ResizeObserver(() => renderList()).observe(list);
list.onpointerdown = event => {
  const el = event.target.closest(".row");
  if (!el || state.playlist === null || state.query || event.button !== 0) return;
  drag = { index: Number(el.dataset.index), y: event.clientY, id: event.pointerId };
};
function clearMarker() {
  list.querySelector(".drop-before, .drop-after")?.classList.remove("drop-before", "drop-after");
}
list.onpointermove = event => {
  if (!drag || event.pointerId !== drag.id || !(event.buttons & 1)) return;
  if (!list.hasPointerCapture(drag.id)) {
    if (Math.abs(drag.y - event.clientY) < 5) return;
    if (!selectedRow(rows[drag.index])) select(drag.index, {});
    list.setPointerCapture(drag.id);
  }
  clearMarker();
  const el = document.elementFromPoint(event.clientX, event.clientY)?.closest("[data-index]");
  if (!el) return;
  const bounds = el.getBoundingClientRect();
  el.classList.add(event.clientY > bounds.y + bounds.height / 2 ? "drop-after" : "drop-before");
};
list.onpointerup = event => {
  const target = list.querySelector(".drop-before, .drop-after");
  if (target && drag?.id === event.pointerId) {
    const index = Number(target.dataset.index);
    const row = rows[index];
    const next = rows[index + Number(target.classList.contains("drop-after"))];
    const before = row.track && next?.list === row.list ? next.track?.id ?? null : null;
    if (source !== row.list || !selected.has(before)) send({ MoveTo: { from: source, to: row.list, ids: ids(), before } });
  }
  list.onpointercancel();
};
list.onpointercancel = () => { clearMarker(); drag = null; };
list.onclick = event => {
  const node = event.target.closest("[data-index]");
  if (!node) return;
  const index = Number(node.dataset.index);
  const row = rows[index];
  select(index, event);
  if (!row.track && (row.list === null || event.target.matches("img"))) toggle(row);
};
list.ondblclick = event => {
  const el = event.target.closest("[data-index]");
  if (!el || event.target.matches("img")) return;
  const row = rows[el.dataset.index];
  if (row.track || row.list !== null) activate(row);
};

function imports(listId) {
  return ["添加文件", "添加文件夹"].map((label, i) => {
    const pick = playlist => () => invoke("pick", { folder: i === 1, playlist }).catch(showError);
    if (listId === undefined && state.playlist !== null && state.playlists.length > 1) {
      return [label, state.playlists.map(p => [(p.id === state.playlist ? "✓  " : "") + p.name, pick(p.id)])];
    }
    return [label, pick(listId ?? state.playlist)];
  });
}
function remove(from = source, selection = ids()) {
  if (state.review || !selection.length) return;
  const apply = () => send({ Remove: [from, selection] });
  if (from !== null) return apply();
  ask(`从音乐库移除所选的 ${selection.length} 首歌曲？\n这些歌曲也会从所有歌单中移除，磁盘文件会保留。`, null, apply, "移除");
}
function libraryTools(selection = []) {
  const items = [["响度均衡", options({ Off: "关闭", Track: "单曲均衡", Album: "专辑均衡" }, state.normalization, "Normalize")]];
  if (!state.review) {
    const maintenance = [];
    if (selection.length) maintenance.push(["更新所选歌曲信息", () => send({ Rescan: selection })]);
    maintenance.push(["更新全部歌曲信息", () => send("RescanLibrary")],
      ["清理失效歌曲", () => send({ PreviewCleanup: "Library" })]);
    items.push(null, ["刷新音乐库 (F5)", () => send("RefreshFolders")], ["音乐库维护", maintenance]);
  }
  if (state.analysis_progress) {
    items.push(["取消分析 " + state.analysis_progress.join("/"), () => send("CancelAnalysis")]);
  } else if (state.review) {
    items.push(["返回音乐库", () => send({ Review: false })]);
  } else {
    if (state.duplicate_groups) items.push([`查看重复歌曲 · ${state.duplicate_groups} 组`, () => send({ Review: true })]);
    items.push(["智能去重", () => send("Analyze")]);
  }
  return items;
}
function reviewMenu(t) {
  if (!t?.review) return libraryTools();
  const items = [["试听此版", () => send({ Play: t.id })],
    ["音质信息", t.review.quality.map(field => [field, null])]];
  for (const other of tracks.filter(u => u.review && u.id !== t.id && u.album === t.album)) {
    const version = other.review.number;
    items.push([`保留此版，合并版本 ${version}`, () =>
      ask(`保留 ${t.path}\n合并 ${other.path} 的歌单引用？原文件均保留。`, null,
        () => send({ Merge: {keep: t.id, remove: other.id} }), "合并")]);
  }
  return [...items, null, ...libraryTools()];
}
function contextMenu(row) {
  if (state.review) return reviewMenu(row?.track);
  const entries = [];
  const selection = row?.track ? ids() : [];
  if (row?.track) {
    const targets = state.playlists.filter(p => p.id !== row.list);
    entries.push(["播放", () => activate(row)]);
    entries.push(["添加到歌单", targets.map(p => [p.name, () => send({ AddTo: [p.id, selection] })])]);
    if (row.list !== null) entries.push(["移动到歌单", targets.map(p => [p.name, () => send({ MoveTo: { from: row.list, to: p.id, ids: selection, before: null } })])]);
    if (row.list !== null) {
      entries.push(["更新歌曲信息", () => send({ Rescan: selection })]);
      entries.push(null, ["从歌单移除", () => remove(row.list, selection)]);
      return entries;
    }
    entries.push(["从音乐库移除", () => remove(null, selection)], null);
  } else if (row?.list != null) {
    entries.push(...imports(row.list), ["按歌名排序", () => send({ Sort: row.list })], null,
      ["重命名", () => ask("重命名歌单", row.name, name => send({ Rename: [row.list, name] }))],
      [state.playlists.length <= 1 ? "删除歌单（至少保留一个）" : "删除歌单", state.playlists.length <= 1 ? null : () => ask("确定要删除歌单“" + row.name + "”吗？此操作无法撤销，音乐文件不会被删除。", null, () => send({ Delete: row.list }), "删除")], null);
  }
  if (state.playlist !== null) {
    entries.push(["新建歌单", () => ask("新建歌单", "新建歌单", name => send({ Create: name }))],
      ["清理失效歌曲", () => send({ PreviewCleanup: "Playlists" })]);
  } else {
    entries.push(["分组方式", options({ None: "不分组", Artist: "按歌手", Album: "按专辑" }, state.grouping, "Group")],
      ...libraryTools(selection));
  }
  return entries;
}
// WebKit 原生提示可能在右键菜单弹出后仍然显示，改用可即时关闭的列表提示。
const trackTip = $("track-tip");
let tipTimer;
function hideTrackTip() {
  clearTimeout(tipTimer);
  trackTip.hidden = true;
}
list.addEventListener("mouseover", event => {
  const row = event.target.closest("[data-hint]");
  if (!row || !menu.hidden || row.contains(event.relatedTarget)) return;
  hideTrackTip();
  tipTimer = setTimeout(() => {
    if (!menu.hidden || !row.isConnected || !row.matches(":hover") || drag) return;
    trackTip.textContent = row.dataset.hint;
    trackTip.hidden = false;
    trackTip.style.left = Math.min(event.clientX + 10, innerWidth - trackTip.offsetWidth - 5) + "px";
    const below = row.getBoundingClientRect().bottom + 4;
    trackTip.style.top = Math.min(below, innerHeight - trackTip.offsetHeight - 5) + "px";
  }, 500);
});
list.addEventListener("mouseout", event => {
  const row = event.target.closest("[data-hint]");
  if (row && !row.contains(event.relatedTarget)) hideTrackTip();
});
list.addEventListener("pointerdown", hideTrackTip);
window.addEventListener("blur", hideTrackTip);
list.oncontextmenu = event => {
  hideTrackTip();
  event.preventDefault();
  const el = event.target.closest("[data-index]");
  const row = el && rows[el.dataset.index];
  if (row && !selectedRow(row)) select(Number(el.dataset.index), {});
  menu.classList.add("context");
  popup(contextMenu(row), event.clientX, event.clientY);
};

const search = $("search");
let submittedSearch = null;
$("title").parentElement.ondblclick = () => {
  if (!state?.current) return;
  clearTimeout(searchTimer);
  submittedSearch = null;
  send("LocateCurrent");
};

function focusFirstMatch() {
  submittedSearch = null;
  const first = rows.find(row => row.track || row.expandable);
  if (!first) return;
  if (first.expandable && !first.open) toggle(first);
  const index = rows.findIndex(row => row.track);
  select(index, {});
  list.focus();
  reveal(index);
}

function searchOpen(open) {
  $("filter").hidden = !open;
  if (open) { uncoverList(); search.select(); }
  else {
    clearTimeout(searchTimer);
    search.value = "";
    send({ Search: "" });
    list.focus();
  }
}
$("find").onclick = () => searchOpen($("filter").hidden);
$("clear").onclick = () => { search.value = ""; search.oninput(); search.focus(); };
search.onblur = () => { submittedSearch = null; };
search.oninput = () => {
  submittedSearch = null;
  clearTimeout(searchTimer);
  searchTimer = setTimeout(() => send({ Search: search.value }), 100);
};
function uncoverList() {
  if (!lyrics.hidden && innerWidth < 700) $("lyric").click();
}
$("library").onclick = () => { uncoverList(); send({ Open: null }); };
$("playlists").onclick = () => {
  uncoverList();
  send({ Open: state.playlists.find(p => p.id === lastList)?.id ?? state.playlists[0]?.id ?? null });
};
$("add").onclick = () => dropdown($("add"), imports());
$("hint").querySelector("button").onclick = () => state.query ? searchOpen(false) : $("add").click();

document.onkeydown = event => {
  hideTrackTip();
  if (event.key === "F5") {
    event.preventDefault();
    if (state && !event.repeat && !$("prompt").open) send("RefreshFolders");
    return;
  }
  document.body.classList.remove("pointer");
  if (!state || event.isComposing || $("prompt").open) return;
  const ctrl = event.ctrlKey || event.metaKey;
  if (!menu.hidden) {
    if (event.key === "Escape" || (event.key === "ArrowLeft" && menuBack)) {
      (menuBack || closeMenu)();
    } else if (event.key === "ArrowRight" && event.target.matches("[aria-haspopup]")) {
      event.target.click();
    } else if (event.key === "Home" || event.key === "End") {
      const buttons = menu.querySelectorAll("button:enabled");
      buttons[event.key === "End" ? buttons.length - 1 : Number(!!menuBack)]?.focus();
    } else if (["ArrowDown", "ArrowUp"].includes(event.key)) {
      const buttons = [...menu.querySelectorAll("button:enabled")];
      const i = buttons.indexOf(document.activeElement);
      buttons[(i + (event.key === "ArrowDown" ? 1 : -1) + buttons.length) % buttons.length]?.focus();
    } else return;
  } else if (event.key === "Escape" && !$("filter").hidden) searchOpen(false);
  else if (event.key === "Escape" && !lyrics.hidden) $("lyric").click();
  else if (ctrl && event.key.toLowerCase() === "f") searchOpen(true);
  else if (event.target === search && event.key === "Enter") {
    clearTimeout(searchTimer);
    submittedSearch = search.value.replace(/^\p{White_Space}+|\p{White_Space}+$/gu, "");
    send({ Search: submittedSearch });
    if (submittedSearch === state.query) focusFirstMatch();
  } else if (ctrl && !event.shiftKey && !event.altKey && event.key.toLowerCase() === "z" && event.target !== search) {
    if (!event.repeat) send("UndoRemove");
  } else if (event.target === seek && ctrl && ["ArrowRight", "ArrowLeft"].includes(event.key)) {
    send(event.key === "ArrowRight" ? "Next" : "Previous");
  } else if (event.target.matches("input")) return;
  else if (event.key === " " && !event.target.closest("button")) send("Toggle");
  else if (event.key === "Delete" && !ctrl && !event.shiftKey && !event.altKey) {
    if (lyrics.hidden || innerWidth >= 700) remove();
  }
  else if (["ArrowDown", "ArrowUp", "Home", "End", "PageUp", "PageDown"].includes(event.key) && rows.length) {
    if (!lyrics.hidden && innerWidth < 700) return;
    const edge = event.key === "Home" || event.key === "End";
    const page = cursor !== null && (event.key === "PageUp" || event.key === "PageDown");
    const backwards = event.key === "End" || cursor !== null && ["ArrowUp", "PageUp"].includes(event.key);
    const delta = backwards ? -1 : 1;
    let next = edge || cursor === null ? (backwards ? rows.length - 1 : 0) : cursor + delta;
    const eligible = row => {
      const sameList = cursor !== null && row.list === source;
      const focusable = row.track || (row.list === null ? !event.shiftKey : edge || sameList);
      return focusable && (!event.shiftKey || cursor === null || sameList);
    };
    if (page) {
      const distance = Math.floor(delta * list.clientHeight / rowHeight()) || delta;
      next = Math.max(0, Math.min(rows.length - 1, cursor + distance));
      while (next !== cursor && !eligible(rows[next])) next -= delta;
      if (next === cursor) return event.preventDefault();
    } else {
      while (rows[next] && !eligible(rows[next])) next += delta;
    }
    if (!rows[next]) return event.preventDefault();
    select(next, event);
    list.focus();
    reveal(next);
  } else if (event.key === "Enter" && cursor !== null && !event.target.matches("button")) activate(rows[cursor]);
  else if (ctrl && event.key.toLowerCase() === "a") {
    selected.clear();
    for (const row of rows) if (row.track && row.list === source) selected.add(row.track.id);
    renderList();
  } else if (event.key === "ArrowRight" || event.key === "ArrowLeft") {
    const forward = event.key === "ArrowRight";
    send(ctrl ? (forward ? "Next" : "Previous") : { Seek: Math.min(state.duration_ms, Math.max(0, state.position_ms + (forward ? 5000 : -5000))) });
  } else return;
  event.preventDefault();
};
