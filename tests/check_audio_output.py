#!/usr/bin/env python3
"""在专用 PulseAudio 服务中断开播放器音频流，核对续播、跳转和退出。"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import time

from Xlib import display
from check_ui_interaction import samples
from check_ui_layout import click, wait_for
from fuzz_ui import MENU
from x11_session import close_player, player_env, profile_root, run_isolated, visible_player, xdo


def check(binary):
    root = profile_root()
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
        player = subprocess.Popen([binary, *files], env=env)
        window = wait_for(lambda: visible_player(screen), "播放器未启动", 12)
        xdo("windowmove", window.id, 0, 0, "windowfocus", window.id)
        time.sleep(1)
        click(22, 290)
        click(120, 330, 2)
        wait_for(streams, "第一首未打开音频输出")
        time.sleep(.8)
        disconnect()
        wait_for(streams, "断开后未重新打开输出")
        time.sleep(.5)
        xdo("key", "Right")
        time.sleep(1.3)
        xdo("key", "space")
        time.sleep(.4)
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
            close_player(screen, window)
            assert player.wait(timeout=8) == 0
            state = saved()
            assert state["current"] == paused["current"], state
            assert state["position_ms"] > paused["position_ms"] + 500, state
            print(binary.name, "暂停断流后续播", paused["position_ms"], "→", state["position_ms"], "ms")
    finally:
        if player and player.poll() is None:
            player.kill()
            player.wait()
        server.terminate()
        server.wait(timeout=5)
        screen.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        check(Path(sys.argv[2]))
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        targets = [name for name in MENU if name != "qt"]
        parser.add_argument("--ui", choices=targets, action="append")
        parser.add_argument("--bin-dir", type=Path, default=Path("target/debug"))
        args = parser.parse_args()
        for ui in args.ui or targets:
            path = args.bin_dir / f"musicplayer-{ui}"
            run_isolated(__file__, path.resolve(strict=True), timeout=35)
