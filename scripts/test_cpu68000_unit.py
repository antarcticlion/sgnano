#!/usr/bin/env python3
"""68000 の共通 CPU 部品（apps/lib/cpu/cpu68000.c）のユニットテスト（2026-12-15）。

    python3 scripts/test_cpu68000_unit.py
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build_tools", "test_cpu68000_unit")
SRC = [
    os.path.join(ROOT, "scripts", "host_cpu", "test_cpu68000_unit.c"),
    os.path.join(ROOT, "apps", "lib", "cpu", "cpu68000.c"),
]


def main():
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    subprocess.run(
        ["gcc", "-O2", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-I",
         os.path.join(ROOT, "apps", "lib", "cpu"), "-o", BIN] + SRC,
        check=True,
    )
    return subprocess.run([BIN]).returncode


if __name__ == "__main__":
    sys.exit(main())
