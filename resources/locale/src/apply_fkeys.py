#!/usr/bin/env python3
"""SGCALC のファンクションキーの訳（review/fkeys.py）を全言語の msg.phrase に当てる（2026-11-21）。
使い方: python3 apply_fkeys.py [--apply]。1 欄 8 桁を超える訳は誤り"""
import os, sys, importlib.util, unicodedata
HERE = os.path.dirname(os.path.abspath(__file__)); LOC = os.path.dirname(HERE)
spec = importlib.util.spec_from_file_location('fk', os.path.join(HERE, 'review', 'fkeys.py'))
fk = importlib.util.module_from_spec(spec); spec.loader.exec_module(fk)
def cols(s): return sum(2 if unicodedata.east_asian_width(c) in 'WF' else 0 if unicodedata.combining(c) else 1 for c in s)
bad = 0
for code, words in sorted(fk.W.items()):
    if len(words) != len(fk.KEYS): print(code, 'has', len(words), 'words'); bad += 1; continue
    want = {}
    for k, w in zip(fk.KEYS, words):
        t = k.split(' ', 1)[0] + ' ' + w
        if cols(t) > 8: print('%s too wide (%d): %r' % (code, cols(t), t)); bad += 1
        want[k] = t
    want['3 Save'] = '3 ' + words[fk.KEYS.index('11 Save')]
    if bad: continue
    p = os.path.join(LOC, code + '.txt')
    lines = open(p, encoding='utf-8').read().splitlines(True)
    out, seen = [], set()
    for l in lines:
        q = l.rstrip('\n').split('\t')
        if len(q) >= 3 and q[0] == 'msg.phrase' and q[1] in want:
            seen.add(q[1]); l = 'msg.phrase\t%s\t%s\n' % (q[1], want[q[1]])
        out.append(l)
    if out and not out[-1].endswith('\n'): out[-1] += '\n'
    out += ['msg.phrase\t%s\t%s\n' % (k, t) for k, t in want.items() if k not in seen]
    if '--apply' in sys.argv: open(p, 'w', encoding='utf-8').writelines(out)
missing = sorted(set(c[:-4] for c in os.listdir(LOC) if c.endswith('.txt')) - set(fk.W) - {'en', 'template'})
if missing: print('no labels for:', ' '.join(missing)); bad += 1
print('problems:', bad)
sys.exit(1 if bad else 0)
