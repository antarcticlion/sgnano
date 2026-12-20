#!/usr/bin/env python3
"""整数の演算 x 型 x 値の総当たり（2026-12-18）。正解は Python で計算する。

    python3 scripts/sgcc_adv/ops.py [--sgcc パス] [--targets x86,z80] [--levels O0,Os]

型の組ごとに、変数どうし・右が定数・左が定数・if の条件の 4 つの形を走らせ、値の
チェックサムを Python の計算と比べる。C で未定義のもの（符号つきのあふれ・負の値の
左シフト・0 での割り算）は飛ばす。"""
import argparse
import concurrent.futures as cf
import os
import sys
import tempfile

import diff_opt as D
import run_adv as A

BASE = [("signed char", 1, 1), ("unsigned char", 1, 0), ("short", 2, 1),
        ("unsigned short", 2, 0), ("int", 0, 1), ("unsigned", 0, 0), ("long", 4, 1),
        ("unsigned long", 4, 0)]
VALS = [0, 1, -1, 2, 3, 8, 100, -100, 255, 300, 32767, 65535, 65536, 0x12345678,
        -70000, 0x7fffffff]
CONS = [0, 1, 2, 3, 7, 8, 16, 100, 255, 256, 1000, 32767]
GROUP = [["+", "-", "*"], ["&", "|", "^"], ["/", "%"], ["<", ">", "<="],
         [">=", "==", "!="], ["<<", ">>"]]


def norm(v, size, sg):
    v &= (1 << (8 * size)) - 1
    return v - (1 << (8 * size)) if sg and v >> (8 * size - 1) else v


def types(isz):
    return [(n, s or isz, g) for n, s, g in BASE]


def prom(t, isz):
    return (isz, 1) if t[1] < isz else (t[1], t[2])


def calc(op, a, ta, b, tb, isz):
    """(値, 大きさ, 符号)。未定義なら None"""
    pa, pb = prom(ta, isz), prom(tb, isz)
    if op in ("<<", ">>"):
        s, g = pa
        x = norm(a, s, g)
        if b < 0 or b >= 8 * s or (g and op == "<<" and
                                  (x < 0 or (x << b) >> (8 * s - 1))):
            return None
        return norm(x << b if op == "<<" else x >> b, s, g), s, g
    s = max(pa[0], pb[0])
    g = (pa[1] and pb[1]) if pa[0] == pb[0] else (pa[1] if pa[0] > pb[0] else pb[1])
    x, y = norm(a, s, g), norm(b, s, g)
    cmpf = {"<": x < y, ">": x > y, "<=": x <= y, ">=": x >= y, "==": x == y, "!=": x != y}
    if op in cmpf:
        return int(cmpf[op]), isz, 1
    if op in "/%":
        if y == 0:
            return None
        q = abs(x) // abs(y) * (1 if (x < 0) == (y < 0) else -1)
        r = q if op == "/" else x - q * y
        if op == "%" and norm(q, s, g) != q:
            return None
    else:
        r = {"+": x + y, "-": x - y, "*": x * y, "&": x & y, "|": x | y, "^": x ^ y}[op]
    if g and norm(r, s, g) != r:
        return None
    return norm(r, s, g), s, g


def program(isz, gi, li, part=None):
    """part: 右の型の番号だけ（8〜11 = 定数の形だけを 4 つに分けて）。8 ビット機は全部だと 64KB に入らない"""
    ops = GROUP[gi]
    T = types(isz)
    ta = T[li]
    o = ["extern int putchar(int);",
         "static void ph(unsigned long v){int i;for(i=28;i>=0;i-=4)"
         "putchar(\"0123456789abcdef\"[(int)((v>>i)&15)]);putchar('\\n');}",
         "static unsigned long h;",
         "static void ck(long v){h=((h<<5)+h)^(unsigned long)v;}",
         "long V[%d]={%s};" % (len(VALS), ",".join("%dL" % v for v in VALS))]
    main, want = [], []
    for j, tb in enumerate(T):
        if part not in (None, j):
            continue
        for k, op in enumerate(ops):
            f = "f%d_%d" % (j, k)
            va = [norm(v, ta[1], ta[2]) for v in VALS]
            vb = [norm(v, tb[1], tb[2]) for v in VALS]
            ok = [[calc(op, a, ta, b, tb, isz) for b in vb] for a in va]
            msk = ["%dU" % sum(1 << q for q in range(16) if r[q] is not None) for r in ok]
            h = 0
            for r in ok:
                for x in r:
                    if x is not None:
                        h = ((h * 33) ^ norm(x[0], 4, 0)) & 0xffffffff
                        if x[0]:
                            h = ((h * 33) ^ 7) & 0xffffffff
            want.append(h)
            o.append("static unsigned short m%s[16]={%s};" % (f, ",".join(msk)))
            o.append("static void %s(void){int p,q;h=0;for(p=0;p<16;p++)for(q=0;q<16;q++)"
                     "if((m%s[p]>>q)&1){%s x=(%s)V[p];%s y=(%s)V[q];ck((long)(x%sy));"
                     "if(x%sy)ck(7);}ph(h);}" % (f, f, ta[0], ta[0], tb[0], tb[0], op, op))
            main.append(f + "();")
    ti = ("int", isz, 1)
    for k, op in enumerate(ops if part is None or part >= 8 else []):  # 定数の形
        body, h = [], 0
        for c in CONS if part is None else CONS[part - 8::4]:
            for a in VALS[::3]:
                a = norm(a, ta[1], ta[2])
                for left in (0, 1):
                    r = calc(op, c, ti, a, ta, isz) if left else calc(op, a, ta, c, ti, isz)
                    if r is None:
                        continue
                    e = "%d%sx" % (c, op) if left else "x%s%d" % (op, c)
                    body.append("x=(%s)%dL;ck((long)(%s));" % (ta[0], a, e))
                    h = ((h * 33) ^ norm(r[0], 4, 0)) & 0xffffffff
        want.append(h)
        o.append("static void c%d(void){%s x;h=0;%sph(h);}" % (k, ta[0], "".join(body)))
        main.append("c%d();" % k)
    o.append("int main(void){%s return 0;}" % "".join(main))
    return "\n".join(o) + "\n", ["%08x" % w for w in want]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sgcc", default="")
    ap.add_argument("--targets", default="m33,x86,6502,65c02,z80,68k")
    ap.add_argument("--levels", default="O0,O1,Os")
    a = ap.parse_args()
    A.RUN_TIMEOUT = 20
    bad = n = 0
    with tempfile.TemporaryDirectory(prefix="sgcc_ops_") as td:
        env = A.Env(td, a)
        env.build()
        src = {}
        for isz, parts in ((2, [None]), (4, [None]), (2, list(range(12)))):
            for g in range(len(GROUP)):
                for li in range(8):
                    for pt in parts:
                        p = os.path.join(td, "o%d_%d_%d_%s.c" % (isz, g, li, pt))
                        t, w = program(isz, g, li, pt)
                        with open(p, "w") as f:
                            f.write(t)
                        src[isz, g, li, pt] = (p, w)

        def one(job):
            t, lv, g, li, pt = job
            p, w = src[4 if t in ("m33", "68k") else 2, g, li, pt]
            work = tempfile.mkdtemp(dir=td)
            (rc, o), _ = D.build_run(env, D.NAMES[t], p, lv, work, "")
            o = (o.decode("latin1") if isinstance(o, bytes) else str(o)).split()
            if t == "m33":
                o = [x for x in o if len(x) == 8 and not x.startswith("@")]
            return job, rc, o[:len(w)], w

        small = ("6502", "65c02", "z80")
        jobs = [(t, lv, g, li, pt) for t in a.targets.split(",") for lv in a.levels.split(",")
                for g in range(len(GROUP)) for li in range(8)
                for pt in (range(12) if t in small else [None])]
        with cf.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
            for (t, lv, g, li, pt), rc, o, w in ex.map(one, jobs):
                n += 1
                if o == w:
                    continue
                bad += 1
                k = next((i for i in range(len(w)) if i >= len(o) or o[i] != w[i]), -1)
                no = len(GROUP[g])
                yt = (k // no) if pt is None else pt
                what = ("y=%s" % BASE[yt][0]) if yt < 8 else "const"
                print("NG %s -%s x=%s op %s %s rc=%s (%d of %d lines)" % (
                    t, lv, BASE[li][0], GROUP[g][k % no], what, rc,
                    sum(x != y for x, y in zip(o, w)) + len(w) - len(o), len(w)))
                if not o and rc != 0:
                    print("   ", o)
    print("ops: %d programs, %d NG" % (n, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
