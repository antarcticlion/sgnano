#!/usr/bin/env python3
"""Generate src/zh_cn_bigrams.inc from data/zh_cn_bigrams.tsv.

The word list is read first so the generated table uses word indices.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--words", default="data/zh_cn_words.tsv")
    ap.add_argument("--source", default="data/zh_cn_bigrams.tsv")
    ap.add_argument("--out", default="src/zh_cn_bigrams.inc")
    args = ap.parse_args()

    index = {}
    for line in Path(args.words).read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 2:
            continue
        surface = cols[1].strip()
        if surface and surface not in index:
            index[surface] = len(index)

    rows = []
    seen = set()
    for line in Path(args.source).read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 3:
            print(f"invalid line: {line!r}", file=sys.stderr)
            return 2
        prev, nxt, bonus = cols[0].strip(), cols[1].strip(), cols[2].strip()
        if prev not in index or nxt not in index:
            print(f"unknown word in bigram: {prev!r} + {nxt!r}",
                  file=sys.stderr)
            return 2
        try:
            value = int(bonus)
        except ValueError:
            print(f"invalid bonus: {bonus!r}", file=sys.stderr)
            return 2
        key = (prev, nxt)
        if key in seen:
            continue
        seen.add(key)
        rows.append((index[prev], index[nxt], value))

    out = [
        "// Generated from data/zh_cn_bigrams.tsv. Do not edit by hand.",
        "// Regenerate with: python3 tools/gen_zh_cn_bigrams.py",
    ]
    out += [f'    {{ {a}, {b}, {v} }},' for a, b, v in rows]
    Path(args.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {args.out}: {len(rows)} bigrams")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
