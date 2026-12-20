#!/usr/bin/env python3
"""段の違うオブジェクトを混ぜてリンクし、どれも同じ結果になるか（2026-12-18）。

    python3 scripts/sgcc_adv/link_mix.py [--sgcc パス] [--targets m33,z80]"""
import argparse
import concurrent.futures as cf
import os
import sys
import tempfile

import diff_opt as D
import run_adv as A

SRC_A = r"""
#include <stdio.h>
extern int tab[];
extern long sh(long, int);
static int unused = 3;
int (*fp)(const char *) = puts;
struct S { char a; int b[5]; };
extern struct S s;
int main(void) {
    int i, t = 0;
    for (i = 0; i < 5; i++) t += tab[i] * s.b[i];
    printf("%d %ld\n", t, sh(-99999999L, 7));
    fp("hi");
    return s.b[3] + tab[4];
}
"""
SRC_B = r"""
#include <stdio.h>
int tab[5] = {1, 2, 3, 4, 5};
struct S { char a; int b[5]; } s = {1, {9, 8, 7, 6, 5}};
int (*g)(const char *) = puts;
long sh(long a, int n) { g("sh"); return (a >> n) / 3 * (a & 15); }
"""
LV = ["O0", "O1", "Os"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sgcc", default="")
    ap.add_argument("--targets", default="m33,x86,6502,65c02,z80,68k,68k-os9")
    a = ap.parse_args()
    bad = n = 0
    with tempfile.TemporaryDirectory(prefix="sgcc_lnk_") as td:
        env = A.Env(td, a)
        env.build()
        for nm, t in (("a", SRC_A), ("b", SRC_B)):
            with open(os.path.join(td, nm + ".c"), "w") as f:
                f.write(t)

        def one(t):
            name, flags, ext, _ = D.NAMES[t]
            res = []
            for nm in "ab":
                for lv in LV:
                    r = A.sh([env.sgcc, "-" + lv, *flags, "-c", "%s/%s.c" % (td, nm), "-o",
                              "%s/%s%s%s.o" % (td, t, nm, lv)])
                    if r.returncode:
                        return t, [("-c %s %s" % (nm, lv), r.stderr[-200:])]
            for x in LV:
                # OS-9 の分岐は +-32KB。-O0 の printf は全部入りで届かない
                if t == "68k-os9" and x == "O0":
                    continue
                for y in LV:
                    out = "%s/%s_%s%s%s" % (td, t, x, y, ext)
                    r = A.sh([env.sgcc, *flags, "%s/%sa%s.o" % (td, t, x),
                              "%s/%sb%s.o" % (td, t, y), "-o", out])
                    if r.returncode:
                        res.append((x + y, r.stderr[-200:]))
                        continue
                    if name == "m33":
                        w = tempfile.mkdtemp(dir=td)
                        rc, o, e = A.run_m33(env, out, w, "")
                        res.append((x + y, (rc, o) if e is None else e))
                    else:
                        q = A.sh([env.comrun, out], timeout=20, input=b"", cwd=td)
                        res.append((x + y, (q.returncode, q.stdout.replace(b"\r", b""))))
            return t, res

        want = (11, b"sh\n95 -260416\nhi\n")
        with cf.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
            for t, res in ex.map(one, a.targets.split(",")):
                for k, got in res:
                    n += 1
                    # CP/M は main の戻り値を返さない
                    if got != want and not (t in ("6502", "65c02", "z80") and
                                            got == (0, want[1])):
                        bad += 1
                        print("NG %s %s\n   %s" % (t, k, str(got)[:300]))
    print("link_mix: %d links, %d NG" % (n, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
