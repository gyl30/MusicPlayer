#!/usr/bin/env python3
"""Linux 下对比 Qt 歌单。每组在新进程内测量，标准输出为逐次 JSON。

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PROJECT_MusicPlayer_INCLUDE="$PWD/tests/qt_playlist_benchmark.cmake"
cmake --build build --target qt_playlist_benchmark
python3 tests/benchmark_qt_playlist.py build/qt_playlist_benchmark [另一个版本]
"""
import argparse
import json
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binaries", type=Path, nargs="+")
    parser.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("至少运行一次")
    for run in range(args.runs):
        for case in ("10000", "50000", "100000", "overlap"):
            for binary in args.binaries:
                output = subprocess.check_output([binary.resolve(), case], timeout=90)
                sample = dict(binary=str(binary), run=run + 1, **json.loads(output))
                print(json.dumps(sample, ensure_ascii=False), flush=True)


if __name__ == "__main__":
    main()
