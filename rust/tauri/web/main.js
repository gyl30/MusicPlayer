"use strict";
const $ = id => document.getElementById(id);
const { invoke } = window.__TAURI__.core;
const appWindow = window.__TAURI__.window.getCurrentWindow();
const send = command => invoke("dispatch", { command }).catch(showError);
const themes = { Light: "浅色", Dark: "深色", Xp: "XP", Mac: "Mac" };
const modes = { ListLoop: "列表循环", SingleLoop: "单曲循环", Shuffle: "随机播放", Sequential: "顺序播放" };
const modeIcons = { ListLoop: "repeat", SingleLoop: "repeat-one", Shuffle: "shuffle", Sequential: "sequential" };
const menu = $("menu");
let menuTrigger, menuBack;
let state, icons, statusTimer, maximized = false;

function showError(error) {
  clearTimeout(statusTimer);
  $("status").textContent = String(error);
  statusTimer = setTimeout(() => $("status").textContent = state?.status ?? "", 3500);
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

function closeMenu() {
  menu.hidden = true;
  menuBack = null;
  menuTrigger?.focus();
}

function popup(entries, x, y, back = null, active = 0) {
  if (!back && menu.hidden) menuTrigger = document.activeElement;
  menuBack = back;
  menu.replaceChildren();
  if (back) {
    const button = element("button", "‹  返回");
    button.setAttribute("role", "menuitem");
    button.onclick = back;
    menu.append(button);
  }
  const buttons = entries.map((entry, index) => {
    if (!entry) {
      menu.append(element("hr"));
      return null;
    }
    const [name, action] = entry;
    const button = element("button", name);
    const submenu = Array.isArray(action);
    button.setAttribute("role", "menuitem");
    if (submenu) button.setAttribute("aria-haspopup", "menu");
    button.disabled = !action || (submenu && !action.length);
    button.onclick = () => {
      if (submenu) popup(action, x, y, () => popup(entries, x, y, back, index));
      else { closeMenu(); action(); }
    };
    menu.append(button);
    return button;
  });
  menu.hidden = false;
  menu.style.left = Math.max(2, Math.min(x, innerWidth - menu.offsetWidth - 3)) + "px";
  menu.style.top = Math.max(2, Math.min(y, innerHeight - menu.offsetHeight - 3)) + "px";
  (buttons[active]?.disabled ? menu.querySelector("button:enabled") : buttons[active])?.focus();
}

function dropdown(button, entries) {
  const rect = button.getBoundingClientRect();
  menu.classList.remove("context");
  popup(entries, rect.right - 140, rect.bottom);
}

function options(labels, active, command) {
  return Object.entries(labels).map(([key, name]) => [
    (key === active ? "✓  " : "　") + name, () => send({ [command]: key })
  ]);
}

function ask(question, value, confirm, action = "确定") {
  const dialog = $("prompt");
  $("question").textContent = question;
  dialog.querySelector(".primary").textContent = action;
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
  const y = event.clientY, x = event.clientX, border = 8;
  return (y < border ? "North" : y >= innerHeight - border ? "South" : "") +
    (x < border ? "West" : x >= innerWidth - border ? "East" : "");
}
document.addEventListener("mousemove", event => {
  const direction = edge(event);
  document.body.style.cursor = direction ? direction.replace(/[a-z]/g, "").toLowerCase() + "-resize" : "";
});
document.addEventListener("mousedown", event => {
  document.body.classList.add("pointer");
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
  layoutLyrics();
};
document.oncontextmenu = event => {
  if (!event.target.matches("input")) event.preventDefault();
};
document.querySelectorAll("[data-act]").forEach(button => button.onclick = () => send(button.dataset.act));
$("mode").oncontextmenu = () => dropdown($("mode"), options(modes, state.mode, "SetMode"));
$("theme").onclick = () => dropdown($("theme"), options(themes, state.theme, "SetTheme"));
const seek = $("seek"), preview = $("seek-preview");
let seekPointer = false;
seek.onpointerdown = event => {
  if (event.button !== 0) return;
  seekPointer = true;
  send("BeginSeek");
};
seek.onpointercancel = () => { seekPointer = false; };
seek.onkeydown = () => { if (!seek.matches(":active")) seekPointer = false; };
seek.onchange = () => {
  send(seekPointer ? { CommitSeek: seek.valueAsNumber / seek.max } : { Seek: seek.valueAsNumber });
  seekPointer = false;
};
seek.oninput = () => {
  range(seek, seek.value);
  $("position").textContent = clock(seek.valueAsNumber);
};
seek.onpointermove = event => {
  if (!state?.duration_ms) return;
  const rect = seek.getBoundingClientRect();
  const thumb = { Mac: 14, Xp: 10 }[state.theme] ?? 12;
  const ratio = (event.clientX - rect.left - thumb / 2) / Math.max(1, rect.width - thumb);
  preview.textContent = clock(Math.round(Math.max(0, Math.min(1, ratio)) * state.duration_ms));
  preview.hidden = false;
  preview.style.left = Math.max(rect.left, Math.min(rect.right - preview.offsetWidth, event.clientX - preview.offsetWidth / 2)) + "px";
  preview.style.top = rect.top - preview.offsetHeight + "px";
};
seek.onpointerleave = () => preview.hidden = true;
const volume = $("volume");
volume.onpointerdown = () => volume.focus();
volume.oninput = () => {
  range(volume, volume.value);
  send({ PreviewVolume: volume.valueAsNumber });
};
volume.onchange = () => send({ Volume: volume.valueAsNumber });
function adjustVolume(value) {
  range(volume, value);
  volume.onchange();
}
volume.onkeydown = event => {
  const current = volume.valueAsNumber;
  const value = { ArrowUp: current + 5, ArrowRight: current + 5, ArrowDown: current - 5, ArrowLeft: current - 5, Home: 0, End: 100 }[event.key];
  if (value === undefined) return;
  event.preventDefault();
  adjustVolume(value);
};
// WebKitGTK 的鼠标滚轮会同时给出像素值和每格 120 的刻度。触控板保留像素增量。
function wheelDelta(event, step) {
  if (event.wheelDeltaY && event.wheelDeltaY % 120 === 0) return -event.wheelDeltaY / 120 * step;
  return event.deltaMode === WheelEvent.DOM_DELTA_PIXEL ? event.deltaY : Math.sign(event.deltaY) * step;
}
volume.onwheel = event => {
  event.preventDefault();
  if (event.deltaY) adjustVolume(volume.valueAsNumber - wheelDelta(event, 5));
};
function range(input, value) {
  if (!input.matches(":active")) input.value = value;
  input.style.setProperty("--fill", input.value / input.max * 100 + "%");
}
const lyrics = $("lyrics"), resume = $("resume-lyrics");
let holdLyrics, lyricFrame;
function centerLine(smooth = false) {
  if (lyrics.hidden || holdLyrics) return;
  const line = lyrics.querySelector(".active") || lyrics.firstElementChild;
  cancelAnimationFrame(lyricFrame);
  if (!line) return;
  const target = line.offsetTop - (lyrics.clientHeight - line.offsetHeight) / 2;
  if (!smooth || matchMedia("(prefers-reduced-motion: reduce)").matches) {
    lyrics.scrollTop = target;
    return;
  }
  const from = lyrics.scrollTop;
  if (Math.abs(from - target) < 0.5) return;
  const start = performance.now();
  function step(now) {
    const t = Math.max(0, Math.min(1, (now - start) / 380));
    lyrics.scrollTop = from + (target - from) * t * t * (3 - 2 * t);
    if (t < 1) lyricFrame = requestAnimationFrame(step);
  }
  lyricFrame = requestAnimationFrame(step);
}

function resumeLyrics() {
  cancelAnimationFrame(lyricFrame);
  clearTimeout(holdLyrics?.timer);
  holdLyrics = null;
  resume.hidden = true;
}

function returnToCurrent() {
  resumeLyrics();
  centerLine(true);
}
resume.onclick = returnToCurrent;

lyrics.addEventListener("wheel", event => {
  event.preventDefault();
  if (!event.deltaY || lyrics.dataset.available !== "true") return;
  resumeLyrics();
  lyrics.scrollTop += wheelDelta(event, 60);
  holdLyrics = {
    offset: lyrics.scrollTop,
    timer: setTimeout(returnToCurrent, 3000)
  };
  resume.hidden = false;
}, { passive: false });

function layoutLyrics() {
  if (lyrics.hidden) return;
  const parent = innerWidth >= 700 ? $("content") : $("panel");
  if (lyrics.parentElement !== parent) parent.append(lyrics, resume);
  const height = lyrics.clientHeight;
  lyrics.classList.toggle("short", height <= 180);
  const inset = line => Math.max(0, (height - (line?.offsetHeight ?? 0)) / 2) + "px";
  const first = inset(lyrics.firstElementChild);
  const last = inset(lyrics.lastElementChild);
  lyrics.style.paddingBlock = first + " " + last;
  if (holdLyrics) lyrics.scrollTop = holdLyrics.offset;
  else centerLine();
}
new ResizeObserver(layoutLyrics).observe(lyrics, { box: "border-box" });

function updateLyricsButton() {
  const available = lyrics.dataset.available === "true";
  const label = lyrics.hidden ? "显示歌词" : "隐藏歌词";
  icon("lyric", available ? (lyrics.hidden ? "lyrics" : "lyrics-active") : "lyrics-unavailable", available ? label : "无歌词");
  $("lyric").title = available ? label : "当前歌曲没有歌词，点击" + label;
  $("lyric").setAttribute("aria-expanded", !lyrics.hidden);
}

$("lyric").onclick = async () => {
  lyrics.hidden = !lyrics.hidden;
  resumeLyrics();
  updateLyricsButton();
  await invoke("set_lyrics_open", { open: !lyrics.hidden }).catch(showError);
  layoutLyrics();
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
  if (frame.tint) {
    document.body.classList.toggle("tinted", state.theme === "Light" || state.theme === "Dark");
    document.body.classList.toggle("fade-cover", previous?.theme === state.theme);
    document.body.style.setProperty("--top", "rgb(" + frame.tint.join(",") + ")");
  }
  const current = state.current;
  if (frame.icons) {
    icons = Object.fromEntries(Object.entries(frame.icons).map(([key, data]) => [key, "data:image/png;base64," + data]));
    document.body.dataset.theme = state.theme;
    document.querySelectorAll("[data-icon]").forEach(el => el.src = icons[el.dataset.icon]);
    windowIcons();
  }
  if (!previous || previous.current?.title !== current?.title) {
    $("title").textContent = current?.title || "欢迎使用";
    $("title").parentElement.title = current ? current.title + "\n双击定位当前歌曲" : "";
    $("title").classList.remove("scroll");
    marquee();
  }
  if (!previous || previous.current?.artist !== current?.artist) {
    $("artist").textContent = current ? current.artist.trim() || "未知歌手" : "本地音乐";
    $("artist").title = current?.artist || "";
  }
  if (previous?.album_label !== state.album_label) {
    $("album").textContent = state.album_label;
    $("album").title = state.album_label;
  }
  if (frame.cover !== undefined || (frame.icons && !current)) {
    $("cover").src = frame.cover ? "data:image/png;base64," + frame.cover : icons.song;
    $("cover").classList.toggle("fallback", !frame.cover);
  }
  if (!seek.matches(":active")) {
    const elapsed = clock(state.position_ms);
    if ($("position").textContent !== elapsed) $("position").textContent = elapsed;
  }
  if (previous?.duration_ms !== state.duration_ms || previous?.current?.id !== current?.id) {
    preview.hidden = true;
    $("duration").textContent = state.duration_ms ? clock(state.duration_ms) : "--:--";
    seek.max = state.duration_ms || 1;
    seek.disabled = !state.duration_ms;
  }
  range(seek, state.position_ms);
  if (frame.icons || previous?.volume !== state.volume) {
    range(volume, state.volume);
    volume.title = state.volume + "%";
    icon("mute", state.volume ? "volume" : "volume-muted", state.volume ? "静音" : "取消静音");
  }
  if (frame.icons || previous?.mode !== state.mode) {
    icon("mode", modeIcons[state.mode], modes[state.mode]);
  }
  if (frame.icons || previous?.playback !== state.playback) {
    const playing = state.playback === "Playing";
    icon("toggle", playing ? "pause" : "play", playing ? "暂停" : "播放");
  }
  if (previous?.analysis_hint !== state.analysis_hint) {
    document.querySelector("header").title = state.analysis_hint;
  }
  if (previous?.status !== state.status) {
    clearTimeout(statusTimer);
    $("status").textContent = state.status;
  }
  updateTracks(previous, frame);
  if (frame.lyrics_changed) {
    resumeLyrics();
    const lines = state.lyrics.map(line => {
      const button = element("button");
      button.dataset.text = line.text;
      button.append(element("span", line.text));
      button.onclick = () => {
        resumeLyrics();
        send({ Seek: line.ms });
        if (button.classList.contains("active")) centerLine(true);
      };
      return button;
    });
    lyrics.replaceChildren();
    if (!lines.length) lyrics.append(element("p", "没有歌词"));
    for (const line of lines) lyrics.append(line);
    lyrics.dataset.available = String(lines.length > 0);
  }
  if (frame.icons || frame.lyrics_changed) updateLyricsButton();
  if (frame.lyrics_changed || previous?.line !== state.line) {
    const old = lyrics.querySelector(".active");
    if (old) {
      old.classList.remove("active");
      old.firstElementChild.textContent = old.dataset.text;
    }
    lyrics.children[state.line]?.classList.add("active");
    if (frame.lyrics_changed) layoutLyrics();
    else centerLine(true);
  }
  if (state.line != null && (frame.lyrics_changed || previous?.line !== state.line || previous?.sung !== state.sung)) {
    const text = lyrics.children[state.line].dataset.text;
    lyrics.children[state.line].firstElementChild.replaceChildren(
      element("strong", text.slice(0, frame.sung_utf16)), text.slice(frame.sung_utf16)
    );
  }
}

async function poll(full, first = false) {
  try {
    render(await invoke("poll", { full }));
    full = false;
  } catch (error) {
    showError(error);
    full = true;
  }
  if (first) await appWindow.show();
  setTimeout(() => poll(full), full ? 100 : document.hidden && !first ? 1000 : 0);
}
document.addEventListener("DOMContentLoaded", () => { window.onresize(); poll(true, true); });
