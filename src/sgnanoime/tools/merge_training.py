#!/usr/bin/env python3
"""Convert textsim's training.tsv into a system-dictionary extra TSV.

training.tsv (textsim, 13 columns):
  reading surface pos1 pos2 pos3 pos4 ctype cform cost
  source_model source_kind source_ref created

The first 9 columns are exactly the format consumed by
tools/build_dict.py --extra-tsv.  This tool validates and writes that
9-column file, plus a manifest that records which LLM/source contributed
each word.  Proper nouns and words without source_model/source_kind/
source_ref are rejected.  A user-dictionary entry is identified by
reading + surface; when training.tsv has duplicates, the last row wins.

Usage:
  python3 tools/merge_training.py \
      --source /path/to/sd/SystemSettings/SgnanoIME/training.tsv \
      --out data/thirdparty/training/system_extra.tsv \
      --manifest data/thirdparty/manifests/training-<date>.json
"""
from __future__ import annotations

import argparse
import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(__file__))
from dict_manifest import base_manifest, file_info, write_manifest
from import_ipadic import KANA, kata_to_hira


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--cost-limit", type=int, default=12000)
    args = ap.parse_args()

    if not os.path.isfile(args.source):
        print(f"not a file: {args.source}", file=sys.stderr)
        return 2

    rejected_proper = 0
    rejected_provenance = 0
    rejected_other = 0
    sources = Counter()
    kinds = Counter()
    # training.tsv is an append log.  The effective user-dictionary entry is
    # identified by reading + surface, so the last row for a pair wins.
    records = {}
    raw_rows = 0
    with open(args.source, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            c = line.split("\t")
            if len(c) < 13:
                rejected_other += 1
                continue
            try:
                cost = int(c[8])
            except ValueError:
                rejected_other += 1
                continue
            reading = kata_to_hira(c[0])
            key = (reading, c[1])
            if key in records:
                records.pop(key)
            records[key] = (c, cost)
            raw_rows += 1

    entries = []
    for (reading, surface), (c, cost) in records.items():
        pos1, pos2, pos3, pos4, ctype, cform = c[2:8]
        source_model, source_kind, source_ref = c[9], c[10], c[11]
        if not source_model or not source_kind or not source_ref:
            rejected_provenance += 1
            continue
        if pos1 == "名詞" and pos2 == "固有名詞":
            rejected_proper += 1
            continue
        if not reading or not all(ch in KANA for ch in reading):
            rejected_other += 1
            continue
        if cost > args.cost_limit:
            rejected_other += 1
            continue
        entries.append((reading, surface, pos1, pos2, pos3, pos4,
                        ctype, cform, cost, source_model, source_kind,
                        source_ref, c[12]))
        sources[source_model] += 1
        kinds[source_kind] += 1

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as out:
        out.write("# reading\tsurface\tpos1\tpos2\tpos3\tpos4\tctype\tcform\tcost\n")
        for e in entries:
            out.write("\t".join(str(x) for x in e[:9]) + "\n")

    kept = len(entries)
    manifest = base_manifest(
        "training", "textsim", "", [file_info(args.source)],
        "LLM-generated training words (provenance in source_model/source_kind/source_ref)",
        None, "tools/merge_training.py")
    manifest["transformations"] = [
        {"step": "parse", "format": "training.tsv", "rows": raw_rows},
        {"step": "dedup", "key": ["reading", "surface"], "kept": len(records)},
        {"step": "reject", "rule": "missing provenance", "count": rejected_provenance},
        {"step": "reject", "rule": "proper noun", "count": rejected_proper},
        {"step": "reject", "rule": "invalid/cost/reading", "count": rejected_other},
        {"step": "keep", "count": kept},
    ]
    manifest["sources"] = dict(sources)
    manifest["source_kinds"] = dict(kinds)
    manifest["output"] = file_info(args.out)
    manifest["notes"] = ("Use this TSV with tools/build_dict.py --extra-tsv. "
                         "Keep the original training.tsv for provenance.")
    write_manifest(args.manifest, manifest)
    print(f"kept {len(entries)}, provenance {rejected_provenance}, "
          f"proper {rejected_proper}, other {rejected_other} -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
