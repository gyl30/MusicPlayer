import os
from pathlib import Path
import re
import subprocess
import sys


def elf(report):
    return {
        "PIE": re.search(r"Type:\s+DYN\b", report) and re.search(r"\(FLAGS_1\).*\bPIE\b", report),
        "NX stack": re.search(r"^\s*GNU_STACK\s+.*\sRW\s+\S+$", report, re.MULTILINE),
        "RELRO": re.search(r"^\s*GNU_RELRO\s", report, re.MULTILINE),
        "BIND_NOW": re.search(r"\(FLAGS(?:_1)?\).*\b(?:BIND_NOW|NOW)\b|\(BIND_NOW\)", report),
    }


def macho(report):
    headers = [line.split() for line in report.splitlines() if line.lstrip().startswith("MH_MAGIC")]
    return {
        "PIE": headers and all("EXECUTE" in row and "PIE" in row for row in headers),
        "NX stack": headers and all("ALLOW_STACK_EXECUTION" not in row for row in headers),
    }


def pe(report):
    def field(label):
        match = re.search(rf"^\s*([0-9a-f]+)\s+{label}\s*$", report, re.IGNORECASE | re.MULTILINE)
        return int(match[1], 16) if match else 0

    dll = field("DLL characteristics")
    guard = field("Guard Flags")
    return {
        "ASLR": dll & 0x0040,
        "High entropy VA": dll & 0x0020,
        "DEP": dll & 0x0100,
        "CFG": dll & 0x4000,
        "CF Instrumented": guard & 0x0100,
        "FID table": guard & 0x0400 and field("Guard CF function count") > 0,
    }


def verify(binary):
    if sys.platform == "linux":
        parse, command = elf, ["readelf", "-W", "-h", "-l", "-d"]
    elif sys.platform == "darwin":
        parse, command = macho, ["otool", "-arch", "all", "-hv"]
    elif sys.platform == "win32":
        parse, command = pe, [os.environ.get("DUMPBIN", "dumpbin"), "/headers", "/loadconfig"]
    else:
        raise SystemExit(f"未支持的平台 {sys.platform}")

    report = subprocess.check_output(
        [*command, str(binary.resolve(strict=True))],
        env=dict(os.environ, LC_ALL="C", VSLANG="1033"),
        text=True, errors="replace",
    )
    checks = parse(report)
    missing = [name for name, present in checks.items() if not present]
    if missing:
        for line in report.splitlines():
            if re.search(r"characteristics|guard|instrumented|FID table|GNU_STACK|GNU_RELRO|FLAGS|MH_MAGIC", line, re.I):
                print(line, file=sys.stderr)
        raise SystemExit(f"{binary} 未通过加固检查 {', '.join(missing)}")
    print(f"{binary} 通过加固检查 {', '.join(checks)}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    if len(sys.argv) != 2:
        raise SystemExit("用法 python tests/verify_hardening.py <播放器路径>")
    verify(Path(sys.argv[1]))
