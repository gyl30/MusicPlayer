#!/usr/bin/env python3
"""在临时 X11 和 D-Bus 会话中验证导入、托盘或播放与会话恢复。"""

import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import time
import wave

from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def check(executable, playback):
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib
    from Xlib import display

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    interface = "org.kde.StatusNotifierWatcher"

    class Watcher(dbus.service.Object):
        item = None

        @dbus.service.method(interface, in_signature="s")
        def RegisterStatusNotifierItem(self, name):
            self.item = str(name)

        @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
        def Get(self, _interface, _name):
            return dbus.Boolean(True)

    class Notifications(dbus.service.Object):
        @dbus.service.method("org.freedesktop.Notifications", in_signature="susssasa{sv}i", out_signature="u")
        def Notify(self, app, replaces, icon, summary, body, actions, hints, timeout):
            messages.append((str(summary), str(body)))
            return len(messages)

    messages = []
    notifications = Notifications(dbus.service.BusName("org.freedesktop.Notifications", bus),
                                  "/org/freedesktop/Notifications")
    watcher = None
    screen = display.Display()
    root = profile_root()
    song = root / "测试 音频.wav"
    with wave.open(str(song), "wb") as wav:
        wav.setparams((1, 2, 8000, 0, "NONE", ""))
        wav.writeframes(bytes(16_000 * 25))
    songs = [song]
    if playback:
        second = root / "下一首.wav"
        second.write_bytes(song.read_bytes())
        songs.append(second)

    def visible():
        return visible_player(screen)

    def received_hint():
        return bool(messages)

    def lyrics_and_selection(window):
        from check_ui_layout import capture
        frame = capture(window)
        return frame.width == 900 and frame.getpixel((30, 330)) != frame.getpixel((30, 370))

    def imported():
        if not database.exists():
            return False
        with sqlite3.connect(database) as connection:
            return connection.execute("SELECT path FROM tracks ORDER BY id").fetchall() == [(str(p),) for p in songs]

    def wait(condition):
        deadline = time.monotonic() + 12
        loop = GLib.MainContext.default()
        while time.monotonic() < deadline:
            while loop.pending():
                loop.iteration(False)
            if process.poll() is not None:
                raise RuntimeError(f"播放器提前退出 {process.returncode}")
            result = condition()
            if result:
                return result
            time.sleep(0.05)
        raise TimeoutError(condition.__name__)

    def exercise(window):
        # 与 Qt 基准使用同一套窗口坐标。通过 XTest 发送真实按键和鼠标事件。
        def click(x, y, count=1):
            xdo("mousemove", "--window", window.id, x, y,
                "click", "--repeat", count, "--delay", 60, 1)

        time.sleep(0.6)
        size = window.get_geometry()
        assert (size.width, size.height) == (540, 740), (size.width, size.height)
        xdo("windowfocus", window.id)
        xdo("key", "ctrl+f")
        xdo("key", "Escape")
        time.sleep(0.35)
        click(22, 290)
        click(120, 330, 2)
        time.sleep(1)
        xdo("key", "ctrl+Right")
        time.sleep(0.8)
        xdo("key", "space")
        xdo("key", "Right")
        click(207, 191)
        click(425, 191)
        xdo("windowsize", window.id, "600", "760")
        time.sleep(0.4)

    expected_messages = []
    for with_tray in ((False,) if playback else (False, True, True)):
        if with_tray:
            if watcher is None:
                watcher = Watcher(dbus.service.BusName(interface, bus), "/StatusNotifierWatcher")
            watcher.item = None
        profile = root / ("tray" if with_tray else "plain")
        database = profile / "library.sqlite3"
        process = subprocess.Popen([executable, *map(str, songs)],
                                   env=player_env(profile))
        try:
            window = wait(visible)
            wait(imported)
            if playback:
                exercise(window)
            if with_tray:
                wait(lambda: watcher.item)
            check_view = with_tray and Path(executable).name == "musicplayer-gpui"
            if check_view:
                from check_ui_layout import click
                xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
                click(22, 290)
                click(120, 330)
                click(474, 246)
                wait(lambda: lyrics_and_selection(window))
            assert messages == expected_messages, messages
            close_player(screen, window)
            if with_tray:
                wait(lambda: not visible())
                wait(received_hint)
                expected_messages = [("MusicPlayer 仍在运行", "窗口已隐藏到系统托盘，可从托盘图标重新打开或退出。")]
                item = bus.get_object(watcher.item, "/StatusNotifierItem")
                item.Activate(0, 0, dbus_interface="org.kde.StatusNotifierItem")
                restored = wait(visible)
                if check_view:
                    wait(lambda: lyrics_and_selection(restored))
                menu = dbus.Interface(bus.get_object(watcher.item, "/MenuBar"), "com.canonical.dbusmenu")
                _, layout = menu.GetLayout(0, 1, dbus.Array([], signature="s"))
                quit_id = next(row[0] for row in layout[2] if row[1].get("label") == "退出")
                menu.Event(quit_id, "clicked", dbus.Int32(0), 0)
            if process.wait(timeout=8) != 0:
                raise RuntimeError(f"播放器退出异常 {process.returncode}")
            loop = GLib.MainContext.default()
            while loop.pending():
                loop.iteration(False)
            assert messages == expected_messages, messages
            with sqlite3.connect(database) as connection:
                session = connection.execute("SELECT state FROM sessions").fetchone()
                if not session:
                    raise RuntimeError(f"{profile.name} 退出时未保存会话")
                if playback:
                    state = json.loads(session[0])
                    assert state["playlist"] == state["queue"] == 1, state
                    assert state["current"] == 2, state
                    assert 5000 <= state["position_ms"] < 10000, state
                    assert state["mode"] == "SingleLoop", state
                    assert state["volume"] == 0 and state["unmuted"] == 80, state
                    assert state["window_size"] == [600, 760, False], state
            if playback:
                process = subprocess.Popen([executable],
                    env=player_env(profile))
                window = wait(visible)
                time.sleep(0.8)
                size = window.get_geometry()
                assert (size.width, size.height) == (600, 760), (size.width, size.height)
                xdo("windowfocus", window.id, "key", "Right")
                time.sleep(.3)
                close_player(screen, window)
                if process.wait(timeout=8) != 0:
                    raise RuntimeError("恢复会话后退出异常")
                with sqlite3.connect(database) as connection:
                    saved = json.loads(connection.execute("SELECT state FROM sessions").fetchone()[0])
                    assert saved == state, (state, saved)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    notifications.remove_from_connection()
    screen.close()
    print(f"{Path(executable).name} 通过", flush=True)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--child":
        check(sys.argv[2], sys.argv[3] == "playback")
    else:
        playback = "--playback" in sys.argv
        binaries = [arg for arg in sys.argv[1:] if arg != "--playback"] or [
            f"target/debug/musicplayer-{ui}"
            for ui in ("egui", "gpui", "gtk4", "iced", "slint", "tauri")
        ]
        for binary in binaries:
            run_isolated(__file__, Path(binary).resolve(strict=True), "playback" if playback else "tray")
