#!/usr/bin/env python3
"""在 X11 隔离窗口内验证尺寸切换、长歌词换行和点击定位。"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from Xlib import display
from check_ui_layout import capture, click, wait_for
from check_ui_parity import meter_length, samples
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def music(root):
    folder = samples(root)
    lines = [
        "微风吹过海面我听见遥远的潮声沿着小路一直走向灯塔",
        "小船靠岸",
        "山谷里的晨雾渐渐散去阳光落在窗前的花朵上",
        "Clouds drift over the distant hills and the winding path leads home",
        "第一个清晨",
    ] + [f"沿岸散记 · 第 {i} 行" for i in range(6, 21)]
    (folder / "01.lrc").write_text("".join(
        f"[{i // 10:02}:{i % 10 * 6:02}.00]{line}\n" for i, line in enumerate(lines)), encoding="utf8")
    return folder


def check_track(image):
    compact = image.width < 482
    top = 310 if compact else (316 if image.width < 522 else 313)
    height = 30 if compact else 36
    ys = [y for y in range(285, image.height)
          if image.getpixel((30, y)) in [(227, 238, 252), (228, 238, 251)]]
    if not ys or abs(ys[0] - top) > 1 or abs(ys[-1] + 1 - top - height) > 1:
        raise AssertionError(f"{image.size} 首行应位于 {top}、高 {height}，实测 {ys[:1]} 到 {ys[-1:]}")


def check_caption(image, center, height, lines):
    side = image.width >= 700
    x = image.width - 300 if side else 38
    ys = [y for y in range(60 if side else 285, image.height - 10)
          if image.getpixel((x, y)) == (227, 238, 252)]
    if not ys or abs((ys[0] + ys[-1]) / 2 - center) > 2 or abs(ys[-1] - ys[0] + 1 - height) > 3:
        raise AssertionError(f"{image.size} 歌词应居中于 {center}、高 {height}，实测 {ys[:1]} 到 {ys[-1:]}")
    left = image.width - 325 if side else 38
    # 逐字着色后，已唱的蓝字和待唱的灰字都属于当前行。
    ink = [y for y in range(ys[0], ys[-1] + 1)
           if any(r < 145 and g < 165 for r, g, _ in
                  image.crop((left, y, image.width - 35, y + 1)).getdata())]
    count = int(bool(ink)) + sum(b - a > 3 for a, b in zip(ink, ink[1:]))
    if count != lines:
        raise AssertionError(f"{image.size} 应显示 {lines} 行高亮文字，实测 {count}")


def exercise(ui, window, folder, output):
    def snap(name, width, height):
        xdo("windowsize", window.id, width, height)
        wait_for(lambda: capture(window).size == (width, height), f"窗口无法调整至 {width}×{height}")
        time.sleep(.7)
        image = capture(window)
        image.save(output / f"{ui}-{name}.png")
        if image.size != (width, height):
            raise AssertionError(f"{name} 目标尺寸 {width}×{height}，布局后为 {image.size}")
        return image

    if ui == "qt":
        click(437, 246)
        xdo("key", "Down", "Down", "Return")
        time.sleep(1)
        xdo("type", folder)
        xdo("key", "Return")
        time.sleep(1.2)
        xdo("windowfocus", window.id)
    click(22, 290)
    click(124, 330, 2)
    time.sleep(.9)
    xdo("key", "space")
    click(120, 410)
    for name, width, height in [
        ("normal", 540, 740), ("small", 340, 400), ("compact", 420, 610),
        ("row-before", 481, 620), ("row-after", 482, 620),
        ("player-before", 521, 640), ("player-after", 522, 640),
        ("column-before", 821, 640), ("column-after", 822, 640), ("wide", 960, 720),
    ]:
        check_track(snap(name, width, height))
    xdo("windowsize", window.id, 540, 740)
    time.sleep(.35)
    click(474, 246)
    wait_for(lambda: capture(window).width == 900, "歌词侧栏没有展开")
    check_caption(snap("lyrics", 900, 740), 392, 74, 2)
    check_caption(snap("split", 700, 600), 322, 74, 2)
    check_caption(snap("direct-shrink", 340, 400), 332, 56, 2)
    check_caption(snap("overlay", 699, 600), 430, 46, 1)
    check_caption(snap("short", 340, 400), 332, 56, 2)
    restored = snap("reflow", 900, 740)
    check_caption(restored, 392, 74, 2)
    click(715, 452)
    time.sleep(1)
    second = snap("seek", 900, 740)
    check_caption(second, 392, 46, 1)
    before, after = (meter_length(frame, 227, 154, 263) for frame in (restored, second))
    if abs(before - 12) > 2 or abs(after - 24) > 2:
        raise AssertionError(f"点击第二句应跳到第 6 秒，进度条实测 {before} → {after} 像素")
    click(715, 345)
    time.sleep(1.5)
    first = capture(window)
    check_caption(first, 392, 74, 2)
    if abs(meter_length(first, 227, 154, 263) - before) > 2:
        raise AssertionError("点击长句第二行未回到首句时间戳")
    xdo("windowsize", window.id, 699, 600)
    wait_for(lambda: capture(window).size == (699, 600), "无法恢复覆盖模式")
    time.sleep(.5)
    click(634, 246)
    wait_for(lambda: capture(window).getpixel((30, 330)) in [(227, 238, 252), (228, 238, 251)],
             "关闭歌词后未恢复歌单")
    time.sleep(.4)
    if capture(window).size != (699, 600):
        raise AssertionError("关闭覆盖层时窗口意外缩小")
    xdo("mousemove", 642, 191, "mousedown", 1, "mouseup", 1, "mousemove", 1100, 800)
    wait_for(lambda: abs(meter_length(capture(window), 604, 191, 77) - 38) <= 3,
             "快速点击后立即移出窗口，音量未变为约一半")
    xdo("key", "Home")
    wait_for(lambda: meter_length(capture(window), 604, 191, 77) <= 2, "音量键盘焦点丢失")
    xdo("windowsize", window.id, 540, 740)
    wait_for(lambda: capture(window).size == (540, 740), "关闭覆盖层后无法还原窗口")
    right = window.get_geometry().root.get_geometry().width
    start = right - 540 - 35
    xdo("windowmove", window.id, start, 0)
    time.sleep(.35)

    def at(x, width):
        geometry = window.get_geometry()
        return (geometry.x, geometry.y, geometry.width, geometry.height) == (x, 0, width, 740)

    click(start + 474, 246)
    wait_for(lambda: at(right - 900, 900), "靠近右缘展开歌词时窗口未完整移入屏幕")
    time.sleep(.7)
    reopened = capture(window)
    reopened.save(output / f"{ui}-reopened.png")
    check_caption(reopened, 392, 74, 2)
    click(right - 900 + 474, 246)
    wait_for(lambda: at(start, 540), "收起歌词时未恢复窗口位置和大小")


def check(ui, binary, output, folder):
    screen = display.Display()
    player = subprocess.Popen([binary] if ui == "qt" else [binary, folder],
                              env=player_env(profile_root() / "rust"))
    try:
        w = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", w.id, 0, 0, "windowfocus", w.id, "mousemove", 1190, 805)
        time.sleep(1)
        exercise(ui, w, folder, Path(output))
        close_player(screen, w)
        if player.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        print(ui, "尺寸回放通过", flush=True)
    finally:
        if player.poll() is None:
            player.kill()
            player.wait()
        screen.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--ui", choices=MENU, action="append")
    parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as temp:
        folder = music(Path(temp))
        for ui in args.ui or [u for u in MENU if u != "qt" or args.qt]:
            binary = args.qt if ui == "qt" else args.bin_dir / f"musicplayer-{ui}"
            if binary is None:
                parser.error("请用 --qt 指定 Qt 可执行文件")
            run_isolated(__file__, ui, binary.resolve(strict=True), args.output.resolve(), folder, timeout=110)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        main()
