#!/usr/bin/env python3
"""docs/data/gj_base_candidates.tsv から、Fumit の GJ 一覧用の PUP の表を作る。

    python3 scripts/make_fumit_gj.py

出力: apps/fumit/gj9420.h（全 9,420 字の PUP。並びは GJ 名の順 = 行の順）。
PUP は飛び飛びなので（U+100000..U+10EF26 のうち 9,420 字だけ）、1 字ずつ持つ。
データは CC BY-SA 2.1 JP（docs/data/LICENSE）。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'docs/data/gj_base_candidates.tsv')
DST = os.path.join(ROOT, 'apps/fumit/gj9420.h')


def main():
    pups = []
    with open(SRC, encoding='utf-8') as f:
        head = f.readline().rstrip('\n').split('\t')
        if head[:2] != ['GJ名', 'PUP']:
            sys.exit('unexpected header: %r' % head)
        for line in f:
            line = line.rstrip('\n')
            if not line:
                continue
            c = line.split('\t')
            m = re.fullmatch(r'U\+([0-9A-Fa-f]+)', c[1])
            if not m:
                sys.exit('bad PUP: %r' % c[1])
            pups.append(int(m.group(1), 16))
    if len(pups) != 9420:
        sys.exit('expected 9420, got %d' % len(pups))
    out = []
    out.append('// 自動生成: scripts/make_fumit_gj.py（元: docs/data/gj_base_candidates.tsv）')
    out.append('// GJ の全 9,420 字の PUP（第 16 面 U+100000..）。並びは GJ 名の順')
    out.append('// （GJ000001 が先頭）。PUP は飛び飛びなので 1 字ずつ持つ。')
    out.append('// データは CC BY-SA 2.1 JP（docs/data/LICENSE）。手で直さない。')
    out.append('#ifndef GJ9420_H')
    out.append('#define GJ9420_H')
    out.append('')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('#define GJ_COUNT 9420u')
    out.append('static const uint32_t GJ_PUP[GJ_COUNT] = {')
    for i in range(0, len(pups), 8):
        out.append('    ' + ', '.join('0x%Xu' % p for p in pups[i:i + 8]) + ',')
    out.append('};')
    out.append('')
    out.append('#endif')
    os.makedirs(os.path.dirname(DST), exist_ok=True)
    with open(DST, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    print('%s: %u rows' % (os.path.relpath(DST, ROOT), len(pups)))


if __name__ == '__main__':
    main()
