#!/usr/bin/env python3
"""用隔离窗口核对键盘扩选、搜索焦点、播放标记和重复提示。"""
import argparse
from contextlib import closing
import json
import sqlite3
from pathlib import Path
import subprocess
import sys
import time
import wave

from PIL import Image, ImageChops
from Xlib import display
from check_ui_layout import capture, click, wait_for
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def samples(root, count=18):
    folder = root / "audio"
    folder.mkdir()
    for i in range(count):
        with wave.open(str(folder / f"sample-{i:02}.wav"), "wb") as song:
            song.setparams((1, 2, 8000, 0, "NONE", ""))
            song.writeframes(bytes(16_000 * (3 if i == 0 else 30)))
    return sorted(folder.glob("*.wav"))


def import_qt(window):
    click(437, 246)
    xdo("key", "Down", "Down", "Return")
    time.sleep(.7)
    xdo("type", str(profile_root() / "audio"))
    xdo("key", "Return")
    time.sleep(1)
    xdo("windowfocus", window.id)


def check_search(window, library):
    xdo("windowsize", window.id, 540, 820)
    first = 290 if library else 330
    y = first + 40
    title = (189, 56, 400, 126)

    def has_text(row):
        pixels = capture(window).crop((35, row - 13, 220, row + 13)).getdata()
        return sum(max(pixel) < 165 for pixel in pixels) > 50

    if library:
        click(45, 246)
    else:
        click(22, 290)
    sixth = first + 5 * 40
    wait_for(lambda: has_text(sixth), "列表未显示第六首")
    normal = capture(window).getpixel((370, sixth))
    click(120, sixth)
    wait_for(lambda: capture(window).getpixel((370, sixth)) != normal,
             "未选中第六首")
    selected = capture(window).getpixel((370, sixth))

    def selected_rows():
        image = capture(window)
        return [i for i in range(10) if image.getpixel((370, y + 40 * i)) == selected]

    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-0")
    wait_for(lambda: has_text(y) and has_text(y + 40), "搜索未显示多条匹配")
    xdo("key", "Return")
    wait_for(lambda: selected_rows() == [0], "搜索回车未单选首曲")
    xdo("key", "--delay", 100, "shift+Down")
    wait_for(lambda: selected_rows() == [0, 1], "搜索后 Shift+↓ 应只选中前两首")
    if not library:
        click(22, first)
        wait_for(lambda: not has_text(y), "未折叠搜索结果")
    xdo("key", "--delay", 100, "ctrl+f", "Right")
    before = capture(window)
    xdo("key", "--delay", 12, "9", "Return")
    wait_for(lambda: selected_rows() == [0] and has_text(y) and not has_text(y + 40),
             "搜索框回车后未选中首条结果")
    if capture(window).crop(title) != before.crop(title):
        raise AssertionError("第一次回车不应直接播放")
    xdo("key", "Return")
    wait_for(lambda: capture(window).crop(title) != before.crop(title), "第二次回车未播放选中歌曲")


def check_locate(window, db):
    def songs():
        return [row[0] for row in db.execute("SELECT track FROM entries ORDER BY position")]

    original = songs()
    assert len(original) == 18
    click(22, 290)
    click(120, 370, 2)
    time.sleep(.6)
    xdo("key", "space")
    click(22, 290)
    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-17")

    def highlighted():
        pixels = capture(window).crop((30, 353, 210, 387)).getdata()
        return sum(r > 240 and 210 < g < 245 and b < 180 for r, g, b in pixels) > 30

    wait_for(highlighted, "未高亮匹配的标题")
    click(234, 74, 2)
    wait_for(lambda: not highlighted(), "定位没有清除搜索高亮")
    time.sleep(.3)
    xdo("key", "Delete")
    removed = original[:1] + original[2:]
    wait_for(lambda: songs() == removed, "定位没有选中正在播放的歌曲")
    xdo("key", "ctrl+f")
    xdo("type", "sample-17")
    wait_for(highlighted, "删除后搜索未生效")
    xdo("key", "--delay", 100, "ctrl+z", "Escape", "ctrl+shift+z")
    time.sleep(.25)
    assert songs() == removed, "文本编辑或其他快捷键不应撤销移除"
    xdo("key", "ctrl+z")
    wait_for(lambda: songs() == original, "撤销未恢复原歌单顺序")


def check_clipboard(window):
    def clipboard():
        return subprocess.run(["xclip", "-selection", "clipboard", "-o"],
                              capture_output=True, timeout=3).stdout.decode()

    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-09")
    xdo("key", "--delay", 100, "ctrl+f", "ctrl+c")
    wait_for(lambda: clipboard() == "sample-09", "复制未写入剪贴板")
    xdo("key", "--delay", 100, "Right", "shift+Left", "shift+Left", "ctrl+x")
    wait_for(lambda: clipboard() == "09", "剪切应只写入选中文字")
    xdo("key", "--delay", 100, "ctrl+x")
    if clipboard() != "09":
        raise AssertionError("没有选区时不应清空剪贴板")
    xdo("key", "--delay", 100, "ctrl+a", "ctrl+x")
    wait_for(lambda: clipboard() == "sample-", "剪切后剩余文字错误")
    wait_for(lambda: sum(max(p) < 165 for p in capture(window).crop((35, 356, 210, 385)).getdata()) < 10,
             "剪切后搜索结果未清空")


def check_pages(window):
    click(45, 246)
    click(120, 410)
    xdo("key", "Home")
    time.sleep(.35)
    selected = capture(window).getpixel((370, 290))

    def highlighted():
        image = capture(window)
        return sum(image.getpixel((370, y)) == selected for y in range(273, 725))

    xdo("key", "--delay", 100, "shift+Next")
    wait_for(lambda: highlighted() > 365, "Shift+PageDown 未扩选一页")
    xdo("key", "--delay", 100, "shift+Prior")
    wait_for(lambda: 25 < highlighted() < 45, "Shift+PageUp 未缩回首行")
    xdo("key", "End")
    wait_for(lambda: capture(window).getpixel((370, 705)) == selected, "End 未定位末曲")
    xdo("key", "Prior")
    wait_for(lambda: capture(window).getpixel((370, 290)) == selected, "PageUp 未向上翻页")
    xdo("key", "Return")
    time.sleep(.45)


def check_boundaries(window):
    def song_rows_visible():
        return sum(max(p) < 165 for p in capture(window).crop((35, 392, 230, 506)).getdata()) > 60

    click(22, 290)
    wait_for(song_rows_visible, "未展开歌单")
    click(120, 410)
    selected = capture(window).getpixel((370, 410))

    def selected_height(start, end):
        image = capture(window)
        return sum(image.getpixel((370, y)) == selected for y in range(start, end))

    def last():
        xdo("key", "End")
        wait_for(lambda: selected_height(645, 735) > 20 and selected_height(280, 645) == 0,
                 "End 未选中并显示末曲")

    last()
    xdo("key", "Home", "Return")
    wait_for(lambda: not song_rows_visible(), "歌单 Home 后回车未折叠歌单")
    xdo("key", "Return")
    wait_for(song_rows_visible, "再次回车未展开原歌单")
    for key in ("Up", "shift+Up"):
        click(120, 330)
        xdo("key", "--delay", 100, key, "Return")
        wait_for(lambda: not song_rows_visible(), f"首曲 {key} 后回车应折叠歌单")
        xdo("key", "Return")
        wait_for(song_rows_visible, "再次回车未展开原歌单")
    click(45, 246)
    last()
    xdo("key", "Home")
    wait_for(lambda: selected_height(274, 310) > 20 and selected_height(315, 650) == 0,
             "音乐库 Home 未单选首曲")
    click(120, 410)
    xdo("key", "--delay", 100, "shift+End")
    wait_for(lambda: selected_height(400, 700) > 230, "Shift+End 未扩选至末曲")
    xdo("key", "--delay", 100, "shift+Home")
    wait_for(lambda: selected_height(280, 425) > 110 and selected_height(435, 650) == 0,
             "Shift+Home 未从原锚点选到首曲")
    last()
    title = (189, 56, 400, 126)
    before = capture(window).crop(title)
    xdo("key", "Return")
    wait_for(lambda: capture(window).crop(title) != before, "末曲未播放")


def check_list(window, ui):
    def ink(box):
        return sum(max(pixel) < 165 for pixel in capture(window).crop(box).getdata())

    xdo("key", "--delay", 100, "ctrl+f")
    xdo("key", "space", "space")
    time.sleep(.45)
    if ink((35, 354, 210, 468)) > 10:
        raise AssertionError("空白搜索不应展开折叠的歌单")
    xdo("key", "Escape")
    click(22, 290)
    wait_for(lambda: ink((35, 514, 230, 545)) > 45, "未展开歌单")
    click(120, 330)

    def backgrounds():
        image = capture(window)
        return [image.getpixel((25, y)) for y in range(330, 570, 40)]

    def selection(count):
        colors = backgrounds()
        return colors[0] != colors[-1] and colors == [colors[0]] * count + [colors[-1]] * (6 - count)

    wait_for(lambda: selection(1), "第一行未选中")
    for key, n in (("Down", 2), ("Down", 3), ("Up", 2)):
        xdo("key", "--delay", 100, "shift+" + key)
        wait_for(lambda: selection(n), f"Shift+{key} 后应选中前 {n} 首")
    selected = backgrounds()[0]

    def visible_selection(start, end):
        image = capture(window)
        return sum(max(abs(a - b) for a, b in zip(image.getpixel((25, y)), selected)) < 6
                   for y in range(start, end)) >= 20

    xdo("key", "--delay", 90, *(["Down"] * 14))
    wait_for(lambda: visible_selection(440, 738), "方向键移出首屏后，选中行应仍然可见")
    xdo("key", "--delay", 90, *(["Up"] * 15))
    wait_for(lambda: visible_selection(275, 490), "返回首屏后，选中行应仍然可见")
    xdo("mousemove", 150, 450, "click", "--repeat", 6, 4, "mousemove", 1100, 800)
    time.sleep(.4)
    artist = (190, 99, 360, 128)
    before = capture(window).crop(artist)
    click(120, 330, 2)
    wait_for(lambda: capture(window).crop(artist) != before and ink(artist) > 60,
             "缺少歌手时应显示未知歌手")
    playing_selected, _, normal_third = backgrounds()[:3]
    click(120, 410)

    def distinct():
        colors = backgrounds()[:3]
        return all(max(abs(a - b) for a, b in zip(c, other)) > 8
                   for i, c in enumerate(colors) for other in colors[:i])

    wait_for(distinct, "播放行、普通行、选中行应有不同背景")
    playing, _, selected = backgrounds()[:3]
    if playing == playing_selected:
        raise AssertionError("播放行选中时应有独立的背景色")
    wait_for(lambda: backgrounds()[1:3] == [playing, selected],
             "自然播到第二首时，应保留第三首的选区和列表位置", 7)
    xdo("key", "--delay", 100, "ctrl+Left")
    wait_for(lambda: backgrounds()[0] == playing_selected and backgrounds()[2] == normal_third,
             "手动切回第一首时，选区应跟随播放行")
    click(120, 410)
    xdo("key", "Tab")

    def one_match():
        return ink((35, 356, 210, 385)) > 60 and ink((35, 397, 210, 468)) < 10

    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "zz-no-match")
    wait_for(lambda: ink((25, 311, 480, 465)) < 10 and ink((110, 470, 440, 580)) > 80,
             "按钮获焦后 Ctrl+F 输入应显示无匹配提示")
    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-0")
    wait_for(lambda: ink((35, 434, 210, 464)) > 60, "再次按 Ctrl+F 后输入应替换原搜索词")
    xdo("key", "--delay", 100, "ctrl+f", "Right")
    xdo("type", "3")
    wait_for(one_match, "按右键应保留原词，追加 3 后只匹配 sample-03，不能同时匹配 sample-13")
    xdo("key", "--delay", 100, "ctrl+a", "BackSpace")
    wait_for(lambda: ink((35, 434, 210, 464)) > 60, "清空搜索词后应恢复展开的歌单")
    xdo("key", "Escape")
    wait_for(lambda: ink((35, 514, 230, 545)) > 45, "关闭搜索后列表未恢复")
    click(474, 246)
    wait_for(lambda: capture(window).width == 900, "歌词侧栏未展开")
    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-1")
    wait_for(lambda: capture(window).width == 900 and ink((35, 356, 210, 385)) > 60,
             "搜索时应保留歌词侧栏")
    xdo("windowsize", window.id, 540, 740)
    wait_for(lambda: capture(window).width == 540 and ink((35, 356, 210, 465)) < 10,
             "缩窗后歌词未覆盖列表")
    xdo("key", "--delay", 100, "ctrl+f")
    xdo("type", "sample-06")
    wait_for(one_match, "Ctrl+F 应收起覆盖歌词并替换原搜索词")
    xdo("key", "Escape")
    wait_for(lambda: ink((35, 514, 230, 545)) > 45, "收起覆盖歌词后未恢复歌单")
    click(513, 246)
    x, y, gap = MENU[ui]
    click(x, y + gap)
    wait_for(lambda: max(backgrounds()[1]) < 100, "未切到深色主题")
    click(120, 410)
    wait_for(distinct, "深色主题也应区分播放行和选中行")


def check_follow(window):
    click(22, 290)
    click(120, 370, 2)
    time.sleep(.7)
    xdo("key", "space")
    time.sleep(.4)
    click(475, 245)
    wait_for(lambda: capture(window).width == 900, "歌词未展开")
    time.sleep(.6)

    def body():
        return capture(window).crop((565, 130, 868, 670))

    centered = body()
    for manual in (True, False):
        xdo("mousemove", 710, 340, "click", "--repeat", 4, 5, "mousemove", 1100, 800)
        wait_for(lambda: body() != centered, "滚轮没有移动歌词")
        if manual:
            click(837, 705)
            wait_for(lambda: body() == centered, "回到当前按钮未恢复歌词", 1.6)
        else:
            wait_for(lambda: body() == centered, "手动滚动后没有自动回到当前行")


COVERS = [(196, 50, 42), (38, 112, 206)]


def switch_samples(paths):
    songs = []
    for i, path in enumerate(paths[1:4]):
        album = path.parent / str(min(i, 1))
        album.mkdir(exist_ok=True)
        Image.new("RGB", (80, 80), COVERS[min(i, 1)]).save(album / "cover.png")
        songs.append(path.rename(album / path.name))
    songs[1].with_suffix(".lrc").write_text("[00:00.00]测试第二首的歌词", encoding="utf-8")
    return songs


def check_switch(window):
    click(22, 290)
    click(120, 330, 2)
    click(475, 245)
    wait_for(lambda: capture(window).width == 900, "歌词未展开")
    time.sleep(.6)

    def cover(frame):
        pixel = frame.getpixel((95, 120))
        return next((rgb for rgb in COVERS if all(abs(a - b) <= 2 for a, b in zip(pixel, rgb))), pixel)

    def title(frame):
        return frame.crop((190, 55, 405, 90)).convert("L").point(lambda x: 255 if x < 140 else 0)

    def active(frame):
        return sum(pixel == (227, 238, 252) for pixel in frame.crop((560, 340, 865, 440)).getdata()) > 5000

    frame = capture(window)
    assert cover(frame) == COVERS[0] and not active(frame), "第一首封面或歌词状态异常"
    for i in (1, 2):
        previous = title(frame)
        xdo("key", "ctrl+Right")

        def switched():
            frame = capture(window)
            assert cover(frame) in COVERS, f"换曲中出现空白封面 {cover(frame)}"
            if title(frame) != previous and cover(frame) == COVERS[1] and active(frame) == (i == 1):
                return frame
            return None

        frame = wait_for(switched, f"第 {i+1} 首的标题、歌词和封面未同步", interval=.01)


def check_seek(window, database, switch):
    click(22, 290)
    click(120, 370, 2)
    time.sleep(.8)
    xdo("key", "space")
    time.sleep(.3)

    def elapsed():
        return capture(window).crop((189, 143, 224, 165)).tobytes()

    before = elapsed()

    def preview():
        return capture(window).crop((270, 110, 480, 181))

    idle = preview()
    xdo("mousemove", 320, 154)
    wait_for(lambda: preview() != idle, "进度条悬停未显示预览")
    time.sleep(.3)
    first = preview()
    xdo("mousemove", 410, 154)
    wait_for(lambda: preview() not in (idle, first), "预览未随鼠标移动")
    assert elapsed() == before, "悬停改变了当前播放时间"
    xdo("mousemove", 1100, 800)
    wait_for(lambda: preview() == idle, "移开鼠标后预览未消失")
    xdo("mousemove", 234, 154, "mousedown", 1)
    try:
        xdo("mousemove", 405, 154)
        wait_for(lambda: elapsed() != before, "拖动时没有预览目标时间")
        with closing(sqlite3.connect(database)) as db:
            def saved():
                row = db.execute("SELECT state FROM sessions").fetchone()
                return row and json.loads(row[0])

            state = wait_for(lambda: (s := saved()) and s["current"] and s, "未保存暂停位置", 8)
            if state["position_ms"] > 3000:
                raise AssertionError("拖动未松手就改变了实际播放位置")
            if switch:
                title = capture(window).crop((190, 55, 434, 128))
                xdo("key", "ctrl+Right")
                wait_for(lambda: capture(window).crop((190, 55, 434, 128)) != title,
                         "拖动时切歌未更新标题")
                time.sleep(.3)
                xdo("mousemove", 390, 154)
                time.sleep(.2)
    finally:
        xdo("mouseup", 1, "mousemove", 1100, 800)
    time.sleep(.4)


def check_notice(window):
    def footer():
        return capture(window).crop((50, 660, 490, 735)).tobytes()

    idle = footer()
    for attempt in range(2):
        click(270, 191)
        wait_for(lambda: footer() != idle, "空歌单每次点播放都应有提示", 2)
        if attempt == 0:
            time.sleep(2.5)
            click(270, 191)
            time.sleep(1.8)
            if footer() == idle:
                raise AssertionError("连续点击时，旧计时器不应提前清除新提示")
        wait_for(lambda: footer() == idle, "提示未自动消失", 6)


def gtk_dialog(window, screen):
    return next((w for w in screen.screen().root.query_tree().children
                 if w.id != window.id and w.get_attributes().map_state == 2
                 and w.get_geometry().width > 100), None)


def confirm_remove(ui, window, screen):
    if ui == "gtk4":
        target = wait_for(lambda: gtk_dialog(window, screen), "移除确认框未出现")
        xdo("windowfocus", target.id, "key", "Tab", "Return")
    elif ui in ("slint", "gpui"):
        xdo("key", "Down", "Return")
    elif ui == "tauri":
        xdo("key", "Tab", "Return")
    else:
        click(*{"iced": (151, 365), "egui": (177, 380)}[ui])


def check_cleanup(ui, window, screen, db, paths):
    def counts():
        return db.execute("SELECT (SELECT count(*) FROM tracks), count(*) FROM entries").fetchone()

    wait_for(lambda: counts() == (2, 2), "清理用曲目未导入")
    # 临时改为非音频后缀。已确认删除的文件会自动同步，不再进入手动清理流程。
    paths[1].rename(paths[1].with_suffix(".away"))
    for cancel in (True, False):
        xdo("mousemove", 240, 390)
        time.sleep(.2)
        xdo("click", 3)
        time.sleep(.4)
        click(285, 436)
        time.sleep(.6)
        if counts() != (2, 2):
            raise AssertionError("未确认就清理了失效记录")
        if cancel:
            if ui == "gtk4":
                dialog = wait_for(lambda: gtk_dialog(window, screen), "未显示清理确认框")
                xdo("windowfocus", dialog.id)
            xdo("key", "Escape")
            time.sleep(.3)
            xdo("windowfocus", window.id)
        elif ui == "egui":
            click(181, 380)
        else:
            confirm_remove(ui, window, screen)
    wait_for(lambda: counts() == (2, 1), "歌单清理应保留音乐库中的记录")
    remaining = db.execute("SELECT path FROM tracks JOIN entries ON entries.track=tracks.id").fetchone()
    if remaining != (str(paths[0]),) or not paths[0].is_file():
        raise AssertionError("歌单清理误删有效曲目")


REMOVAL_CASES = ("remove", "menu-remove", "library-remove", "library-undo", "stale", "switch")


def check_remove(ui, window, screen, db, case):
    wait_for(lambda: db.execute("SELECT count(*) FROM entries").fetchone()[0] == 2,
             "临时歌单未就绪")
    db.execute("PRAGMA foreign_keys=ON")
    source = db.execute("SELECT id FROM lists").fetchone()[0]

    def songs(playlist):
        return [row[0] for row in db.execute(
            "SELECT track FROM entries WHERE list=? ORDER BY position", (playlist,))]

    original = songs(source)
    with db:
        backup = db.execute("INSERT INTO lists(name) VALUES('备份')").lastrowid
        db.execute("INSERT INTO entries SELECT ?,track,position FROM entries WHERE list=?",
                   (backup, source))
    def backup_visible():
        pixels = capture(window).crop((42, 318, 205, 343)).getdata()
        return sum(max(pixel) < 165 for pixel in pixels) > 25

    # 等待另一窗口写入的歌单可见，避免自动刷新打断正在打开的菜单。
    wait_for(backup_visible, "备份歌单尚未显示")
    if case in ("library-remove", "library-undo"):
        click(45, 246)
        click(120, 290)
        xdo("key", "Delete")
        time.sleep(.4)
        if ui == "gtk4":
            dialog = wait_for(lambda: gtk_dialog(window, screen), "未显示音乐库移除确认框")
            xdo("windowfocus", dialog.id)
        xdo("key", "Escape")
        time.sleep(.3)
        assert songs(source) == songs(backup) == original
        xdo("windowfocus", window.id, "key", "Delete")
        time.sleep(.4)
        if ui == "iced":
            click(151, 384)
        else:
            confirm_remove(ui, window, screen)
        wait_for(lambda: songs(source) == songs(backup) == original[1:], "确认后未同步移除歌单引用")
        if case == "library-undo":
            xdo("windowfocus", window.id, "key", "ctrl+z")
            wait_for(lambda: songs(source) == songs(backup) == original, "撤销没有还原全部歌单引用")
        return

    click(22, 290)
    click(120, 330)
    if case == "remove":
        xdo("key", "shift+Delete")
        time.sleep(.3)
        assert songs(source) == original
        xdo("key", "Delete")
    if case in ("menu-remove", "stale"):
        xdo("mousemove", 124, 330, "click", 3, "mousemove", 1190, 805)
        time.sleep(.3)
        # 菜单仍打开时，另一窗口可能已经删掉了源歌单。
        if case == "stale":
            with db:
                db.execute("DELETE FROM lists WHERE id=?", (source,))
        if ui == "egui":
            click(176, 465)
        else:
            xdo("key", "--delay", 100, "End", "Return")
    if case in ("remove", "menu-remove"):
        wait_for(lambda: songs(source) == original[1:], "未直接从源歌单移除首曲")
    else:
        if case == "switch":
            with db:
                db.execute("DELETE FROM lists WHERE id=?", (source,))

        def switched_to_library():
            row = db.execute("SELECT state FROM sessions").fetchone()
            return row and json.loads(row[0])["playlist"] is None

        wait_for(switched_to_library, "播放器尚未从已删除的歌单切到音乐库", 9)
        if case == "switch":
            time.sleep(.3)
            before = capture(window).crop((120, 300, 420, 430))
            xdo("key", "Delete")
            time.sleep(.5)
            after = capture(window).crop((120, 300, 420, 430))
            if gtk_dialog(window, screen) or ImageChops.difference(before, after).getbbox():
                raise AssertionError("歌单选区被带到了音乐库")
    assert songs(backup) == original


def check_names(ui, window, screen, root):
    def menu(y):
        xdo("mousemove", 170, y, "click", 3)
        time.sleep(.4)

    def focus_editor():
        time.sleep(.4)
        if ui == "gtk4":
            editor = wait_for(lambda: gtk_dialog(window, screen), "歌单编辑器未打开")
            xdo("windowfocus", editor.id)

    qt = ui == "qt"
    path = root / ("share/MusicPlayer/music_library.db" if qt else "rust/library.sqlite3")
    with closing(sqlite3.connect(path)) as db:
        def names():
            table = "Playlists" if qt else "lists"
            return [row[0] for row in db.execute(f"SELECT name FROM {table} ORDER BY rowid")]

        for count in (1, 2):
            menu(390)
            if ui == "iced":
                xdo("key", "Home", "Return")
            else:
                click(219, 409)
            focus_editor()
            xdo("key", "Return")
            wait_for(lambda: names() == ["默认列表"] + ["新建歌单"] * count, "未保留默认歌单名称或重名歌单")
            xdo("windowfocus", window.id)
            time.sleep(.3)
        menu(330)
        if ui in ("egui", "qt"):
            click(219, 437)
        else:
            xdo("key", "Home", "Down", "Down", "Down", "Return")
        focus_editor()
        xdo("type", "after")
        xdo("key", "Return")
        wait_for(lambda: names() == ["默认列表", "after", "新建歌单"], "改名未替换选中的名称或改错了歌单")


def check_tooltips(screen):
    def frame():
        return capture(screen.screen().root).crop((0, 185, 720, 560))

    for x, y, row in [(22, 290, 330), (45, 246, 290)]:
        click(x, y)
        time.sleep(.7)
        before = frame()
        xdo("mousemove", 116, row, "mousemove", 120, row)

        def visible():
            bounds = ImageChops.difference(before, frame()).getbbox()
            return bounds and bounds[3] - bounds[1] > 40 and bounds[2] - bounds[0] > 100

        wait_for(visible, "悬停提示未出现在歌曲行外")
        xdo("mousemove", 1100, 800)
        time.sleep(.4)


def check_import_target(ui, window, screen, db, files):
    source = db.execute("SELECT id FROM lists").fetchone()[0]
    with db:
        target = db.execute("INSERT INTO lists(name) VALUES('接收')").lastrowid
    # 等待播放器检测到另一窗口写入的新歌单。
    time.sleep(2)
    click(22, 290)
    click(120, 330)
    click(437, 246)
    if ui == "egui":
        xdo("mousemove", 476, 281)
        time.sleep(.4)
        xdo("mousemove", 380, 301)
        xdo("click", 1)
    else:
        xdo("key", "--delay", 150, "Home", "Right", "End", "Return")

    def picker():
        dialog = gtk_dialog(window, screen)
        return dialog if dialog and dialog.get_geometry().width > 500 else None

    dialog = wait_for(picker, "未打开文件选择器")
    xdo("windowfocus", dialog.id, "key", "ctrl+l")
    xdo("type", str(files[1]))
    time.sleep(.5)
    xdo("key", "Return")

    def entries():
        return db.execute("SELECT list,path FROM entries JOIN tracks ON track=tracks.id ORDER BY list").fetchall()

    wait_for(lambda: len(entries()) == 2, "未完成目标歌单导入")
    assert entries() == [(source, str(files[0])), (target, str(files[1]))], entries()


def check(ui, binary, case):
    root = profile_root()
    removal = case in REMOVAL_CASES
    count = 40 if ui == "slint" and case == "boundaries" else 18
    paths = [] if case in ("notice", "names") else samples(root, count)
    if case == "artwork":
        paths = switch_samples(paths)
    if case in ("follow", "lyric-seek"):
        paths[1].with_suffix(".lrc").write_text(
            "\n".join(f"[00:{i:02}.00]滚动测试第 {i} 行" for i in range(30)), encoding="utf-8")
    if removal or case in ("cleanup", "tooltips", "follow", "lyric-seek"):
        paths = paths[:2]
    screen = display.Display()
    initial = paths[:1] if case == "import-target" else paths
    app = subprocess.Popen([binary, *([] if ui == "qt" else initial)], env=player_env(root / "rust"))
    try:
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id, "mousemove", 1100, 800)
        time.sleep(1)
        if ui == "qt" and paths:
            import_qt(window)
        if case == "names":
            check_names(ui, window, screen, root)
        elif case == "tooltips":
            check_tooltips(screen)
        elif case in ("search-playlist", "search-library"):
            check_search(window, case == "search-library")
        elif case == "locate":
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                check_locate(window, db)
        elif case == "artwork":
            check_switch(window)
        elif case == "follow":
            check_follow(window)
        elif case in ("seek", "seek-switch", "lyric-seek"):
            check_seek(window, root / "rust/library.sqlite3", case == "seek-switch")
            if case == "lyric-seek":
                click(475, 245)
                wait_for(lambda: capture(window).width == 900, "歌词未展开")
                time.sleep(.6)
                click(710, 570)
                time.sleep(.4)
        elif case == "pages":
            check_pages(window)
        elif case == "boundaries":
            check_boundaries(window)
        elif case == "clipboard":
            check_clipboard(window)
        elif case in ("cleanup", "import-target"):
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                if case == "cleanup":
                    check_cleanup(ui, window, screen, db, paths)
                else:
                    check_import_target(ui, window, screen, db, paths)
        elif removal:
            database = root / "rust/library.sqlite3"
            with closing(sqlite3.connect(database)) as db:
                check_remove(ui, window, screen, db, case)
            time.sleep(.5)
        elif case == "list":
            check_list(window, ui)
        else:
            check_notice(window)
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        if ui != "qt" and case in ("search-playlist", "search-library", "boundaries", "pages"):
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                state = json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])
                current = db.execute("SELECT path FROM tracks WHERE id=?", (state["current"],)).fetchone()
            expected = paths[{"boundaries": -1, "pages": 5}.get(case, 9)]
            if current != (str(expected),):
                raise AssertionError(f"应播放 {expected.stem}，实际曲目为 {current}")
        if case == "follow":
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                saved = json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])
                assert saved["position_ms"] < 3000, "回到当前时误点了下层歌词"
        if case == "seek-switch":
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                saved = json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])
                current = db.execute("SELECT path FROM tracks WHERE id=?", (saved["current"],)).fetchone()
                assert current == (str(paths[2]),), current
                assert saved["position_ms"] < 4000, f"旧拖动改变了下一首的位置 {saved['position_ms']} ms"
        if case in ("seek", "lyric-seek"):
            with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
                saved = json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])
                if case == "lyric-seek":
                    assert 23_000 <= saved["position_ms"] <= 28_000, f"点击后半段歌词跳转到 {saved['position_ms']} ms"
                elif not 18_000 <= saved["position_ms"] <= 22_000:
                    raise AssertionError(f"松手后未跳到预览位置，实际为 {saved['position_ms']} ms")
        if removal:
            with closing(sqlite3.connect(database)) as db:
                count = db.execute("SELECT count(*) FROM tracks").fetchone()[0]
                lists = db.execute("SELECT count(*) FROM entries GROUP BY list ORDER BY list").fetchall()
            if not all(path.is_file() for path in paths):
                raise AssertionError("移除歌曲不应删除磁盘文件")
            if case == "library-undo":
                expected = (2, [(2,), (2,)])
            elif case == "library-remove":
                expected = (1, [(1,), (1,)])
            elif case in ("remove", "menu-remove"):
                expected = (2, [(1,), (2,)])
            else:
                expected = (2, [(2,)])
            if (count, lists) != expected:
                raise AssertionError(f"移除操作改变了错误的目标，曲库 {count} 首，各歌单 {lists}")
        print(ui, case, "通过", flush=True)
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        screen.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", type=Path)
    parser.add_argument("--ui", choices=MENU, action="append")
    args = parser.parse_args()
    for ui in args.ui or [u for u in MENU if u != "qt" or args.qt]:
        binary = args.qt if ui == "qt" else Path(f"target/debug/musicplayer-{ui}")
        if not binary:
            parser.error("Qt 需要 --qt 指定可执行文件")
        cases = ["list"]
        if ui != "qt":
            cases.extend(["notice", *REMOVAL_CASES, "locate", "follow", "artwork", "seek", "seek-switch", "cleanup", "import-target"])
        cases.extend(["names", "tooltips", "search-playlist", "search-library", "boundaries", "pages"])
        if ui == "slint":
            cases.append("lyric-seek")
        if ui == "gpui":
            cases.append("clipboard")
        for case in cases:
            run_isolated(__file__, ui, binary.resolve(strict=True), case)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(*sys.argv[2:])
    else:
        main()
