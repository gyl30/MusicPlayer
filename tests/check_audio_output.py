#!/usr/bin/env python3
"""在专用 PulseAudio 服务中检查设备切换、断流恢复与响度均衡。"""
import argparse
from contextlib import closing
import json
import math
import select
import struct
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import time

from Xlib import display
from check_ui_interaction import confirm_remove, import_qt, samples
from check_ui_layout import capture, click, wait_for
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def tone_samples(root, duration):
    folder = root / "audio"
    folder.mkdir()
    files = [folder / f"sample-{i}.wav" for i in range(2)]
    for path, level in zip(files, (.6, 2)):
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                        f"sine=frequency=600:duration={duration}", "-af", f"volume={level}",
                        "-ac", "2", str(path)], check=True)
    return files


def analysis_samples(root, binary, qt):
    files = tone_samples(root, 18)
    files.append(files[1].with_name("sample-2.wav"))
    files[2].write_bytes(files[1].read_bytes())
    if qt:
        config = root / "config/MusicPlayer/MusicPlayer.conf"
        config.parent.mkdir(parents=True, exist_ok=True)
        config.write_text("[playback]\nnormalization=1\n")
    else:
        (root / "rust").mkdir(exist_ok=True)
        with closing(sqlite3.connect(root / "rust/library.sqlite3")) as db:
            db.execute("CREATE TABLE sessions(ui TEXT PRIMARY KEY,state TEXT NOT NULL)")
            session = dict(normalization="Track", volume=80, mode="ListLoop", theme="Light",
                           position_ms=0, playlist=1, grouping="None")
            db.execute("INSERT INTO sessions VALUES(?,?)", (binary.stem, json.dumps(session)))
            db.commit()
    return files


def monitor_rms(env, sink):
    recorder = subprocess.Popen(["parec", "--format=s16le", "--channels=1", "--rate=44100",
                                 f"--device={sink}.monitor", "--latency-msec=75"],
                                stdout=subprocess.PIPE, env=env)
    try:
        audio = bytearray()
        started = False
        deadline = time.monotonic() + 4
        while len(audio) < 44100:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([recorder.stdout], [], [], remaining)[0]:
                raise AssertionError(f"{sink} 录音超时")
            chunk = recorder.stdout.read1(44100 - len(audio))
            assert chunk, f"{sink} 录音中断"
            audio.extend(chunk)
            if not started:
                # 忽略监视器刚接入时的前导静音，起音后保留完整半秒，包括中途静音。
                offset = 0
                while offset + 2 <= len(audio):
                    if abs(struct.unpack_from("<h", audio, offset)[0]) > 300:
                        started = True
                        break
                    offset += 2
                del audio[:offset]
        return math.sqrt(sum(x*x for x, in struct.iter_unpack("<h", audio)) / 22050)
    finally:
        recorder.terminate()
        recorder.wait(timeout=3)


def check_analysis(ui, window, env, files):
    def output(row):
        click(145, row, 2)
        time.sleep(1.45)
        rms = monitor_rms(env, "musicplayer_test")
        assert rms > 300, "均衡测试未捕获有效输出"
        return 20 * math.log10(rms / 32768)

    qt = ui == "qt"
    if qt:
        import_qt(window)
    click(45, 246)
    root = profile_root()
    path = root / ("share/MusicPlayer/music_library.db" if qt else "rust/library.sqlite3")
    with closing(sqlite3.connect(path)) as db:
        def count(table):
            return db.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0]

        wait_for(lambda: count("measurements") == 3, "未完成后台分析", timeout=12)
        time.sleep(.5)
        gap = abs(output(290) - output(330))
        assert gap < .25, f"均衡后两首相差 {gap} dB"
        xdo("key", "space")
        xdo("mousemove", 125, 428, "click", 3)
        time.sleep(.4)
        if qt:
            click(170, 570)
        else:
            xdo("key", "--delay", 140, "End", "Return")
        time.sleep(1)
        # 复核中的 Delete 不应移除曲目，也不应弹出遮挡后续合并操作的确认框。
        click(125, 331)
        xdo("key", "Delete")
        time.sleep(.3)
        xdo("mousemove", 125, 331, "click", 3)
        time.sleep(.4)
        click(210, 411)
        time.sleep(.5)
        table = "Songs" if qt else "tracks"
        assert count(table) == 3, "确认前不应修改曲库"
        if qt:
            click(390, 365)
        else:
            confirm_remove()
        wait_for(lambda: count(table) == 2, "未合并重复版本")
        assert count("PlaylistSongs" if qt else "entries") == 2
        assert count("measurements") == 2
        assert all(f.exists() for f in files)
        assert files[1].read_bytes() == files[2].read_bytes()
        print(ui, f"均衡后相差 {gap:.3f} dB，已合并引用并保留文件")


def check_devices(env, data, first):
    def pactl(*args):
        return subprocess.check_output(["pactl", *args], text=True, env=env, timeout=3).strip()

    def audible(sink):
        wait_for(lambda: monitor_rms(env, sink) > 300, f"{sink} 未捕获播放信号")

    with closing(sqlite3.connect(data / "library.sqlite3")) as db:
        def position():
            session = json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])
            current = db.execute("SELECT path FROM tracks WHERE id=?", (session["current"],)).fetchone()
            assert current == (str(first),), session
            plays = db.execute("SELECT play_count FROM tracks ORDER BY path").fetchall()
            assert plays == [(1,), (0,)], f"切换设备不应重新计次或切歌，实际播放次数为 {plays}"
            return session["position_ms"]

        audible("musicplayer_test")
        start = wait_for(position, "切换设备前进度未前进", timeout=10, interval=.2)
        module = pactl("load-module", "module-null-sink", "sink_name=musicplayer_alt", "rate=48000")
        pactl("set-default-sink", "musicplayer_alt")
        audible("musicplayer_alt")
        pactl("suspend-sink", "musicplayer_alt", "1")
        assert any(row.split()[1] == "musicplayer_alt" and row.endswith("SUSPENDED")
                   for row in pactl("list", "short", "sinks").splitlines())
        time.sleep(1.5)  # 挂起超过播放器判断音频设备中断的一秒窗口。
        pactl("suspend-sink", "musicplayer_alt", "0")
        audible("musicplayer_alt")
        pactl("unload-module", module)
        audible("musicplayer_test")
        before = position()
        assert before >= start, "设备切换后进度倒退"
        wait_for(lambda: position() > before + 500, "回退到原设备后进度未前进", timeout=10, interval=.2)
        print("切换、挂起唤醒和回退后仍在播放第一首", start, "→", position(), "ms")


def check(binary, mode=None):
    root = profile_root()
    if mode == "devices":
        files = tone_samples(root, 60)
    elif mode:
        files = analysis_samples(root, binary, mode == "qt")
    else:
        files = samples(root)[1:3]
    data = root / "rust"
    native = root / "native"
    control = root / "control"
    config = root / "asound.conf"
    config.write_text("</usr/share/alsa/alsa.conf>\npcm.!default { type pulse }\n")
    env = dict(player_env(data), PULSE_RUNTIME_PATH=str(root), PULSE_STATE_PATH=str(root),
               PULSE_LATENCY_MSEC="120", PULSE_SERVER=f"unix:{native}",
               ALSA_CONFIG_PATH=str(config))

    def streams():
        rows = subprocess.check_output(
            ["pactl", f"--server=unix:{native}", "list", "short", "sink-inputs"],
            text=True, env=env, timeout=3)
        return [row.split()[0] for row in rows.splitlines()]

    def disconnect():
        stream, = streams()
        with socket.socket(socket.AF_UNIX) as client:
            client.settimeout(3)
            client.connect(str(control))
            client.sendall(f"kill-sink-input {stream}\n".encode())
            wait_for(lambda: stream not in streams(), "音频流未断开")

    screen = display.Display()
    server = subprocess.Popen([
        "pulseaudio", "-n", "--exit-idle-time=-1", "--use-pid-file=false",
        f"--load=module-native-protocol-unix socket={native} auth-anonymous=1",
        f"--load=module-cli-protocol-unix socket={control}",
        "--load=module-null-sink sink_name=musicplayer_test",
    ], env=env)
    player = None
    try:
        wait_for(lambda: control.exists() and native.exists(), "私有音频服务未启动")
        player = subprocess.Popen([binary] if mode == "qt" else [binary, *files], env=env)
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
        time.sleep(1)
        if mode and mode != "devices":
            check_analysis(mode, window, env, files)
            close_player(screen, window)
            assert player.wait(timeout=8) == 0
            return

        def toggle_center():
            # 播放三角形中央实心，暂停双竖线中央透出随封面变化的背景。
            return capture(window).crop((287, 189, 291, 193))

        play_icon = toggle_center()
        click(22, 290)
        click(120, 330, 2)
        wait_for(streams, "第一首未打开音频输出")
        if mode == "devices":
            check_devices(env, data, files[0])
            close_player(screen, window)
            assert player.wait(timeout=8) == 0
            return
        time.sleep(.8)
        disconnect()
        wait_for(streams, "断开后未重新打开输出")
        time.sleep(.5)
        xdo("key", "Right")
        time.sleep(1.3)
        wait_for(lambda: toggle_center() != play_icon, "播放时未显示暂停图标")
        xdo("key", "space")
        wait_for(lambda: toggle_center() == play_icon, "按空格后未恢复播放图标")
        disconnect()
        time.sleep(1.8)
        assert not streams(), "暂停时断流不应自动开始播放"
        with closing(sqlite3.connect(data / "library.sqlite3")) as db:
            plays = db.execute("SELECT play_count FROM tracks ORDER BY path").fetchall()
            assert plays == [(1,), (1,)], f"断流后应只切换一次，实际播放次数为 {plays}"

            def saved():
                return json.loads(db.execute("SELECT state FROM sessions").fetchone()[0])

            paused = saved()
            current = db.execute("SELECT path FROM tracks WHERE id=?", (paused["current"],)).fetchone()
            assert current == (str(files[1]),) and paused["position_ms"] > 5000, paused
            xdo("key", "space")
            wait_for(streams, "暂停断流后无法手动续播")
            # 虚拟声卡唤醒时间不固定，以播放器持久化的实际进度为准。
            wait_for(lambda: saved()["position_ms"] > paused["position_ms"] + 500,
                     "重新打开设备后播放进度没有继续前进", timeout=10, interval=.2)
            resumed = saved()
            assert resumed["current"] == paused["current"], resumed
            print(binary.name, "暂停断流后续播", paused["position_ms"], "→", resumed["position_ms"], "ms")

            xdo("key", "space")
            wait_for(lambda: toggle_center() == play_icon, "第二次暂停未生效")
            wait_for(lambda: not streams(), "长时间暂停后仍占用音频设备", timeout=6, interval=.1)
            target = saved()["position_ms"] - 5000
            xdo("key", "Left")
            wait_for(lambda: saved()["position_ms"] == target, "释放设备后无法在暂停时跳转")
            assert not streams(), "暂停跳转不应打开设备"
            start = time.monotonic()
            xdo("key", "space")
            wait_for(streams, "长时间暂停后未重新打开设备")
            wait_for(lambda: saved()["position_ms"] > target + 500,
                     "长时间暂停后无法从跳转位置续播", timeout=10, interval=.2)
            close_player(screen, window)
            assert player.wait(timeout=8) == 0
            state = saved()
            assert state["current"] == paused["current"], state
            elapsed = (time.monotonic() - start) * 1000
            assert target + 500 < state["position_ms"] < target + elapsed + 500, state
            assert db.execute("SELECT play_count FROM tracks ORDER BY path").fetchall() == plays
            print(binary.name, "长暂停跳转后续播", target, "→", state["position_ms"], "ms")
    finally:
        if player and player.poll() is None:
            player.kill()
            player.wait()
        server.terminate()
        server.wait(timeout=5)
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(Path(sys.argv[2]), *sys.argv[3:])
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        targets = [name for name in MENU if name != "qt"]
        parser.add_argument("--ui", choices=targets, action="append")
        scenario = parser.add_mutually_exclusive_group()
        scenario.add_argument("--devices", action="store_true", help="验证默认设备切换、挂起唤醒和移除回退")
        scenario.add_argument("--analysis", action="store_true", help="验证均衡、分析缓存和智能去重")
        parser.add_argument("--qt", type=Path, help="同时验证 Qt 版的音频分析")
        parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
        args = parser.parse_args()
        if args.qt:
            if not args.analysis:
                parser.error("--qt 需与 --analysis 一起使用")
            run_isolated(__file__, args.qt.resolve(strict=True), "qt", timeout=45)
        for ui in args.ui or ([] if args.qt else targets):
            path = args.bin_dir / f"musicplayer-{ui}"
            scenario_args = ["devices"] if args.devices else [ui] if args.analysis else []
            run_isolated(__file__, path.resolve(strict=True), *scenario_args, timeout=45)
