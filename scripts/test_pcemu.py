#!/usr/bin/env python3
"""386SX PC エミュレータ（apps/pcemu/）のホスト自動テスト（2026-12-06）。

    python3 scripts/test_pcemu.py

cpu386 + pc.c + bios.c + vga.c をホスト gcc で組み、リセット〜INT 19h ブート〜
INT 13h/10h/12h/15h/16h/1Ah〜VGA Mode 13h / Mode 12h まで検証する。
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build_tools", "test_pcemu")
SRC = [
    os.path.join(ROOT, "scripts", "host_cpu", "test_pcemu.c"),
    os.path.join(ROOT, "apps", "pcemu", "pc.c"),
    os.path.join(ROOT, "apps", "pcemu", "bios.c"),
    os.path.join(ROOT, "apps", "pcemu", "vga.c"),
    os.path.join(ROOT, "apps", "lib", "cpu", "cpu386.c"),
]


def main():
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    subprocess.run(
        [
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", os.path.join(ROOT, "apps", "pcemu"),
            "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
            "-o", BIN,
        ] + SRC + ["-lm"],
        check=True,
    )
    r = subprocess.run([BIN])
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
