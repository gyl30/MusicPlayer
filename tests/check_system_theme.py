#!/usr/bin/env python3
"""用独立的桌面门户回放系统明暗变化，不改动实际桌面的设置。"""
import argparse
from pathlib import Path
import subprocess
import sys
import time

import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib
from Xlib import display

from check_ui_layout import capture, click, wait_for
from fuzz_ui import COLORS, MENU, saved
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo

SETTINGS = "org.freedesktop.portal.Settings"
APPEARANCE = "org.freedesktop.appearance"


class Portal(dbus.service.Object):
    scheme = 1
    reads = 0

    @dbus.service.method(SETTINGS, in_signature="ss", out_signature="v")
    def Read(self, namespace, key):
        if (namespace, key) != (APPEARANCE, "color-scheme"):
            raise dbus.exceptions.DBusException("unknown setting")
        self.reads += 1
        return dbus.UInt32(self.scheme, variant_level=2)

    @dbus.service.signal(SETTINGS, signature="ssv")
    def SettingChanged(self, namespace, key, value):
        pass

    def change(self, scheme):
        self.scheme = scheme
        self.SettingChanged(APPEARANCE, "color-scheme", dbus.UInt32(scheme))


def check(ui, binary):
    root = profile_root()
    DBusGMainLoop(set_as_default=True)
    name = dbus.service.BusName("org.freedesktop.portal.Desktop", dbus.SessionBus())
    portal = Portal(name, "/org/freedesktop/portal/desktop")
    screen = display.Display()

    def wait(condition, message):
        def poll():
            loop = GLib.MainContext.default()
            while loop.pending():
                loop.iteration(False)
            return condition()
        return wait_for(poll, message, timeout=10, interval=.02)

    def expect(theme):
        wait(lambda: capture(window).getpixel((515, 112)) == COLORS[theme],
             f"{ui} 系统设置 {portal.scheme} 时未切换到 {theme}")

    def select(current, target):
        dy = {"Xp": -8, "Mac": -10}.get(current, 0)
        x, y, gap = MENU[ui]
        click(513, 246 + dy)
        click(x, y + dy + gap * list(COLORS).index(target))
        expect(target)

    try:
        for restart in (False, True):
            reads = portal.reads
            app = subprocess.Popen([binary], env=player_env(root / "rust"))
            try:
                wait(lambda: portal.reads > reads, "未读取系统配色")
                window = wait(lambda: visible_player(screen), "播放器未启动")
                xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
                if not restart:
                    expect("Dark")
                    portal.change(0)
                    expect("Light")
                    select("Light", "Xp")
                    portal.change(1)
                    expect("Dark")
                else:
                    expect("Xp")
                    select("Xp", "Mac")
                    portal.change(1)
                    expect("Dark")
                    portal.change(2)
                    expect("Mac")
                    portal.change(1)
                    expect("Dark")
                    select("Dark", "Xp")
                    portal.change(1)
                    time.sleep(.25)
                    expect("Xp")
                    select("Xp", "Dark")
                    portal.change(0)
                    expect("Xp")
                close_player(screen, window)
                assert app.wait(timeout=8) == 0
                assert saved(root, ui)[0] == ("Xp" if restart else "Dark")
            finally:
                if app.poll() is None:
                    app.kill()
                    app.wait()
            portal.change(2)
        print(ui, "系统主题与亮色恢复通过", flush=True)
    finally:
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        targets = [name for name in MENU if name != "qt"]
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--qt", type=Path, help="验证指定的 Qt 可执行文件")
        parser.add_argument("--ui", choices=targets, action="append")
        args = parser.parse_args()
        if args.qt:
            run_isolated(__file__, "qt", args.qt.resolve(strict=True))
        for ui in args.ui or ([] if args.qt else targets):
            binary = Path(f"target/debug/musicplayer-{ui}").resolve(strict=True)
            run_isolated(__file__, ui, binary)
