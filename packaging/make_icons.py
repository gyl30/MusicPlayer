"""由 icons/app_icon.svg 生成 Windows 和 macOS 程序图标，需要 rsvg-convert 和 icotool。"""
from pathlib import Path
import struct
import subprocess
import tempfile

packaging = Path(__file__).resolve().parent
source = packaging.parent / "icons" / "app_icon.svg"


def render(size):
    return subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), str(source)],
                          check=True, stdout=subprocess.PIPE).stdout


# 256 像素用 PNG 存放，更小的尺寸用位图，兼容旧版资源编译器。
with tempfile.TemporaryDirectory() as directory:
    files = {}
    for size in (16, 24, 32, 48, 64, 256):
        files[size] = Path(directory) / f"{size}.png"
        files[size].write_bytes(render(size))
    large = files.pop(256)
    subprocess.run(["icotool", "-c", "-o", str(packaging / "app_icon.ico"),
                    *map(str, files.values()), f"--raw={large}"], check=True)

# ic11 到 ic14 是高分屏图标，像素为标称尺寸的两倍。
kinds = {"ic11": 32, "ic12": 64, "ic07": 128, "ic13": 256, "ic08": 256, "ic14": 512, "ic09": 512, "ic10": 1024}
images = {size: render(size) for size in set(kinds.values())}
entries = b"".join(kind.encode() + struct.pack(">I", len(images[size]) + 8) + images[size]
                   for kind, size in kinds.items())
(packaging / "app_icon.icns").write_bytes(b"icns" + struct.pack(">I", len(entries) + 8) + entries)
