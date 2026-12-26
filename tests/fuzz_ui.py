#!/usr/bin/env python3
"""在私有 X11 会话中重放 Qt 和 Rust 的随机桌面操作。"""

import argparse
import configparser
from contextlib import closing
import json
from pathlib import Path
import random
import sqlite3
import subprocess
import sys
import time

from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo

# 540×740、1 倍缩放时，主题菜单第一项的中心和相邻项间距。
MENU = {
    "qt": (466, 283, 29), "egui": (485, 279, 21), "gpui": (409, 269, 32),
    "gtk4": (492, 286, 30), "iced": (408, 269, 35), "slint": (394, 285, 32),
    "tauri": (434, 283, 32),
}
COLORS = {"Light": (251, 251, 252), "Dark": (20, 21, 24),
          "Xp": (236, 233, 216), "Mac": (232, 232, 232)}
MODES = ("ListLoop", "SingleLoop", "Shuffle", "Sequential")
NORMAL = (540, 740)


def sequence(seed, steps):
    rng = random.Random(seed)
    themes = list(COLORS)
    rng.shuffle(themes)
    actions = themes + ["mode", "mute", "search", "resize"]
    rng.shuffle(actions)
    for i in range(steps):
        action = actions[i] if i < len(actions) else rng.choice(actions)
        if action == "resize":
            yield rng.choice([340, 459, 480, 540, 820, 960]), rng.randint(410, 790)
        else:
            yield action


def saved(profile, ui):
    if ui == "qt":
        conf = configparser.ConfigParser(interpolation=None)
        conf.read(profile / "config/MusicPlayer/MusicPlayer.conf", encoding="utf-8")
        return (conf["appearance"]["theme"].capitalize(),
                conf.getint("playback", "mode"), conf.getint("playback", "volume", fallback=80))
    uri = (profile / "rust/library.sqlite3").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("SELECT state FROM sessions").fetchall()
        if len(rows) != 1:
            raise AssertionError(f"退出后应有一条会话记录，实际有 {len(rows)} 条")
        state = json.loads(rows[0][0])
        return state["theme"], MODES.index(state["mode"]), state["volume"]


def play_trace(ui, binary, actions, profile):
    from Xlib import X, display

    screen = display.Display()
    theme, mode, volume = "Light", 0, 80
    size = NORMAL

    def wait_for(read, expected, seconds=3):
        end = time.monotonic() + seconds
        while True:
            if player.poll() is not None:
                raise RuntimeError(f"窗口提前退出，退出码 {player.returncode}")
            value = read()
            if value == expected:
                return
            if time.monotonic() >= end:
                raise AssertionError(f"预期 {expected}，实际 {value}")
            time.sleep(0.05)

    def click(x, y):
        xdo("mousemove", "--window", window.id, x, y, "click", "1")

    def geometry():
        g = window.get_geometry()
        return g.width, g.height

    def background():
        # 取播放区右侧的纯色背景。Xvfb 固定为 x24，小端 BGRX。
        b, g, r = window.get_image(geometry()[0] - 25, 112, 1, 1, X.ZPixmap, 0xffffffff).data[:3]
        for name, rgb in COLORS.items():
            if max(abs(x - y) for x, y in zip((r, g, b), rgb)) <= 3:
                return name
        return r, g, b

    def search_region():
        # 仅检查搜索框内侧，避开 Qt 关闭搜索后留下的焦点边框。
        return window.get_image(16, 273, 285, 18, X.ZPixmap, 0xffffffff).data

    def exercise_search():
        # 选择主题后指针可能悬停在第一行，先移出歌单以免把悬停色当成搜索框。
        xdo("mousemove", "--window", window.id, 180, 110)
        before = search_region()

        def search_open():
            pixels = search_region()
            changed = sum(a != b for a, b in zip(pixels, before))
            return changed > len(pixels) // 8

        xdo("key", "--delay", 110, "ctrl+f")
        wait_for(search_open, True)
        xdo("type", "abc")
        xdo("key", "Escape")
        wait_for(search_open, False)

    def resize(dimensions):
        xdo("windowsize", window.id, *dimensions)
        wait_for(geometry, dimensions)

    for restart in (False, True):
        player = subprocess.Popen([binary], env=player_env(profile / "rust"))
        try:
            wait_for(lambda: visible_player(screen) is not None, True, 12)
            window = visible_player(screen)
            xdo("windowmove", window.id, "0", "0", "windowfocus", window.id)
            wait_for(geometry, size)
            wait_for(background, theme)
            if not restart:
                for i, action in enumerate(actions):
                    print(f"{ui} {i + 1} {action}", flush=True)
                    if isinstance(action, tuple):
                        size = action
                        resize(size)
                    elif action == "search":
                        exercise_search()
                    else:
                        if size != NORMAL:
                            size = NORMAL
                            resize(size)
                        dy = {"Xp": -8, "Mac": -10}.get(theme, 0)
                        if action in COLORS:
                            click(513, 246 + dy)
                            x, y, gap = MENU[ui]
                            click(x, y + dy + gap * list(COLORS).index(action))
                            theme = action
                        elif action == "mode":
                            click(207, 191 + dy)
                            mode = (mode + 1) % 4
                        elif action == "mute":
                            click(425, 191 + dy)
                            volume = 80 - volume
                    wait_for(background, theme)
                    wait_for(geometry, size)
            time.sleep(0.3)
            close_player(screen, window)
            if player.wait(timeout=8):
                raise RuntimeError("关闭窗口时退出异常")
            actual = saved(profile, ui)
            expected = theme, mode, volume
            if actual != expected:
                raise AssertionError(f"重启={restart}，预期 {expected}，实际 {actual}")
        finally:
            if player.poll() is None:
                player.kill()
                player.wait()
    screen.close()
    print(f"{ui} 通过，已核对 {len(actions)} 次操作和重启状态", flush=True)


def isolated(ui, binary, seed, steps):
    run_isolated(__file__, ui, binary.resolve(strict=True), seed, steps, timeout=45 + 5 * steps)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=int, default=20261226)
    parser.add_argument("--steps", type=int, default=20)
    parser.add_argument("--qt", type=Path, help="同时检查 CMake 构建的 Qt 程序")
    parser.add_argument("--ui", choices=MENU, action="append", help="仅检查指定目标，可重复")
    args = parser.parse_args()
    if args.steps < 1:
        parser.error("操作数必须为正数")
    targets = args.ui or [ui for ui in MENU if ui != "qt" or args.qt]
    if "qt" in targets and not args.qt:
        parser.error("检查 qt 需要用 --qt 指定可执行文件")
    print(f"seed={args.seed} steps={args.steps}", flush=True)
    failed = []
    for ui in targets:
        binary = args.qt if ui == "qt" else Path(f"target/debug/musicplayer-{ui}")
        try:
            isolated(ui, binary, args.seed, args.steps)
        except (OSError, subprocess.SubprocessError) as error:
            print(f"{ui} 失败，{error}", file=sys.stderr)
            failed.append(ui)
    if failed:
        sys.exit(f"失败目标 {', '.join(failed)}，seed={args.seed} steps={args.steps}")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        _, _, name, executable, seed, steps = sys.argv
        play_trace(name, executable, list(sequence(int(seed), int(steps))), profile_root())
    else:
        main()
