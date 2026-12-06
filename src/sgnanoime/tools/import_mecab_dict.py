#!/usr/bin/env python3
"""Import a MeCab-family dictionary into an intermediate TSV.

Supported inputs:
  --format mecab-bin : sys.dic (+ matrix.bin) read with tools/unidic_reader.py
  --format mecab-csv : one or more MeCab CSV files

This is a preparation tool.  It keeps the source license file and writes a
manifest with every transformation.  The dictionary is not merged into the
runtime dictionary yet.
"""
from __future__ import annotations

import argparse
import csv
import glob
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(__file__))
from dict_manifest import base_manifest, file_info, write_manifest
from import_ipadic import KANA, kata_to_hira, surface_ok
from unidic_reader import UnidicDictionary


def write_row(out, reading: str, surface: str, pos1: str, pos2: str,
              pos3: str, pos4: str, ctype: str, cform: str, cost: int) -> bool:
    reading = kata_to_hira(reading.strip())
    if not reading or reading == "*":
        reading = kata_to_hira(surface)
    if not surface_ok(surface) or not all(ch in KANA for ch in reading):
        return False
    out.write(f"{reading}\t{surface}\t{pos1}\t{pos2}\t{pos3}\t{pos4}\t"
              f"{ctype}\t{cform}\t{cost}\n")
    return True


def import_binary(source: str, out, limit: int = 0) -> tuple[int, int, int]:
    read = kept = dropped = 0
    with UnidicDictionary(source) as dic:
        for e in dic.iter_entries():
            read += 1
            if write_row(out, e.reading, e.surface, e.pos1, e.pos2, e.pos3,
                         e.pos4, e.ctype, e.cform, e.cost):
                kept += 1
            else:
                dropped += 1
            if limit and kept >= limit:
                break
    return read, kept, dropped


def import_csv(paths: list[str], encoding: str, out,
               limit: int = 0) -> tuple[int, int, int]:
    read = kept = dropped = 0
    for path in paths:
        with open(path, encoding=encoding, errors="replace", newline="") as f:
            for cols in csv.reader(f):
                if len(cols) < 12:
                    continue
                read += 1
                surface = cols[0].strip()
                try:
                    cost = int(cols[3])
                except ValueError:
                    dropped += 1
                    continue
                if write_row(out, cols[10], surface, cols[4], cols[5], cols[6],
                             cols[7], cols[8], cols[9], cost):
                    kept += 1
                else:
                    dropped += 1
                if limit and kept >= limit:
                    break
        if limit and kept >= limit:
            break
    return read, kept, dropped


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--format", choices=("mecab-bin", "mecab-csv"),
                    required=True)
    ap.add_argument("--source", required=True,
                    help="sys.dic, a CSV file, or a directory of CSV files")
    ap.add_argument("--matrix", default="", help="matrix.bin for mecab-bin")
    ap.add_argument("--out", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--encoding", default="euc-jp")
    ap.add_argument("--name", default="mecab")
    ap.add_argument("--version", default="unknown")
    ap.add_argument("--url", default="")
    ap.add_argument("--license", default="")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    source_files = []
    if args.format == "mecab-bin":
        if not os.path.isfile(args.source):
            print(f"not a file: {args.source}", file=sys.stderr)
            return 2
        source_files.append(file_info(args.source))
        if args.matrix and os.path.isfile(args.matrix):
            source_files.append(file_info(args.matrix))
    else:
        paths = sorted(glob.glob(args.source))
        if not paths and os.path.isdir(args.source):
            paths = sorted(glob.glob(os.path.join(args.source, "*.csv")))
        if not paths:
            print(f"no CSV files: {args.source}", file=sys.stderr)
            return 2
        source_files.extend(file_info(p) for p in paths)

    if args.license and os.path.exists(args.license):
        dest = os.path.join(os.path.dirname(args.manifest), "LICENSE")
        # Keep the original file; only copy when asked by the caller.
        if os.path.abspath(args.license) != os.path.abspath(dest):
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            shutil.copyfile(args.license, dest)
            args.license = dest
        source_files.append(file_info(args.license))

    manifest = base_manifest(
        args.name, args.version, args.url, source_files,
        f"MeCab dictionary ({args.name})", args.license,
        "tools/import_mecab_dict.py")

    with open(args.out, "w", encoding="utf-8") as out:
        out.write("# reading\tsurface\tpos1\tpos2\tpos3\tpos4\tctype\tcform\tcost\n")
        if args.format == "mecab-bin":
            read, kept, dropped = import_binary(args.source, out, args.limit)
        else:
            paths = sorted(glob.glob(args.source))
            if not paths and os.path.isdir(args.source):
                paths = sorted(glob.glob(os.path.join(args.source, "*.csv")))
            read, kept, dropped = import_csv(paths, args.encoding, out,
                                              args.limit)

    manifest["transformations"] = [
        {"step": "parse", "format": args.format, "rows_read": read},
        {"step": "reading", "rule": "katakana_to_hiragana"},
        {"step": "filter", "rule": "surface_ok + kana reading", "dropped": dropped},
        {"step": "pos_keep", "note": "pos1..pos4, ctype, cform kept as-is"},
        {"step": "cost_keep", "note": "source cost kept as-is for this stage"},
    ]
    manifest["output"] = file_info(args.out)
    manifest["notes"] = ("Intermediate TSV for review.  The dictionary is not "
                         "merged into Jinenjyo yet.")
    write_manifest(args.manifest, manifest)
    print(f"read {read}, kept {kept}, dropped {dropped} -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
