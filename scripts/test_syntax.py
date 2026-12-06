#!/usr/bin/env python3
"""テキストビュアー・エディタの色分け（src/filer/fsyntax.c、2026-11-13）をホストで確かめる。
(1) 小さな見本で、字ごとの種類（予約語・型・定数・文字列・数・注釈・前処理）が期待どおりか
(2) リポジトリの本物のソース（C・Ruby・Python・BASIC）で、バイトの追跡（syn_track、ビュアーの読み込み・エディタの画面の手前）が
    行をまたぐ状態（/* */・''' \"\"\"・=begin）で字の分け方と食い違わないか"""
import glob, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
C, RB, PY, BAS = 1, 2, 3, 4
P, KW, TY, CO, ST, NU, CM, PP = '01234567'

# (言語, 行の並び, 確かめる (行, 字の位置, 長さ, 種類))
CASES = [
    (C, ['#include <stdio.h>', 'static int x = 0x1F; // note', 'const char *s = "a\\"b";', '/* one', 'two */ return NULL;', 'uint32_t v;'],
     [(0, 0, 18, PP), (1, 0, 6, KW), (1, 7, 3, KW), (1, 15, 4, NU), (1, 21, 7, CM), (2, 16, 6, ST), (3, 0, 6, CM), (4, 0, 6, CM), (4, 7, 6, KW),
      (4, 14, 4, CO), (5, 0, 8, TY)]),
    (RB, ['def foo(x) = x + 1  # c', 'puts "hi #{1}"', '@a = :sym', '=begin', 'anything', '=end', 'Machine.fb nil'],
     [(0, 0, 3, KW), (0, 20, 3, CM), (1, 0, 4, TY), (1, 5, 9, ST), (2, 0, 2, CO), (2, 5, 4, CO), (3, 0, 6, CM), (4, 0, 8, CM), (5, 0, 4, CM),
      (6, 0, 7, TY), (6, 11, 3, CO)]),
    (PY, ['import machine', 'def f(a):', '    """doc', '    still"""', '    return None  # c', '@deco', "x = 'q' + 3.5e2"],
     [(0, 0, 6, KW), (1, 0, 3, KW), (2, 4, 6, ST), (3, 0, 12, ST), (4, 4, 6, KW), (4, 11, 4, CO), (4, 17, 3, CM), (5, 0, 5, PP), (6, 4, 3, ST),
      (6, 10, 5, NU)]),
    (BAS, ['10 PRINT "A": GOTO 20', '20 rem lower case', '30 a$ = chr$(65) \' note', '40 x = &H1F'],
     [(0, 0, 2, PP), (0, 3, 5, KW), (0, 9, 3, ST), (0, 14, 4, KW), (0, 19, 2, NU), (1, 3, 14, CM), (2, 8, 4, TY), (2, 17, 6, CM), (3, 7, 4, NU)]),
]

def run(exe, lang, text):
    with tempfile.NamedTemporaryFile('wb', delete=False) as f:
        f.write(text.encode()); name = f.name
    try:
        r = subprocess.run([exe, str(lang), name], capture_output=True, text=True)
    finally:
        os.unlink(name)
    return r

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'syn')
        cmd = ['gcc', '-O1', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(ROOT, 'src'), '-o', exe,
               os.path.join(HERE, 'host_syntax', 'main.c'), os.path.join(ROOT, 'src', 'filer', 'fsyntax.c')]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode: print(r.stderr); return 1
        bad = 0
        for lang, lines, checks in CASES:
            r = run(exe, lang, '\n'.join(lines) + '\n')
            out = [l.split(' ', 1)[1] if ' ' in l else '' for l in r.stdout.splitlines() if not l.startswith('MISMATCH')]
            if 'MISMATCH' in r.stdout: print('NG track', lang, r.stdout); bad += 1
            for (ln, x, w, kind) in checks:
                got = out[ln][x:x + w]
                if got != kind * w:
                    print(f'NG lang {lang} line {ln} "{lines[ln][x:x + w]}": {got} (want {kind * w})'); bad += 1
        # 本物のソースで追跡と分け方を照らし合わせる
        files = {C: glob.glob(os.path.join(ROOT, 'src', '**', '*.[ch]'), recursive=True),
                 RB: glob.glob(os.path.join(ROOT, 'samples', 'ruby', '**', '*.rb'), recursive=True),
                 PY: glob.glob(os.path.join(ROOT, 'samples', 'python', '**', '*.py'), recursive=True) + [os.path.join(ROOT, 'src', 'python', 'prelude.py')],
                 BAS: glob.glob(os.path.join(ROOT, 'samples', 'basic', '**', '*.bas'), recursive=True)}
        total = 0
        for lang, fs in files.items():
            for f in fs:
                r = subprocess.run([exe, str(lang), f], capture_output=True, text=True, errors='replace')
                total += 1
                if r.returncode:
                    print('NG track', os.path.relpath(f, ROOT), r.stdout.splitlines()[0] if 'MISMATCH' in r.stdout else r.returncode); bad += 1
        print(f'syntax: {"OK" if not bad else "NG"}  ({sum(len(c[2]) for c in CASES)} checks, {total} files)')
        return 1 if bad else 0

sys.exit(main())
