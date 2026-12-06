#!/usr/bin/env python3
"""Build the compact SGNANO IME dictionary from UniDic CWJ + CSJ.

Usage:
    python3 tools/build_dict.py \
        --cwj /mnt/c/Temp/unidic-cwj-202512 \
        --csj /mnt/c/Temp/unidic-csj-202512 \
        --out data/sgnanoime.dic

The output is a single little-endian binary file.  See docs/dictionary.md
for the format.  The builder is deliberately self-contained: it reads
MeCab's binary dictionary directly and does not need libmecab.
"""

from __future__ import annotations

import argparse
import array
import csv
import io
import json
import math
import os
import pickle
import re
import struct
import sys
import time
from collections import Counter, defaultdict
from dataclasses import dataclass, replace
from typing import Iterable

import numpy as np

from unidic_reader import UnidicDictionary


# ---------------------------------------------------------------------------
# Kana normalisation / compact reading code
# ---------------------------------------------------------------------------

KANA_FIRST = 0x3041
KANA_LAST = 0x3096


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
        elif o == 0x30FD:
            out.append("ゝ")
        elif o == 0x30FE:
            out.append("ゞ")
        else:
            out.append(ch)
    return "".join(out)


_EXTRA = {
    "ー": 0x57,
    "・": 0x58,
    "ゝ": 0x59,
    "ゞ": 0x5A,
    "ヽ": 0x5B,
    "ヾ": 0x5C,
}


def kana_code(ch: str) -> int:
    o = ord(ch)
    if KANA_FIRST <= o <= KANA_LAST:
        return o - KANA_FIRST + 1
    if 0x30A1 <= o <= 0x30F6:
        return o - 0x60 - KANA_FIRST + 1
    return _EXTRA.get(ch, 0)


def encode_reading(text: str) -> bytes | None:
    """Normalise katakana to hiragana and encode one byte per kana."""
    out = bytearray()
    for ch in kata_to_hira(text):
        c = kana_code(ch)
        if not c:
            return None
        out.append(c)
    return bytes(out)


# ---------------------------------------------------------------------------
# Surface filter
# ---------------------------------------------------------------------------

_ALLOWED_RANGES = (
    (0x0020, 0x007E),   # ASCII
    (0x3005, 0x3007),   # 々 〆 〇
    (0x3041, 0x3096),   # hiragana
    (0x30A1, 0x30FA),   # katakana
    (0x30FC, 0x30FE),   # ー ヽ ヾ
    (0x3400, 0x4DBF),   # CJK ext A
    (0x4E00, 0x9FFF),   # CJK
    (0xF900, 0xFAFF),   # CJK compatibility
    (0xFF01, 0xFF5E),   # fullwidth ASCII
    (0x3001, 0x3002),   # 、。
    (0x300C, 0x3011),   # 「」『』【】
    (0x3014, 0x3015),   # 〔〕
    (0x301C, 0x301C),   # 〜
    (0x2026, 0x2026),   # …
    (0x2015, 0x2015),   # ―
    (0x2018, 0x201D),   # quotes
    (0x2025, 0x2025),   # ‥
)


_KANA_SET = set("あいうえおかきくけこがぎぐげござじずぜぞさしすせそたちつてとだぢづでどなにぬねのはひふへほばびぶべぼぱぴぷぺぽまみむめもやゆよらりるれろわゐゑをん"
                "ぁぃぅぇぉゃゅょっゎゕゖゔー・ゝゞ")


def is_all_kana(s: str) -> bool:
    if not s:
        return False
    for ch in s:
        if ch in _KANA_SET:
            continue
        o = ord(ch)
        if 0x30A1 <= o <= 0x30FA or 0x30FC <= o <= 0x30FE:
            continue
        return False
    return True


def surface_ok(s: str, max_bytes: int = 64) -> bool:
    if not s or s == "*":
        return False
    if len(s.encode("utf-8")) > max_bytes:
        return False
    for ch in s:
        o = ord(ch)
        if o < 0x20 or o == 0x7F:
            return False
        ok = False
        for lo, hi in _ALLOWED_RANGES:
            if lo <= o <= hi:
                ok = True
                break
        if not ok:
            return False
    return True


# ---------------------------------------------------------------------------
# Selection rules
# ---------------------------------------------------------------------------

# Entries are first filtered by POS-specific cost ceilings.  UniDic costs are
# negative-log probabilities scaled by 700; lower is more frequent.  Function
# words are cheap and are almost always kept.
COST_LIMIT = {
    "名詞": 11000,
    "動詞": 14000,
    "形容詞": 14000,
    "形状詞": 14000,
    "副詞": 13000,
    "代名詞": 16000,
    "連体詞": 16000,
    "接続詞": 16000,
    "感動詞": 16000,
    "接頭辞": 16000,
    "接尾辞": 16000,
    "助詞": 18000,
    "助動詞": 18000,
    "記号": 14000,
    "補助記号": 14000,
    "空白": 18000,
}
DEFAULT_COST_LIMIT = 13000
MAX_PER_READING = 8
KANJI_PER_READING = (8, 6, 4)   # 読みごとの漢字の語の数（いちばん安い語のコストが 8000 以下 / 10000 以下 / それより上）

FLAG_CONTENT = 0x01
FLAG_PARTICLE = 0x02
FLAG_AUX = 0x04
FLAG_PREFIX = 0x08
FLAG_SUFFIX = 0x10
FLAG_PUNCT = 0x20
FLAG_NUMERAL = 0x40
FLAG_FUNCTION = 0x80


def pos_flags(e: "Candidate") -> int:
    flags = 0
    p1 = e.pos1
    if p1 in ("名詞", "動詞", "形容詞", "形状詞", "副詞", "連体詞",
              "接続詞", "感動詞", "代名詞"):
        flags |= FLAG_CONTENT
    if p1 == "助詞":
        flags |= FLAG_PARTICLE | FLAG_FUNCTION
    if p1 == "助動詞":
        flags |= FLAG_AUX | FLAG_FUNCTION
    if p1 == "接頭辞":
        flags |= FLAG_PREFIX | FLAG_FUNCTION
    if p1 == "接尾辞":
        flags |= FLAG_SUFFIX | FLAG_FUNCTION
    if p1 in ("記号", "補助記号", "空白"):
        flags |= FLAG_PUNCT
    if p1 == "名詞" and e.pos2 == "数詞":
        flags |= FLAG_NUMERAL
    return flags


@dataclass
class Candidate:
    reading: bytes          # compact kana codes
    reading_text: str
    surface: str
    cost: int
    pos1: str
    pos2: str
    pos3: str
    pos4: str
    ctype: str
    cform: str
    lc: int
    rc: int
    lemma: str = ""

    @property
    def class_key(self) -> tuple[str, ...]:
        if self.pos1 in ("動詞", "形容詞", "助動詞"):
            return (self.pos1, self.ctype)
        return (self.pos1, self.pos2, self.ctype)


# ---------------------------------------------------------------------------
# Dictionary reader pass
# ---------------------------------------------------------------------------

def collect_from_dictionary(
    path: str,
    best: dict[tuple[bytes, str, tuple[str, ...]], Candidate],
    lc_key: dict[int, tuple[str, ...]],
    rc_key: dict[int, tuple[str, ...]],
    stats: dict,
) -> None:
    t0 = time.time()
    reading_cache: dict[str, bytes | None] = {}
    entries = 0
    kept = 0
    with UnidicDictionary(path) as dic:
        for surface_bytes, value in dic.iter_surfaces():
            try:
                surface = surface_bytes.decode("utf-8")
            except UnicodeDecodeError:
                continue
            if not surface_ok(surface):
                continue
            start = value >> 8
            count = value & 0xFF
            for j in range(count):
                lc, rc, _posid, cost, feat_off, _compound = dic.token(start + j)
                fields = dic._parse_fields(dic.feature(feat_off))
                if fields is None:
                    continue
                entries += 1
                pos1, pos2, pos3, pos4 = fields[0], fields[1], fields[2], fields[3]
                ctype, cform = fields[4], fields[5]
                lemma, orth = fields[7], fields[8]
                # If the written form is all kana, the kana itself is the
                # reading an IME should match.  This matters for "いい"
                # (adjective 良い): UniDic's pronunciation field is イー,
                # but users type いい.  For kanji-containing forms, use the
                # inflected form's reading (field 9) when available, else the
                # lemma reading (field 6).
                if is_all_kana(orth):
                    raw_reading = orth
                elif ctype != "*" and orth != lemma and fields[9] not in ("", "*"):
                    raw_reading = fields[9]
                else:
                    raw_reading = fields[6]
                if raw_reading in ("", "*"):
                    raw_reading = fields[9]
                if raw_reading in ("", "*"):
                    continue
                enc = reading_cache.get(raw_reading)
                if enc is None:
                    enc = encode_reading(raw_reading)
                    reading_cache[raw_reading] = enc
                if not enc or len(enc) > 24:
                    continue
                # Build the context-id to class maps.  Each id belongs to one
                # class in UniDic; keep the first occurrence.
                ck = (pos1, ctype) if pos1 in ("動詞", "形容詞", "助動詞") else (pos1, pos2, ctype)
                if lc not in lc_key:
                    lc_key[lc] = ck
                if rc not in rc_key:
                    rc_key[rc] = ck

                limit = COST_LIMIT.get(pos1, DEFAULT_COST_LIMIT)
                if cost > limit:
                    continue
                key = (enc, surface, ck)
                old = best.get(key)
                if old is None or cost < old.cost:
                    best[key] = Candidate(
                        reading=enc,
                        reading_text=kata_to_hira(raw_reading),
                        surface=surface,
                        cost=cost,
                        pos1=pos1, pos2=pos2, pos3=pos3, pos4=pos4,
                        ctype=ctype, cform=cform,
                        lc=lc, rc=rc,
                        lemma=lemma,
                    )
                    kept += 1
    stats[path] = {"entries": entries, "kept_unique": kept,
                   "seconds": round(time.time() - t0, 1)}
    print(f"  {path}: {entries} tokens, {kept} unique class entries, "
          f"{time.time() - t0:.1f}s", flush=True)


# ---------------------------------------------------------------------------
# Group by reading+surface, then per-reading cap
# ---------------------------------------------------------------------------

_SMALL_KANA = set("ァィゥェォッャュョヮヵヶぁぃぅぇぉっゃゅょゎゕゖ")


def natural_penalty(e: Candidate, has_kanji_same_pos: bool,
                    has_function_same_reading: bool,
                    has_hira_same_pos: bool) -> int:
    """A small IME prior on top of UniDic's corpus cost.

    UniDic is a corpus dictionary: colloquial katakana variants and proper
    nouns sometimes have surprisingly low costs.  These penalties make the
    first candidate the one a Japanese user usually expects, while learning
    can still promote a name or a variant later.
    """
    p = 0
    s = e.surface
    r = e.reading_text
    if e.pos2 == "固有名詞":
        # 漢字の地名・人名は普通に使う。カタカナの人名・店名は
        # 同音の普通語より出にくくする（学習で上げられる）。
        if all(0x30A1 <= ord(ch) <= 0x30FA or ch == "ー" for ch in s):
            p += 5000
        else:
            p += 1500
    if re.search(r"[\uFF01-\uFF5E\u0020-\u007E]", s):
        p += 4000
    if re.match(r"^[\u30A1-\u30FA\u30FC]+$", s):
        p += 800
        if "ー" in s and "ー" not in r:
            p += 2500
        for ch in s:
            if ch in _SMALL_KANA and ch not in r:
                p += 1500
                break
        if has_kanji_same_pos:
            p += 3500
        if e.pos1 in ("助詞", "助動詞"):
            if has_hira_same_pos:
                p += 1500
        elif has_function_same_reading:
            p += 5000
    elif re.match(r"^[\u3041-\u3096\u30FC]+$", s):
        if e.pos1 in ("名詞", "動詞", "形容詞", "形状詞", "副詞", "代名詞"):
            p += 600
            if has_kanji_same_pos:
                p += 1800
            if len(s) >= 4:
                p += 1200
        if e.pos1 == "名詞" and has_function_same_reading:
            p += 2500
    # カタカナとひらがな/漢字が混ざる表記（カワいい、スイ太、ガンバり）は
    # 標準的な表記ではないので不利にする。ただし「一ヶ月」のヶは除く。
    has_kata = any(0x30A1 <= ord(ch) <= 0x30FA and ch not in "ァィゥェォッャュョヮヵヶ"
                   for ch in s)
    has_other = any(("\u3041" <= ch <= "\u3096") or
                    ("\u3400" <= ch <= "\u9FFF") or
                    ("\uF900" <= ch <= "\uFAFF") for ch in s)
    if has_kata and has_other:
        p += 2500
    if s.endswith(("〜", "～", "ー")) and not r.endswith(("〜", "～", "ー")):
        p += 1500
    if any(0xF900 <= ord(ch) <= 0xFAFF for ch in s):
        p += 1200
    if re.search(r"[\uFF01-\uFF5E\u0020-\u007E]", s) and any(
            ("\u3041" <= ch <= "\u3096") or ("\u30A1" <= ch <= "\u30FA")
            or ("\u3400" <= ch <= "\u9FFF") for ch in s):
        p += 3000
    if e.pos1 in ("動詞", "形容詞") and e.cform.startswith(("終止形", "連体形")):
        p -= 1200
    return p


def load_common_words(path: str | None = None) -> tuple[set[str], set[str], set[str], set[str]]:
    """Read data/common_words.txt.

    Returns (verbs, adjectives, nouns, preferred surfaces).  The file is
    intentionally plain text so the list can be tuned without rebuilding the
    UniDic cache.
    """
    if path is None:
        path = os.path.join(os.path.dirname(__file__), "..", "data",
                            "common_words.txt")
    verbs: set[str] = set()
    adjs: set[str] = set()
    nouns: set[str] = set()
    prefer: set[str] = set()
    section = ""
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("[") and line.endswith("]"):
                    section = line[1:-1]
                    continue
                if section == "verb":
                    verbs.add(line)
                elif section == "adj":
                    adjs.add(line)
                elif section == "noun":
                    nouns.add(line)
                elif section == "prefer":
                    prefer.add(line)
    except OSError:
        pass
    return verbs, adjs, nouns, prefer


def lemma_bonus(e: Candidate, lemma_counts: dict[str, int]) -> int:
    """Common verbs/adjectives have many inflected forms in UniDic.

    Use that as a cheap frequency signal.  Without it, a rare noun with a low
    corpus cost can beat a common verb form such as 行き or 掛け.
    """
    lemma = getattr(e, "lemma", "")
    if e.pos1 not in ("動詞", "形容詞") or not lemma:
        return 0
    n = lemma_counts.get(lemma, 0)
    if n >= 150:
        return -2500
    if n >= 80:
        return -2000
    if n >= 40:
        return -1500
    if n >= 20:
        return -1000
    if n >= 10:
        return -500
    return 0


def select_entries(best: dict[tuple[bytes, str, tuple[str, ...]], Candidate]) -> list[Candidate]:
    """Choose a compact, usable subset of the UniDic lexicon.

    The full dictionary has ~1M tokens.  For an embedded IME we keep roughly
    200k entries: common words first, then a few script variants per reading.
    Function words (particles, auxiliaries, conjunctions, ...) are kept even
    when their surface is shared with a cheaper content word; this matters for
    "で" (助詞 vs 接続詞) and "が" (助詞 vs 接続詞).
    """
    CJK = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
    KATA = re.compile(r"^[\u30a1-\u30fa\u30fc]+$")
    HIRA = re.compile(r"^[\u3041-\u3096\u30fc]+$")
    LATIN = re.compile(r"^[\uFF01-\uFF5E\u0020-\u007E]+$")

    def category(surface: str) -> str:
        if CJK.search(surface):
            return "kanji"
        if KATA.match(surface):
            return "kata"
        if HIRA.match(surface):
            return "hira"
        if LATIN.match(surface):
            return "latin"
        return "other"

    func_pos = ("助詞", "助動詞", "接続詞", "連体詞", "接頭辞", "接尾辞", "感動詞")
    lemma_counts = Counter(
        getattr(e, "lemma", "") for e in best.values()
        if getattr(e, "lemma", "")
    )
    common_verbs, common_adjs, common_nouns, prefer_surfaces = load_common_words()
    surface_lemmas: dict[str, set[str]] = defaultdict(set)
    for e in best.values():
        if e.pos1 in ("動詞", "形容詞", "形状詞") and getattr(e, "lemma", ""):
            surface_lemmas[e.surface].add(getattr(e, "lemma", ""))
    common_lemmas: set[str] = set()
    for word in common_verbs | common_adjs:
        common_lemmas.update(surface_lemmas.get(word, ()))
    common_content_surfaces = (common_verbs | common_adjs | common_nouns |
                               prefer_surfaces)
    common_keep: dict[tuple[bytes, str, tuple[str, ...]], Candidate] = {}
    by_reading: dict[bytes, list[Candidate]] = defaultdict(list)
    for e in best.values():
        by_reading[e.reading].append(e)

    out: list[Candidate] = []
    for _reading, raw_list in by_reading.items():
        before = len(out)
        kanji_pos = {e.pos1 for e in raw_list
                     if e.pos1 not in func_pos and re.search(
                         r"[\u3400-\u4DBF\u4E00-\u9FFF\uF900-\uFAFF]", e.surface)}
        has_func = any(e.pos1 in func_pos for e in raw_list)
        hira_pos = {e.pos1 for e in raw_list
                    if re.match(r"^[\u3041-\u3096\u30FC]+$", e.surface)}
        lst = []
        for e in raw_list:
            pen = natural_penalty(e, e.pos1 in kanji_pos, has_func,
                                  e.pos1 in hira_pos)
            pen += lemma_bonus(e, lemma_counts)
            if (getattr(e, "lemma", "") in common_lemmas and
                e.pos1 in ("動詞", "形容詞", "形状詞") and
                not e.cform.startswith("命令形")):
                pen -= 3500
            if e.surface in common_content_surfaces:
                pen -= 4000
            if e.surface in prefer_surfaces:
                pen -= 1500
            cost = max(-32000, min(32000, e.cost + pen))
            lst.append(replace(e, cost=cost))
        lst.sort(key=lambda e: e.cost)

        # Remember common words even when the per-reading category limit
        # below would drop them.  They are appended after all readings.
        for e in lst:
            if e.cost > 14000:
                continue
            if ((getattr(e, "lemma", "") in common_lemmas and
                 e.pos1 in ("動詞", "形容詞", "形状詞") and
                 not e.cform.startswith("命令形")) or
                    e.surface in common_content_surfaces):
                k = (e.reading, e.surface, e.class_key)
                old = common_keep.get(k)
                if old is None or e.cost < old.cost:
                    common_keep[k] = e
        # Content words: one entry per surface (the cheapest POS).
        by_surface: dict[str, Candidate] = {}
        for e in lst:
            if e.pos1 in func_pos:
                continue
            old = by_surface.get(e.surface)
            if old is None or e.cost < old.cost:
                by_surface[e.surface] = e
        content = sorted(by_surface.values(), key=lambda e: e.cost)

        # Function words: keep distinct POS/class even if the surface is the
        # same.  This preserves で(助詞)/で(接続詞), が(助詞)/が(接続詞), etc.
        funcs: list[Candidate] = []
        seen_func: set[tuple[str, str, str, str]] = set()
        for e in lst:
            if e.pos1 not in func_pos:
                continue
            key = (e.surface, e.pos1, e.pos2, e.ctype)
            if key in seen_func:
                continue
            seen_func.add(key)
            funcs.append(e)
            if len(funcs) >= 6:
                break

        best_cost = content[0].cost if content else 99999
        if content and best_cost > 11000 and not funcs:
            continue

        if content:
            # 漢字の語の数（2026-11-15）: 以前は 2 / 2 / 1 で、「きしゃ」が汽車・喜捨だけになり記者・貴社が落ちた。
            # --kanji-per-reading で 3 段の数を決める（既定は KANJI_PER_READING）
            k1, k2, k3 = KANJI_PER_READING
            if best_cost <= 8000:
                # 英字（「で」-> ｄｅ など）は入れない（2026-11-15: 文の終わりの「で」が ｄｅ になった。IME では英字は直接打つ）
                limits = {"kanji": k1, "kata": 2, "hira": 2, "latin": 0, "other": 1}
            elif best_cost <= 10000:
                limits = {"kanji": k2, "kata": 1, "hira": 1, "latin": 0, "other": 1}
            else:
                limits = {"kanji": k3, "kata": 1, "hira": 1, "latin": 0, "other": 1}
            cats: dict[str, list[Candidate]] = defaultdict(list)
            for e in content:
                cats[category(e.surface)].append(e)
            for cat, limit in limits.items():
                if limit <= 0:
                    continue
                out.extend(cats.get(cat, [])[:limit])
        out.extend(funcs)

        # Keep alternate POS/conjugation forms for the surfaces that were
        # selected above.  A surface such as 行き is both a noun/suffix and
        # the 連用形 of 行く; keeping only the cheapest POS loses 行きます.
        # The extra set is small (a few thousand entries).
        #
        # If a reading has no verb/adjective at all, add a few common forms
        # even when a noun was cheaper.  This is what makes 書い (かい),
        # 聞き (きき), 会い (あい) reachable.
        if not any(e.pos1 in ("動詞", "形容詞") for e in out[before:]):
            added = 0
            seen_inf: set[tuple[str, tuple[str, ...]]] = set()
            for e in sorted(lst, key=lambda x: (x.cost, len(x.surface))):
                if e.pos1 not in ("動詞", "形容詞"):
                    continue
                k = (e.surface, e.class_key)
                if k in seen_inf:
                    continue
                seen_inf.add(k)
                out.append(e)
                added += 1
                if added >= 8:
                    break

        selected = out[before:]
        selected_surfaces = {e.surface for e in selected}
        selected_keys = {(e.surface, e.class_key) for e in selected}
        extra_by_key: dict[tuple[str, tuple[str, ...]], Candidate] = {}
        for e in lst:
            if e.pos1 in func_pos or e.surface not in selected_surfaces:
                continue
            k = (e.surface, e.class_key)
            if k in selected_keys:
                continue
            old = extra_by_key.get(k)
            if old is None or e.cost < old.cost:
                extra_by_key[k] = e
        out.extend(extra_by_key.values())

    selected_keys = {(e.reading, e.surface, e.class_key) for e in out}
    for k, e in common_keep.items():
        if k not in selected_keys:
            out.append(e)
            selected_keys.add(k)

    out.sort(key=lambda e: (e.reading, e.cost, e.surface))
    return out


# ---------------------------------------------------------------------------
# Matrix aggregation
# ---------------------------------------------------------------------------

def aggregate_matrix(
    dic: UnidicDictionary,
    lc_key: dict[int, tuple[str, ...]],
    rc_key: dict[int, tuple[str, ...]],
    class_ids: dict[tuple[str, ...], int],
    n_classes: int,
) -> tuple[np.ndarray, np.ndarray]:
    lc_class = np.full(dic.lsize, -1, dtype=np.int16)
    rc_class = np.full(dic.rsize, -1, dtype=np.int16)
    for i, key in lc_key.items():
        cid = class_ids.get(key)
        if cid is not None and 0 <= i < dic.lsize:
            lc_class[i] = cid
    for i, key in rc_key.items():
        cid = class_ids.get(key)
        if cid is not None and 0 <= i < dic.rsize:
            rc_class[i] = cid
    rc_valid = rc_class >= 0
    rc_vals = rc_class[rc_valid]
    rc_counts = np.bincount(rc_vals, minlength=n_classes).astype(np.int64)

    sums = np.zeros((n_classes, n_classes), dtype=np.int64)
    counts = np.zeros((n_classes, n_classes), dtype=np.int64)
    block = 256
    t0 = time.time()
    with dic.read_matrix() as mat:
        for start in range(0, dic.lsize, block):
            rows = min(block, dic.lsize - start)
            block_lc = lc_class[start:start + rows]
            present = np.unique(block_lc[block_lc >= 0])
            if len(present) == 0:
                continue
            data = mat.rows(start, rows).astype(np.int64)
            for p in present:
                row_mask = block_lc == p
                colsum = data[row_mask].sum(axis=0)
                sums[p] += np.bincount(rc_vals, weights=colsum[rc_valid],
                                       minlength=n_classes).astype(np.int64)
                counts[p] += int(row_mask.sum()) * rc_counts
    print(f"  matrix {dic.lsize}x{dic.rsize} aggregated in {time.time() - t0:.1f}s",
          flush=True)
    return sums, counts


# ---------------------------------------------------------------------------
# Binary writer
# ---------------------------------------------------------------------------

MAGIC = b"SGNIME1\0"
HEADER_SIZE = 96
VERSION = 1


def read_dictionary_revision() -> str:
    path = os.path.join(os.path.dirname(__file__), "..", "VERSION")
    try:
        for line in open(path, encoding="utf-8"):
            if line.startswith("dictionary="):
                return line.split("=", 1)[1].strip() or "R01.001"
    except OSError:
        pass
    return "R01.001"

ENTRY_FMT = "<IhBB"
READING_FMT = "<II"
BUCKET_COUNT = 256


def packed_off_len(off: int, length: int) -> int:
    assert 0 <= off < (1 << 24), off
    assert 0 <= length < 256, length
    return ((length & 0xFF) << 24) | (off & 0xFFFFFF)


def write_dictionary(
    path: str,
    entries: list[Candidate],
    class_ids: dict[tuple[str, ...], int],
    class_names: list[str],
    matrix: np.ndarray,
    unknown_class: int,
    revision: str,
) -> dict:
    n_entries = len(entries)
    n_classes = len(class_names)

    # Entries sorted by (reading, cost) so every reading has a contiguous range.
    entries = sorted(entries, key=lambda e: (e.reading, e.cost, e.surface))
    readings: dict[bytes, tuple[int, int]] = {}
    for i, e in enumerate(entries):
        if e.reading not in readings:
            readings[e.reading] = (i, 1)
        else:
            start, count = readings[e.reading]
            readings[e.reading] = (start, count + 1)
    reading_list = sorted(readings.items())

    # Pools.
    reading_pool = bytearray()
    reading_records = bytearray()
    reading_offsets: dict[bytes, int] = {}
    for r, (start, count) in reading_list:
        off = len(reading_pool)
        reading_offsets[r] = off
        reading_pool += r
        assert len(r) <= 255 and count <= 255 and start < (1 << 24)
        reading_records += struct.pack(READING_FMT,
                                       packed_off_len(off, len(r)),
                                       ((count & 0xFF) << 24) | (start & 0xFFFFFF))

    surface_pool = bytearray()
    surface_offsets: dict[str, int] = {}
    entry_records = bytearray()
    for e in entries:
        off = surface_offsets.get(e.surface)
        if off is None:
            off = len(surface_pool)
            surface_offsets[e.surface] = off
            surface_pool += e.surface.encode("utf-8")
        cid = class_ids[e.class_key]
        assert off < (1 << 24) and len(e.surface.encode("utf-8")) < 256
        entry_records += struct.pack(ENTRY_FMT,
                                     packed_off_len(off, len(e.surface.encode("utf-8"))),
                                     max(-32768, min(32767, int(round(e.cost)))),
                                     cid, pos_flags(e))

    # First-kana bucket table: 257 uint32 indexes into reading_records.
    buckets = [0] * (BUCKET_COUNT + 1)
    rec_off = 0
    ri = 0
    for code in range(BUCKET_COUNT):
        while ri < len(reading_list) and (len(reading_list[ri][0]) == 0 or reading_list[ri][0][0] < code):
            rec_off += 8
            ri += 1
        buckets[code] = rec_off
        while ri < len(reading_list) and reading_list[ri][0][0] == code:
            rec_off += 8
            ri += 1
    buckets[BUCKET_COUNT] = rec_off

    class_meta = bytes(pos_flags_from_name(name) for name in class_names)
    class_name_blob = bytearray()
    class_name_offsets = []
    for name in class_names:
        class_name_offsets.append(len(class_name_blob))
        class_name_blob += name.encode("utf-8") + b"\0"

    # Layout.  Every section starts on a 4-byte boundary so the C reader may
    # cast the pointers on Cortex-M33 without unaligned-access faults.
    body = bytearray()

    def append_section(data: bytes, align: int = 4) -> int:
        while len(body) % align:
            body.append(0)
        off = HEADER_SIZE + len(body)
        body.extend(data)
        return off

    matrix_bytes = np.clip(matrix, -32768, 32767).astype("<i2").tobytes()
    bucket_bytes = struct.pack(f"<{BUCKET_COUNT + 1}I", *buckets)
    class_name_offset_bytes = struct.pack(f"<{len(class_name_offsets)}I",
                                          *class_name_offsets)
    off_entries = append_section(bytes(entry_records))
    off_reading_idx = append_section(bytes(reading_records))
    off_bucket = append_section(bucket_bytes)
    off_reading_pool = append_section(bytes(reading_pool), align=1)
    off_surface_pool = append_section(bytes(surface_pool), align=1)
    off_matrix = append_section(matrix_bytes)
    off_class_meta = append_section(class_meta, align=1)
    off_class_names = append_section(bytes(class_name_blob), align=1)
    off_class_name_offsets = append_section(class_name_offset_bytes)
    total = HEADER_SIZE + len(body)

    header = struct.pack(
        "<8sHH" + "I" * 15,
        MAGIC, VERSION, HEADER_SIZE, n_entries, n_classes,
        len(reading_list), len(surface_offsets),
        off_entries, off_reading_idx, off_bucket, off_reading_pool,
        off_surface_pool, off_matrix, off_class_meta,
        off_class_names, off_class_name_offsets, total,
        unknown_class & 0xFFFFFFFF,
    )
    rev = revision.encode("utf-8")[:15].ljust(16, b"\0")
    header += rev + b"\0" * 8
    assert len(header) == HEADER_SIZE, len(header)

    with open(path, "wb") as f:
        f.write(header)
        f.write(body)

    return {
        "entries": n_entries,
        "readings": len(reading_list),
        "surfaces": len(surface_offsets),
        "classes": n_classes,
        "bytes": total,
        "reading_records": len(reading_records),
        "reading_pool": len(reading_pool),
        "surface_pool": len(surface_pool),
        "matrix_bytes": len(matrix_bytes),
    }


def pos_flags_from_name(name: str) -> int:
    parts = name.split("/")
    p1 = parts[0]
    p2 = parts[1] if len(parts) > 1 else "*"
    flags = 0
    if p1 in ("名詞", "動詞", "形容詞", "形状詞", "副詞", "連体詞",
              "接続詞", "感動詞", "代名詞"):
        flags |= FLAG_CONTENT
    if p1 == "助詞":
        flags |= FLAG_PARTICLE | FLAG_FUNCTION
    if p1 == "助動詞":
        flags |= FLAG_AUX | FLAG_FUNCTION
    if p1 == "接頭辞":
        flags |= FLAG_PREFIX | FLAG_FUNCTION
    if p1 == "接尾辞":
        flags |= FLAG_SUFFIX | FLAG_FUNCTION
    if p1 in ("記号", "補助記号", "空白"):
        flags |= FLAG_PUNCT
    if p1 == "名詞" and p2 == "数詞":
        flags |= FLAG_NUMERAL
    return flags


def load_extra(path: str, best: dict, override: bool = True) -> int:
    """Load a 9-column TSV into `best`.

    override=True is for hand-tuned data/ime_extra.tsv (a lower cost may
    replace UniDic).  override=False is for external dictionaries such as
    NAIST-jdic: they only fill (reading, surface, class) keys that UniDic
    does not already have.
    """
    if not path or not os.path.exists(path):
        return 0
    n = 0
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            if len(cols) < 9:
                continue
            reading, surface, pos1, pos2, pos3, pos4, ctype, cform, cost_s = cols[:9]
            enc = encode_reading(reading)
            if not enc:
                continue
            try:
                cost = int(cost_s)
            except ValueError:
                continue
            ck = (pos1, ctype) if pos1 in ("動詞", "形容詞", "助動詞") \
                 else (pos1, pos2, ctype)
            c = Candidate(reading=enc, reading_text=kata_to_hira(reading),
                          surface=surface, cost=cost,
                          pos1=pos1, pos2=pos2, pos3=pos3, pos4=pos4,
                          ctype=ctype, cform=cform, lc=-1, rc=-1)
            key = (enc, surface, ck)
            old = best.get(key)
            if old is None or (override and cost < old.cost):
                best[key] = c
                n += 1
    return n


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cwj", default="/mnt/c/Temp/unidic-cwj-202512")
    ap.add_argument("--csj", default="/mnt/c/Temp/unidic-csj-202512")
    ap.add_argument("--out", default="data/sgnanoime.dic")
    ap.add_argument("--no-csj", action="store_true")
    ap.add_argument("--extra", default="data/ime_extra.tsv")
    ap.add_argument("--extra-tsv", action="append", default=[],
                    help="追加の 9 列 TSV（IPA / MeCab / Sudachi の中間ファイル）")
    ap.add_argument("--kanji-per-reading", default=None,
                    help="kanji surfaces kept per reading, three numbers like 8,6,4 (was 2,2,1)")
    ap.add_argument("--cache", default="data/.unidic_cache.pkl")
    ap.add_argument("--rebuild-cache", action="store_true")
    args = ap.parse_args()
    global KANJI_PER_READING
    if args.kanji_per_reading:
        KANJI_PER_READING = tuple(int(x) for x in args.kanji_per_reading.split(","))

    best: dict[tuple[bytes, str, tuple[str, ...]], Candidate] = {}
    stats: dict = {}
    lc_maps = []
    rc_maps = []
    if args.cache and os.path.exists(args.cache) and not args.rebuild_cache:
        print(f"loading cache {args.cache}", flush=True)
        with open(args.cache, "rb") as f:
            best, stats, lc_maps, rc_maps = pickle.load(f)
    else:
        for path in [args.cwj] + ([] if args.no_csj else [args.csj]):
            sysd = os.path.join(path, "sys.dic")
            print(f"reading {sysd}", flush=True)
            lc_key: dict[int, tuple[str, ...]] = {}
            rc_key: dict[int, tuple[str, ...]] = {}
            collect_from_dictionary(sysd, best, lc_key, rc_key, stats)
            lc_maps.append((sysd, lc_key))
            rc_maps.append((sysd, rc_key))
        if args.cache:
            with open(args.cache, "wb") as f:
                pickle.dump((best, stats, lc_maps, rc_maps), f, protocol=4)
            print(f"wrote cache {args.cache}", flush=True)

    extra_n = 0
    for path in [args.extra] + args.extra_tsv:
        if path:
            override = (path == args.extra)
            n = load_extra(path, best, override=override)
            extra_n += n
            if n:
                print(f"extra entries from {path}: {n}", flush=True)
    if extra_n:
        print(f"extra IME entries: {extra_n}", flush=True)
    print(f"unique class entries before selection: {len(best)}", flush=True)
    entries = select_entries(best)
    print(f"selected entries: {len(entries)}", flush=True)

    class_keys = sorted({e.class_key for e in entries})
    class_ids = {k: i for i, k in enumerate(class_keys)}
    class_names = ["/".join(k) for k in class_keys]
    n_classes = len(class_names)
    print(f"connection classes: {n_classes}", flush=True)

    # Aggregate both matrices into the same class space.
    total_sums = np.zeros((n_classes, n_classes), dtype=np.int64)
    total_counts = np.zeros((n_classes, n_classes), dtype=np.int64)
    for (sysd, lc_key), (_, rc_key) in zip(lc_maps, rc_maps):
        with UnidicDictionary(sysd) as dic:
            s, c = aggregate_matrix(dic, lc_key, rc_key, class_ids, n_classes)
            total_sums += s
            total_counts += c
    matrix = np.zeros((n_classes, n_classes), dtype=np.float64)
    mask = total_counts > 0
    matrix[mask] = total_sums[mask] / total_counts[mask]
    # Missing transitions get a neutral, slightly expensive value.
    if not mask.all():
        default = float(np.median(matrix[mask])) if mask.any() else 0.0
        matrix[~mask] = default
    # MeCab stores matrix[next_lcAttr][prev_rcAttr].  The runtime wants
    # conn[prev_class][next_class], so transpose here.
    matrix = np.ascontiguousarray(matrix.T)

    unknown_class = class_ids.get(("名詞", "普通名詞", "*"), 0xFFFFFFFF)
    revision = read_dictionary_revision()
    info = write_dictionary(args.out, entries, class_ids, class_names, matrix,
                            unknown_class, revision)
    info.update({
        "revision": revision,
        "cwj": args.cwj,
        "csj": None if args.no_csj else args.csj,
        "unique_before_selection": len(best),
        "stats": stats,
        "cost_limits": COST_LIMIT,
        "max_per_reading": MAX_PER_READING,
        "kanji_per_reading": list(KANJI_PER_READING),
    })
    with open(os.path.splitext(args.out)[0] + ".json", "w", encoding="utf-8") as f:
        json.dump(info, f, ensure_ascii=False, indent=2)

    print("wrote", args.out, flush=True)
    for k, v in info.items():
        if k not in ("stats", "cost_limits"):
            print(f"  {k}: {v}")
    print(f"  size: {info['bytes'] / 1024 / 1024:.2f} MiB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
