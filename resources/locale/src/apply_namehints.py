#!/usr/bin/env python3
"""ファイラーの名前の窓の案内（review/namehints.py）を当てる（2026-11-21）。使い方: python3 apply_namehints.py [--apply]。
案内の欄は 56 桁（filer.c の draw_name_dialog: w - 16）。入らなければ空白を詰め、BS / Del を BS/Del にする"""
import os, sys, importlib.util, unicodedata
HERE = os.path.dirname(os.path.abspath(__file__)); LOC = os.path.dirname(HERE)
spec = importlib.util.spec_from_file_location('nh', os.path.join(HERE, 'review', 'namehints.py'))
nh = importlib.util.module_from_spec(spec); spec.loader.exec_module(nh)
def cols(s): return sum(2 if (unicodedata.east_asian_width(c) in 'WF' or c in '←→') else 0 if unicodedata.combining(c) else 1 for c in s)
KT = '年-月-日 時:分  Enter 合わせる  ESC そのまま'
KV = {4: 'Enter 走らせる  ←→ 動かす  BS / Del 消す  ESC やめる', 5: 'Enter 変える  ←→ 動かす  BS / Del 消す  ESC やめる',
      6: 'Enter 作る  ←→ 動かす  BS / Del 消す  ESC やめる', 7: 'Enter 圧縮する  ←→ 動かす  BS / Del 消す  ESC やめる'}
def fit(forms):
    for f in forms:
        if cols(f) <= 56: return f
    return None
bad = 0
for code, h in sorted(nh.H.items()):
    d, t, st, keep, run, ren, mk, arc, mv, de, ca = h
    want = {KT: fit(['%s %s  Enter %s  ESC %s' % (d, t, st, keep), '%s %s Enter %s ESC %s' % (d, t, st, keep)])}
    for i, k in KV.items():
        v = h[i]
        want[k] = fit(['Enter %s  ←→ %s  BS / Del %s  ESC %s' % (v, mv, de, ca), 'Enter %s  ←→ %s  BS/Del %s  ESC %s' % (v, mv, de, ca),
                       'Enter %s ←→ %s BS/Del %s ESC %s' % (v, mv, de, ca)])
    wide = [k for k, v in want.items() if v is None]
    for k in wide: print(code, 'too wide:', k)
    bad += len(wide)
    if wide: continue
    p = os.path.join(LOC, code + '.txt'); lines = open(p, encoding='utf-8').read().split('\n'); n = 0
    for i, l in enumerate(lines):
        q = l.split('\t')
        if len(q) == 3 and q[0] == 'ui' and q[1] in want: lines[i] = 'ui\t%s\t%s' % (q[1], want[q[1]]); n += 1
    if n != 5: print(code, 'found', n, 'of 5'); bad += 1
    if '--apply' in sys.argv: open(p, 'w', encoding='utf-8').write('\n'.join(lines))
print('problems:', bad); sys.exit(1 if bad else 0)
