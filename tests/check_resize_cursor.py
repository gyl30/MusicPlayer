#!/usr/bin/env python3
"""在独立 X11 会话中测试窗口管理器接管拖动后的真实鼠标指针。"""
from pathlib import Path
import subprocess
import sys

from Xlib import display
from Xlib.protocol import rq

from check_ui_layout import wait_for
from x11_session import player_env, profile_root, run_isolated, xdo


class CursorImage(rq.ReplyRequest):
    # python-xlib 没有封装 XFixesGetCursorImage。比较像素，不依赖系统指针主题或名称。
    _request = rq.Struct(rq.Card8("opcode"), rq.Opcode(4), rq.RequestLength())
    _reply = rq.Struct(rq.ReplyCode(), rq.Pad(1), rq.Card16("sequence_number"),
                       rq.ReplyLength(), rq.Pad(24), rq.Binary("pixels"))


def exercise(screen, player):
    window = subprocess.check_output(
        ["xdotool", "search", "--onlyvisible", "--sync", "--pid", str(player.pid), "--name", "MusicPlayer"],
        timeout=10, text=True).splitlines()[-1]

    def geometry():
        fields = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True)
        return {k: int(v) for k, v in (line.split("=") for line in fields.splitlines())}

    def cursor(x, y):
        xdo("mousemove", "--window", window, x, y)
        return CursorImage(display=screen.display, opcode=screen.display.get_extension_major("XFIXES")).pixels

    def drag(dx, dy):
        xdo("mousedown", 1)
        xdo("mousemove_relative", "--", dx, dy)
        xdo("mouseup", 1)

    arrow = cursor(90, 360)
    # 先缩放一次，然后移动标题栏，确保两种拖动都不会锁住指针。
    for horizontal, vertical in [(1, 0), (0, 1), (-1, 0), (0, -1),
                                 (1, 1), (-1, -1), (1, -1), (-1, 1)]:
        before = geometry()
        x = {-1: 3, 0: 180, 1: before["WIDTH"] - 3}[horizontal]
        y = {-1: 3, 0: 180, 1: before["HEIGHT"] - 3}[vertical]
        assert cursor(x, y) != arrow, f"移至边框 ({x}, {y}) 后没有显示缩放指针"
        drag(-horizontal * 16, -vertical * 16)
        after = geometry()
        assert (after["WIDTH"] < before["WIDTH"]) == bool(horizontal), (before, after)
        assert (after["HEIGHT"] < before["HEIGHT"]) == bool(vertical), (before, after)
        assert cursor(90, 360) == arrow, f"离开边框 ({x}, {y}) 后指针未恢复"
        if (horizontal, vertical) == (1, 0):
            assert cursor(120, 22) == arrow
            drag(24, 10)
            assert geometry()["X"] != after["X"], "标题栏未移动窗口"


def check(binary):
    root = profile_root()
    config = root / "i3.conf"
    config.write_text('# i3 config file (v4)\nfont pango:Sans 10\nfor_window [class=".*"] floating enable, border none\n')
    env = dict(player_env(root / "data"), XDG_RUNTIME_DIR=str(root))
    env.pop("I3SOCK", None)
    screen = display.Display()
    screen.xfixes_query_version()
    wm = subprocess.Popen(["i3", "-c", config], env=env)
    try:
        wait_for(lambda: screen.screen().root.get_full_property(screen.intern_atom("_NET_SUPPORTED"), 0),
                 "窗口管理器未就绪")
        player = subprocess.Popen([binary], env=env)
        try:
            exercise(screen, player)
            print("标题栏移动和八个方向的窗口缩放指针检查通过")
        finally:
            player.terminate()
            player.wait(timeout=5)
    finally:
        wm.terminate()
        wm.wait(timeout=5)
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(sys.argv[2])
    else:
        run_isolated(__file__, Path(sys.argv[1]).resolve(strict=True))
