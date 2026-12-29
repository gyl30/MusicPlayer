#!/usr/bin/env python3
"""在独立 X11 会话里从外部窗口拖入歌曲，再按行的上下半区排序。"""
import argparse
from contextlib import closing
from pathlib import Path
import sqlite3
import subprocess
import sys
import time

from Xlib import display
from check_ui_interaction import samples
from check_ui_layout import click, wait_for
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def file_source(uri):
    import gi
    gi.require_version("Gtk", "3.0")
    gi.require_version("Gdk", "3.0")
    from gi.repository import Gdk, Gtk

    window = Gtk.Window(title="文件")
    window.move(800, 230)
    window.set_default_size(220, 150)
    button = Gtk.Button(label="拖入歌曲")
    button.drag_source_set(Gdk.ModifierType.BUTTON1_MASK, [], Gdk.DragAction.COPY)
    button.drag_source_add_uri_targets()
    button.connect("drag-data-get", lambda _, ctx, data, info, ts: data.set_uris([uri]))
    window.add(button)
    window.show_all()
    Gtk.main()


def exercise(ui, db, path):
    def songs(playlist):
        return [row[0] for row in db.execute(
            "SELECT path FROM entries JOIN tracks ON track=tracks.id WHERE list=? ORDER BY position",
            (playlist,))]

    first = db.execute("SELECT id FROM lists").fetchone()[0]
    original = wait_for(lambda: len(songs(first)) == 3 and songs(first), "未导入三首测试歌曲")
    with db:
        second = db.execute("INSERT INTO lists(name) VALUES('目标歌单')").lastrowid
    time.sleep(2)
    xdo("mousemove", 900, 300, "mousedown", 1, "mousemove", 870, 302)
    xdo("mousemove", 780, 310, "mousemove", 630, 320, "mousemove", 460, 320)
    xdo("mousemove", 360, 325, "mousemove", 240, 329, "mousemove", 187, 330, "mouseup", 1)
    wait_for(lambda: songs(second) == [str(path)], "拖入文件没有落在第二个歌单")
    if songs(first) != original:
        raise AssertionError("拖入另一个歌单时改变了当前歌单")

    click(22, 290)
    time.sleep(.4)
    swapped = [original[1], original[0], original[2]]
    for start, end, expected in [(330, 382, swapped), (370, 318, original)]:
        xdo("mousemove", 110, start, "mousedown", 1)
        xdo("mousemove", 127, start, "mousemove", 143, start)
        xdo("mousemove", 145, 350, "mousemove", 151, end)
        xdo("mousemove", 157, end, "mouseup", 1)
        wait_for(lambda: songs(first) == expected, f"拖动 {start} → {end} 后顺序不对")
        time.sleep(.3)

    if ui == "gtk4":
        xdo("mousemove", 110, 370, "mousedown", 1)
        xdo("mousemove", 127, 370, "mousemove", 143, 370)
        with db:
            db.execute("DELETE FROM entries WHERE list=? AND track=(SELECT id FROM tracks WHERE path=?)",
                       (first, original[0]))
        time.sleep(2)
        xdo("mousemove", 145, 350, "mousemove", 151, 382)
        xdo("mousemove", 157, 382, "mouseup", 1)
        wait_for(lambda: songs(first) == [original[2], original[1]], "行号改变后没有拖动原曲目")


def check(ui):
    root = profile_root()
    paths = samples(root)
    screen = display.Display()
    player = subprocess.Popen([f"target/debug/musicplayer-{ui}", *paths[:3]], env=player_env(root / "rust"))
    source = subprocess.Popen([sys.executable, __file__, "--source", paths[3].as_uri()])
    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
            exercise(ui, db, paths[3])
        close_player(screen, window)
        if player.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        print(ui, "拖放通过", flush=True)
    finally:
        for process in (source, player):
            if process.poll() is None:
                process.kill()
                process.wait()
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--source"]:
        file_source(sys.argv[2])
    elif sys.argv[1:2] == ["--child"]:
        check(sys.argv[2])
    else:
        targets = [ui for ui in MENU if ui != "qt"]
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--ui", choices=targets, action="append")
        for ui in parser.parse_args().ui or targets:
            run_isolated(__file__, ui)
