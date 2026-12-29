#!/usr/bin/env python3
"""测量 Slint 歌单搜索从按键到结果数量和首曲更新的时间。"""
from contextlib import closing
import hashlib
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import time

import psutil
from Xlib import X, XK, display
from Xlib.ext import xtest

from check_ui_layout import wait_for
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def measure(binary):
    screen = display.Display()
    data = profile_root() / "rust"
    player = subprocess.Popen([binary], env=player_env(data))

    def pixels(x, y, w, h):
        return window.get_image(x, y, w, h, X.ZPixmap, 0xffffffff).data

    def result():
        return pixels(370, 275, 110, 24), pixels(45, 358, 200, 24)

    def change(key, target):
        code = screen.keysym_to_keycode(XK.string_to_keysym(key))
        if result() == target:
            raise AssertionError("操作前已经显示目标结果")
        start = time.monotonic_ns()
        for event in (X.KeyPress, X.KeyRelease):
            xtest.fake_input(screen, event, code)
        screen.flush()
        wait_for(lambda: result() == target, "未显示预期结果", interval=.001)
        elapsed = (time.monotonic_ns() - start) / 1e6
        time.sleep(.1)
        return elapsed

    try:
        window = wait_for(lambda: visible_player(screen), "窗口未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        time.sleep(.5)
        blank = pixels(40, 318, 140, 24)
        with closing(sqlite3.connect(data / "library.sqlite3")) as db:
            db.executescript(Path(__file__).with_name("playlist_edit.sql").read_text())
            assert db.execute("SELECT count(*) FROM entries").fetchone() == (40000,)
        wait_for(lambda: pixels(40, 318, 140, 24) != blank, "未载入歌单")
        xdo("key", "--delay", 90, "ctrl+f")
        xdo("type", "--delay", 15, "artist ")
        time.sleep(.6)
        broad = result()
        xdo("key", "9")
        time.sleep(.4)
        narrow = result()
        if any(a == b for a, b in zip(broad, narrow)):
            raise AssertionError("未观察到结果数量和首曲变化")
        process = psutil.Process(player.pid)
        samples = []
        for _ in range(9):
            wide_ms = change("BackSpace", broad)
            memory = process.memory_full_info().pss / 2**20
            narrow_ms = change("9", narrow)
            samples.append(dict(broad_ms=wide_ms, narrow_ms=narrow_ms, broad_pss_mib=memory))
        close_player(screen, window)
        if player.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        digest = hashlib.sha256(b"".join(broad + narrow)).hexdigest()
        print(json.dumps(dict(samples=samples, pixels=digest)))
    finally:
        if player.poll() is None:
            player.kill()
            player.wait()
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        measure(sys.argv[2])
    elif len(sys.argv) == 2:
        run_isolated(__file__, Path(sys.argv[1]).resolve(strict=True))
    else:
        sys.exit("用法：benchmark_search.py <musicplayer-slint>")
