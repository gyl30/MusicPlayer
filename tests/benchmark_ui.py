#!/usr/bin/env python3
"""用 XTest 测量播放模式按键到目标图标出现的延迟，单位为毫秒。"""
from pathlib import Path
import statistics
import subprocess
import sys
import time

from Xlib import X, XK, display
from Xlib.ext import xtest

from fuzz_ui import saved
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player


def measure(ui, binary):
    screen = display.Display()
    root = profile_root()
    player = subprocess.Popen([binary], env=player_env(root / "rust"))

    def key(name):
        code = screen.keysym_to_keycode(XK.string_to_keysym(name))
        for kind in (X.KeyPress, X.KeyRelease):
            xtest.fake_input(screen, kind, code)
        screen.sync()

    def icon():
        return window.get_image(198, 184, 18, 15, X.ZPixmap, 0xffffffff).data

    try:
        deadline = time.monotonic() + 12
        while not (window := visible_player(screen)):
            if time.monotonic() > deadline or player.poll() is not None:
                raise RuntimeError("窗口未就绪")
            time.sleep(.05)
        window.set_input_focus(X.RevertToParent, X.CurrentTime)
        screen.sync()
        time.sleep(1)
        for _ in range(4 if ui in ("slint", "tauri") else 1):
            key("Tab")
            time.sleep(.16)

        # 校准完整的四种模式，忽略重绘时的空白帧与焦点边框变化。
        expected = []
        for _ in range(4):
            key("Return")
            time.sleep(.4)
            expected.append(icon())
        if len(set(expected)) != 4:
            raise AssertionError("未观察到四个不同的播放模式图标")

        times = []
        for i in range(21):
            time.sleep(.051 + (i * 17 % 80) / 1000)
            start = time.monotonic_ns()
            key("Return")
            while icon() != expected[i % 4]:
                if time.monotonic_ns() - start > 2_000_000_000:
                    raise AssertionError(f"第 {i+1} 次未显示目标模式")
                time.sleep(.0005)
            times.append((time.monotonic_ns() - start) / 1e6)
        close_player(screen, window)
        if player.wait(timeout=8) or saved(root, ui) != ("Light", 1, 80):
            raise AssertionError("退出后会话不匹配")
        print(ui, statistics.median(times), *times, flush=True)
    finally:
        if player.poll() is None:
            player.kill()
            player.wait()
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        measure(*sys.argv[2:])
    elif len(sys.argv) == 3 and sys.argv[1] in {"slint", "iced", "gpui", "tauri", "egui"}:
        run_isolated(__file__, sys.argv[1], Path(sys.argv[2]).resolve(strict=True))
    else:
        sys.exit("用法：benchmark_ui.py <egui|gpui|slint|iced|tauri> <可执行文件>")
