#!/usr/bin/env python3
"""見直した訳（review/<code>.py の SGCALC・TRACKER）を resources/locale/<code>.txt の msg.phrase に当てる（2026-11-21）。

使い方: python3 apply_review.py <code> [--apply]
- 鍵は英語の元の文。SGCALC（apps/sgcalc/src/app）とトラッカー（apps/tracker）のソースに無い鍵は誤り
- 日本語で「訳さない」と決めた文（ja.txt で訳が英語と同じもの）は、英語のまま
- % の並びが違う訳・キーの行（「  F5          説明」）の頭（空白とキーの欄）が英語と違う訳は誤り
- 言語ファイルに無い文は末尾に足す
"""
import glob
import importlib.util
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LOC = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(LOC))
PCT = re.compile(r'%[-+ #0-9.*]*(?:l|ll|z)?[diouxXcspfeg%]')
KEYLINE = re.compile(r'^(\s+\S.*?\s{2,})(\S.*)$')
LIT = re.compile(r'"((?:[^"\\]|\\.)*)"')


def cols(s):
    import unicodedata
    # ←↑→↓ はフォント ROM で 2 桁（2026-11-21 に実機で確かめた）
    return sum(2 if unicodedata.east_asian_width(c) in 'WF' or '\u2190' <= c <= '\u2193' else 1 for c in s)


def sources():
    used = set()
    for d in ('apps/sgcalc/src/app', 'apps/tracker'):
        for f in glob.glob(os.path.join(ROOT, d, '*.c')):
            for line in open(f, encoding='utf-8'):
                used.update(m.group(1) for m in LIT.finditer(line.split('//')[0]))
    return used


def main():
    code = sys.argv[1]
    spec = importlib.util.spec_from_file_location('rv', os.path.join(HERE, 'review', code + '.py'))
    rv = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rv)
    tr = dict(rv.SGCALC)
    tr.update(rv.TRACKER)
    used = sources()
    ja = {}
    for l in open(os.path.join(LOC, 'ja.txt'), encoding='utf-8'):
        q = l.rstrip('\n').split('\t')
        if len(q) >= 3 and q[0] == 'msg.phrase':
            ja.setdefault(q[1], q[2])
    keep = {e for e in used if e in ja and ja[e] == e}
    bad = 0
    for e, t in tr.items():
        if e not in used:
            print('not in the sources:', repr(e)); bad += 1
        if PCT.findall(e) != PCT.findall(t):
            print('% differs:', repr(e), '->', repr(t)); bad += 1
        m = KEYLINE.match(e)
        if m and e.startswith('  ') and not m.group(2).startswith(':') and not t.startswith(m.group(1)) and not ('Arrows' in e or 'SHIFT+ARR' in e or 'ARROWS' in e):
            print('key column differs:', repr(e), '->', repr(t)); bad += 1
        if e.startswith('#') and not t.startswith('#'):
            print('heading lost #:', repr(e)); bad += 1
        w = cols(t.replace('\\n', ''))
        # 桁の決まった行だけ: 状態の欄・ヘルプの行（\n で終わる）・トラッカーの窓の行（頭が空白か #）。ほかの知らせは窓で折り返す
        # ファイルの窓の下の案内（files.c が 1 桁目から書く）は 79 桁まで
        lim = 79 if e.startswith('Enter=') and 'Esc=cancel' in e else 5 if e in ('EDIT  ', 'READY ') else 74 if e.startswith(('  ', '#')) else 76 if e.endswith('\\n') else 999
        if w > lim:
            print('too wide (%d > %d):' % (w, lim), repr(t)); bad += 1
    if bad:
        print('%d problem(s); nothing written' % bad)
        return 1
    want = {e: t for e, t in tr.items()}
    want.update({e: e for e in keep if e not in want})
    p = os.path.join(LOC, code + '.txt')
    out, seen, changed = [], set(), 0
    for l in open(p, encoding='utf-8'):
        q = l.rstrip('\n').split('\t')
        if len(q) >= 3 and q[0] == 'msg.phrase' and q[1] in want:
            seen.add(q[1])
            if q[2] != want[q[1]]:
                q[2] = want[q[1]]; changed += 1
            l = '\t'.join(q) + '\n'
        out.append(l)
    add = ['msg.phrase\t%s\t%s\n' % (e, t) for e, t in sorted(tr.items()) if e not in seen]
    print('%s: %d changed, %d added (reviewed %d, kept English %d)' % (code, changed, len(add), len(tr), len(keep)))
    if '--apply' in sys.argv:
        if add and not out[-1].endswith('\n'):
            out[-1] += '\n'
        open(p, 'w', encoding='utf-8').writelines(out + add)
    return 0


if __name__ == '__main__':
    sys.exit(main())
