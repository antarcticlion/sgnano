#!/usr/bin/env python3
"""MicroPython の前置き src/python/prelude.py から src/python/prelude.h（C の文字列）を作る（2026-10-31）。

    python3 scripts/make_py_prelude.py

pyrun.c が py_prelude を毎回の実行の初めにコンパイルして走らせる。prelude.py を直したら必ず作り直す
"""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
src = open(os.path.join(ROOT, 'src', 'python', 'prelude.py'), encoding='utf-8').read()
out = ['// 自動生成: src/python/prelude.py から（scripts/make_py_prelude.py。手で直さない）', 'static const char py_prelude[] =']
for line in src.split('\n'):
    esc = line.replace('\\', '\\\\').replace('"', '\\"')
    out.append('"%s\\n"' % esc)
out[-1] += ';'
open(os.path.join(ROOT, 'src', 'python', 'prelude.h'), 'w', encoding='utf-8').write('\n'.join(out) + '\n')
print('prelude.h: %d lines' % (len(out) - 2))
