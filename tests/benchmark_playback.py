#!/usr/bin/env python3
"""测量 Slint 输入到虚拟声卡监视器收到目标信号的时间，以及连续播放时的静音帧数。"""
import argparse
from contextlib import closing, contextmanager
import os
from pathlib import Path
import select
import sqlite3
import struct
import subprocess
import time
import wave

from Xlib import X, display
from Xlib.ext import xtest

from check_ui_layout import click, wait_for
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


RATE = 44100
MIXED = [
    (300, 44100, 2, "flac", "flac"),
    (350, 48000, 1, "mp3", "libmp3lame"),
    (400, 32000, 2, "m4a", "aac"),
    (450, 44100, 1, "mp4", "aac"),
    (500, 96000, 2, "flac", "flac"),
]


def mixed_signals(root):
    paths = []
    for i, (hz, rate, channels, ext, encoder) in enumerate(MIXED):
        path = root / f"{i}.{ext}"
        subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                        f"sine=f={hz}:r={rate}:d=1", "-ac", str(channels), "-c:a", encoder, path],
                       check=True, timeout=10)
        paths.append(path)
    return paths


def signals(root):
    paths = []
    for i, levels in enumerate([[(1, 8)], [(2, 4), (-2, 3)], [(3, 1)], [(-3, 1)]]):
        path = root / f"{i}.wav"
        with wave.open(str(path), "wb") as f:
            f.setparams((2, 2, RATE, 0, "NONE", ""))
            for level, seconds in levels:
                f.writeframes(struct.pack("<h", level * 5000) * (2 * RATE * seconds))
        paths.append(path)
    return paths


def samples(pipe):
    pending = b""
    while select.select([pipe], [], [], 5)[0]:
        data = os.read(pipe.fileno(), 4096)
        received = time.monotonic()
        if not data:
            break
        data = pending + data
        limit = len(data) & ~1
        pending = data[limit:]
        for sample, in struct.iter_unpack("<h", data[:limit]):
            yield received, sample
    raise RuntimeError("虚拟声卡录音中断")


def measure_fades(audio):
    def transition(target):
        last = None
        peak = stable = 0
        deadline = time.monotonic() + 4
        for received, value in audio:
            if received > deadline:
                raise AssertionError(f"未到达目标电平 {target}，最后样本为 {value}")
            if last is not None:
                peak = max(peak, abs(value - last))
            last = value
            stable = stable + 1 if abs(value - target) < 70 else 0
            if stable >= 1000:
                return peak

    transition(4000)
    click(425, 191)
    mute = transition(0)
    click(425, 191)
    restore = transition(4000)
    xdo("mousemove", 483, 191, "click", 5)
    down = transition(3750)
    xdo("click", 4)
    up = transition(4000)
    xdo("key", "space")
    pause = transition(0)
    xdo("key", "space")
    resume = transition(4000)
    click(125, 370, 2)
    switch = transition(8000)
    print("暂停、恢复、手动切歌最大相邻采样差", pause, resume, switch, flush=True)
    print("静音、取消静音、滚轮减小和增大音量最大相邻采样差", mute, restore, down, up, flush=True)
    if max(pause, resume, switch, mute, restore, down, up) >= 200:
        raise AssertionError("电平跳变达到首段信号幅度的 5%")


def measure(screen, audio):
    def transition(source, target, start, timeout=5):
        silent = longest = stable = unexpected = 0
        for received, value in audio:
            if received - start > timeout:
                raise AssertionError(f"未收到信号 {target}，最后样本为 {value}")
            silent = silent + 1 if abs(value) < 40 else 0
            longest = max(longest, silent)
            on_target = abs(value - target * 4000) < 100
            if silent or abs(value - source * 4000) < 100 or on_target:
                unexpected = 0
            else:
                unexpected += 1
                if unexpected > RATE // 50:
                    raise AssertionError(f"播放顺序错误，等待 {source} 到 {target}，收到 {value}")
            if on_target:
                if not stable:
                    first = received
                stable += 1
                if stable == 32:
                    return round((first - start) * 1000, 3), longest
            else:
                stable = 0

    transition(0, 1, time.monotonic())
    xtest.fake_input(screen, X.MotionNotify, x=125, y=370)
    screen.sync()
    start = time.monotonic()
    for _ in range(2):
        xtest.fake_input(screen, X.ButtonPress, 1)
        xtest.fake_input(screen, X.ButtonRelease, 1)
    screen.sync()
    switch, _ = transition(1, 2, start)
    xtest.fake_input(screen, X.MotionNotify, x=234, y=154)
    xtest.fake_input(screen, X.ButtonPress, 1)
    xtest.fake_input(screen, X.MotionNotify, x=405, y=154)
    screen.sync()
    time.sleep(.08)
    start = time.monotonic()
    xtest.fake_input(screen, X.ButtonRelease, 1)
    screen.sync()
    seek, _ = transition(2, -2, start, timeout=2)
    _, first = transition(-2, 3, time.monotonic())
    _, second = transition(3, -3, time.monotonic())
    print("双击毫秒", switch, "跳转毫秒", seek, "静音帧", first, second, flush=True)
    return max(first, second)


def measure_mixed(audio):
    signal = []
    deadline = time.monotonic() + 10
    for received, sample in audio:
        if received > deadline:
            raise AssertionError("未录到完整的混合格式序列")
        if signal or abs(sample) >= 120:
            signal.append(sample)
        if len(signal) >= RATE * len(MIXED) - RATE // 10:
            break

    # 每段中间半秒的上升过零次数可以区分曲目，避开有损编码的首尾振铃。
    for i, (hz, *_) in enumerate(MIXED):
        start = i * RATE + RATE // 4
        part = signal[start:start + RATE // 2]
        cycles = sum(a <= 0 < b for a, b in zip(part, part[1:]))
        if abs(2 * cycles - hz) > 4:
            raise AssertionError(f"第 {i + 1} 段应为 {hz} Hz，实测约 {2 * cycles} Hz")
    silent = longest = jump = 0
    for left, right in zip(signal, signal[1:]):
        silent = silent + 1 if abs(right) < 40 else 0
        longest = max(longest, silent)
        jump = max(jump, abs(left - right))
    peak = max(map(abs, signal))
    print("最长近静音帧", longest, "最大相邻采样差", jump, "峰值", peak, flush=True)
    # 最高 500 Hz 的正弦每帧变化不到峰值的 8%，为编码失真留出余量。
    if jump > peak / 4:
        raise AssertionError("混合格式连播出现异常波形跳变")
    return longest


@contextmanager
def audio_server(root):
    native = root / "native"
    config = root / "asound.conf"
    config.write_text("</usr/share/alsa/alsa.conf>\npcm.!default { type pulse }\n")
    env = dict(player_env(root / "rust"), PULSE_RUNTIME_PATH=str(root), PULSE_STATE_PATH=str(root),
               PULSE_SERVER=f"unix:{native}", ALSA_CONFIG_PATH=str(config))
    server = subprocess.Popen([
        "pulseaudio", "-n", "--exit-idle-time=-1", "--use-pid-file=false",
        f"--load=module-native-protocol-unix socket={native} auth-anonymous=1 auth-cookie-enabled=0",
        f"--load=module-null-sink sink_name=test rate={RATE}",
    ], env=env)
    try:
        wait_for(native.exists, "私有音频服务启动失败")
        yield env
    finally:
        server.terminate()
        server.wait(timeout=5)


def soak_playback(app, pipe, database, seconds):
    proc = Path(f"/proc/{app.pid}")
    start = None
    last_sound = time.monotonic()
    next_poll = 0
    previous = 0
    print("秒,累计播放次数,RSS_KiB,线程,文件描述符", flush=True)
    with closing(sqlite3.connect(f"{database.as_uri()}?mode=ro", uri=True)) as db:
        while select.select([pipe], [], [], 5)[0]:
            block = os.read(pipe.fileno(), 16384)
            now = time.monotonic()
            if not block or app.poll() is not None:
                break
            # 按 16 位采样检查信号，忽略静音期间的量化噪声。
            if any(abs(x) > 120 for x, in struct.iter_unpack("<h", block[:len(block) & ~1])):
                last_sound = now
                if start is None:
                    start = now
                    next_poll = now + min(5, seconds)
            if now - last_sound > 5:
                raise AssertionError("连续五秒无声")
            if start is None or now < next_poll:
                continue
            elapsed = now - start
            counts = [n for n, in db.execute("SELECT play_count FROM tracks")]
            plays = sum(counts)
            rss = int((proc / "statm").read_text().split()[1]) * os.sysconf("SC_PAGE_SIZE") // 1024
            threads, fds = [len(list((proc / key).iterdir())) for key in ("task", "fd")]
            print(f"{elapsed:.2f},{plays},{rss},{threads},{fds}", flush=True)
            if len(counts) != len(MIXED) or max(counts) - min(counts) > 1 or plays <= previous:
                raise AssertionError(f"循环播放顺序或进度异常 {counts}")
            if elapsed >= seconds:
                return
            previous = plays
            next_poll = now + 30 if seconds - elapsed >= 35 else start + seconds
    raise RuntimeError("连续播放过程中音频流中断")


def check(binary, args, env):
    root = profile_root()
    screen = display.Display()
    app = recorder = None
    try:
        tracks = mixed_signals(root) if args.mixed or args.soak else signals(root)
        app = subprocess.Popen([binary, *tracks], env=env)
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
        time.sleep(.6)
        click(22, 290)
        recorder = subprocess.Popen(["parec", "--device=test.monitor", "--format=s16le",
                                     "--channels=1", f"--rate={RATE}", "--latency-msec=5"],
                                    stdout=subprocess.PIPE, env=env)
        click(125, 330, 2)
        if args.soak:
            soak_playback(app, recorder.stdout, root / "rust/library.sqlite3", args.soak)
        elif args.fades:
            measure_fades(samples(recorder.stdout))
        else:
            audio = samples(recorder.stdout)
            gap = measure_mixed(audio) if args.mixed else measure(screen, audio)
            if args.strict and gap > RATE / 1000:
                raise AssertionError(f"自然衔接静音超过 1 毫秒，共 {gap} 帧")
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError(f"播放器退出异常，返回码 {app.returncode}")
    finally:
        for process in (app, recorder):
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        screen.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--strict", action="store_true", help="检查自动切歌静音不超过 1 毫秒")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--fades", action="store_true", help="检查音量、静音、手动切歌与暂停恢复的电平变化")
    mode.add_argument("--mixed", action="store_true", help="用 FFmpeg 生成不同格式的信号，检查连续播放波形")
    mode.add_argument("--soak", type=int, metavar="秒", help="循环播放混合格式信号并记录资源占用")
    parser.add_argument("--child", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.soak is not None and args.soak < 10:
        parser.error("--soak 至少为 10 秒")
    if args.strict and (args.soak or args.fades):
        parser.error("--strict 仅用于自然衔接检查")
    if args.child:
        with audio_server(profile_root()) as env:
            check(args.binary, args, env)
    else:
        flags = [f"--{name}" for name in ("strict", "mixed", "fades") if getattr(args, name)]
        if args.soak:
            flags.extend(["--soak", args.soak])
        run_isolated(__file__, args.binary.resolve(strict=True), *flags, timeout=60 + (args.soak or 0))
