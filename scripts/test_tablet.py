#!/usr/bin/env python3
"""Graphire4 のホイールの読み取り（src/input/usbtablet.h）のホスト試験（2026-11-05）。

Linux の式をそのまま使うと 1 レポートが +3 / -4 になることがあるため、1 刻みにそろえた。
実機の向き（bit5 = 手前）と、板のボタン（0x40 / 0x80）が混ざらないことを確かめる。
"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')


def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'tablet')
        r = subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', os.path.join(ROOT, 'src'), '-o', exe,
                            os.path.join(HERE, 'host_tablet', 'main.c')],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            return 1
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end='')
        return r.returncode


if __name__ == '__main__':
    sys.exit(main())
