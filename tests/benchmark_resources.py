#!/usr/bin/env python3
"""在 Linux 测量 Rust 播放器窗口启动时间、进程树 CPU 和内存，需要 python3-psutil。"""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time
import wave

import psutil
from Xlib import display

from benchmark_playback import RATE, audio_server, samples, signals
from check_ui_layout import capture, click, wait_for
from x11_session import close_player, profile_root, run_isolated, visible_player, xdo


SECONDS = 3


def package_energy():
    # RAPL 覆盖整个处理器封装，包含其他进程的消耗。
    try:
        return {zone: int((zone / "energy_uj").read_text())
                for zone in Path("/sys/class/powercap").glob("intel-rapl:*")
                if (zone / "name").read_text().startswith("package-")}
    except (OSError, ValueError):
        return {}


def snapshot(player):
    processes = [player, *player.children(recursive=True)]
    cpu = pss = 0
    for process in processes:
        times = process.cpu_times()
        cpu += times.user + times.system + times.children_user + times.children_system
        pss += process.memory_full_info().pss
    return time.monotonic(), cpu, pss, len(processes), package_energy()


def lyric_frame(window):
    return capture(window).crop((565, 130, 868, 670))


def measure(player, audio=None, seconds=SECONDS, lyrics=None):
    started, before, _, _, first = snapshot(player)
    if audio is None:
        time.sleep(seconds)
    else:
        heard = 0
        previous = None
        next_frame = started
        for received, value in audio:
            if received >= started + seconds:
                break
            if received >= started and abs(value - 4000) < 100:
                heard += 1
            if lyrics is not None and received >= next_frame:
                frame = lyric_frame(lyrics)
                if frame == previous:
                    raise AssertionError("播放期间歌词画面未更新")
                previous = frame
                next_frame = received + 1
        if heard < RATE * seconds * .9:
            raise AssertionError(f"只录到 {heard / RATE:.2f} 秒有效音频")
    ended, after, pss, count, last = snapshot(player)
    elapsed = ended - started
    watts = None
    if first and first.keys() == last.keys() and all(last[k] >= first[k] for k in first):
        watts = round(sum(last[k] - first[k] for k in first) / 1_000_000 / elapsed, 2)
    return dict(cpu_percent=round(100 * (after - before) / elapsed, 2),
                pss_mib=round(pss / 2**20, 2), processes=count, package_watts=watts)


def open_lyrics(window, pause):
    click(125, 330, 2)
    time.sleep(.7)
    if pause:
        xdo("key", "space")
        time.sleep(.4)
    click(475, 245)
    wait_for(lambda: capture(window).width == 900, "歌词未展开")
    time.sleep(.6)


def measure_lyrics(player, window):
    centered = lyric_frame(window)
    xdo("mousemove", 710, 340, "click", "--repeat", 4, 5, "mousemove", 1100, 800)
    wait_for(lambda: lyric_frame(window) != centered, "滚动未生效")
    time.sleep(.25)
    held = lyric_frame(window)
    result = measure(player, seconds=2)
    if held == centered or lyric_frame(window) != held:
        raise AssertionError("测量期间歌词未保持静止")
    wait_for(lambda: lyric_frame(window) == centered, "歌词未恢复跟随")
    return result


def check(binary, mode=None):
    root = profile_root()
    lines = 48 if mode == "playing" else 30
    if mode == "playing":
        track = root / "lyrics.wav"
        with wave.open(str(track), "wb") as song:
            song.setparams((2, 2, RATE, 0, "NONE", ""))
            song.writeframes(struct.pack("<h", 5000) * (2 * RATE * lines))
    else:
        track = signals(root)[0]
    if mode:
        track.with_suffix(".lrc").write_text(
            "\n".join(f"[00:{i:02}.00]滚动测试第 {i} 行" for i in range(lines)), encoding="utf-8")
    screen = display.Display()
    with audio_server(root) as env:
        started = time.monotonic()
        app = subprocess.Popen([binary, track], env=env)
        recorder = None
        try:
            window = wait_for(lambda: visible_player(screen), "窗口未启动", 15, .005)
            startup = (time.monotonic() - started) * 1000
            player = psutil.Process(app.pid)
            xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
            time.sleep(1)
            click(22, 290)
            time.sleep(.5)
            result = {}
            if mode:
                open_lyrics(window, pause=mode == "hold")
            else:
                result["idle"] = measure(player)
            if mode == "hold":
                result["lyrics_hold"] = measure_lyrics(player, window)
            else:
                recorder = subprocess.Popen(["parec", "--device=test.monitor", "--format=s16le",
                                             "--channels=1", f"--rate={RATE}", "--latency-msec=20"],
                                            stdout=subprocess.PIPE, env=env)
                if not mode:
                    click(125, 330, 2)
                audio = samples(recorder.stdout)
                deadline = time.monotonic() + 6
                first_sound = None
                for received, value in audio:
                    if received > deadline:
                        raise AssertionError("未录到播放信号")
                    if abs(value - 4000) < 100:
                        first_sound = first_sound or received
                        if received - first_sound >= .5:
                            break
                if mode == "playing":
                    result["lyrics_playing"] = measure(player, audio, seconds=8, lyrics=window)
                else:
                    result["playing"] = measure(player, audio)
            close_player(screen, window)
            if app.wait(timeout=8):
                raise RuntimeError("播放器退出异常")
            print(json.dumps(dict(binary=binary.name, startup_ms=round(startup, 2),
                                  load1=os.getloadavg()[0], **result)), flush=True)
        finally:
            for process in (recorder, app):
                if process and process.poll() is None:
                    process.terminate()
                    process.wait(timeout=5)
            screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(Path(sys.argv[2]), *sys.argv[3:])
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        targets = ["gtk4", "egui", "slint", "iced", "tauri", "gpui"]
        parser.add_argument("--ui", choices=targets, action="append")
        parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
        lyrics = parser.add_mutually_exclusive_group()
        lyrics.add_argument("--lyrics", dest="mode", action="store_const", const="hold",
                            help="测量暂停时手动滚动歌词后的两秒静止区间")
        lyrics.add_argument("--lyrics-playing", dest="mode", action="store_const", const="playing",
                            help="测量播放 48 行歌词时连续八秒的资源占用")
        args = parser.parse_args()
        for ui in args.ui or targets:
            binary = args.bin_dir / f"musicplayer-{ui}"
            run_isolated(__file__, binary.resolve(strict=True), *([args.mode] if args.mode else []))
