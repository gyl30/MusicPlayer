"""为每个桌面测试创建独立的 X11、D-Bus 和应用数据目录。"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def run_isolated(script, *args, timeout=60):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        config = root / "bus.conf"
        config.write_text("""<busconfig>
  <type>session</type><listen>unix:tmpdir=/tmp</listen>
  <policy context="default">
    <allow send_destination="*"/><allow receive_sender="*"/><allow own="*"/>
  </policy>
</busconfig>""")
        env = dict(os.environ, MUSICPLAYER_TEST_ROOT=tmp,
                   XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "share"),
                   XDG_CACHE_HOME=str(root / "cache"), GDK_BACKEND="x11", NO_AT_BRIDGE="1",
                   GSK_RENDERER="cairo", WEBKIT_DISABLE_DMABUF_RENDERER="1", QT_QPA_PLATFORM="xcb")
        env.pop("WAYLAND_DISPLAY", None)
        subprocess.run([
            "xvfb-run", "-a", "-s", "-screen 0 1300x850x24",
            "dbus-run-session", f"--config-file={config}", "--",
            sys.executable, "-B", script, "--child", *map(str, args)
        ], env=env, check=True, timeout=timeout)


def profile_root():
    return Path(os.environ["MUSICPLAYER_TEST_ROOT"])


def player_env(data):
    # 仅为播放器更换 HOME，测试进程仍能加载用户安装的 Python 模块。
    return dict(os.environ, HOME=str(profile_root()), MUSICPLAYER_DATA_DIR=str(data))


def visible_player(screen):
    from Xlib import X, error

    root = screen.screen().root
    title = screen.intern_atom("_NET_WM_NAME")
    for w in root.query_tree().children:
        try:
            prop = w.get_full_property(title, X.AnyPropertyType)
            if not prop or w.get_attributes().map_state != X.IsViewable:
                continue
            if b"MusicPlayer" in prop.value or "音乐播放器".encode() in prop.value:
                return w
        except error.BadWindow:
            pass
    return None


def xdo(*args):
    subprocess.run(["xdotool", *map(str, args)], timeout=4, check=True)
    time.sleep(0.15)


def close_player(screen, window):
    from Xlib import X
    from Xlib.protocol.event import ClientMessage

    window.send_event(ClientMessage(
        window=window.id, client_type=screen.intern_atom("WM_PROTOCOLS"),
        data=(32, [screen.intern_atom("WM_DELETE_WINDOW"), X.CurrentTime, 0, 0, 0]),
    ))
    screen.flush()
