#!/usr/bin/env python3
"""在 Linux 上循环播放五段混合格式信号，检查 Qt 播放器的录音、播放计数和资源。

/usr/bin/python3 -B tests/soak_qt.py build/MusicPlayer > soak.jsonl
依赖与 benchmark_playback.py 相同，另需 python3-psutil。短测加 --seconds 30 --interval 5。
录音确认第一首后开始计时，默认持续八小时，每分钟输出一行 JSON。
连续五秒未识别到下一段、顺序或次数不符、进程异常退出、错误或缓冲欠载日志均判失败。
CPU 为上个采样区间占单核的百分比，内存以 KiB 计。
关注预热后各项资源的趋势。跨格式重开设备会短暂静音，最长近静音与播放器欠载分开统计。
"""
import argparse
from contextlib import closing, contextmanager
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import select
import signal
import sqlite3
import struct
import subprocess
import sys
import time

import psutil
from Xlib import display

from benchmark_playback import MIXED, RATE, audio_server, mixed_signals
from check_ui_interaction import import_qt
from check_ui_layout import click, wait_for
from x11_session import close_player, profile_root, run_isolated, visible_player, xdo


def report(event, **values):
    stamp = datetime.now(timezone.utc).isoformat(timespec="seconds")
    print(json.dumps(dict(event=event, utc=stamp, **values), ensure_ascii=False), flush=True)


@contextmanager
def process(command, env):
    with subprocess.Popen(command, env=env, stdout=subprocess.PIPE) as proc:
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.kill()


class Diagnostics:
    def __init__(self, stream):
        self.stream = stream
        os.set_blocking(stream.fileno(), False)
        self.pending = b""
        self.warnings = self.underrun_reports = self.errors = 0

    def drain(self):
        while data := self.stream.read(65536):
            *lines, self.pending = (self.pending + data).split(b"\n")
            for line in lines:
                if b" ERR " in line or b" CTL " in line:
                    self.errors += 1
                elif "播放缓冲欠载".encode() in line:
                    self.underrun_reports += 1
                elif b" WRN " in line and "没有播放列表 创建默认列表".encode() not in line:
                    self.warnings += 1
                else:
                    continue
                if self.warnings + self.errors + self.underrun_reports <= 10:
                    report("diagnostic", message=line.decode(errors="replace"))


def blocks(pipe):
    window = struct.Struct(f"<{RATE // 10}h")
    pending = b""
    while select.select([pipe], [], [], 5)[0]:
        data = os.read(pipe.fileno(), 16384)
        if not data:
            break
        pending += data
        while len(pending) >= window.size:
            yield window.unpack_from(pending)
            pending = pending[window.size:]
    raise RuntimeError("虚拟声卡录音中断")


class Playback:
    def __init__(self):
        self.silent = self.longest = self.tracks = 0
        self.previous = self.current = None
        self.stable = 0

    def observe(self, samples):
        crossings = 0
        last = samples[0]
        for value in samples:
            if last <= 0 < value:
                crossings += 1
            last = value
            if abs(value) >= 40:
                self.silent = 0
            elif self.tracks:
                self.silent += 1
                self.longest = max(self.longest, self.silent)

        # 相邻信号相差 50 Hz。连续三个窗口命中才换曲，避开边界混合和编码振铃。
        tone = None
        if max(samples) > 120:
            tone = next((hz for hz, *_ in MIXED if abs(crossings * 10 - hz) <= 10), None)
        self.stable = self.stable + 1 if tone == self.previous else 1
        self.previous = tone
        if tone is None or tone == self.current or self.stable != 3:
            return False
        expected = MIXED[self.tracks % len(MIXED)][0]
        if tone != expected:
            raise AssertionError(f"第 {self.tracks + 1} 段应为 {expected} Hz，录到 {tone} Hz")
        self.current = tone
        self.tracks += 1
        return True


def monitor(app, pipe, db, logs, args):
    player = psutil.Process(app.pid)
    audio = Playback()
    start = None
    last_change = time.monotonic()
    frames = 0
    for samples in blocks(pipe):
        now = time.monotonic()
        logs.drain()
        if app.poll() is not None:
            raise RuntimeError(f"播放器提前退出，返回码 {app.returncode}")
        if now - last_change > 5:
            raise AssertionError(f"连续五秒没有录到下一段信号，已识别 {audio.tracks} 段")
        if audio.observe(samples):
            last_change = now
        if start is None:
            if not audio.tracks:
                continue
            start = now
            next_poll = start + args.interval
            player.cpu_percent()
            report("start", pid=app.pid, monitor_pid=os.getpid(), seconds=args.seconds)
            continue
        frames += len(samples)
        elapsed = now - start
        if now < next_poll and elapsed < args.seconds:
            continue
        counts = [n for n, in db.execute("SELECT play_count FROM Songs ORDER BY file_path")]
        memory = player.memory_full_info()
        report("sample", elapsed_s=round(elapsed, 3), recorded_s=round(frames / RATE, 3),
               plays=counts, transitions=audio.tracks - 1, longest_quiet_ms=round(1000 * audio.longest / RATE, 2),
               cpu_percent=player.cpu_percent(), pss_kib=memory.pss // 1024, rss_kib=memory.rss // 1024,
               threads=player.num_threads(), fds=player.num_fds(), warnings=logs.warnings,
               errors=logs.errors, underrun_reports=logs.underrun_reports)
        # 数据库在选曲时计数，录音需等新曲稳定后才能确认，允许领先一首。
        total = sum(counts)
        loops, extra = divmod(total, len(MIXED))
        expected = [loops + 1] * extra + [loops] * (len(MIXED) - extra)
        if counts != expected or total not in (audio.tracks, audio.tracks + 1):
            raise AssertionError(f"播放计数 {counts} 与录音 {audio.tracks} 段不符")
        if elapsed >= args.seconds:
            return
        next_poll += args.interval


def run(args):
    root = profile_root()
    folder = root / "audio"
    folder.mkdir()
    mixed_signals(folder)
    # 频繁重开设备时 PulseAudio 的 memblock_replace_import 会触发断言，两端都改用本地套接字传数据。
    client = root / "client.conf"
    client.write_text("enable-shm = no\nautospawn = no\n")
    with audio_server(root) as env, closing(display.Display()) as screen:
        env.update(SDL_AUDIODRIVER="pulseaudio", PULSE_CLIENTCONFIG=str(client),
                   LOG_FILE_SIZE="262144", LOG_FILE_COUNT="1")
        for key in ("PULSE_LATENCY_MSEC", "DEBUG", "TRACE"):
            env.pop(key, None)
        with process([args.binary], env) as app:
            logs = Diagnostics(app.stdout)
            window = wait_for(lambda: visible_player(screen), "播放器未启动", 15)
            xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
            time.sleep(.6)
            import_qt(window)
            click(22, 290)
            database = root / "share/MusicPlayer/music_library.db"
            record = ["parec", "--device=test.monitor", "--format=s16le", "--channels=1",
                      f"--rate={RATE}", "--latency-msec=20"]
            with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db, \
                    process(record, env) as recorder:
                click(125, 330, 2)
                monitor(app, recorder.stdout, db, logs, args)
            close_player(screen, window)
            if app.wait(timeout=8):
                raise RuntimeError(f"播放器退出异常，返回码 {app.returncode}")
            logs.drain()
            if logs.errors or logs.underrun_reports:
                raise AssertionError(f"错误 {logs.errors} 次，欠载 {logs.underrun_reports} 条")
    report("passed", warnings=logs.warnings, errors=logs.errors, underrun_reports=logs.underrun_reports)


def interrupt(signum, frame):
    raise RuntimeError(f"长测超时或中断，信号 {signum}")


def cancel(signum, frame):
    # xvfb-run 和 dbus-run-session 在父子 Python 进程之间。由监测进程退出上下文后再关闭 X11。
    for child in psutil.Process().children(recursive=True):
        try:
            command = child.cmdline()
            if command[:1] == [sys.executable] and __file__ in command and "--child" in command:
                child.terminate()
                return
        except psutil.NoSuchProcess:
            pass
    interrupt(signum, frame)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--seconds", type=int, default=28800)
    parser.add_argument("--interval", type=int, default=60, help="心跳间隔秒数")
    parser.add_argument("--child", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.seconds < 10 or args.interval < 1:
        parser.error("时长至少 10 秒，心跳间隔至少 1 秒")
    if args.child:
        signal.signal(signal.SIGTERM, interrupt)
        signal.signal(signal.SIGALRM, interrupt)
        signal.alarm(args.seconds + 60)
        try:
            run(args)
        except Exception as error:
            report("failed", reason=str(error))
            raise SystemExit(1)
    else:
        signal.signal(signal.SIGTERM, cancel)
        try:
            run_isolated(__file__, args.binary.resolve(strict=True), "--seconds", args.seconds,
                         "--interval", args.interval, timeout=args.seconds + 90)
        except subprocess.CalledProcessError as error:
            raise SystemExit(error.returncode)
