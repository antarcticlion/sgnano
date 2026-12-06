#!/usr/bin/env python3
"""Import NAIST-jdic (BSD 3-clause) into the common intermediate TSV.

NAIST-jdic's CSV is IPADIC-like but has 15 columns:

  0 surface, 1 left-id, 2 right-id, 3 cost,
  4 pos1, 5 pos2, 6 pos3, 7 pos4, 8 ctype, 9 cform,
  10 lemma/orth, 11 reading, 12 pronunciation, ...

The reading is column 11 (not 10).  This importer maps NAIST's old POS names
to the UniDic-style classes used by Jinenjyo, applies a small proper-noun /
loanword cost offset, and writes the 9-column TSV consumed by
tools/build_dict.py --extra-tsv.

Verbs and auxiliaries are skipped by default because UniDic already covers
them and NAIST's conjugation classes need a separate mapping.  Use
--include-verbs only when that mapping has been checked.
"""
from __future__ import annotations

import argparse
import csv
import glob
import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(__file__))
from dict_manifest import base_manifest, file_info, write_manifest
from import_ipadic import KANA, kata_to_hira, surface_ok

map_verbs = False
map_adjs = False
only_proper = False

FORM_MAP = {
    "基本形": "終止形-一般",
    "連用形": "連用形-一般",
    "連用タ接続": "連用形-一般",
    "連用テ接続": "連用形-一般",
    "連用ゴザイ接続": "連用形-一般",
    "体言接続": "連体形-一般",
    "体言接続特殊": "連体形-一般",
    "体言接続特殊２": "連体形-一般",
    "仮定形": "仮定形-一般",
    "仮定縮約１": "仮定形-一般",
    "仮定縮約２": "仮定形-一般",
    "未然形": "未然形-一般",
    "未然ウ接続": "未然形-一般",
    "未然特殊": "未然形-一般",
    "命令ｅ": "命令形",
    "命令ｒｏ": "命令形",
    "命令ｙｏ": "命令形",
}

VERB_CTYPE = {
    "五段・ラ行": "五段-ラ行",
    "五段・マ行": "五段-マ行",
    "五段・サ行": "五段-サ行",
    "五段・ガ行": "五段-ガ行",
    "五段・カ行イ音便": "五段-カ行",
    "五段・カ行促音便": "五段-カ行",
    "五段・カ行促音便ユク": "五段-カ行",
    "五段・タ行": "五段-タ行",
    "五段・バ行": "五段-バ行",
    "五段・ナ行": "五段-ナ行",
    "五段・ワ行促音便": "五段-ワア行",
    "五段・ワ行ウ音便": "五段-ワア行",
    "サ変・−スル": "サ行変格",
    "サ変・スル": "サ行変格",
    "カ変・クル": "カ行変格",
    "カ変・来ル": "カ行変格",
}


def map_pos(pos1: str, pos2: str, pos3: str, pos4: str,
            ctype: str, cform: str) -> tuple[str, str, str, str, str, str] | None:
    """Return UniDic-style (pos1,pos2,pos3,pos4,ctype,cform) or None."""
    if only_proper and not (pos1 == "名詞" and pos2 == "固有名詞"):
        return None
    if pos1 == "名詞":
        if only_proper and pos2 != "固有名詞":
            return None
        if pos2 == "固有名詞":
            return ("名詞", "固有名詞", pos3 or "一般", pos4 or "*", "*", "*")
        if pos2 == "代名詞":
            return ("代名詞", "*", "*", "*", "*", "*")
        if pos2 == "数":
            return ("名詞", "数詞", "*", "*", "*", "*")
        if pos2 == "形容動詞語幹":
            return ("形状詞", "一般", "*", "*", "*", "*")
        if pos2 == "接尾":
            return ("接尾辞", "名詞的", "*", "*", "*", "*")
        if pos2 == "ナイ形容詞語幹":
            return ("形容詞", "一般", "*", "*", "形容詞", "*")
        if pos2 in ("一般", "サ変接続", "副詞可能", "非自立"):
            return ("名詞", "普通名詞", "一般", "*", "*", "*")
        return None
    if pos1 == "接頭詞":
        return ("接頭辞", "*", "*", "*", "*", "*")
    if pos1 == "形容詞":
        if not map_adjs:
            return None
        if pos2 == "接尾":
            return ("接尾辞", "形容詞的", "*", "*", "形容詞",
                    FORM_MAP.get(cform, "*"))
        return ("形容詞", "一般", "*", "*", "形容詞",
                FORM_MAP.get(cform, "*"))
    if pos1 == "副詞":
        return ("副詞", "*", "*", "*", "*", "*")
    if pos1 == "連体詞":
        return ("連体詞", "*", "*", "*", "*", "*")
    if pos1 == "接続詞":
        return ("接続詞", "*", "*", "*", "*", "*")
    if pos1 == "感動詞":
        return ("感動詞", "一般", "*", "*", "*", "*")
    if pos1 == "フィラー":
        return ("感動詞", "フィラー", "*", "*", "*", "*")
    if pos1 == "記号":
        p2 = "文字" if pos2 == "アルファベット" else "一般"
        return ("記号", p2, "*", "*", "*", "*")
    if pos1 == "動詞" and map_verbs:
        mapped = VERB_CTYPE.get(ctype)
        if mapped:
            return ("動詞", "一般", "*", "*", mapped,
                    FORM_MAP.get(cform, "*"))
    return None


def cost_with_offset(cost: int, orig_pos1: str, orig_pos2: str,
                     surface: str, source_penalty: int) -> int:
    c = cost + source_penalty
    if orig_pos2 == "固有名詞":
        c += 2500
    elif orig_pos1 == "名詞":
        c += 1500
    elif orig_pos1 in ("形容詞", "副詞", "接頭詞"):
        c += 1000
    if surface and all(0x30A1 <= ord(ch) <= 0x30FA or ch == "ー"
                       for ch in surface):
        c += 1500
    if any(0x20 <= ord(ch) <= 0x7E or 0xFF01 <= ord(ch) <= 0xFF5E
           for ch in surface):
        c += 2500
    return max(-32000, min(32000, c))


def main() -> int:
    global map_verbs, map_adjs, only_proper
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True,
                    help="directory containing naist-jdic.csv")
    ap.add_argument("--out", required=True)
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--encoding", default="euc-jp")
    ap.add_argument("--version", default="unknown")
    ap.add_argument("--url", default="http://sourceforge.jp/projects/naist-jdic/")
    ap.add_argument("--license", default="")
    ap.add_argument("--include-verbs", action="store_true",
                    help="also import verbs (conjugation mapping is approximate)")
    ap.add_argument("--include-adjectives", action="store_true",
                    help="also import adjectives (UniDic usually covers these)")
    ap.add_argument("--source-penalty", type=int, default=3000,
                    help="cost added to every NAIST entry (default 3000)")
    ap.add_argument("--only-proper", action="store_true",
                    help="import only proper nouns (safest first stage)")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()
    map_verbs = args.include_verbs
    map_adjs = args.include_adjectives
    only_proper = args.only_proper

    paths = sorted(glob.glob(os.path.join(args.source, "*.csv")))
    if not paths and os.path.isfile(args.source):
        paths = [args.source]
    if not paths:
        print(f"no CSV under {args.source}", file=sys.stderr)
        return 2

    source_files = [file_info(p) for p in paths]
    if args.license and os.path.exists(args.license):
        source_files.append(file_info(args.license))

    manifest = base_manifest(
        "naist-jdic", args.version, args.url, source_files,
        "NAIST-jdic (BSD 3-clause)", args.license,
        "tools/import_naist_jdic.py")

    counts = Counter()
    entries: dict[tuple, int] = {}
    for path in paths:
        with open(path, encoding=args.encoding, errors="replace",
                  newline="") as f:
            for cols in csv.reader(f):
                counts["read"] += 1
                if len(cols) < 12:
                    counts["short"] += 1
                    continue
                surface = cols[0].strip()
                if not surface_ok(surface):
                    counts["surface_filtered"] += 1
                    continue
                try:
                    cost = int(cols[3])
                except ValueError:
                    counts["bad_cost"] += 1
                    continue
                orig_pos1, orig_pos2 = cols[4], cols[5]
                mapped = map_pos(cols[4], cols[5], cols[6], cols[7],
                                 cols[8], cols[9])
                if mapped is None:
                    counts["pos_skipped"] += 1
                    continue
                reading = kata_to_hira(cols[11].strip() if len(cols) > 11
                                       else cols[10].strip())
                if not reading or reading == "*":
                    reading = kata_to_hira(surface)
                if not all(ch in KANA for ch in reading):
                    counts["reading_filtered"] += 1
                    continue
                p1, p2, p3, p4, ct, cf = mapped
                c = cost_with_offset(cost, orig_pos1, orig_pos2, surface,
                                     args.source_penalty)
                key = (reading, surface, p1, p2, p3, p4, ct, cf)
                old = entries.get(key)
                if old is None or c < old:
                    entries[key] = c
                if args.limit and len(entries) >= args.limit:
                    break
        if args.limit and len(entries) >= args.limit:
            break

    with open(args.out, "w", encoding="utf-8") as out:
        out.write("# reading\tsurface\tpos1\tpos2\tpos3\tpos4\tctype\tcform\tcost\n")
        for key in sorted(entries, key=lambda k: (k[0], entries[k], k[1])):
            reading, surface, p1, p2, p3, p4, ct, cf = key
            out.write(f"{reading}\t{surface}\t{p1}\t{p2}\t{p3}\t{p4}\t"
                      f"{ct}\t{cf}\t{entries[key]}\n")

    manifest["transformations"] = [
        {"step": "decode", "from": args.encoding, "to": "utf-8"},
        {"step": "parse", "format": "naist-jdic-csv", "rows_read": counts["read"]},
        {"step": "reading", "column": 11,
         "rule": "katakana_to_hiragana"},
        {"step": "filter", "rule": "surface_ok + kana reading",
         "dropped": counts["surface_filtered"] + counts["reading_filtered"]},
        {"step": "pos_map", "to": "UniDic-style classes",
         "skipped": counts["pos_skipped"],
         "verbs": bool(args.include_verbs)},
        {"step": "cost", "rule": "source+3000 / proper+2500 / noun+1500 / "
                                 "adj+1000 / katakana+1500 / latin+2500",
         "source_penalty": args.source_penalty,
         "only_proper": args.only_proper},
        {"step": "dedup", "key": ["reading", "surface", "pos", "ctype", "cform"],
         "kept": len(entries)},
    ]
    manifest["output"] = file_info(args.out)
    manifest["notes"] = ("Intermediate TSV for review.  Keep COPYING verbatim "
                         "and record this manifest with the generated dictionary.")
    write_manifest(args.manifest, manifest)
    print(f"read {counts['read']}, kept {len(entries)}, "
          f"surface {counts['surface_filtered']}, "
          f"reading {counts['reading_filtered']}, "
          f"pos {counts['pos_skipped']} -> {args.out}")
    return 0


if __name__ == "__main__":
    map_verbs = False
    map_adjs = False
    only_proper = False
    raise SystemExit(main())
