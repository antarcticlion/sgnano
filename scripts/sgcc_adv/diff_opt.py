#!/usr/bin/env python3
"""sgcc の -O0 と -O1 / -Os の実行結果を突き合わせる（2026-12-18）。

    python3 scripts/sgcc_adv/diff_opt.py [--sgcc パス] [--levels O1,Os]
        [--targets m33,x86,...] [--only 名前] [--rand 本数] [--seed 始め] [--no-corpus]

コーパスは c-testsuite・crossbench・scripts/sgcc_adv/cases・sgcc_c99_harness/p。--rand で
gen_rand.py の乱数プログラムを足す。-O0 で組めて走るものだけを比べ、出力か終了状態が
違えば NG。乱数のプログラムは、int が 32 ビットのターゲットは gcc -m32、16 ビットの
ターゲットは z80 と 6502 の -O0 の結果を正解にして、-O0 自身も確かめる。大きさと、エミュレーターの実行時間ではなく出力の大きさの合計も出す。"""
import argparse
import concurrent.futures as cf
import glob
import hashlib
import os
import pickle
import re
import sys
import tempfile
import threading

import gen_rand
import run_adv as A

A.RUN_TIMEOUT = 10
NAMES = {t[0]: t for t in A.TARGETS}
# 命令の選び方だけが変わるもの（--targets で名前を書いたときだけ）
for _cpu in ("186", "286"):
    NAMES["x" + _cpu] = ("x" + _cpu, ["--target=x86", "--cpu=" + _cpu, "--fpu=none"], ".COM", 16)


def build_run(env, tgt, src, level, work, args, ll=True):
    name, flags, ext, _ = tgt
    out = os.path.join(work, "%s_%s%s" % (name, level, ext))
    r = A.sh([env.sgcc, "-" + level, *flags, "-I", A.HERE, "-DADV_LL", "-o", out, src])
    if r.returncode != 0:
        return ("CC%d" % r.returncode, r.stderr[-200:]), -1
    size = os.path.getsize(out)
    # 同じ実行ファイルの結果は控えを使う（SGCC_ADV_CACHE があるとき。時間切れは控えない）
    keep = None
    if os.environ.get("SGCC_ADV_CACHE"):
        h = hashlib.md5(open(out, "rb").read() + (name + args).encode()).hexdigest()
        keep = os.path.join(os.environ["SGCC_ADV_CACHE"], "run", h)
        if os.path.exists(keep):
            with open(keep, "rb") as f:
                return pickle.load(f), size
    if name == "m33":
        rc, body, err = A.run_m33(env, out, work, args)
        res = (rc if err is None else err, body)
        good = err is None
    else:
        x = A.sh([env.comrun, out] + args.split(), timeout=A.RUN_TIMEOUT, input=b"", cwd=work)
        res = (x.returncode, x.stdout)
        good = x.returncode != -999
    if keep and good:
        os.makedirs(os.path.dirname(keep), exist_ok=True)
        tmp = "%s.%d.%d" % (keep, os.getpid(), threading.get_ident())
        with open(tmp, "wb") as f:
            pickle.dump(res, f)
        os.replace(tmp, keep)
    return res, size


def hexes(r):
    """乱数のプログラムの出力から、チェックサムの行だけ"""
    b = r[1] if isinstance(r[1], bytes) else str(r[1]).encode()
    return (r[0], re.findall(rb"^[0-9a-f]{8}$", b.replace(b"\r", b""), re.M))


def oracle(env, src, work, w32):
    if w32:
        exe = os.path.join(work, "host")
        r = A.sh(["gcc", "-m32", "-w", "-fwrapv", src, "-o", exe])
        if r.returncode:
            return None
        x = A.sh([exe], timeout=5)
        return hexes((x.returncode, x.stdout)) if x.returncode == 0 else None
    got = [hexes(build_run(env, NAMES[t], src, "O0", work, "")[0]) for t in ("z80", "6502")]
    good = [g for g in got if g[0] == 0]
    if len(good) == 2 and good[0] != good[1]:
        print("NG %s: z80 and 6502 disagree at -O0" % os.path.basename(src), flush=True)
    return good[0] if good else None


def unusable(t, base, s0, src):
    """-O0 の結果が正解に使えない: 時間切れか、64KB のターゲットで置き場に入らない"""
    if s0 < 0:
        return "-O0 does not build"
    if base[0] in (-999, "timeout"):
        return "-O0 timed out"
    if t[0] == "m33" and os.path.basename(src) == "p09_varargs.c":
        return "printf of the QEMU loader does not know %zu %td %jd"
    if t[0] in ("6502", "65c02", "z80") and s0 > 60000 and base == (2, b""):
        return "-O0 does not fit in 64 KB"
    return None


def no_ms(r):
    """経過時間（ms=0x...）は段で変わるので比べない"""
    if isinstance(r, tuple) and len(r) > 1 and isinstance(r[1], bytes):
        return (r[0], re.sub(rb"ms=0x[0-9A-F]+", b"ms=", r[1])) + tuple(r[2:])
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sgcc", default="")
    ap.add_argument("--levels", default="O1,Os")
    ap.add_argument("--targets", default="m33,x86,x87,6502,65c02,z80,68k,68k-os9")
    ap.add_argument("--only", default="")
    ap.add_argument("--rand", type=int, default=0)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--no-corpus", action="store_true")
    ap.add_argument("--shard", default="0/1", help="i/n: 例を n 個に分けた i 番目だけ")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    tg = [NAMES[t] for t in a.targets.split(",")]
    levels = a.levels.split(",")
    with tempfile.TemporaryDirectory(prefix="sgcc_opt_") as td:
        env = A.Env(td, a)
        env.build()
        files = []
        if not a.no_corpus:
            files = (sorted(glob.glob(A.REPO + "/build_tools/c-testsuite/tests/single-exec/*.c"))
                     + sorted(glob.glob(A.HERE + "/cases/*.c"))
                     + sorted(glob.glob(A.HARNESS + "/p/*.c"))
                     + [A.REPO + "/apps/crossbench/crossbench.c",
                        A.REPO + "/apps/crossbench/crossbench_gfx.c"])
        for i in range(a.rand):
            p = os.path.join(td, "r%d.c" % (a.seed + i))
            with open(p, "w") as f:
                f.write(gen_rand.make(a.seed + i, ll=(i % 4 == 3)))
            files.append(p)
        files = [f for f in files if a.only in os.path.basename(f)]
        si, sn = (int(x) for x in a.shard.split("/"))
        files = files[si::sn]
        orc = {}
        lock = threading.Lock()

        def one(job):
            src, t = job
            work = tempfile.mkdtemp(dir=td)
            meta = A.parse_meta(src)
            base, s0 = build_run(env, t, src, "O0", work, meta["args"])
            res = []
            why = unusable(t, base, s0, src)
            if why and s0 >= 0:
                print("skip %s %s: %s" % (os.path.basename(src), t[0], why), flush=True)
            if os.path.dirname(src) == td:
                w32 = (t[3] == 32)
                with lock:
                    k = orc.setdefault((src, w32), [threading.Lock(), False, None])
                with k[0]:
                    if not k[1]:
                        k[1:] = [True, oracle(env, src, work, w32)]
                if s0 >= 0 and k[2] is not None:
                    res.append(("O0", hexes(base) == k[2], s0, s0, k[2], hexes(base)))
                base = hexes(base) if s0 >= 0 else base
            for lv in levels:
                got, s = build_run(env, t, src, lv, work, meta["args"])
                got, base = no_ms(got), no_ms(base)
                if os.path.dirname(src) == td:
                    got = hexes(got) if s >= 0 else got
                if why:
                    res.append((lv, None, s0, s, base, got))
                else:
                    res.append((lv, got == base, s0, s, base, got))
            for f in glob.glob(work + "/*"):
                if os.path.isfile(f):
                    os.remove(f)
            return os.path.basename(src), t[0], res

        tot = {}
        bad = skip = n = 0
        with cf.ThreadPoolExecutor(a.j) as ex:
            for src, t, res in ex.map(one, [(f, t) for f in files for t in tg]):
                for lv, ok, s0, s, base, got in res:
                    if ok is None:
                        skip += 1
                        continue
                    n += 1
                    k = tot.setdefault((t, lv), [0, 0])
                    if s >= 0:
                        k[0] += s0
                        k[1] += s
                    if not ok:
                        bad += 1
                        print("NG %s %s %s\n   want %s\n   %s %s" % (
                            src, t, lv, str(base)[-220:], lv, str(got)[-220:]), flush=True)
        for (t, lv), (x, y) in sorted(tot.items()):
            print("%-8s %-3s %10d -> %10d  %5.1f%%" % (t, lv, x, y, 100.0 * y / max(x, 1)))
        print("diff_opt: %d compared, %d NG, %d skipped (no usable -O0 result)" % (n, bad, skip))
        return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
