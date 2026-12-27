#!/usr/bin/env python3
"""在相同曲库和窗口尺寸下回放 Qt 及 Rust 日常操作，保留各阶段截图。"""
import argparse
from contextlib import closing
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from PIL import ImageChops
from Xlib import display
from check_ui_layout import capture, click, wait_for
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def samples(root):
    folder = root / "audio"
    folder.mkdir()
    titles = ["风从海上来", "薄雾与山谷", "夜航 · Night Ferry",
              "很长很长的标题用来检查窄窗口下是否仍能读完这行文字", "雨后的车站",
              "Tide Lines", "归鸟", "破晓", "城南旧路", "看见海岸", "回声", "午后的散步"]
    for index, title in enumerate(titles):
        artist = ("林野", "周遥", "乔木")[index % 3]
        subprocess.run(["ffmpeg", "-loglevel", "error", "-nostdin", "-f", "lavfi",
                        "-i", "anullsrc=r=16000:cl=mono", "-t", "125",
                        "-metadata", f"title={title}", "-metadata", "album=沿岸散记", "-metadata", "date=2024-03-16",
                        "-metadata", f"artist={artist}", folder / f"{index + 1:02}.flac"], check=True)
    (folder / "01.lrc").write_text("".join(
        f"[{i // 20:02}:{i % 20 * 3:02}.00]第 {i + 1:02} 行 · 海岸与山谷\n"
        for i in range(40)), encoding="utf8")
    return folder


def line_center(image):
    if image.width < 890:
        return -1
    rows = [y for y in range(45, 725) if image.getpixel((600, y)) == (227, 238, 252)]
    return (rows[0] + rows[-1]) / 2 if 42 <= len(rows) <= 48 else -1


def meter_length(image, x, y, width):
    return max(sum(b > r + 90 and b > 150 for r, _, b in
                   image.crop((x, row, x + width, row + 1)).getdata())
               for row in range(y - 2, y + 3))


def exercise(ui, screen, window, folder, output):
    failures = []

    def expect(condition, reason):
        if not condition:
            failures.append(reason)

    def snap(name, delay=.45):
        time.sleep(delay)
        image = capture(window)
        image.save(output / f"{ui}-{name}.png")
        return image

    if ui == "qt":
        click(437, 246)
        xdo("key", "Down", "Down", "Return")
        time.sleep(.7)
        xdo("type", folder)
        xdo("key", "Return")
        time.sleep(1.2)
        xdo("windowfocus", window.id)
    click(22, 290)
    click(124, 330, 2)
    time.sleep(.9)
    xdo("key", "space")
    click(120, 410)
    light = snap("light")
    expect(sum(max(pixel) < 185 for pixel in light.crop((270, 116, 340, 136)).getdata()) > 10,
           "播放区的专辑后缺少日期")
    for field, y, label in [("title", 68, "歌名"), ("artist", 103, "歌手"), ("album", 124, "专辑")]:
        before = capture(screen.screen().root).crop((165, 32, 640, 205))
        xdo("mousemove", 200, y, "mousemove", 203, y)
        time.sleep(1.3)
        hover = capture(screen.screen().root).crop((165, 32, 640, 205))
        hover.save(output / f"{ui}-{field}.png")
        box = ImageChops.difference(before, hover).getbbox()
        expect(box and box[2] - box[0] > 20 and box[3] - box[1] > 12, f"播放区{label}缺少悬停提示")
        xdo("mousemove", 1100, 800)
        time.sleep(.4)
    xdo("key", "--delay", 105, "ctrl+f")
    xdo("type", "tide")
    filtered = snap("filtered")
    xdo("key", "Escape")
    restored = snap("restored")
    bg = light.getpixel((25, 410))
    expect(bg != filtered.getpixel((25, 410)) and bg == restored.getpixel((25, 410)), "搜索后选区丢失")
    xdo("mousemove", 124, 410, "click", 3, "mousemove", 1190, 805)
    time.sleep(.4)
    capture(screen.screen().root).crop((0, 0, 700, 780)).save(output / f"{ui}-menu.png")
    xdo("key", "Escape")
    x, y, gap = MENU[ui]
    dy = 0
    for name, idx, next_dy in [("dark", 1, 0), ("xp", 2, -8), ("mac", 3, -10), ("reset", 0, 0)]:
        click(513, 246 + dy)
        click(x, y + dy + gap * idx)
        image = snap(name)
        dy = next_dy
        if name in ("xp", "mac"):
            color = (49, 106, 197) if name == "xp" else (47, 111, 204)
            rows = [j for j in range(365, 440) if image.getpixel((390, j)) == color]
            expect(len(rows) >= 26 and sum(min(image.getpixel((i, j))) > 225
                   for j in rows for i in range(470, 514)) > 6, f"{name} 选中行时长缺少白色文字")

    click(474, 246)
    lyrics = snap("lyrics", .9)
    xdo("mousemove", 680, 400, "click", "--repeat", 3, "--delay", 105, 5, "mousemove", 1190, 805)
    moved = snap("manual")
    xdo("windowsize", window.id, 650, 740)
    time.sleep(.3)
    xdo("windowsize", window.id, 900, 740)
    held = snap("hold", 1.1)
    returned = snap("return", 2.6)
    for stage, image, target in [("初始", lyrics, 391), ("手动", moved, 211),
                                 ("保持", held, 211), ("恢复", returned, 391)]:
        center = line_center(image)
        expect(abs(center - target) <= 3, f"{stage}歌词中心应在 {target}，实测 {center}")
    click(474, 246)
    click(483, 191)
    seek = meter_length(capture(window), 227, 154, 263)
    for key, pixels in [("Home", 0), ("Right", 4), ("Right", 8), ("End", 77), ("wheel", 69)]:
        if key == "wheel":
            xdo("mousemove", 483, 191, "click", "--repeat", 2, "--delay", 150, 5, "mousemove", 1190, 805)
        else:
            xdo("key", key)
        frame = snap(f"volume-{pixels}", .25)
        length = meter_length(frame, 445, 191, 77)
        expect(abs(length - pixels) <= 2, f"音量 {key} 应填充 {pixels} 像素，实测 {length}")
        expect(meter_length(frame, 227, 154, 263) == seek, f"调整音量 {key} 时误跳转")
    click(483, 191)
    click(120, 370, 2)
    time.sleep(.7)
    click(474, 246)
    empty = snap("empty")
    expect(empty.width == 900, "无歌词时未打开面板")
    if failures:
        raise AssertionError("、".join(failures))


def transfer(ui, screen, window, output):
    database = profile_root() / "rust/library.sqlite3"
    with closing(sqlite3.connect(database)) as db:
        source = db.execute("SELECT id FROM lists").fetchone()[0]

        def songs(playlist):
            return [row[0] for row in db.execute(
                "SELECT track FROM entries WHERE list=? ORDER BY position", (playlist,))]

        original = songs(source)
        with db:
            target = db.execute("INSERT INTO lists(name) VALUES('备份')").lastrowid
        time.sleep(3)
        for action, y, count in [("copy", 330, 1), ("move", 370, 2)]:
            click(120, y)
            time.sleep(.3)
            highlight = capture(window).getpixel((370, y))
            xdo("mousemove", 124, y, "click", 3, "mousemove", 1190, 805)
            if ui == "egui":
                xdo("mousemove", 176, y + (15 if count == 1 else 40))
            else:
                xdo("key", "Home")
                if count == 2:
                    xdo("key", "Down")
                xdo("key", "Right")
            time.sleep(.35)
            capture(screen.screen().root).crop((0, 0, 700, 780)).save(output / f"{ui}-{action}.png")
            if ui == "egui":
                xdo("mousemove", 307, y + (20 if count == 1 else 44), "click", 1)
            else:
                xdo("key", "Return")
            wait_for(lambda: songs(target) == original[:count], f"{action} 目标歌单内容错误")
            expected = original if count == 1 else original[:1] + original[2:]
            if songs(source) != expected:
                raise AssertionError(f"{action} 源歌单内容错误")
            xdo("key", "--delay", 100, "ctrl+f")
            xdo("type", "01.flac" if count == 1 else "02.flac")
            target_y = 450 if count == 1 else 370
            wait_for(lambda: capture(window).getpixel((370, target_y)) == highlight,
                     f"{action} 目标歌单未选中刚转入的歌曲")
            xdo("key", "Escape")
            time.sleep(.4)


def check(ui, binary, output, folder):
    root = profile_root()
    screen = display.Display()
    app = subprocess.Popen([binary] if ui == "qt" else [binary, folder], env=player_env(root / "rust"))
    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1190, 805)
        time.sleep(1)
        exercise(ui, screen, window, folder, Path(output))
        if ui != "qt":
            click(474, 246)
            time.sleep(.5)
            transfer(ui, screen, window, Path(output))
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        print(ui, "对齐检查通过", flush=True)
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        screen.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ui", choices=MENU, action="append")
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    targets = args.ui or [ui for ui in MENU if ui != "qt" or args.qt]
    if "qt" in targets and not args.qt:
        parser.error("请用 --qt 指定 Qt 可执行文件")
    with tempfile.TemporaryDirectory() as temp:
        folder = samples(Path(temp))
        for ui in targets:
            binary = args.qt if ui == "qt" else args.bin_dir / f"musicplayer-{ui}"
            run_isolated(__file__, ui, binary.resolve(strict=True), args.output.resolve(), folder, timeout=90)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        main()
