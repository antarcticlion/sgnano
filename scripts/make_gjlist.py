#!/usr/bin/env python3
"""docs/data/gj_base_verified.tsv から、SGX の一覧アプリ用の C の表を作る。

    python3 scripts/make_gjlist.py

出力: apps/gjlist/gj716.h（716 行の GJ 名・PUP・基底・画数）。
表は CC BY-SA 2.1 JP（docs/data/LICENSE）。作り直したらヘッダの日付も変わる。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'docs/data/gj_base_verified.tsv')
DST = os.path.join(ROOT, 'apps/gjlist/gj716.h')


def ucs(s):
    m = re.fullmatch(r'U\+([0-9A-Fa-f]+)', s.strip())
    if not m:
        raise ValueError('bad code point: %r' % s)
    return int(m.group(1), 16)


def main():
    rows = []
    with open(SRC, encoding='utf-8') as f:
        head = f.readline().rstrip('\n').split('\t')
        if head[:4] != ['GJ名', 'PUP', '基底UCS', '基底字']:
            sys.exit('unexpected header: %r' % head)
        for line in f:
            line = line.rstrip('\n')
            if not line:
                continue
            c = line.split('\t')
            m = re.fullmatch(r'GJ(\d{6})', c[0])
            if not m:
                sys.exit('bad GJ name: %r' % c[0])
            strokes = int(c[6]) if len(c) > 6 and c[6].strip() else 0
            rows.append((int(m.group(1)), ucs(c[1]), ucs(c[2]), strokes))
    if not rows:
        sys.exit('no rows')
    rows.sort()
    out = []
    out.append('// 自動生成: scripts/make_gjlist.py（元: docs/data/gj_base_verified.tsv）')
    out.append('// 確定 716 字の GJ 名・PUP・基底・画数。データは CC BY-SA 2.1 JP')
    out.append('// （docs/data/LICENSE の帰属を残す）。手で直さない。')
    out.append('#ifndef GJ716_H')
    out.append('#define GJ716_H')
    out.append('')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('typedef struct {')
    out.append('    uint32_t pup;     // U+100000.. の私用面')
    out.append('    uint32_t base;    // 基底の UCS')
    out.append('    uint16_t num;     // GJ 名の番号')
    out.append('    uint8_t strokes;  // 画数（0 = 不明）')
    out.append('} gj_entry_t;')
    out.append('')
    out.append('static const gj_entry_t GJ716[] = {')
    for num, pup, base, strokes in rows:
        out.append('    {0x%Xu, 0x%Xu, %uu, %uu},' % (pup, base, num, strokes))
    out.append('};')
    out.append('')
    out.append('#define GJ716_COUNT %uu' % len(rows))
    out.append('')
    out.append('#endif')
    os.makedirs(os.path.dirname(DST), exist_ok=True)
    with open(DST, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    print('%s: %u rows' % (os.path.relpath(DST, ROOT), len(rows)))


if __name__ == '__main__':
    main()
