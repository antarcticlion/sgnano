#!/usr/bin/env python3
"""Import the IPA dictionary (MeCab ipadic CSV) into an intermediate TSV.

This is a preparation tool.  It does not ship the dictionary; it reads a
local copy under data/thirdparty/ipa/ and writes:

  - an intermediate TSV in the format used by data/ime_extra.tsv
  - a manifest JSON with file hashes and every transformation step

The IPA dictionary's COPYING is not BSD-3-Clause.  Keep the original
COPYING verbatim and keep this manifest with the generated dictionary.
See docs/dictionaries/ipa.md and docs/modification_log.md.
"""
from __future__ import annotations

import argparse
import csv
import glob
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from dict_manifest import base_manifest, file_info, write_manifest

KANA = set("あいうえおかきくけこがぎぐげござじずぜぞさしすせそたちつてと"
           "だぢづでどなにぬねのはひふへほばびぶべぼぱぴぷぺぽまみむめも"
           "やゆよらりるれろわゐゑをんぁぃぅぇぉゃゅょっゎゕゖゔー・ゝゞ")


def kata_to_hira(text: str) -> str:
    out = []
    for ch in text:
        o = ord(ch)
        if 0x30A1 <= o <= 0x30F6:
            out.append(chr(o - 0x60))
        elif o == 0x30F7:
            out.append("わ")
        elif o == 0x30F8:
            out.append("ゐ")
        elif o == 0x30F9:
            out.append("ゑ")
        elif o == 0x30FA:
            out.append("を")
        else:
            out.append(ch)
    return "".join(out)


def surface_ok(s: str) -> bool:
    if not s or s == "*":
        return False
    for ch in s:
        o = ord(ch)
        if o < 0x20 or o == 0x7F:
            return False
    return True


def parse_csv(path: str, encoding: str) -> list[list[str]]:
    with open(path, encoding=encoding, errors="replace", newline="") as f:
        return list(csv.reader(f))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True,
                    help="directory containing IPADIC *.csv")
    ap.add_argument("--out", required=True, help="intermediate TSV")
    ap.add_argument("--manifest", required=True, help="manifest JSON")
    ap.add_argument("--encoding", default="euc-jp")
    ap.add_argument("--version", default="unknown")
    ap.add_argument("--url", default="")
    ap.add_argument("--source-name", default="ipadic",
                    help="manifest に書く辞書名（naist-jdic など）")
    ap.add_argument("--license-name",
                    default="IPADIC (NAIST copyright + ICOT Free Software terms)")
    ap.add_argument("--license", default="", help="path to COPYING")
    ap.add_argument("--tool-name", default=os.path.basename(__file__))
    ap.add_argument("--limit", type=int, default=0, help="stop after N rows")
    args = ap.parse_args()

    csv_paths = sorted(glob.glob(os.path.join(args.source, "*.csv")))
    if not csv_paths:
        print(f"no *.csv under {args.source}", file=sys.stderr)
        return 2
    source_files = [file_info(p) for p in csv_paths]
    if args.license and os.path.exists(args.license):
        source_files.append(file_info(args.license))
    manifest = base_manifest(
        args.source_name, args.version, args.url, source_files,
        args.license_name, args.license,
        args.tool_name)

    kept = 0
    read = 0
    dropped = 0
    reading_changed = 0
    with open(args.out, "w", encoding="utf-8") as out:
        out.write("# reading\tsurface\tpos1\tpos2\tpos3\tpos4\tctype\tcform\tcost\n")
        for path in csv_paths:
            for cols in parse_csv(path, args.encoding):
                if len(cols) < 12:
                    continue
                read += 1
                surface = cols[0].strip()
                if not surface_ok(surface):
                    dropped += 1
                    continue
                try:
                    cost = int(cols[3])
                except ValueError:
                    dropped += 1
                    continue
                pos1, pos2, pos3, pos4 = (cols[4], cols[5], cols[6], cols[7])
                ctype, cform = cols[8], cols[9]
                reading = kata_to_hira(cols[10].strip())
                if reading != cols[10].strip():
                    reading_changed += 1
                if not reading or reading == "*":
                    reading = kata_to_hira(surface)
                if not all(ch in KANA for ch in reading):
                    dropped += 1
                    continue
                out.write(f"{reading}\t{surface}\t{pos1}\t{pos2}\t{pos3}\t"
                          f"{pos4}\t{ctype}\t{cform}\t{cost}\n")
                kept += 1
                if args.limit and kept >= args.limit:
                    break
            if args.limit and kept >= args.limit:
                break

    manifest["transformations"] = [
        {"step": "decode", "from": args.encoding, "to": "utf-8"},
        {"step": "parse", "format": "ipadic-csv", "rows_read": read},
        {"step": "filter", "rule": "surface_ok", "dropped": dropped},
        {"step": "reading", "rule": "katakana_to_hiragana",
         "changed": reading_changed},
        {"step": "pos_keep", "note": "pos1..pos4, ctype, cform kept as-is"},
        {"step": "cost_keep", "note": "IPADIC cost kept as-is for this stage"},
    ]
    manifest["output"] = file_info(args.out)
    manifest["notes"] = ("Intermediate TSV for review.  The dictionary is not "
                         "merged into Jinenjyo yet.")
    write_manifest(args.manifest, manifest)
    print(f"read {read}, kept {kept}, dropped {dropped} -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
