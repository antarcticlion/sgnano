#!/usr/bin/env python3
"""Generate src/zh_cn_words.inc from data/zh_cn_words.tsv."""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

READING_RE = re.compile(r"^[a-z]+$")
TONE_RE = re.compile(r"^[1-5]+$")


def fuzzy(reading: str) -> str:
    """Collapse common Pinyin confusions: z/zh, c/ch, s/sh, an/ang, en/eng, in/ing."""
    retro = []
    i = 0
    while i < len(reading):
        if reading.startswith("zh", i):
            retro.append("z")
            i += 2
        elif reading.startswith("ch", i):
            retro.append("c")
            i += 2
        elif reading.startswith("sh", i):
            retro.append("s")
            i += 2
        else:
            retro.append(reading[i])
            i += 1
    s = "".join(retro)

    out = []
    i = 0
    while i < len(s):
        if s.startswith("ang", i) or s.startswith("eng", i) or s.startswith("ing", i):
            out.append(s[i])
            out.append("n")
            i += 3
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default="data/zh_cn_words.tsv")
    ap.add_argument("--out", default="src/zh_cn_words.inc")
    args = ap.parse_args()

    entries = []
    seen = set()
    for line in Path(args.source).read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 4:
            print(f"invalid line: {line!r}", file=sys.stderr)
            return 2
        reading, surface, tones, soft = (
            cols[0].strip(), cols[1].strip(), cols[2].strip(),
            cols[3].strip())
        if not reading or not surface or not tones or not soft:
            return 2
        if not READING_RE.fullmatch(reading):
            print(f"invalid reading: {reading!r}", file=sys.stderr)
            return 2
        if not TONE_RE.fullmatch(tones):
            print(f"invalid tones: {tones!r}", file=sys.stderr)
            return 2
        if not READING_RE.fullmatch(soft) or len(soft) != len(reading):
            print(f"invalid soft reading: {soft!r}", file=sys.stderr)
            return 2
        if (reading, surface) in seen:
            continue
        seen.add((reading, surface))
        f = fuzzy(reading)
        fs = fuzzy(soft)
        if not f or not READING_RE.fullmatch(f):
            print(f"invalid fuzzy reading: {reading!r} -> {f!r}",
                  file=sys.stderr)
            return 2
        if not fs or not READING_RE.fullmatch(fs) or len(fs) != len(f):
            print(f"invalid fuzzy soft reading: {soft!r} -> {fs!r}",
                  file=sys.stderr)
            return 2
        entries.append((reading, f, soft, fs, surface, tones))

    out = [
        "// Generated from data/zh_cn_words.tsv. Do not edit by hand.",
        "// Regenerate with: python3 tools/gen_zh_cn_words.py",
    ]
    out += [f'    {{ "{r}", "{f}", "{so}", "{fs}", "{s}", "{t}", '
            f'{len(r)}, {len(f)} }},'
            for r, f, so, fs, s, t in entries]
    Path(args.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {args.out}: {len(entries)} entries")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
