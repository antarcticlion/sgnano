#!/usr/bin/env python3
"""8086 / 80186 / NEC V30 共通 CPU 部品のユニットテスト（2026-12-06）。

    python3 scripts/test_cpu8086_unit.py

apps/lib/cpu/cpu8086.c をホストの gcc で組み、8086・80186・V30（8080 モード含む）の
命令と挙動をページ表あり・コールバックのみの両方で検証する。
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build_tools", "test_cpu8086_unit")
SRC = [
    os.path.join(ROOT, "scripts", "host_cpu", "test_cpu8086_unit.c"),
    os.path.join(ROOT, "apps", "lib", "cpu", "cpu8086.c"),
]


def main():
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    subprocess.run(
        [
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
            "-o", BIN,
        ] + SRC,
        check=True,
    )
    r = subprocess.run([BIN])
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
