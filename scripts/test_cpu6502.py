#!/usr/bin/env python3
"""6502 の共通の CPU の部品（apps/lib/cpu/cpu6502.c）を Tom Harte の SingleStepTests（6502、MIT）に当てる（2026-11-22）。

    python3 scripts/test_cpu6502.py [--ops a9,b5,...] [--limit N]

- 試しのデータ（1 命令 1 ファイル、各 10,000 通り、全部で約 1GB）はリポジトリに入れず、build_tools/singlestep/6502 に取ってくる。
- 1 命令を走らせ、レジスタ・メモリ・サイクル数を比べる。ページの表の道と、読み書きの関数だけの道の両方で。
- 公開の命令と、SID の曲がよく使う非公開の命令（LAX SAX DCP ISC SLO RLA SRE RRA ANC ALR ARR SBX、NOP の変種）は全部通ること。
  不安定な非公開の命令（ANE LXA SHA SHX SHY TAS LAS）と止まる命令（KIL）は数だけ出して、合否に入れない。
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "build_tools", "singlestep", "6502")
HOST = os.path.join(ROOT, "build_tools", "ss6502")
URL = "https://raw.githubusercontent.com/SingleStepTests/65x02/main/6502/v1/%02x.json"

KIL = {0x02, 0x12, 0x22, 0x32, 0x42, 0x52, 0x62, 0x72, 0x92, 0xB2, 0xD2, 0xF2}
UNSTABLE = {0x8B, 0xAB, 0x93, 0x9F, 0x9E, 0x9C, 0x9B, 0xBB}     # ANE LXA SHA SHA SHX SHY TAS LAS


def build():
    src = [os.path.join(ROOT, "scripts", "host_cpu", "ss6502.c"), os.path.join(ROOT, "apps", "lib", "cpu", "cpu6502.c")]
    if os.path.exists(HOST) and all(os.path.getmtime(HOST) > os.path.getmtime(s) for s in src):
        return
    os.makedirs(os.path.dirname(HOST), exist_ok=True)
    subprocess.run(["gcc", "-O2", "-Wall", "-I", os.path.join(ROOT, "apps", "lib", "cpu"), "-o", HOST] + src, check=True)


def fetch(op):
    path = os.path.join(DATA, "%02x.json" % op)
    if not os.path.exists(path):
        os.makedirs(DATA, exist_ok=True)
        tmp = path + ".part"
        with urllib.request.urlopen(URL % op, timeout=120) as r, open(tmp, "wb") as f:
            f.write(r.read())
        os.replace(tmp, path)
    with open(path, "rb") as f:
        return json.load(f)


def run(tests, mode):
    buf = bytearray()
    wants = []
    for t in tests:
        i, fi = t["initial"], t["final"]
        buf += struct.pack("<HBBBBB", i["pc"], i["s"], i["a"], i["x"], i["y"], i["p"])
        buf += struct.pack("<H", len(i["ram"]))
        for a, v in i["ram"]:
            buf += struct.pack("<HB", a, v)
        w = [a for a, _ in fi["ram"]]
        wants.append(w)
        buf += struct.pack("<H", len(w)) + b"".join(struct.pack("<H", a) for a in w)
    out = subprocess.run([HOST, mode], input=bytes(buf), capture_output=True, check=True).stdout
    res, p = [], 0
    for w in wants:
        pc, s, a, x, y, fl, cy = struct.unpack_from("<HBBBBBH", out, p)
        p += 9
        vals = list(out[p:p + len(w)])
        p += len(w)
        res.append((pc, s, a, x, y, fl, cy, vals))
    return res


def compare(t, r):
    fi = t["final"]
    pc, s, a, x, y, fl, cy, vals = r
    bad = []
    for k, got in (("pc", pc), ("s", s), ("a", a), ("x", x), ("y", y)):
        if fi[k] != got:
            bad.append("%s %x!=%x" % (k, got, fi[k]))
    if (fi["p"] | 0x30) != (fl | 0x30):                     # B と未使用のビットはレジスタに無い
        bad.append("p %02x!=%02x" % (fl, fi["p"]))
    if cy != len(t["cycles"]):
        bad.append("cycles %d!=%d" % (cy, len(t["cycles"])))
    for (addr, want), got in zip(fi["ram"], vals):
        if want != got:
            bad.append("ram[%04x] %02x!=%02x" % (addr, got, want))
            break
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ops", help="試す命令（16 進をカンマで）。省くと全部")
    ap.add_argument("--limit", type=int, default=0, help="1 命令あたりの試しの数（0 = 全部）")
    a = ap.parse_args()
    build()
    ops = [int(o, 16) for o in a.ops.split(",")] if a.ops else list(range(256))
    ng_ops, info = [], []
    for op in ops:
        if op in KIL:
            continue
        tests = fetch(op)
        if a.limit:
            tests = tests[:a.limit]
        fails = {}
        for mode in ("page", "func"):
            for t, r in zip(tests, run(tests, mode)):
                bad = compare(t, r)
                if bad:
                    fails.setdefault(mode, (0, t["name"], bad))
                    fails[mode] = (fails[mode][0] + 1, fails[mode][1], fails[mode][2])
        if not fails:
            print("OK  %02x (%d)" % (op, len(tests)), flush=True)
            continue
        n, name, bad = next(iter(fails.values()))
        line = "%02x: %d/%d wrong (%s), first '%s': %s" % (op, n, len(tests), "/".join(fails), name, ", ".join(bad[:4]))
        if op in UNSTABLE:
            info.append(line); print("--  " + line, flush=True)
        else:
            ng_ops.append(line); print("NG  " + line, flush=True)
    print("\n%d opcodes NG%s" % (len(ng_ops), "" if not info else ", %d unstable opcodes differ (not counted)" % len(info)))
    return 1 if ng_ops else 0


if __name__ == "__main__":
    sys.exit(main())
