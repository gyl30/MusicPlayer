#!/usr/bin/env python3
"""在私有 X11 窗口中验证布局、焦点、按钮命中和歌词配色。"""

import argparse
from pathlib import Path
import subprocess
import sys
import time
import wave

from PIL import Image
from Xlib import X, display

from fuzz_ui import COLORS, MENU, saved
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def wait_for(condition, reason, timeout=5, interval=0.08):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = condition()
        if result:
            return result
        time.sleep(interval)
    raise AssertionError(reason)


def capture(window):
    geometry = window.get_geometry()
    size = geometry.width, geometry.height
    data = window.get_image(0, 0, *size, X.ZPixmap, 0xffffffff).data
    return Image.frombytes("RGB", size, data, "raw", "BGRX")


def click(x, y, count=1):
    xdo("mousemove", x, y, "click", "--repeat", count, "--delay", 70, 1, "mousemove", 1100, 800)


def check_layout(ui, window):
    # 连续六次 Tab 必须逐步改变可见焦点。Slint 先经过标题栏按钮。
    previous = capture(window)
    mode_tab = 4 if ui == "slint" else None
    for step in range(1, 7):
        xdo("key", "Tab")
        current = wait_for(lambda: changed_frame(window, previous), f"Tab 第 {step} 步没有可见焦点变化")
        if step == mode_tab:
            # 图标切换后焦点应留在同一个按钮，下一次按键仍然切换播放模式。
            for key in ("Return", "space"):
                xdo("key", key)
                current = wait_for(lambda: changed_frame(window, current), f"{key} 未切换播放模式图标")
        previous = current

    def resize(width, height):
        xdo("windowsize", window.id, width, height)
        wait_for(lambda: capture(window).size == (width, height), "窗口尺寸未生效")

    resize(340, 400)
    xdo("key", "--delay", 110, "ctrl+f")

    def separated():
        # 标题、间隔、短提示三个区域。避免比较不同字体抗锯齿产生的细小像素差异。
        image = capture(window)

        def ink(top, bottom):
            return sum(max(pixel) < 165 for pixel in image.crop((25, top, 315, bottom)).getdata())

        return ink(317, 339) > 70 and ink(343, 355) < 10 and ink(359, 383) > 70

    wait_for(separated, "340×400 搜索时歌单标题和空状态提示未分开")
    xdo("key", "Escape")
    for width in (502, 521, 522):
        resize(width, 530)

        # 大封面越过 x=153，紧凑封面在此之前结束。
        def correct_cover():
            color = capture(window).getpixel((153, 80))
            return (max(color) < 246) == (width >= 522)

        wait_for(correct_cover, f"宽度 {width} 时未按 Qt 可用宽度切换封面")
    resize(502, 530)
    click(317, 198)
    click(429, 198)
    return "Light", 2 if mode_tab else 0, 0


def changed_frame(window, previous):
    current = capture(window)
    return current if current != previous else None


def sample_song():
    path = profile_root() / "example.wav"
    with wave.open(str(path), "wb") as song:
        song.setparams((1, 2, 8000, 0, "NONE", ""))
        song.writeframes(bytes(16_000 * 30))
    path.with_suffix(".lrc").write_text("[00:00.00]当前<00:04.00>行文<00:08.00>字示<00:12.00>例\n[00:15.00]下一行文字示例\n", encoding="utf-8")
    return path


def check_lyrics(ui, window, theme, song):
    if ui == "qt":
        click(437, 246)
        xdo("key", "Down", "Return")
        time.sleep(0.5)
        xdo("type", str(song))
        xdo("key", "Return")
        time.sleep(1)
        xdo("windowfocus", window.id)
    click(22, 290)
    click(120, 330, 2)
    time.sleep(1)
    xdo("key", "space")
    if ui == "slint":
        image = capture(window)
        end = round(image.height * .55)
        top, middle, bottom = (image.getpixel((6, y)) for y in (8, (end + 8) // 2, end))
        if bottom != COLORS["Light"] or max(abs(a - b) for a, b in zip(top, bottom)) < 8:
            raise AssertionError("封面渐变未在窗口高度的 55% 处过渡到页面底色")
        if any(abs((a + b) / 2 - m) > 2 for a, m, b in zip(top, middle, bottom)):
            raise AssertionError("封面渐变中点颜色异常")
    click(513, 246)
    x, y, gap = MENU[ui]
    click(x, y + gap * list(COLORS).index(theme))
    wait_for(lambda: capture(window).getpixel((515, 112)) == COLORS[theme], "主题未生效")
    click(474, 238 if theme == "Xp" else 236)
    foreground, background = {
        "Xp": ((11, 79, 206), (220, 232, 251)),
        "Mac": ((20, 80, 168), (207, 227, 250)),
    }[theme]

    def highlighted():
        image = capture(window)
        if image.width < 890:
            return False
        colors = image.crop((560, 300, 865, 445)).getdata()
        if sum(c == background for c in colors) < 9000:
            return 0
        return sum(c == foreground for c in colors)

    wait_for(lambda: highlighted() > 50, f"{theme} 当前歌词的文字或背景色与 Qt 不一致")
    time.sleep(.45)
    first = highlighted()
    for _ in range(2):
        xdo("key", "Right")
        wait_for(lambda: highlighted() > first + 120, "快进后未逐字高亮")
        xdo("key", "Left")
        wait_for(lambda: highlighted() == first, "回退后未还原逐字高亮")
    return theme, 0, 80


def check(ui, binary, case):
    root = profile_root()
    song = sample_song() if case in ("Xp", "Mac") else None
    args = [binary, song] if song and ui != "qt" else [binary]
    screen = display.Display()
    player = subprocess.Popen(args, env=player_env(root / "rust"))
    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        time.sleep(0.8)
        expected = check_lyrics(ui, window, case, song) if song else check_layout(ui, window)
        close_player(screen, window)
        if player.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        actual = saved(root, ui)
        if actual != expected:
            raise AssertionError(f"操作后应保存 {expected}，实际为 {actual}")
    finally:
        if player.poll() is None:
            player.kill()
            player.wait()
        screen.close()
    print(f"{ui} {case} 通过", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ui", choices=MENU, action="append")
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--lyrics", action="store_true", help="增加需要音频输出的 XP 和 Mac 歌词测试")
    args = parser.parse_args()
    targets = args.ui or [ui for ui in MENU if ui != "qt" or args.qt]
    if "qt" in targets and not args.qt:
        parser.error("请用 --qt 指定 Qt 可执行文件")
    for ui in targets:
        binary = args.qt if ui == "qt" else Path(f"target/debug/musicplayer-{ui}")
        cases = ["layout", "Xp", "Mac"] if args.lyrics else ["layout"]
        for case in cases:
            run_isolated(__file__, ui, binary.resolve(strict=True), case)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        main()
