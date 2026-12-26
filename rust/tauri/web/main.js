"use strict";
const $ = id => document.getElementById(id);
const { invoke } = window.__TAURI__.core;
const appWindow = window.__TAURI__.window.getCurrentWindow();
const send = command => invoke("dispatch", { command }).catch(showError);
const themes = { Light: "浅色", Dark: "深色", Xp: "XP", Mac: "Mac" };
const modes = { ListLoop: "列表循环", SingleLoop: "单曲循环", Shuffle: "随机播放", Sequential: "顺序播放" };
const modeIcons = { ListLoop: "repeat", SingleLoop: "repeat-one", Shuffle: "shuffle", Sequential: "sequential" };
const menu = $("menu");
let menuTrigger;
let state, icons, statusTimer, maximized = false;

function showError(error) {
  clearTimeout(statusTimer);
  $("status").textContent = String(error);
  statusTimer = setTimeout(() => $("status").textContent = "", 3500);
}

function clock(ms) {
  const s = Math.floor(ms / 1000);
  const two = n => String(n).padStart(2, "0");
  return (s >= 3600 ? Math.floor(s / 3600) + ":" + two(Math.floor(s / 60) % 60) : Math.floor(s / 60)) + ":" + two(s % 60);
}

function element(tag, text) {
  const el = document.createElement(tag);
  if (text !== undefined) el.textContent = text;
  return el;
}

function popup(entries, x, y) {
  if (!menu.contains(document.activeElement)) menuTrigger = document.activeElement;
  menu.replaceChildren();
  for (const [name, action] of entries) {
    const button = element("button", name);
    button.setAttribute("role", "menuitem");
    button.disabled = !action;
    button.onclick = () => {
      menu.hidden = true;
      if (Array.isArray(action)) popup(action, x, y);
      else { menuTrigger?.focus(); action(); }
    };
    menu.append(button);
  }
  menu.hidden = false;
  menu.style.left = Math.max(2, Math.min(x, innerWidth - menu.offsetWidth - 3)) + "px";
  menu.style.top = Math.max(2, Math.min(y, innerHeight - menu.offsetHeight - 3)) + "px";
  menu.querySelector("button:enabled")?.focus();
}

function dropdown(button, entries) {
  const rect = button.getBoundingClientRect();
  popup(entries, rect.right - 140, rect.bottom);
}

function options(labels, active, command) {
  return Object.entries(labels).map(([key, name]) => [
    (key === active ? "✓  " : "　") + name, () => send({ [command]: key })
  ]);
}

function ask(question, value, confirm) {
  const dialog = $("prompt");
  $("question").textContent = question;
  $("name").hidden = value === null;
  $("name").value = value || "";
  dialog.returnValue = "";
  dialog.onclose = () => {
    const name = $("name").value.trim();
    if (dialog.returnValue === "ok" && (value === null || name)) confirm(name);
  };
  dialog.showModal();
  if (value !== null) $("name").select();
}

$("name").onkeydown = event => {
  if (!event.isComposing && event.key === "Enter") {
    event.preventDefault();
    if (event.target.value.trim()) $("prompt").close("ok");
  }
};

function icon(button, name, title) {
  if (!icons) return;
  const img = $(button).querySelector("img");
  if (img.src !== icons[name]) img.src = icons[name];
  $(button).title = title;
  $(button).setAttribute("aria-label", title);
}

function windowIcons() {
  const mac = state?.theme === "Mac";
  icon("minimize", mac ? "window-minimize" : "minimize", "最小化");
  icon("maximize", mac ? "window-zoom" : maximized ? "restore" : "maximize", maximized ? "还原" : "最大化");
  icon("close", mac ? "window-close" : "close", "关闭");
}

$("minimize").onclick = () => appWindow.minimize().catch(showError);
$("maximize").onclick = () => appWindow.toggleMaximize().catch(showError);
$("close").onclick = () => appWindow.close().catch(showError);
function edge(event) {
  if (maximized) return "";
  const y = event.clientY, x = event.clientX;
  return (y < 5 ? "North" : y >= innerHeight - 5 ? "South" : "") +
    (x < 5 ? "West" : x >= innerWidth - 5 ? "East" : "");
}
document.addEventListener("mousemove", event => {
  const direction = edge(event);
  document.body.style.cursor = direction ? direction.replace(/[a-z]/g, "").toLowerCase() + "-resize" : "";
});
document.addEventListener("mousedown", event => {
  if (!event.target.closest("#menu")) menu.hidden = true;
  if (event.button !== 0 || $("prompt").open) return;
  const direction = edge(event);
  if (direction) appWindow.startResizeDragging(direction).catch(showError);
  else if (event.target.closest("header") && !event.target.closest("button")) {
    if (event.detail === 2) $("maximize").click();
    else appWindow.startDragging().catch(showError);
  } else return;
  event.preventDefault();
}, true);
window.onresize = () => {
  appWindow.isMaximized().then(value => { maximized = value; windowIcons(); }).catch(showError);
  centerLine();
};
document.oncontextmenu = event => {
  if (!event.target.matches("input")) event.preventDefault();
};
document.querySelectorAll("[data-act]").forEach(button => button.onclick = () => send(button.dataset.act));
$("mode").oncontextmenu = () => dropdown($("mode"), options(modes, state.mode, "SetMode"));
$("theme").onclick = () => dropdown($("theme"), options(themes, state.theme, "SetTheme"));
$("seek").onchange = () => send({ Seek: Number($("seek").value) });
$("seek").oninput = () => $("position").textContent = clock(+$("seek").value);
$("volume").oninput = () => send({ Volume: Number($("volume").value) });
$("volume").onwheel = event => {
  event.preventDefault();
  send({ Volume: Math.max(0, Math.min(100, +$("volume").value - 5 * Math.sign(event.deltaY))) });
};
function range(input, value) {
  if (!input.matches(":active")) input.value = value;
  input.style.setProperty("--fill", input.value / input.max * 100 + "%");
}
const lyrics = $("lyrics");
function centerLine() {
  if (lyrics.hidden) return;
  const parent = innerWidth >= 700 ? $("content") : $("panel");
  if (lyrics.parentElement !== parent) parent.append(lyrics);
  lyrics.style.paddingBlock = Math.max(0, lyrics.clientHeight / 2 - 39) + "px";
  const line = lyrics.querySelector(".active") || lyrics.firstElementChild;
  if (line) lyrics.scrollTop = line.offsetTop - (lyrics.clientHeight - line.offsetHeight) / 2 + 15;
}
$("lyric").onclick = async () => {
  lyrics.hidden = !lyrics.hidden;
  await invoke("set_lyrics_open", { open: !lyrics.hidden }).catch(showError);
  centerLine();
};
function marquee() {
  const title = $("title");
  const shift = title.parentElement.clientWidth - title.offsetWidth;
  title.classList.toggle("scroll", shift < 0);
  title.style.setProperty("--shift", shift + "px");
  title.style.setProperty("--period", (2 + Math.abs(shift) / 26) + "s");
}
new ResizeObserver(marquee).observe($("title").parentElement);

function render(frame) {
  const previous = state;
  state = frame.state;
  if (!frame.playlists_changed) state.playlists = previous.playlists;
  if (frame.tint) document.body.style.setProperty("--top", "rgb(" + frame.tint.join(",") + ")");
  const current = state.current;
  if (frame.icons) {
    icons = Object.fromEntries(Object.entries(frame.icons).map(([key, data]) => [key, "data:image/png;base64," + data]));
    document.body.dataset.theme = state.theme;
    document.querySelectorAll("[data-icon]").forEach(el => el.src = icons[el.dataset.icon]);
    windowIcons();
  }
  if (!previous || previous.current?.title !== current?.title) {
    $("title").textContent = current?.title || "欢迎使用";
    $("title").classList.remove("scroll");
    marquee();
  }
  $("artist").textContent = current ? current.artist || "未知歌手" : "本地音乐";
  $("album").textContent = current?.album || "";
  if (frame.cover !== undefined || (frame.icons && !current)) {
    $("cover").src = frame.cover ? "data:image/png;base64," + frame.cover : icons.song;
    $("cover").classList.toggle("fallback", !frame.cover);
    document.body.classList.toggle("playing", !!frame.cover);
  }
  if (!$("seek").matches(":active")) $("position").textContent = clock(state.position_ms);
  $("duration").textContent = state.duration_ms ? clock(state.duration_ms) : "--:--";
  $("seek").max = state.duration_ms || 1;
  $("seek").disabled = !state.duration_ms;
  range($("seek"), state.position_ms);
  range($("volume"), state.volume);
  $("volume").title = state.volume + "%";
  icon("mute", state.volume ? "volume" : "volume-muted", state.volume ? "静音" : "取消静音");
  icon("mode", modeIcons[state.mode], modes[state.mode]);
  const playing = state.playback === "Playing";
  icon("toggle", playing ? "pause" : "play", playing ? "暂停" : "播放");
  if (state.status && previous?.status !== state.status && !state.status.endsWith("失败 0 首")) showError(state.status);
  updateTracks(previous, frame);
  if (frame.lyrics_changed) {
    const lines = state.lyrics.map(line => {
      const button = element("button", line.text);
      button.onclick = () => send({ Seek: line.ms });
      return button;
    });
    lyrics.replaceChildren();
    if (!lines.length) lyrics.append(element("p", "暂无歌词"));
    for (const line of lines) lyrics.append(line);
    lyrics.dataset.available = String(lines.length > 0);
  }
  icon("lyric", !lyrics.hidden ? "lyrics-active" : lyrics.dataset.available === "true" ? "lyrics" : "lyrics-unavailable",
       lyrics.hidden ? "显示歌词" : "隐藏歌词");
  if (frame.lyrics_changed || previous?.line !== state.line) {
    lyrics.querySelector(".active")?.classList.remove("active");
    lyrics.children[state.line]?.classList.add("active");
    centerLine();
  }
}

async function poll(full) {
  try {
    render(await invoke("poll", { full }));
    full = false;
  } catch (error) {
    showError(error);
    full = true;
  }
  setTimeout(() => poll(full), document.hidden ? 1000 : full ? 100 : 0);
}
document.addEventListener("DOMContentLoaded", () => { window.onresize(); poll(true); });
