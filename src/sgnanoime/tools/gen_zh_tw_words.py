#!/usr/bin/env python3
"""Generate src/zh_tw_words.inc from data/zh_tw_words.tsv."""
from __future__ import annotations

import argparse
import sys
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default="data/zh_tw_words.tsv")
    ap.add_argument("--out", default="src/zh_tw_words.inc")
    args = ap.parse_args()

    entries = []
    seen = set()
    for line in Path(args.source).read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 2:
            print(f"invalid line: {line!r}", file=sys.stderr)
            return 2
        reading, surface = cols[0].strip(), cols[1].strip()
        if not reading or not surface:
            return 2
        if (reading, surface) in seen:
            continue
        seen.add((reading, surface))
        syllables = 0
        has_symbol = False
        for ch in reading:
            if "1" <= ch <= "5":
                if not has_symbol:
                    print(f"tone without a syllable: {reading!r}",
                          file=sys.stderr)
                    return 2
                syllables += 1
                has_symbol = False
            elif "\u3105" <= ch <= "\u312f":
                has_symbol = True
            else:
                print(f"invalid reading character {ch!r}: {reading!r}",
                      file=sys.stderr)
                return 2
        if has_symbol or syllables == 0:
            print(f"reading without a final tone: {reading!r}",
                  file=sys.stderr)
            return 2
        entries.append((reading, surface, syllables))

    out = [
        "// Generated from data/zh_tw_words.tsv. Do not edit by hand.",
        "// Regenerate with: python3 tools/gen_zh_tw_words.py",
    ]
    out += [f'    {{ "{r}", "{s}", {n} }},' for r, s, n in entries]
    Path(args.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {args.out}: {len(entries)} entries")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
