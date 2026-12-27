#!/usr/bin/env python3
"""在真实窗口分开发送滚轮按下和释放，验证一次刻度只改变一次音量。"""
import argparse
from pathlib import Path
import subprocess
import sys
import time

from Xlib import display
from check_ui_layout import click, wait_for
from fuzz_ui import MENU, saved
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def check(ui, binary):
    root = profile_root()
    screen = display.Display()
    player = subprocess.Popen([binary], env=player_env(root / "rust"))
    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
        time.sleep(.8)
        click(483, 191)
        xdo("key", "Home")
        xdo("mousemove", 483, 191)
        for button in (4, 4, 5, 4, 4):
            xdo("mousedown", button, "sleep", .02, "mouseup", button)
        close_player(screen, window)
        if player.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        volume = saved(root, ui)[2]
        if volume != 15:
            raise AssertionError(f"{ui} 从零向上四格、向下一格，音量应为 15%，实际为 {volume}%")
        print(ui, "滚轮步进通过", flush=True)
    finally:
        if player.poll() is None:
            player.kill()
            player.wait()
        screen.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ui", choices=MENU, action="append")
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
    args = parser.parse_args()
    for ui in args.ui or [name for name in MENU if name != "qt" or args.qt]:
        binary = args.qt if ui == "qt" else args.bin_dir / f"musicplayer-{ui}"
        if binary is None:
            parser.error("请用 --qt 指定 Qt 可执行文件")
        run_isolated(__file__, ui, binary.resolve(strict=True))


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        main()
