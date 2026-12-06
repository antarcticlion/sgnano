#!/usr/bin/env python3
"""Prepare a SudachiDict import (Apache-2.0).

The Sudachi binary dictionary format is not handled yet.  This tool accepts a
Sudachi source TSV with one row per word and writes the common intermediate
TSV plus a manifest.  For binary-only distributions, use SudachiPy to export
the lexicon first (the export step must be recorded in the manifest too).

License checklist (see docs/dictionaries/sudachi.md):
  - LICENSE-2.0.txt must be kept verbatim
  - LEGAL must be kept (SudachiDict includes UniDic and part of NEologd)
  - modified files/transformations must be recorded
"""
from __future__ import annotations

import argparse
import csv
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(__file__))
from dict_manifest import base_manifest, file_info, write_manifest
from import_ipadic import KANA, kata_to_hira, surface_ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True,
                    help="Sudachi source TSV (not the binary .dic)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--version", default="unknown")
    ap.add_argument("--url", default="https://github.com/WorksApplications/SudachiDict")
    ap.add_argument("--license", default="",
                    help="path to LICENSE-2.0.txt")
    ap.add_argument("--legal", default="", help="path to SudachiDict LEGAL")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    if args.source.endswith((".dic", ".bin")):
        print("Sudachi binary dictionaries are not supported yet.\n"
              "Export the lexicon to TSV first and record that step.",
              file=sys.stderr)
        return 2
    if not os.path.isfile(args.source):
        print(f"not a file: {args.source}", file=sys.stderr)
        return 2

    source_files = [file_info(args.source)]
    # Copy the license files next to the manifest so they cannot be lost.
    out_dir = os.path.dirname(args.manifest)
    os.makedirs(out_dir, exist_ok=True)
    for label, path in (("LICENSE-2.0.txt", args.license),
                        ("LEGAL", args.legal)):
        if path and os.path.exists(path):
            dest = os.path.join(out_dir, label)
            if os.path.abspath(path) != os.path.abspath(dest):
                shutil.copyfile(path, dest)
            source_files.append(file_info(dest))

    manifest = base_manifest(
        "sudachi", args.version, args.url, source_files,
        "Apache License 2.0 (SudachiDict; includes UniDic and NEologd)",
        args.license, "tools/import_sudachi.py")

    read = kept = dropped = 0
    with open(args.source, encoding="utf-8", newline="") as f, \
            open(args.out, "w", encoding="utf-8") as out:
        out.write("# reading\tsurface\tpos1\tpos2\tpos3\tpos4\tctype\tcform\tcost\n")
        for cols in csv.reader(f, delimiter="\t"):
            if not cols or cols[0].startswith("#"):
                continue
            if len(cols) < 9:
                continue
            read += 1
            surface, pos1, pos2, pos3, pos4, ctype, cform, reading, cost_s = cols[:9]
            try:
                cost = int(cost_s)
            except ValueError:
                dropped += 1
                continue
            reading = kata_to_hira(reading.strip())
            if not surface_ok(surface) or not reading or \
                    not all(ch in KANA for ch in reading):
                dropped += 1
                continue
            out.write(f"{reading}\t{surface}\t{pos1}\t{pos2}\t{pos3}\t{pos4}\t"
                      f"{ctype}\t{cform}\t{cost}\n")
            kept += 1
            if args.limit and kept >= args.limit:
                break

    manifest["transformations"] = [
        {"step": "export", "note": "Sudachi source TSV used; binary not read"},
        {"step": "parse", "format": "sudachi-tsv", "rows_read": read},
        {"step": "reading", "rule": "katakana_to_hiragana"},
        {"step": "filter", "rule": "surface_ok + kana reading", "dropped": dropped},
        {"step": "cost_keep", "note": "source cost kept as-is for this stage"},
    ]
    manifest["output"] = file_info(args.out)
    manifest["notes"] = ("Intermediate TSV for review.  Keep LICENSE-2.0.txt "
                         "and LEGAL with the distributed dictionary.")
    write_manifest(args.manifest, manifest)
    print(f"read {read}, kept {kept}, dropped {dropped} -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
