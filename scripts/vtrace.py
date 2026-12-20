#!/usr/bin/env python3
# 表示の時刻つきの記録（src/video/vtrace.h、-DSGNANO_VTRACE=ON で組んだファーム）を SWD で取り出し、fifo_stall の出たラインの前後を並べる（2026-10-18）。
# 止めずに読む（vtrace_arm を立て、fifo_stall のあと VTRACE_POST 件書いて止まったら読む）。
#
#   使い方: python3 scripts/vtrace.py [-n 回] [-w 前の µs] [elf]
#   出力: fifo_stall ごとに、その 1 つ前のライン割り込みの少し前から、見つけたライン割り込みまでの記録（時刻は見つけた時から µs）。
#         止まったのは「1 つ前のライン割り込み」から「見つけたライン割り込み」の間（約 31.8µs）。最後に、その間に重なっていたものの集計
import os, re, subprocess, sys, time, collections

args = sys.argv[1:]
N = int(args[args.index("-n") + 1]) if "-n" in args else 5
WIN = float(args[args.index("-w") + 1]) if "-w" in args else 80.0
rest = [a for i, a in enumerate(args) if not a.startswith("-") and (i == 0 or args[i - 1] not in ("-n", "-w"))]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF = rest[0] if rest else os.path.join(ROOT, "build/sgnano.elf")
O = os.environ.get("OPENOCD", os.path.expanduser("~/Project/openocd"))
LINE_US = 31.78
NAMES = {1: "STALL", 2: "fe_start", 3: "fe_done", 4: "pair0_start", 5: "pair0_end", 6: "pair1_start", 7: "pair1_end",
         8: "tick_in", 9: "tick_out", 10: "park_in", 11: "park_out", 12: "line", 13: "usb_in", 14: "usb_out"}

sym = {}
for l in subprocess.run(["arm-none-eabi-nm", ELF], capture_output=True, text=True).stdout.split("\n"):
    p = l.split()
    if len(p) == 3: sym[p[2]] = int(p[0], 16)
for s in ("vtrace_buf", "vtrace_n", "vtrace_arm", "vtrace_frozen", "vtrace_left"):
    if s not in sym: sys.exit("no %s in %s (build with -DSGNANO_VTRACE=ON)" % (s, ELF))


def ocd(cmds):
    a = [O + "/src/openocd", "-s", O + "/tcl", "-f", os.path.join(os.path.dirname(os.path.realpath(__file__)), 'probe.cfg'), "-f", "target/rp2350.cfg", "-c", "adapter speed 5000", "-c", "init"]
    for c in cmds: a += ["-c", c]
    a += ["-c", "rp2350.cm0 mww 0xE000EDF0 0xA05F0000", "-c", "rp2350.cm1 mww 0xE000EDF0 0xA05F0000", "-c", "exit"]
    r = subprocess.run(a, capture_output=True, text=True)
    return r.stdout + r.stderr


def words(out):
    v = []
    for l in out.split("\n"):
        m = re.match(r"^0x[0-9a-f]+:\s+(.*)$", l.strip())
        if m: v += [int(x, 16) for x in m.group(1).split()]
    return v


over = collections.Counter(); got = 0
for r in range(N):
    ocd(["mww %d 0" % sym["vtrace_frozen"], "mww %d 0" % sym["vtrace_left"], "mww %d 0" % sym["vtrace_n"], "mww %d 1" % sym["vtrace_arm"]])
    for _ in range(40):
        time.sleep(0.25)
        if words(ocd(["mdw %d 1" % sym["vtrace_frozen"]]))[0]: break
    else:
        print("no fifo_stall in 10 s"); continue
    v = words(ocd(["mww %d 0" % sym["vtrace_arm"], "mdw %d 1" % sym["vtrace_n"], "mdw %d %d" % (sym["vtrace_buf"], 512 * 2)]))
    n, buf = v[0], v[1:]
    k0 = max(0, n - 512)
    recs = []
    for k in range(k0, n):
        w0, w1 = buf[(k % 512) * 2], buf[(k % 512) * 2 + 1]
        recs.append(((w0 >> 4), (w0 & 15) | (w1 >> 28 << 4), w1 & 0x0FFFFFFF))
    # 時刻は 28 ビット（µs）。並べ直す（環なので書いた順だが、両コアから書くので時刻で並べる）
    t_end = recs[-1][0]
    recs = [((t - t_end + (1 << 27)) % (1 << 28) - (1 << 27), ty, val) for t, ty, val in recs]
    recs.sort()
    stalls = [x for x in recs if x[1] == 1]
    if not stalls: print("trace without a stall"); continue
    ts = stalls[0][0]
    print("== fifo_stall at line %d (record %d)" % (stalls[0][2], r + 1))
    # その時点で続いていたもの（始めが窓の前でも）
    state = {}
    for t, ty, val in recs:
        if t > ts: break
        nm = NAMES.get(ty, "ev%d" % ty)
        if t >= ts - WIN: print("  %+8.1f us  %-12s %d" % (t - ts, nm, val))
        if nm.endswith(("_start", "_in")): state[nm.rsplit("_", 1)[0]] = t
        elif nm.endswith(("_end", "_out", "_done")): state.pop(nm.rsplit("_", 1)[0], None) if not nm.startswith("fe") else state.pop("fe", None)
        # 止まった間（ts - 1 ライン .. ts）に動いていたもの
    lo = ts - LINE_US
    active = set()
    open_ = {}
    for t, ty, val in recs:
        if t > ts: break
        nm = NAMES.get(ty, "ev%d" % ty)
        base = "fe" if nm.startswith("fe") else nm.rsplit("_", 1)[0]
        if nm.endswith(("_start", "_in")): open_[base] = t
        elif nm.endswith(("_end", "_out", "_done")):
            st = open_.pop(base, None)
            if (st is None or st <= ts) and t >= lo: active.add(base)
    for base, st in open_.items():
        if st <= ts: active.add(base)
    print("  active during the stalled line:", " ".join(sorted(active)) or "-")
    for a in active: over[a] += 1
    got += 1
print("== %d stalls: " % got + " ".join("%s %d" % kv for kv in over.most_common()))
