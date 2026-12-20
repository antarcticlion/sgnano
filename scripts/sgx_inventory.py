#!/usr/bin/env python3
"""sgx_inventory.py [build/sgx] [件数]: 各 SGX の .map から、リンクで残ったコードと定数（.text・.rodata・
.data・.ARM）を部品ごとに数え、複数の SGX に入っている部品を重複の多い順に出す（2026-12-18）。

map の「Discarded input sections」（gc-sections で捨てた区画）は数えない。最初の台本はそこまで数えていて、
libm が全部の SGX に入っているように見えた。apps/lib/cpu（CPU エミュレーションの本体）は除く。
"""
import collections
import glob
import os
import re
import sys


def kept(path):
    lines = open(path, errors='replace').read().splitlines()
    try:
        st = next(i for i, l in enumerate(lines)
                  if l.startswith('Linker script and memory map'))
    except StopIteration:
        return {}
    lines = lines[st:]
    c = collections.Counter()
    for i, l in enumerate(lines):
        m = re.match(r'^ (\.\S+)\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+)', l)
        if m:
            sec, _a, s, obj = m.groups()
        else:
            m0 = re.match(r'^ (\.\S+)$', l)
            if not (m0 and i + 1 < len(lines)):
                continue
            m2 = re.match(r'^\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+)',
                          lines[i + 1])
            if not m2:
                continue
            sec = m0.group(1)
            _a, s, obj = m2.groups()
        if not sec.startswith(('.text', '.rodata', '.data', '.ARM')):
            continue
        if '/lib/cpu/' in obj:
            continue
        obj = re.sub(r'.*/CMakeFiles/[^/]+\.dir/', '', obj)
        obj = re.sub(r'.*/(lib[^/]+\.a)', r'\1', obj)
        c[obj] += int(s, 16)
    return c


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else 'build/sgx'
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 30
    by = collections.defaultdict(dict)
    maps = sorted(glob.glob(os.path.join(d, '*.map')))
    for mp in maps:
        app = os.path.basename(mp)[:-4]
        for obj, n in kept(mp).items():
            if n:
                by[obj][app] = n
    rows = []
    for obj, apps in by.items():
        if len(apps) < 2:
            continue
        sizes = sorted(apps.values())
        dup = sum(sizes) - max(sizes)  # 2 本目以降の分
        rows.append((dup, obj, len(apps), max(sizes)))
    rows.sort(reverse=True)
    print('%d maps, duplicated total %d B' % (len(maps), sum(r[0] for r in rows)))
    print('%9s %5s %7s  %s' % ('dup B', 'apps', 'max B', 'part'))
    for dup, obj, n, mx in rows[:top]:
        print('%9d %5d %7d  %s' % (dup, n, mx, obj))


if __name__ == '__main__':
    main()
