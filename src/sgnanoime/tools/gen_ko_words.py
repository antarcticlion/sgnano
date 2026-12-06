#!/usr/bin/env python3
"""Generate src/ko_words.inc from data/ko_common_words.txt."""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

WORD_RE = re.compile(r"^[\uac00-\ud7a3]+$")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default="data/ko_common_words.txt")
    ap.add_argument("--out", default="src/ko_words.inc")
    args = ap.parse_args()

    words: list[str] = []
    seen: set[str] = set()
    for line in Path(args.source).read_text(encoding="utf-8").splitlines():
        w = line.strip()
        if not w or w.startswith("#"):
            continue
        if not WORD_RE.fullmatch(w):
            print(f"invalid word: {w!r}", file=sys.stderr)
            return 2
        if w not in seen:
            seen.add(w)
            words.append(w)

    out = [
        "// Generated from data/ko_common_words.txt. Do not edit by hand.",
        "// Regenerate with: python3 tools/gen_ko_words.py",
    ]
    out += [f'    "{w}",' for w in words]
    Path(args.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {args.out}: {len(words)} words")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
