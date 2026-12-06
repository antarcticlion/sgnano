#!/usr/bin/env python3
"""空きクラスタのビット数え（src/fs/fs_int.h の fs_count_free_bits）のホスト試験（2026-10-28）。

exFAT の割り当て表と NTFS の $Bitmap で同じ走査をしていたので共通化した。
境界（32 ビットの速い道・端数・整列していない先頭）をここで確かめる。
"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')


def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'fs_bitmap')
        r = subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', os.path.join(ROOT, 'src'), '-o', exe,
                            os.path.join(HERE, 'host_fs', 'bitmap.c')],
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
