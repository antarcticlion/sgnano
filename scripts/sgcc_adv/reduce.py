#!/usr/bin/env python3
"""食い違いを保ったままプログラムを縮める（2026-12-18）。

    python3 scripts/sgcc_adv/reduce.py 番号か.c ターゲット 段 正解
      正解 = gcc（int 32 ビットの m33・68k 用）か ターゲット:段（例 z80:O0）
    --sgcc で組んだ sgcc を渡せる。縮めたソースを標準出力へ。"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

import diff_opt as D
import gen_rand
import run_adv as A


def toks(line):
    """1 行の中の、釣り合ったかっこの組の位置（外側から）。"""
    st, out = [], []
    for i, ch in enumerate(line):
        if ch == "(":
            st.append(i)
        elif ch == ")" and st:
            j = st.pop()
            out.append((j, i + 1))
    return sorted(out, key=lambda x: x[0] - x[1])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("target")
    ap.add_argument("level")
    ap.add_argument("oracle")
    ap.add_argument("--sgcc", default="")
    ap.add_argument("--secs", type=int, default=60, help="ここで打ち切り、そこまでを出す")
    a = ap.parse_args()
    A.RUN_TIMEOUT = 3 if a.target == "m33" else 1
    end = time.time() + a.secs
    td = tempfile.mkdtemp(prefix="sgcc_red_")
    env = A.Env(td, a)
    env.build()
    if a.src.isdigit():
        text = gen_rand.make(int(a.src), ll=(int(a.src) % 4 == 3))
    else:
        text = open(a.src).read()
    p = os.path.join(td, "t.c")
    exe = os.path.join(td, "t")

    def hexes(b):
        b = b if isinstance(b, bytes) else str(b).encode()
        return re.findall(rb"^[0-9a-f]{8}\r?$", b.replace(b"\r", b""), re.M)

    keep = [ln for ln in text.split("\n") if ln.startswith("static void ph(")
            or ln.startswith("static void ck(") or ln.startswith("extern int putchar")]

    def bad(t):
        if time.time() > end:
            return False
        if any(k not in t for k in keep):
            return False  # 試しの足場は変えない
        with open(p, "w") as f:
            f.write(t)
        g = subprocess.run(["gcc", "-m32", "-fwrapv", "-Werror=uninitialized",
                            "-Werror=return-type", "-Werror=implicit-function-declaration",
                            "-Werror=maybe-uninitialized", "-Werror=int-conversion",
                            "-O1", "-fsanitize=undefined,address", p, "-o", exe],
                           capture_output=True)
        if g.returncode:
            return False
        try:
            r = subprocess.run([exe], capture_output=True, timeout=3)
        except subprocess.TimeoutExpired:
            return False
        if r.returncode or r.stderr:
            return False
        if a.oracle == "gcc":
            ref = hexes(r.stdout)
        else:
            x, y = a.oracle.split(":")
            q = D.build_run(env, D.NAMES[x], p, y, td, "")[0]
            if q[0] != 0:
                return False
            ref = hexes(q[1])
        o = D.build_run(env, D.NAMES[a.target], p, a.level, td, "")[0]
        if isinstance(o[0], str) and o[0].startswith("CC"):
            return False
        return hexes(o[1]) != ref

    if not bad(text):
        print("no difference", file=sys.stderr)
        return 1
    lines = text.split("\n")
    while True:
        before = "\n".join(lines)
        n = max(len(lines) // 2, 1)
        while n >= 1:
            i = 0
            while i < len(lines):
                t = lines[:i] + lines[i + n:]
                if bad("\n".join(t)):
                    lines = t
                else:
                    i += n
            n //= 2
        # ブロックの始めと終わりを組で外す
        i = 0
        while i < len(lines):
            if lines[i].rstrip().endswith("{"):
                d = 0
                for j in range(i, len(lines)):
                    d += lines[j].count("{") - lines[j].count("}")
                    if d <= 0 and j > i:
                        for t in (lines[:i] + lines[j + 1:],
                                  lines[:i] + lines[i + 1:j] + lines[j + 1:]):
                            if bad("\n".join(t)):
                                lines = t
                                i -= 1
                                break
                        break
            i += 1
        # かっこの式を 0・1・中身・中の式に替える
        for i in range(len(lines)):
            again = True
            while again:
                again = False
                for j, k in toks(lines[i]):
                    s = lines[i]
                    inner = [s[x:y] for x, y in toks(s) if x > j and y < k][:4]
                    for rep in ["0", "1"] + inner:
                        if len(rep) >= k - j:
                            continue
                        t = lines[:i] + [s[:j] + rep + s[k:]] + lines[i + 1:]
                        if bad("\n".join(t)):
                            lines = t
                            again = True
                            break
                    if again:
                        break
        if "\n".join(lines) == before:
            break
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
