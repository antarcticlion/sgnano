#!/usr/bin/env python3
"""Generate src/cangjie.inc from Unicode Unihan kCangjie data."""
from __future__ import annotations

import argparse
import sys
import zipfile
from pathlib import Path


def load_priority(words: Path) -> set[str]:
    chars: set[str] = set()
    if not words.exists():
        return chars
    for line in words.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) >= 2:
            chars.update(cols[1])
    return chars


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--unihan", required=True, help="Unihan.zip")
    ap.add_argument("--words", default="data/zh_tw_words.tsv")
    ap.add_argument("--out", default="src/cangjie.inc")
    args = ap.parse_args()

    priority = load_priority(Path(args.words))
    entries = []
    try:
        with zipfile.ZipFile(args.unihan) as z:
            with z.open("Unihan_DictionaryLikeData.txt") as f:
                for raw in f:
                    line = raw.decode("utf-8", "replace").rstrip("\n")
                    if not line or line.startswith("#"):
                        continue
                    cols = line.split("\t")
                    if len(cols) < 3 or cols[1] != "kCangjie":
                        continue
                    up = cols[0]
                    code = cols[2].strip()
                    if not up.startswith("U+"):
                        continue
                    cp = int(up[2:], 16)
                    if not (0x4E00 <= cp <= 0x9FFF):
                        continue
                    if not code or not all("A" <= c <= "Z" for c in code):
                        continue
                    char = chr(cp)
                    # 常用語に含まれる字を同じコード内で先に出す。
                    rank = 0 if char in priority else 1
                    entries.append((code, rank, cp, char))
    except (OSError, KeyError, zipfile.BadZipFile) as e:
        print(f"cannot read Unihan: {e}", file=sys.stderr)
        return 1

    entries.sort(key=lambda e: (e[0], e[1], e[2]))
    out = [
        "// Generated from Unicode Unihan kCangjie. Do not edit by hand.",
        "// See data/thirdparty/unihan/README.md and license/UNICODE-LICENSE.txt.",
    ]
    out += [f'    {{ "{code}", "{char}" }},' for code, _rank, _cp, char in entries]
    Path(args.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {args.out}: {len(entries)} characters")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
