#!/usr/bin/env python3
"""vimg_fmt（FDD / CD-ROM イメージ形式パーサ）のホスト単体テスト。"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "host_vimg_test")


def main() -> int:
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    cmd = [
        "gcc",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-std=c11",
        f"-I{os.path.join(ROOT, 'src')}",
        os.path.join(ROOT, "src", "storage", "vimg_fmt.c"),
        os.path.join(ROOT, "scripts", "host_vimg", "main.c"),
        "-o",
        BIN,
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([BIN], check=False)
    return res.returncode


if __name__ == "__main__":
    sys.exit(main())
