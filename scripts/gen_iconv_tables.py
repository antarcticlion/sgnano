#!/usr/bin/env python3
"""FreeBSD の JIS 変換表から sdk/sgx/iconv_tables.inc を作る（2026-12-18）。

  python3 scripts/gen_iconv_tables.py [--cache DIR]

表は FreeBSD src の share/i18n/csmapper/JIS/ の *.src から作る。
生の .src は Unicode, Inc. の再配布の条件があるためリポジトリに入れず、
必要な 6 本を取得して（sha256 を確かめる）差分を詰めた形に変換して
sdk/sgx/iconv_tables.inc に書く。生成物だけをコミットする。
"""
import argparse
import base64
import hashlib
import os
import re
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW_BASE = "https://raw.githubusercontent.com/freebsd/freebsd-src/main/"

# (論理名, リポジトリからの道, sha256)
SOURCES = [
    ("JIS X 0208:1990 forward",
     "share/i18n/csmapper/JIS/JISX0208@1990%UCS.src",
     "72230a3f5f059f30acce3afa13f131ccb04c86acd7fa6384f8828fa06c37828a"),
    ("JIS X 0208:1990 reverse",
     "share/i18n/csmapper/JIS/UCS%JISX0208@1990.src",
     "405fe72e759e2dbbadab066d1c7d2943fd6f11ba7f2e915990aad301e4aae3b8"),
    ("JIS X 0208:1978 forward",
     "share/i18n/csmapper/JIS/JISX0208@1978%UCS.src",
     "e766e92fe548814a09a3c6e4bd0d9de2abe7b66fc4f242c1793320b4139a8aa1"),
    ("JIS X 0208:1978 reverse",
     "share/i18n/csmapper/JIS/UCS%JISX0208@1978.src",
     "610b81a33559896004d4b95635fd6d337f875b617014acb2dfc5c99335dd447c"),
    ("JIS X 0212 forward",
     "share/i18n/csmapper/JIS/JISX0212%UCS.src",
     "63785af55f16e58efa9fd61363cb147d70a8e1a09718dfc0e667c4f004e9f008"),
    ("JIS X 0212 reverse",
     "share/i18n/csmapper/JIS/UCS%JISX0212.src",
     "a600a7679a612a23d5e0bcd12d80ea4fb9c331828f3a4d05f11325fe973f75a3"),
]

TABLES = [
    ("JIS X 0208:1990", SOURCES[0], SOURCES[1]),
    ("JIS X 0208:1978", SOURCES[2], SOURCES[3]),
    ("JIS X 0212", SOURCES[4], SOURCES[5]),
]

MAP_LINE = re.compile(r"^(0x[0-9A-Fa-f]+)\s*=\s*(0x[0-9A-Fa-f]+)$")


def fetch(relpath, sha, cache):
    local = os.path.join(cache, os.path.basename(relpath))
    data = None
    if os.path.exists(local):
        with open(local, "rb") as f:
            data = f.read()
    if data is None or hashlib.sha256(data).hexdigest() != sha:
        url = RAW_BASE + relpath.replace("%", "%25").replace("@", "%40")
        data = urllib.request.urlopen(url, timeout=30).read()
        got = hashlib.sha256(data).hexdigest()
        if got != sha:
            raise SystemExit(f"sha256 mismatch for {relpath}: {got}")
        os.makedirs(cache, exist_ok=True)
        with open(local, "wb") as f:
            f.write(data)
    return data.decode("utf-8")


def parse_map(text):
    mapping = {}
    in_map = False
    for line in text.splitlines():
        s = line.strip()
        if s == "BEGIN_MAP":
            in_map = True
            continue
        if s == "END_MAP":
            break
        if not in_map or not s or s.startswith("#"):
            continue
        m = MAP_LINE.match(s)
        if m:
            mapping[int(m.group(1), 16)] = int(m.group(2), 16)
    return mapping


def encode_table(forward):
    """94x94 の行ごとの差分を可変長整数で詰める（0 は未対応）。"""
    prev = 0
    out = bytearray()
    vals = []
    for r in range(0x21, 0x7F):
        for c in range(0x21, 0x7F):
            v = forward.get((r << 8) | c, 0)
            vals.append(v)
            if v == 0:
                out.append(0)
                continue
            delta = v - prev
            prev = v
            zz = (delta << 1) if delta >= 0 else (((-delta) << 1) - 1)
            while True:
                b = zz & 0x7F
                zz >>= 7
                out.append(b | 0x80 if zz else b)
                if not zz:
                    break
    # 復号で元に戻ることを確かめる
    dec = []
    pos = 0
    prev = 0
    for _ in range(94 * 94):
        if out[pos] == 0:
            pos += 1
            dec.append(0)
            continue
        zz = 0
        shift = 0
        while True:
            b = out[pos]
            pos += 1
            zz |= (b & 0x7F) << shift
            if not (b & 0x80):
                break
            shift += 7
        delta = -((zz + 1) >> 1) if (zz & 1) else (zz >> 1)
        prev += delta
        dec.append(prev)
    if dec != vals or pos != len(out):
        raise SystemExit("delta round-trip check failed")
    return bytes(out)


def c_lines(name, text):
    chunk = 76
    out = [f"static const char *const {name}[] = {{"]
    for i in range(0, len(text), chunk):
        out.append(f'    "{text[i:i + chunk]}",')
    out.append("};")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cache", default="/tmp/opencode/iconv_tables_cache")
    args = ap.parse_args()
    cache = args.cache
    texts = {}
    for _name, rel, sha in SOURCES:
        texts[rel] = fetch(rel, sha, cache)
    encoded = []
    aliases = []
    comments = []
    for tid, (label, fsrc, rsrc) in enumerate(TABLES):
        fwd = parse_map(texts[fsrc[1]])
        rev = parse_map(texts[rsrc[1]])
        if len(fwd) == 0:
            raise SystemExit(f"empty mapping: {fsrc[0]}")
        raw = encode_table(fwd)
        b64 = base64.b64encode(raw).decode("ascii")
        encoded.append(b64)
        fvals = set(fwd.values())
        extra = [(u, j) for u, j in sorted(rev.items())
                 if u not in fvals and u >= 0x80]
        for u, j in extra:
            aliases.append((tid, u, j))
        comments.append(
            f"// {tid}: {label} ({len(fwd)} mapped, delta {len(raw)} B, "
            f"base64 {len(b64)} B)")
    lines = [
        "// 作られたファイル: scripts/gen_iconv_tables.py（手で直さない）。",
        "// 出所: FreeBSD src share/i18n/csmapper/JIS/ の *.src。",
        "// 著作権表示と Unicode, Inc. の注意は sdk/sgx/ICONV_LICENSES.txt にある。",
        "// 各表は 94x94 の JIS 行桁 -> Unicode を差分の可変長整数にし、base64 で持つ。",
    ]
    lines.extend(comments)
    for tid, b64 in enumerate(encoded):
        lines.extend(c_lines(f"k_iconv_b64_{tid}", b64))
    lines.append("static const iconv_table_blob_t k_iconv_table_blobs[3] = {")
    for tid in range(3):
        n = f"k_iconv_b64_{tid}"
        lines.append(
            f"    {{ {n}, (int)(sizeof({n}) / sizeof({n}[0])) }},")
    lines.append("};")
    if aliases:
        lines.append("static const iconv_table_alias_t k_iconv_table_aliases[] = {")
        for tid, u, j in aliases:
            lines.append(f"    {{ {tid}u, 0x{u:04X}u, 0x{j:04X}u }},")
        lines.append("};")
    else:
        lines.append("static const iconv_table_alias_t k_iconv_table_aliases[1] = { { 255u, 0u, 0u } };")
    out_path = os.path.join(ROOT, "sdk", "sgx", "iconv_tables.inc")
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"{out_path}: {len(encoded)} tables, {len(aliases)} aliases, "
          f"{sum(len(b) for b in encoded)} base64 bytes")


if __name__ == "__main__":
    main()
