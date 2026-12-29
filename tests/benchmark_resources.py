#!/usr/bin/env python3
"""在 Linux 测量 Rust 播放器窗口启动时间、进程树 CPU 和内存，需要 python3-psutil。"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time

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


def measure(player, audio=None, seconds=SECONDS):
    started, before, _, _, first = snapshot(player)
    if audio is None:
        time.sleep(seconds)
    else:
        heard = 0
        for received, value in audio:
            if received >= started + seconds:
                break
            if received >= started and abs(value - 4000) < 100:
                heard += 1
        if heard < RATE * seconds * .9:
            raise AssertionError(f"只录到 {heard / RATE:.2f} 秒有效音频")
    ended, after, pss, count, last = snapshot(player)
    elapsed = ended - started
    watts = None
    if first and first.keys() == last.keys() and all(last[k] >= first[k] for k in first):
        watts = round(sum(last[k] - first[k] for k in first) / 1_000_000 / elapsed, 2)
    return dict(cpu_percent=round(100 * (after - before) / elapsed, 2),
                pss_mib=round(pss / 2**20, 2), processes=count, package_watts=watts)


def measure_lyrics(player, window):
    click(125, 330, 2)
    time.sleep(.7)
    xdo("key", "space")
    time.sleep(.4)
    click(475, 245)
    wait_for(lambda: capture(window).width == 900, "歌词未展开")
    time.sleep(.6)

    def body():
        return capture(window).crop((565, 130, 868, 670))

    centered = body()
    xdo("mousemove", 710, 340, "click", "--repeat", 4, 5, "mousemove", 1100, 800)
    wait_for(lambda: body() != centered, "滚动未生效")
    time.sleep(.25)
    held = body()
    result = measure(player, seconds=2)
    if held == centered or body() != held:
        raise AssertionError("测量期间歌词未保持静止")
    wait_for(lambda: body() == centered, "歌词未恢复跟随")
    return result


def check(binary, lyrics):
    root = profile_root()
    track = signals(root)[0]
    if lyrics:
        track.with_suffix(".lrc").write_text(
            "\n".join(f"[00:{i:02}.00]滚动测试第 {i} 行" for i in range(30)), encoding="utf-8")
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
            if lyrics:
                result = dict(lyrics_hold=measure_lyrics(player, window))
            else:
                idle = measure(player)
                recorder = subprocess.Popen(["parec", "--device=test.monitor", "--format=s16le",
                                             "--channels=1", f"--rate={RATE}", "--latency-msec=20"],
                                            stdout=subprocess.PIPE, env=env)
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
                playing = measure(player, audio)
                result = dict(idle=idle, playing=playing)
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
        check(Path(sys.argv[2]), "--lyrics" in sys.argv[3:])
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        targets = ["gtk4", "egui", "slint", "iced", "tauri", "gpui"]
        parser.add_argument("--ui", choices=targets, action="append")
        parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
        parser.add_argument("--lyrics", action="store_true", help="测量暂停时手动滚动歌词后的两秒静止区间")
        args = parser.parse_args()
        for ui in args.ui or targets:
            binary = args.bin_dir / f"musicplayer-{ui}"
            run_isolated(__file__, binary.resolve(strict=True), *(["--lyrics"] if args.lyrics else []))
