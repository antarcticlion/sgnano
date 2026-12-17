#!/usr/bin/env python3
"""sgcc に埋め込むソフト浮動小数点ランタイムの C 文字列を生成する。
使い方: python3 scripts/gen_sgcc_soft_rt.py
入力: apps/sgcc/sgcc_soft_core.c / sgcc_soft_lib.c / sgcc_soft_stdio.c
出力: apps/sgcc/sgcc_soft_rt.inc / sgcc_soft_lib.inc / sgcc_soft_stdio.inc
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GEN = [
    ("sgcc_soft_core.c", "sgcc_soft_rt.inc", "sgcc_soft_rt_src"),
    ("sgcc_soft_lib.c", "sgcc_soft_lib.inc", "sgcc_soft_lib_src"),
    ("sgcc_soft_stdio.c", "sgcc_soft_stdio.inc", "sgcc_soft_stdio_src"),
]


def c_escape(s):
    # C の文字列リテラル用。文字列は UTF-8 のバイト列として埋め込む。
    out = []
    for b in s.encode("utf-8"):
        if b == 0x5C:
            out.append("\\\\")
        elif b == 0x22:
            out.append('\\"')
        elif b == 0x0A:
            out.append("\\n")
        elif b == 0x0D:
            out.append("\\r")
        elif b == 0x09:
            out.append("\\t")
        elif 32 <= b < 127:
            out.append(chr(b))
        else:
            out.append("\\%03o" % b)
    return "".join(out)


def emit(src_name, out_name, var_name):
    in_path = os.path.join(ROOT, "apps", "sgcc", src_name)
    out_path = os.path.join(ROOT, "apps", "sgcc", out_name)
    with open(in_path, encoding="utf-8") as f:
        src = f.read()
    lines = src.splitlines(keepends=True)
    chunks = ['    "%s"' % c_escape(line) for line in lines]
    body = "\n".join(chunks)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("/* 自動生成: scripts/gen_sgcc_soft_rt.py が %s から作る。直接編集しない。 */\n" % src_name)
        f.write("static const char %s[] =\n" % var_name)
        f.write(body.rstrip("\n"))
        f.write(";\n")
    print("wrote", out_path, len(src), "bytes")


def main():
    for a in GEN:
        emit(*a)


if __name__ == "__main__":
    main()
