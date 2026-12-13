#!/usr/bin/env python3
"""Intel 80386 共通 CPU 部品のユニットテスト（2026-12-06）。

    python3 scripts/test_cpu386_unit.py

apps/lib/cpu/cpu386.c をホストの gcc で組み、リアルモード・0x66/0x67・SIB・
32 ビットプロテクトモード・386 拡張命令・2 段ページング・#PF(14)・A20 を
ページ表あり・コールバックのみの両方で検証する。
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build_tools", "test_cpu386_unit")
SRC = [
    os.path.join(ROOT, "scripts", "host_cpu", "test_cpu386_unit.c"),
    os.path.join(ROOT, "apps", "lib", "cpu", "cpu386.c"),
]


def main():
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    subprocess.run(
        [
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
            "-o", BIN,
        ] + SRC + ["-lm"],
        check=True,
    )
    r = subprocess.run([BIN])
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
