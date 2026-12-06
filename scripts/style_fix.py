#!/usr/bin/env python3
"""コーディングルールの括弧（§5）を機械的に付ける試作（2026-12-01）。

検査器 `scripts/check_style.py` の構文木を使い、`paren.op` / `paren.whole` の
指摘に合わせて `(` `)` を挿す。式の意味は変えない（括弧を増やすだけ）。
1 回で式全体の二重の括弧が揃わないことがあるので、括弧の指摘が減らなくなるまで
数回くり返す。

  python3 scripts/style_fix.py --dry FILE...   # 何をするかだけ（書き換えない）
  python3 scripts/style_fix.py --write FILE... # 書き換える
"""
from __future__ import annotations

import argparse
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check_style import Checker, iter_files  # noqa: E402


def _apply(text: str, fixes) -> tuple[str, int]:
    """fixes の位置に括弧を挿す。戻り値: 新しい文と、挿した数。"""
    chk = Checker('<fix>', text, 80, False)
    chk.run()
    toks = chk.tokens
    ins = []
    seen = set()
    for node, kind in fixes:
        if node.start_i < 0 or node.end_i < 0 or node.start_i > node.end_i:
            continue
        key = (node.start_i, node.end_i, kind)
        if key in seen:
            continue
        seen.add(key)
        s = toks[node.start_i]
        e = toks[node.end_i]
        if s.line < 1 or e.line < 1:
            continue
        ins.append((s.line, s.col, '('))
        ins.append((e.line, e.col + len(e.text), ')'))
    if not ins:
        return text, 0
    lines = text.splitlines(keepends=True)
    by_line = defaultdict(list)
    for ln, col, ch in ins:
        by_line[ln].append((col, ch))
    n = 0
    for ln, items in by_line.items():
        if ln - 1 >= len(lines):
            continue
        line = lines[ln - 1]
        # 同じ位置では閉じる括弧を先に（隣り合う式で `)(` になるように）
        for col, ch in sorted(items, key=lambda x: (-x[0], 0 if x[1] == ')' else 1)):
            idx = max(0, min(col - 1, len(line)))
            line = line[:idx] + ch + line[idx:]
            n += 1
        lines[ln - 1] = line
    return ''.join(lines), n


def fix_text(path: str, text: str, rounds: int = 6) -> tuple[str, int, int]:
    """括弧を付ける。戻り値: (新しい文, 挿した数, 残った括弧の指摘)。"""
    total = 0
    for _ in range(rounds):
        chk = Checker(path, text, 80, False)
        chk.run()
        fixes = list(chk.fixes)
        if not fixes:
            break
        text2, n = _apply(text, fixes)
        if not n:
            break
        text = text2
        total += n
    chk = Checker(path, text, 80, False)
    chk.run()
    left = sum(1 for i in chk.issues if i.rule.startswith('paren.'))
    return text, total, left


def main() -> int:
    ap = argparse.ArgumentParser(description='§5 の括弧を機械的に付ける（試作）')
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--write', action='store_true', help='ファイルを書き換える')
    ap.add_argument('--dry', action='store_true', help='書き換えない（既定）')
    a = ap.parse_args()
    files = list(iter_files(a.paths))
    changed = 0
    for path in files:
        try:
            with open(path, encoding='utf-8', errors='replace') as f:
                text = f.read()
        except OSError as e:
            print(f'{path}: 読めない: {e}', file=sys.stderr)
            continue
        new, n, left = fix_text(path, text)
        if n:
            print(f'{path}: +{n} parens, left {left}')
            if a.write:
                with open(path, 'w', encoding='utf-8') as f:
                    f.write(new)
                changed += 1
        elif left:
            print(f'{path}: no change, left {left}')
    print(f'{changed} file(s) written')
    return 0


if __name__ == '__main__':
    sys.exit(main())
