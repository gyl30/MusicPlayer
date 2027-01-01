#!/usr/bin/env python3
"""在独立的 Linux 桌面和虚拟声卡中对照 Qt 和 Slint。"""
import argparse
from collections import defaultdict
from contextlib import closing, contextmanager
import json
import math
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import random
import sqlite3
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave

import psutil
from Xlib import X, XK, display
from Xlib.ext import xtest

from benchmark_playback import RATE, audio_server
from benchmark_resources import measure
from check_ui_interaction import import_qt
from check_ui_layout import wait_for
from fuzz_ui import COLORS, MENU
from x11_session import close_player, profile_root, run_isolated, visible_player, xdo

MEDIA_CASES = ("playback", "lyrics", "controls")
IMPORT_COUNT = 12000


@contextmanager
def process(args, env, **kwargs):
    with subprocess.Popen(args, env=env, **kwargs) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.kill()


def pixels(window, x, y, w, h):
    return window.get_image(x, y, w, h, X.ZPixmap, 0xffffffff).data


def ink(image):
    channel = image[1::4]
    return min(sum(v < 160 for v in channel), sum(v > 185 for v in channel))


def ready(window):
    return (ink(pixels(window, 184, 50, 260, 54)) > 80
            and ink(pixels(window, 179, 169, 225, 42)) > 90
            and ink(pixels(window, 8, 231, 150, 36)) > 60)


@contextmanager
def launch(screen, args, env, result, *, focus=True):
    start = time.monotonic()
    with process(args, env, stdout=subprocess.DEVNULL) as app:
        window = wait_for(lambda: visible_player(screen), "窗口未启动", 12, .004)
        wait_for(lambda: ready(window), "播放控件未就绪", 8, .002)
        result["ready_ms"] = (time.monotonic() - start) * 1000
        if focus:
            xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        yield window, psutil.Process(app.pid)
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError("播放器退出异常")


def seed_library(db, qt, case, count):
    folder = Path("music") if case == "library" else profile_root() / "music"
    if case == "online":
        folder.mkdir()
        for i in range(1, count + 1):
            (folder / f"{i:06}.wav").touch()
    suffix = "" if case == "library" else " · 测试曲库的重复标签"

    if qt:
        table, links = "Songs", "PlaylistSongs"
        columns = "song_id,file_path,file_name,title,artist,album,duration_ms"
        filename = "printf('%06d.wav', i),"
    else:
        table, links = "tracks", "entries"
        columns = "id,path,title,artist,album,duration"
        filename = ""
    db.execute(f"""WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<?)
        INSERT INTO {table}({columns}) SELECT i,? || printf('/%06d.wav',i),{filename}
        CASE WHEN i%20=0 THEN 'Blue' WHEN i%2=0 THEN 'Green' ELSE 'Yellow' END || printf(' %06d',i),
        CASE WHEN i%20=0 THEN 'Artist X9' WHEN i%2=0 THEN 'Artist X0' ELSE 'Artist Q' END || ?,
        'Record '||(i/12)||?,180000 FROM ids""", (count, str(folder), suffix, suffix))
    db.execute(f"INSERT INTO {links} SELECT 1,rowid,rowid FROM {table}")
    if db.execute(f"SELECT count(*) FROM {links}").fetchone() != (count,):
        raise AssertionError("歌单写入不完整")


def wait_for_snapshot(database, qt, result, start, count):
    table = "FolderState" if qt else "folder_state"
    query = f"SELECT length(snapshot) FROM {table} WHERE id=1"
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        wait_for(lambda: db.execute(query).fetchone()[0] > 2, "在线目录快照未写入", 10 * (count // 100000), .025)
        result["snapshot_ms"] = (time.monotonic() - start) * 1000
        snapshot = json.loads(db.execute(f"SELECT snapshot FROM {table} WHERE id=1").fetchone()[0])
        if len(snapshot[str(profile_root() / "music")]["files"]) != count:
            raise AssertionError("在线曲库文件数量不符")


def rename_online(database, qt, result, count):
    track_id = count // 2
    source = profile_root() / "music" / f"{track_id:06}.wav"
    target = source.with_name("改名后 " + source.name)
    query = ("SELECT file_path FROM Songs WHERE song_id=?" if qt else
             "SELECT path FROM tracks WHERE id=?")
    links, playlist, track = (("PlaylistSongs", "playlist_id", "song_id") if qt else
                              ("entries", "list", "track"))
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        def current():
            return db.execute(query, (track_id,)).fetchone()

        if current() != (str(source),):
            raise AssertionError("待改名的曲目路径不符")
        start = time.monotonic()
        source.rename(target)
        wait_for(lambda: current() == (str(target),),
                 "改名后未保留原曲目 ID", 12 * (count // 100000), .025)
        result["rename_ms"] = (time.monotonic() - start) * 1000
        retained = db.execute(f"""SELECT count(*), count(CASE WHEN {track}=? AND position=? THEN 1 END)
                                  FROM {links} WHERE {playlist}=1""", (track_id, track_id)).fetchone()
        if retained != (count, 1):
            raise AssertionError("改名后歌单条目丢失或位置改变")


def anonymous_mib(player):
    for line in Path(f"/proc/{player.pid}/smaps_rollup").read_text().splitlines():
        if line.startswith("Pss_Anon:"):
            return int(line.split()[1]) / 1024
    raise RuntimeError("当前内核未提供匿名 PSS")


def search(window, screen, player, result):
    time.sleep(2)
    result["library_pss_mib"] = player.memory_full_info().pss / 2**20
    for line in Path(f"/proc/{player.pid}/status").read_text().splitlines():
        if line.startswith("VmHWM:"):
            result["peak_mib"] = int(line.split()[1]) / 1024
    result["library_anon_mib"] = anonymous_mib(player)
    xdo("key", "ctrl+f")
    time.sleep(.4)

    def rows():
        return tuple(pixels(window, 45, y, 214, 22) for y in (356, 396))

    empty = rows()
    xdo("key", "x")
    time.sleep(.45)
    wide = rows()
    xdo("key", "9")
    time.sleep(.45)
    narrow = rows()
    if any(len(set(states)) != 3 for states in zip(empty, wide, narrow)):
        raise AssertionError("搜索结果的前两行未随查询改变")
    for _ in range(10):
        for name, target, metric in (("BackSpace", wide, "wide_ms"), ("9", narrow, "narrow_ms")):
            time.sleep(.1)
            if rows() == target:
                raise AssertionError("操作前已经显示目标结果")
            key = screen.keysym_to_keycode(XK.string_to_keysym(name))
            start = time.monotonic()
            for event in (X.KeyPress, X.KeyRelease):
                xtest.fake_input(screen, event, key)
            screen.flush()
            wait_for(lambda: rows() == target, "未显示预期搜索结果", interval=.001)
            result.setdefault(metric, []).append((time.monotonic() - start) * 1000)
    result["filtered_anon_mib"] = anonymous_mib(player)
    result["search_growth_mib"] = result["filtered_anon_mib"] - result["library_anon_mib"]
    xdo("key", "ctrl+a", "BackSpace")
    wait_for(lambda: rows() == empty, "清空查询后未恢复原始列表")
    time.sleep(.45)
    result["cleared_anon_mib"] = anonymous_mib(player)


def title_buttons(window, screen):
    buttons = {}
    for width in (680, 540):
        window.configure(width=width)
        screen.sync()
        time.sleep(.25)
        buttons[width] = pixels(window, width - 106, 4, 94, 30)
        if ink(buttons[width]) < 10:
            raise AssertionError("未检测到标题栏按钮")
    return buttons


def resize_once(window, screen, width, reference):
    def resized():
        return (window.get_geometry().width == width and
                pixels(window, width - 106, 4, 94, 30) == reference)

    start = time.monotonic()
    window.configure(width=width)
    screen.flush()
    wait_for(resized, "调整宽度后标题栏未重绘", interval=.001)
    return (time.monotonic() - start) * 1000


def resize(window, screen, result):
    buttons = title_buttons(window, screen)
    for _ in range(5):
        for width, reference in buttons.items():
            time.sleep(.1)
            result.setdefault("resize_ms", []).append(resize_once(window, screen, width, reference))


def import_songs(binary, qt, screen, env, database, buttons):
    folder = profile_root() / "audio"
    folder.mkdir()
    sample = folder / "0000.wav"
    with wave.open(str(sample), "wb") as song:
        song.setparams((1, 2, 8000, 0, "NONE", ""))
        song.writeframes(bytes(1600))
    data = sample.read_bytes()
    for i in range(1, IMPORT_COUNT):
        (folder / f"{i:04}.wav").write_bytes(data)
    query = ("SELECT count(*) FROM Songs WHERE duration_ms > 0" if qt else
             "SELECT count(*) FROM tracks WHERE duration > 0")
    result = {}
    args = [binary] if qt else [binary, folder]
    with launch(screen, args, env, result, focus=qt) as (window, _), closing(
            sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        if qt:
            click(screen, 437, 246)
            xdo("key", "Down", "Down", "Return")
            time.sleep(.7)
            xdo("type", str(folder))
            xdo("key", "Return")
            xdo("windowfocus", window.id)

        def scanned():
            return db.execute(query).fetchone()[0]

        times = []
        for width in (680, 540) * 10:
            if scanned() == IMPORT_COUNT:
                break
            times.append(resize_once(window, screen, width, buttons[width]))
            time.sleep(.02)
        if not times:
            raise AssertionError("导入已结束，未采集到窗口响应")
        wait_for(lambda: scanned() == IMPORT_COUNT, "未完成所有文件的时长扫描", 45)
        result["import_resize_ms"] = times
    return result


def tracks(root):
    folder = root / "audio"
    folder.mkdir()
    for i in (1, 2):
        path = folder / f"{i}.wav"
        with wave.open(str(path), "wb") as f:
            f.setparams((2, 2, RATE, 0, "NONE", ""))
            for sign in (1, -1):
                f.writeframes(struct.pack("<h", 5000 * i * sign) * (RATE * 2 * 24))
        path.with_suffix(".lrc").write_text("".join(
            f"[00:{j:02}.00]进度测试第 {j:02} 行 ·{j % 3} 显示文本\n" for j in range(48)))
        yield path


def click(screen, x, y, count=1):
    xtest.fake_input(screen, X.MotionNotify, x=x, y=y)
    screen.sync()
    for i in range(count):
        if i:
            time.sleep(.065)
        start = time.monotonic()
        for event in (X.ButtonPress, X.ButtonRelease):
            xtest.fake_input(screen, event, 1)
        screen.flush()
    return start


@contextmanager
def monitor(env):
    blocks = SimpleQueue()
    flags = ["--format=s16le", "--channels=1", f"--rate={RATE}", "--latency-msec=5"]

    def record(pipe):
        while block := os.read(pipe.fileno(), 4096):
            received = time.monotonic()
            if len(block) >= 16:
                blocks.put((received, statistics.mean(struct.unpack_from("<8h", block, len(block) - 16))))

    def heard(start, target):
        deadline = start + 4
        while time.monotonic() < deadline:
            try:
                received, level = blocks.get(timeout=max(0, deadline - time.monotonic()))
            except Empty:
                break
            if received >= start and abs(level - target) < max(40, abs(target) * .035):
                return (received - start) * 1000
        raise AssertionError(f"虚拟声卡未收到目标电平 {target}")

    with open("/dev/zero", "rb") as zero, \
            process(["pacat", "--playback", "--device=test", *flags], env, stdin=zero), \
            process(["parec", "--device=test.monitor", *flags], env, stdout=subprocess.PIPE) as rec:
        reader = threading.Thread(target=record, args=(rec.stdout,))
        reader.start()
        try:
            heard(time.monotonic(), 0)
            yield heard
        finally:
            rec.kill()
            reader.join()


def lyric_sections(path):
    lines = [(0, "一"), (6, "逐字高亮显示测试用的完整歌词")]
    lines.extend((t, str(t - 10)) for t in range(10, 15))
    lines.extend((t, f"第 {t} 行 · 歌词换行显示的测试文本" * 3) for t in range(15, 26))
    path.with_suffix(".lrc").write_text("".join(f"[00:{t:02}.00]{s}\n" for t, s in lines))


def main_cpu_seconds(player):
    return int(Path(f"/proc/{player.pid}/schedstat").read_text().split()[0]) / 1e9


def thread_times(player):
    times = {}
    for task in Path(f"/proc/{player.pid}/task").iterdir():
        try:
            name = (task / "comm").read_text().strip()
            seconds = int((task / "schedstat").read_text().split()[0]) / 1e9
        except (FileNotFoundError, ProcessLookupError):
            continue
        if int(task.name) == player.pid:
            group = "main"
        elif name.startswith(("SDLAudioP", "cpal_alsa_out")):
            group = "output"
        else:
            group = "other"
        times[(group, task.name)] = seconds
    return times


def thread_usage(player, result, state, before, elapsed):
    groups = defaultdict(float)
    for key, end in thread_times(player).items():
        if key in before:
            groups[key[0]] += end - before[key]
    for group, seconds in groups.items():
        result[f"{state}_{group}_cpu"] = 100 * seconds / elapsed


def lyrics(window, screen, player, result, env, level):
    click(screen, 22, 290)
    time.sleep(.45)
    with monitor(env) as heard:
        start = click(screen, 125, 330, 2)
        origin = start + heard(start, level) / 1000

        def until(t):
            time.sleep(max(0, origin + t - time.monotonic()))

        def panel():
            return pixels(window, 555, 255, 320, 205)

        def sample(name, begin, end):
            until(begin)
            threads = thread_times(player)
            player.cpu_percent()
            then = time.monotonic()
            if then - origin - begin > .2:
                raise AssertionError(f"错过采样时段 {name}")
            before = panel() if name != "audio" else None
            until(end)
            result[name + "_cpu"] = player.cpu_percent()
            elapsed = time.monotonic() - then
            thread_usage(player, result, name, threads, elapsed)
            if before is not None and (before == panel()) != (name == "static"):
                raise AssertionError(f"歌词变化与预期不符 {name}")

        sample("audio", .5, 2.5)
        opened = click(screen, 475, 245)
        wait_for(lambda: window.get_geometry().width == 900 and ink(panel()) > 60,
                 "未显示歌词", interval=.002)
        result["open_ms"] = (time.monotonic() - opened) * 1000
        sample("static", 3.5, 5.25)
        sample("highlight", 6.6, 9.25)
        sample("scroll", 10.9, 14.9)
        sample("wrap", 15.9, 19.9)
        result["lyrics_pss_mib"] = player.memory_full_info().pss / 2**20
        previous = panel()
        last = time.monotonic()
        while time.monotonic() < origin + 23.9:
            time.sleep(.005)
            frame = panel()
            if frame != previous:
                now = time.monotonic()
                result.setdefault("change_ms", []).append((now - last) * 1000)
                phase = (now - origin + .25) % 1
                if now - last < phase < .35:
                    result.setdefault("scroll_change_ms", []).append((now - last) * 1000)
                previous, last = frame, now
        if not result.get("scroll_change_ms"):
            raise AssertionError("滚动歌词未更新")


def drag_back(screen):
    xtest.fake_input(screen, X.MotionNotify, x=405, y=154)
    xtest.fake_input(screen, X.ButtonPress, 1)
    for x in (390, 360, 320, 275, 240):
        xtest.fake_input(screen, X.MotionNotify, x=x, y=154)
        screen.flush()
        time.sleep(.01)
    start = time.monotonic()
    xtest.fake_input(screen, X.ButtonRelease, 1)
    screen.flush()
    return start


def playback(window, screen, player, result, env, level, trial):
    click(screen, 22, 290)
    time.sleep(.45)

    def resources(state, seconds):
        start = time.monotonic()
        threads = thread_times(player)
        before = player.num_ctx_switches().voluntary
        result[state + "_cpu"] = measure(player, seconds=seconds)["cpu_percent"]
        switches = player.num_ctx_switches().voluntary - before
        elapsed = time.monotonic() - start
        thread_usage(player, result, state, threads, elapsed)
        result[state + "_main_switches_s"] = switches / elapsed

    resources("idle", 2)
    with monitor(env) as heard:
        result["first_ms"] = heard(click(screen, 125, 330, 2), level)
        rng = random.Random(trial)
        main = main_cpu_seconds(player)
        for j in range(10):
            n = 2 - j % 2
            time.sleep(rng.uniform(.09, .13))
            deadline = time.monotonic() + rng.uniform(.26, .31)
            start = click(screen, 125, 330 + 40 * (n - 1), 2)
            result.setdefault("switch_ms", []).append(heard(start, n * level))
            time.sleep(max(0, deadline - .14 - time.monotonic()))
            start = click(screen, 405, 154)
            result.setdefault("seek_ms", []).append(heard(start, -n * level))
            time.sleep(max(0, deadline - time.monotonic()))
            result.setdefault("drag_ms", []).append(heard(drag_back(screen), n * level))
        result["interaction_main_ms"] = (main_cpu_seconds(player) - main) * 1000
    click(screen, 475, 245)
    wait_for(lambda: window.get_geometry().width == 900, "未展开歌词")
    time.sleep(.6)
    before = pixels(window, 565, 135, 300, 525)
    resources("lyrics", 4)
    if before == pixels(window, 565, 135, 300, 525):
        raise AssertionError("歌词未更新")
    playing = pixels(window, 267, 170, 44, 42)
    xdo("key", "space")
    wait_for(lambda: pixels(window, 267, 170, 44, 42) != playing, "未观察到暂停图标")
    time.sleep(3.6)
    resources("paused", 2)


def controls(ui, window, screen, result):
    x, y, gap = MENU[ui]
    for theme in ("Dark", "Xp", "Mac", "Light") * 2:
        click(screen, 513, 246)
        time.sleep(.15)
        start = click(screen, x, y + gap * list(COLORS).index(theme))
        color = bytes(reversed(COLORS[theme]))
        wait_for(lambda: pixels(window, 6, 650, 1, 1)[:3] == color,
                 f"{theme} 主题未生效", interval=.002)
        result.setdefault("theme_ms", []).append((time.monotonic() - start) * 1000)
        time.sleep(.1)
    click(screen, 22, 290)
    time.sleep(.4)
    click(screen, 125, 330, 2)
    time.sleep(.7)
    for _ in range(5):
        for width, metric in ((900, "expand_ms"), (540, "collapse_ms")):
            start = click(screen, 475, 245)
            wait_for(lambda: window.get_geometry().width == width and
                     (width == 540 or ink(pixels(window, 555, 255, 320, 205)) > 60),
                     "歌词面板未切换", interval=.002)
            result.setdefault(metric, []).append((time.monotonic() - start) * 1000)
            time.sleep(.18)


def trial(ui, binary, case, index, count):
    qt = ui == "qt"
    root = profile_root()
    result = {}
    with closing(display.Display()) as screen, audio_server(root) as env:
        env["SDL_AUDIODRIVER"] = "pulseaudio"
        files = list(tracks(root)) if case in MEDIA_CASES else []
        if case == "lyrics":
            lyric_sections(files[0])
        database = root / ("share/MusicPlayer/music_library.db" if qt else "rust/library.sqlite3")
        initial = {}
        with launch(screen, [binary, *([] if qt else files)], env, initial) as (window, _):
            time.sleep(.55)
            if qt and files:
                import_qt(window)
            time.sleep(.4)
            if case == "import":
                buttons = title_buttons(window, screen)
        if case == "import":
            return import_songs(binary, qt, screen, env, database, buttons)
        if case == "startup":
            result["fresh_ms"] = initial["ready_ms"]
        with closing(sqlite3.connect(database.as_uri() + "?mode=rw", uri=True)) as db, db:
            if not files:
                seed_library(db, qt, case, count)
            else:
                table = "PlaylistSongs" if qt else "entries"
                if db.execute(f"SELECT count(*) FROM {table}").fetchone() != (2,):
                    raise AssertionError("音频样本导入不完整")
        start = time.monotonic()
        with launch(screen, [binary], env, result) as (window, player):
            if case == "startup":
                time.sleep(2)
            elif case == "controls":
                controls(ui, window, screen, result)
            elif case == "lyrics":
                lyrics(window, screen, player, result, env, 2560 if qt else 4000)
            elif files:
                playback(window, screen, player, result, env, 2560 if qt else 4000, index)
            else:
                if case == "online":
                    wait_for_snapshot(database, qt, result, start, count)
                search(window, screen, player, result)
                resize(window, screen, result)
                if case == "online":
                    rename_online(database, qt, result, count)
        if case == "startup":
            warm = {}
            with launch(screen, [binary], env, warm):
                result["restart_ms"] = warm["ready_ms"]
    return result


def summarize(samples):
    values = sorted(samples)
    return dict(n=len(values), median=statistics.median(values), min=values[0], max=values[-1],
                p95=values[math.ceil(len(values) * .95) - 1], p99=values[math.ceil(len(values) * .99) - 1])


def select_cpus(kind):
    path = Path("/sys/devices") / ("cpu_core" if kind == "performance" else "cpu_atom") / "cpus"
    if not path.is_file():
        raise ValueError("内核未提供混合架构核心列表，请用 taskset 指定可用核心")
    cpus = set()
    for group in path.read_text().strip().split(","):
        bounds = group.split("-")
        cpus.update(range(int(bounds[0]), int(bounds[-1]) + 1))
    allowed = cpus & os.sched_getaffinity(0)
    if not allowed:
        raise ValueError("所选核心不在当前进程允许的 CPU 范围内")
    os.sched_setaffinity(0, allowed)


def limit(value):
    try:
        name, maximum = value.split("=")
        metric, stat = name.rsplit(".", 1)
        maximum = float(maximum)
        if stat in ("median", "p95", "p99", "max") and math.isfinite(maximum) and maximum >= 0:
            return metric, stat, maximum
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("上限格式示例 slint.playback.lyrics_cpu.median=5")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--slint", type=Path)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--tracks", type=int, choices=[100000, 500000], default=100000)
    parser.add_argument("--cpu-class", choices=["performance", "efficiency"])
    parser.add_argument("--limit", type=limit, action="append", default=[], metavar="METRIC.STAT=MAX")
    cases = ["startup", "playback", "library", "lyrics", "offline", "online", "controls", "import"]
    parser.add_argument("--case", choices=[*cases, "all"], default="all")
    args = parser.parse_args()
    apps = [(ui, path.resolve(strict=True)) for ui, path in (("qt", args.qt), ("slint", args.slint)) if path]
    if not apps or args.rounds < 1:
        parser.error("需要至少一个播放器和正数轮次")
    if args.case != "all":
        cases = [args.case]
    if args.cpu_class:
        try:
            select_cpus(args.cpu_class)
        except (OSError, ValueError) as err:
            parser.error(str(err))
    totals = defaultdict(list)
    with tempfile.TemporaryDirectory() as tmp:
        for i in range(args.rounds):
            for ui, binary in (apps if i % 2 == 0 else reversed(apps)):
                for case in cases:
                    out = Path(tmp) / f"{i}-{ui}-{case}.json"
                    run_isolated(__file__, ui, binary, case, i, args.tracks, out,
                                 timeout=180 if args.tracks == 500000 else 60)
                    row = json.loads(out.read_text())
                    count = IMPORT_COUNT if case == "import" else 2 if case in MEDIA_CASES else args.tracks
                    print(json.dumps(dict(ui=ui, case=case, trial=i, tracks=count, samples=row)), flush=True)
                    for key, value in row.items():
                        totals[f"{ui}.{case}.{key}"].extend(value if isinstance(value, list) else [value])
    summary = {key: summarize(seq) for key, seq in totals.items()}
    errors = []
    for metric, stat, maximum in args.limit:
        if metric not in summary:
            errors.append(f"缺少指标 {metric}")
        elif summary[metric][stat] > maximum:
            errors.append(f"{metric}.{stat} = {summary[metric][stat]:.3f} > {maximum}")
    print(json.dumps(dict(summary=summary, cpus=sorted(os.sched_getaffinity(0)), errors=errors)))
    if errors:
        raise SystemExit("\n".join(errors))


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        ui, binary, case, index, count, output = sys.argv[2:]
        Path(output).write_text(json.dumps(trial(ui, binary, case, int(index), int(count))))
    else:
        main()
