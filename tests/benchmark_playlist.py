#!/usr/bin/env python3
"""在隔离的 Slint 窗口测量移除首曲和撤销到下一行更新的时间。"""
from contextlib import closing
from pathlib import Path
import sqlite3
import statistics
import subprocess
import sys
import time

from Xlib import X, XK, display
from Xlib.ext import xtest

from check_ui_layout import click, wait_for
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def measure(binary):
    screen = display.Display()
    data = profile_root() / "rust"
    app = subprocess.Popen([binary], env=player_env(data))

    def row(number=2):
        return window.get_image(48, 319 + (number - 1) * 40, 55, 22, X.ZPixmap, 0xffffffff).data

    def change(undo, expected, track=1):
        keys = ["Control_L", "z"] if undo else ["Delete"]
        codes = [screen.keysym_to_keycode(XK.string_to_keysym(key)) for key in keys]
        if row(track + 1) == expected:
            raise AssertionError("操作前下一行已是目标歌曲")
        start = time.monotonic_ns()
        for code in codes:
            xtest.fake_input(screen, X.KeyPress, code)
        for code in reversed(codes):
            xtest.fake_input(screen, X.KeyRelease, code)
        screen.sync()
        wait_for(lambda: row(track + 1) == expected, "下一行没有显示预期歌曲", interval=.0005)
        elapsed = (time.monotonic_ns() - start) / 1e6
        tracks = db.execute("SELECT track FROM entries WHERE list=1 ORDER BY position").fetchall()
        if tracks != [(i,) for i in range(1, 1001) if undo or i != track]:
            raise AssertionError("歌单顺序与预期不符")
        return elapsed

    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        with closing(sqlite3.connect(data / "library.sqlite3")) as db:
            time.sleep(.6)
            blank = row()
            db.executescript(Path(__file__).with_name("playlist_edit.sql").read_text())
            collapsed = wait_for(lambda: (pixels := row()) != blank and pixels, "歌单尚未载入")
            click(22, 290)
            second = wait_for(lambda: (pixels := row()) != collapsed and pixels, "未展开默认歌单")
            third = row(3)
            if second == third:
                raise AssertionError("无法区分第二、三首歌")
            remove, undo = [], []
            for _ in range(12):
                click(125, 330)
                remove.append(change(False, third))
                time.sleep(.12)
                undo.append(change(True, second))
            fifth, sixth = row(5), row(6)
            click(125, 450)
            change(False, sixth, track=4)
            time.sleep(.12)
            change(True, fifth, track=4)
            if row() != second:
                raise AssertionError("撤销后列表顶部发生跳动")
            if db.execute("SELECT count(*) FROM entries").fetchone() != (40000,):
                raise AssertionError("歌单条目数量不符")
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        for name, times in [("移除", remove), ("撤销", undo)]:
            print(name, "中位毫秒", statistics.median(times[1:]), "各轮", *times[1:])
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        measure(sys.argv[2])
    elif len(sys.argv) == 2:
        run_isolated(__file__, Path(sys.argv[1]).resolve(strict=True))
    else:
        sys.exit("用法：benchmark_playlist.py <musicplayer-slint>")
