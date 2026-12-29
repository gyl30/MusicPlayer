#!/usr/bin/env python3
"""测量 GTK4 输入到虚拟声卡监视器收到目标信号的时间，以及连续播放时的静音帧数。"""
import argparse
import os
from pathlib import Path
import select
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


def check(binary, strict, mixed):
    root = profile_root()
    native = root / "native"
    config = root / "asound.conf"
    config.write_text("</usr/share/alsa/alsa.conf>\npcm.!default { type pulse }\n")
    env = dict(player_env(root / "rust"), PULSE_RUNTIME_PATH=str(root), PULSE_STATE_PATH=str(root),
               PULSE_SERVER=f"unix:{native}", ALSA_CONFIG_PATH=str(config))
    screen = display.Display()
    server = subprocess.Popen([
        "pulseaudio", "-n", "--exit-idle-time=-1", "--use-pid-file=false",
        f"--load=module-native-protocol-unix socket={native} auth-anonymous=1 auth-cookie-enabled=0",
        f"--load=module-null-sink sink_name=test rate={RATE}",
    ], env=env)
    app = recorder = None
    try:
        wait_for(native.exists, "私有音频服务启动失败")
        tracks = mixed_signals(root) if mixed else signals(root)
        app = subprocess.Popen([binary, *tracks], env=env)
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
        time.sleep(.6)
        click(22, 290)
        recorder = subprocess.Popen(["parec", "--device=test.monitor", "--format=s16le",
                                     "--channels=1", f"--rate={RATE}", "--latency-msec=5"],
                                    stdout=subprocess.PIPE, env=env)
        click(125, 330, 2)
        audio = samples(recorder.stdout)
        gap = measure_mixed(audio) if mixed else measure(screen, audio)
        close_player(screen, window)
        if app.wait(timeout=8):
            raise RuntimeError("播放器退出异常")
        if strict and gap > RATE / 1000:
            raise AssertionError(f"自然衔接静音超过 1 毫秒，共 {gap} 帧")
    finally:
        for process in (app, recorder, server):
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        screen.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--strict", action="store_true", help="检查自动切歌静音不超过 1 毫秒")
    parser.add_argument("--mixed", action="store_true", help="用 FFmpeg 生成不同格式的信号，检查连续播放波形")
    parser.add_argument("--child", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.child:
        check(args.binary, args.strict, args.mixed)
    else:
        flags = [flag for flag, enabled in [("--strict", args.strict), ("--mixed", args.mixed)] if enabled]
        run_isolated(__file__, args.binary.resolve(strict=True), *flags)
