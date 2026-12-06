#!/usr/bin/env python3
"""HID レポートのフィールド読み取り（src/input/hid_report.h）のホスト試験（2026-10-28）。

マウスとゲームパッドで同じ読み方をしていた get_field() を共通化したので、
符号つき・符号なし・ビット位置・範囲外をここで確かめる。
"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')


def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'hid_report')
        r = subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', os.path.join(ROOT, 'src'), '-o', exe,
                            os.path.join(HERE, 'host_hid', 'main.c')],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            sys.exit(1)
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end='')
        print('OK' if r.returncode == 0 else 'NG')
        sys.exit(r.returncode)


if __name__ == '__main__':
    main()
