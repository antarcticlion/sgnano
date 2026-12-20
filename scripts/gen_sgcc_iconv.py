#!/usr/bin/env python3
"""sdk/sgx/sgx_iconv.c から sgcc 内蔵ヘッダ <iconv.h> の文字列を作る（2026-12-18）。

  python3 scripts/gen_sgcc_iconv.py [--check]

出力: apps/sgcc/sgcc_iconv.inc（手で直さない）。
sgx_iconv.c の #include "iconv_tables.inc" を中身に差し替え、
M33（__arm__ && __thumb2__）のときだけ実装を static で読み込むヘッダにする。
"""
import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SDK = os.path.join(ROOT, "sdk", "sgx")
OUT = os.path.join(ROOT, "apps", "sgcc", "sgcc_iconv.inc")

PREAMBLE = """\
#ifndef SGNANO_ICONV_H
#define SGNANO_ICONV_H
// sgnano iconv (FreeBSD libc iconv / Citrus Project 由来、sdk/sgx/ICONV_LICENSES.txt)。
// sgcc の M33 ターゲットでは実装と表をこのヘッダに埋め込み、ほかのターゲットでは宣言だけを読む。
#include <stddef.h>
struct __tag_iconv_t;
typedef struct __tag_iconv_t *iconv_t;
#if defined(__arm__) && defined(__thumb2__)
#define SGNANO_ICONV_API static
#define SGNANO_ICONV_EMBEDDED 1
"""

POSTAMBLE = """\
#else
iconv_t iconv_open(const char *tocode, const char *fromcode);
size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft,
             char **outbuf, size_t *outbytesleft);
int iconv_close(iconv_t cd);
#endif
#endif
"""


def make_source():
    with open(os.path.join(SDK, "sgx_iconv.c"), encoding="utf-8") as f:
        src = f.read()
    with open(os.path.join(SDK, "iconv_tables.inc"), encoding="utf-8") as f:
        tables = f.read()
    marker = '#include "iconv_tables.inc"'
    if marker not in src:
        raise SystemExit('missing include marker in sgx_iconv.c')
    src = src.replace(marker, tables, 1)
    # 内蔵ヘッダの文字列は少しでも短くするため、先頭の著作権の長い説明以外の
    # 行コメントは残しても害が無いが、ここではそのまま入れる（出所を失わない）。
    return PREAMBLE + src + "\n" + POSTAMBLE


def escape(src):
    out = []
    for line in src.splitlines():
        s = (line.replace("\\", "\\\\").replace('"', '\\"')
                 .replace("\t", "\\t"))
        out.append(f'    "{s}\\n"')
    return "\n".join(out)


def build():
    text = make_source()
    return (
        "// 作られたファイル: scripts/gen_sgcc_iconv.py（手で直さない）。\n"
        "// sdk/sgx/sgx_iconv.c と sdk/sgx/iconv_tables.inc から sgcc の内蔵ヘッダを作る。\n"
        "static const char sgcc_builtin_iconv_h[] =\n"
        + escape(text) + ";\n"
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    data = build()
    if args.check:
        old = open(OUT, encoding="utf-8").read() if os.path.exists(OUT) else ""
        if old != data:
            print("NG: apps/sgcc/sgcc_iconv.inc is out of date", file=sys.stderr)
            return 1
        print("OK: apps/sgcc/sgcc_iconv.inc is up to date")
        return 0
    with open(OUT, "w", encoding="utf-8") as f:
        f.write(data)
    print(f"{OUT}: {len(data)} B")
    return 0


if __name__ == "__main__":
    sys.exit(main())
