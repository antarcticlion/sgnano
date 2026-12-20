#!/usr/bin/env python3
"""M33BEATOS のプロファイル（mb_prof、src/rtos/mb_prof.c）を SWD で止めずに読んで表にする（2026-10-23）。

   使い方: python3 scripts/mbprof.py [elf] [-n 単位時間の数（既定 10）]
   列はタスク。各欄は「走り出した回数 / 自分で数えた回数 / 走った割合 % / 状態」。
   状態: R = 走れる、B = 待ち（ミューテックス・セマフォなど）、S = 眠り、D = 終わった、* = 止められている
   読み終えたら両コアの C_DEBUGEN を下ろす（CLAUDE.md の作法）"""
import os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OPENOCD = os.environ.get("OPENOCD", os.path.expanduser("~/Project/openocd/src/openocd"))
SCRIPTS = os.environ.get("OPENOCD_SCRIPTS", os.path.expanduser("~/Project/openocd/tcl"))
SLOTS, TASKS = 100, 10
ENT = 6                                    # mb_prof_ent_t の大きさ（u16 u16 u8 u8）
STATE = {1: "R", 2: "B", 3: "S", 4: "D"}


def sym(elf, name):
    out = subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout
    for l in out.splitlines():
        p = l.split()
        if len(p) == 3 and p[2] == name:
            return int(p[0], 16)
    sys.exit("symbol %s not found in %s" % (name, elf))


def read(addr, nbytes):
    words = (nbytes + 3) // 4
    cmd = [OPENOCD, "-s", SCRIPTS, "-f", os.path.join(os.path.dirname(os.path.realpath(__file__)), 'probe.cfg'), "-f", "target/rp2350.cfg", "-c", "adapter speed 10000",
           "-c", "init", "-c", "mdw 0x%08x %d" % (addr, words),
           "-c", "rp2350.cm0 mww 0xE000EDF0 0xA05F0000", "-c", "rp2350.cm1 mww 0xE000EDF0 0xA05F0000", "-c", "exit"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    data = b""
    for l in r.stderr.splitlines() + r.stdout.splitlines():
        m = re.match(r"^0x[0-9a-f]+:((?: [0-9a-f]{8})+)", l)
        if m:
            data += b"".join(struct.pack("<I", int(w, 16)) for w in m.group(1).split())
    if len(data) < nbytes:
        sys.exit("could not read the memory (%d of %d bytes)" % (len(data), nbytes))
    return data[:nbytes]


def main():
    a = sys.argv[1:]
    n = 10
    if "-n" in a:
        i = a.index("-n"); n = int(a[i + 1]); del a[i:i + 2]
    elf = a[0] if a else os.path.join(ROOT, "build", "sgnano.elf")
    # 2026-10-30 から mb_prof は PSRAM の環を指すポインタ（2026-10-31 に読み手を合わせた）。指す先を読む
    base = struct.unpack("<I", read(sym(elf, "mb_prof"), 4))[0]
    if not base:
        sys.exit("mb_prof is NULL (the profiler has not started)")
    # 並び: period_us seq ntasks task[10] name[10][8] prio[10] (pad 2) t_us[100] kswitch[100] ent[100][10]
    off_task = 12
    off_name = off_task + 4 * TASKS
    off_prio = off_name + 8 * TASKS
    off_t = (off_prio + TASKS + 3) & ~3
    off_ks = off_t + 4 * SLOTS
    off_ent = off_ks + 2 * SLOTS
    size = off_ent + ENT * TASKS * SLOTS
    d = read(base, size)
    period, seq, ntasks = struct.unpack_from("<III", d, 0)
    names = [d[off_name + 8 * i:off_name + 8 * i + 8].split(b"\0")[0].decode("ascii", "replace") for i in range(min(ntasks, TASKS))]
    prio = list(d[off_prio:off_prio + TASKS])
    print("period %u us, %u periods written, %u tasks" % (period, seq, ntasks))
    print("%-8s %8s " % ("t(s)", "kswitch") + " ".join("%-18s" % ("%s(%u)" % (nm, prio[i])) for i, nm in enumerate(names)))
    for s in range(max(0, seq - n), seq):
        slot = s % SLOTS
        t = struct.unpack_from("<I", d, off_t + 4 * slot)[0]
        ks = struct.unpack_from("<H", d, off_ks + 2 * slot)[0]
        cells = []
        for c in range(len(names)):
            sw, cnt, run, st = struct.unpack_from("<HHBB", d, off_ent + ENT * (slot * TASKS + c))
            cells.append("%-18s" % ("%u/%u/%.1f%%/%s%s" % (sw, cnt, run * 100.0 / 200.0, STATE.get(st & 0x7F, "?"), "*" if st & 0x80 else "")))
        print("%-8.1f %8u " % (t / 1e6, ks) + " ".join(cells))


if __name__ == "__main__":
    main()
