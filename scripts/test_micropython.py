#!/usr/bin/env python3
# MicroPython のホスト版で、import（積み残し 61）と REPL の行編集（積み残し 62）を確かめる。
import os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / 'src/python'
ELF = ROOT / 'build_micropython/host/firmware.elf'

def run(args, data, cwd, timeout=15):
    try:
        p = subprocess.run(args, input=data.encode(), cwd=str(cwd), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=timeout)
        return p.stdout.decode('utf-8', 'replace'), p.returncode
    except subprocess.TimeoutExpired as e:
        return (e.stdout or b'').decode('utf-8', 'replace'), 124

def main():
    b = subprocess.run(['make', '-C', str(SRC)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if b.returncode:
        print(b.stdout.decode('utf-8', 'replace')[-2000:])
        return 1
    with tempfile.TemporaryDirectory(prefix='mp-test-') as td:
        t = Path(td)
        (t / 'mod.py').write_text('X = 42\n')
        (t / 'pkg').mkdir()
        (t / 'pkg/__init__.py').write_text('Y = 7\n')
        (t / 'pkg/sub.py').write_text('Z = 9\n')
        src = 'import mod\nprint(mod.X)\nimport pkg.sub\nprint(pkg.sub.Z)\n[\n]\n'
        out, rc = run([str(ELF)], src, t)
        ok = '42' in out and '9' in out and '[]' in out
        if not ok:
            print(out[-3000:])
            return 1
        # 長い行で Home（ESC [ H）を押しても、行編集の VT100 バッファを壊さないこと
        long = 'a' * 1200 + '\x1b[HX\n'
        out2, rc2 = run([str(ELF)], long, t)
        if 'stack smashing' in out2 or '***' in out2:
            print(out2[-2000:])
            return 1
    print('micropython host tests: OK')
    return 0

if __name__ == '__main__':
    sys.exit(main())
