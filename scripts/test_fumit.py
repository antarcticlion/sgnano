#!/usr/bin/env python3
"""Fumit（apps/fumit/fumit.c）の UNDO と題の欄をホストで確かめる（2026-12-11）。"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'fumit')
        # 画面・PDF の関数は呼ばないので、使わない物の警告は見ない
        cmd = ['gcc', '-O1', '-g', '-w', '-fsanitize=address,undefined',
               '-I', os.path.join(ROOT, 'sdk/sgx/include'),
               '-I', os.path.join(ROOT, 'apps/fumit'), '-o', exe,
               os.path.join(HERE, 'host_fumit/main.c'), '-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(r.stderr[-3000:])
            return 1
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end='')
        if r.returncode:
            print(r.stderr[-3000:])
            return 1
    print('fumit: OK')
    return 0

if __name__ == '__main__':
    sys.exit(main())
