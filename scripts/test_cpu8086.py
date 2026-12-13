#!/usr/bin/env python3
"""8086 の共通 CPU 部品（apps/lib/cpu/cpu8086.c）を Tom Harte の SingleStepTests（8086、MIT）に当てる（2026-12-06）。

    python3 scripts/test_cpu8086.py [--ops 00,01,80.0,...] [--limit N]

- 試しのデータ（SingleStepTests/8086、MIT）はリポジトリに入れず、build_tools/singlestep/8086 に取ってくる。
- 1 命令を走らせ、レジスタ・メモリを比べる。ページの表の道（page）と関数だけの道（func）の両方で。
"""
import argparse
import gzip
import json
import os
import struct
import subprocess
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "build_tools", "singlestep", "8086")
HOST = os.path.join(ROOT, "build_tools", "ss8086")
URL = "https://raw.githubusercontent.com/SingleStepTests/8086/main/v1/%s.json.gz"

REG_ORDER = ("ax", "bx", "cx", "dx", "cs", "ss", "ds", "es", "sp", "bp", "si", "di", "ip", "flags")

DEFAULT_OPS = [
    "00", "01", "02", "03", "04", "05", "06", "07",
    "08", "09", "0a", "0b", "0c", "0d", "0e", "0f",
    "10", "11", "12", "13", "14", "15", "16", "17",
    "18", "19", "1a", "1b", "1c", "1d", "1e", "1f",
    "20", "21", "22", "23", "24", "25", "27",
    "28", "29", "2a", "2b", "2c", "2d", "2f",
    "30", "31", "32", "33", "34", "35", "37",
    "38", "39", "3a", "3b", "3c", "3d", "3f",
    "40", "48", "50", "54", "58",
    "70", "74", "75", "80.0", "81.0", "83.0",
    "84", "85", "86", "87", "88", "89", "8a", "8b", "8c", "8d", "8e", "8f",
    "90", "91", "98", "99", "9a", "9c", "9d", "9e", "9f",
    "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "a8", "a9", "aa", "ab", "ac", "ad", "ae", "af",
    "b0", "b8", "c2", "c3", "c4", "c5", "c6", "c7", "ca", "cb", "cc", "cd", "ce", "cf",
    "d0.0", "d0.4", "d1.4", "d2.4", "d3.4", "d4", "d5", "d6", "d7",
    "e0", "e1", "e2", "e3", "e8", "e9", "ea", "eb",
    "f5", "f6.0", "f6.2", "f6.3", "f6.4", "f6.5", "f6.6", "f6.7",
    "f7.4", "f7.5", "f7.6", "f7.7",
    "f8", "f9", "fa", "fb", "fc", "fd",
    "fe.0", "fe.1", "ff.0", "ff.1", "ff.2", "ff.3", "ff.4", "ff.5", "ff.6",
]


def build():
    src = [
        os.path.join(ROOT, "scripts", "host_cpu", "ss8086.c"),
        os.path.join(ROOT, "apps", "lib", "cpu", "cpu8086.c"),
    ]
    if os.path.exists(HOST) and all(os.path.getmtime(HOST) > os.path.getmtime(s) for s in src):
        return
    os.makedirs(os.path.dirname(HOST), exist_ok=True)
    subprocess.run(
        ["gcc", "-O2", "-Wall", "-I", os.path.join(ROOT, "apps", "lib", "cpu"), "-o", HOST] + src,
        check=True,
    )


def fetch(op_name):
    op_up = op_name.upper()
    path = os.path.join(DATA, "%s.json.gz" % op_up)
    if not os.path.exists(path):
        os.makedirs(DATA, exist_ok=True)
        tmp = path + ".part"
        with urllib.request.urlopen(URL % op_up, timeout=120) as r, open(tmp, "wb") as f:
            f.write(r.read())
        os.replace(tmp, path)
    with gzip.open(path, "rb") as f:
        return json.load(f)


def run(tests, mode):
    buf = bytearray()
    wants = []
    for t in tests:
        ir = t["initial"]["regs"]
        buf += struct.pack("<14H", *(ir[k] for k in REG_ORDER))
        ram = t["initial"]["ram"]
        buf += struct.pack("<H", len(ram))
        for a, v in ram:
            buf += struct.pack("<IB", a, v)
        w = [a for a, _ in t["final"]["ram"]]
        wants.append(w)
        buf += struct.pack("<H", len(w)) + b"".join(struct.pack("<I", a) for a in w)
    out = subprocess.run([HOST, mode], input=bytes(buf), capture_output=True, check=True).stdout
    res, p = [], 0
    for w in wants:
        regs = struct.unpack_from("<14H", out, p)
        p += 28
        vals = list(out[p:p + len(w)])
        p += len(w)
        res.append((regs, vals))
    return res


def compare(t, r, mask_flags=0x0FD5):
    ir = t["initial"]["regs"]
    fr = dict(ir)
    fr.update(t["final"]["regs"])
    regs, vals = r
    bad = []
    for idx, k in enumerate(REG_ORDER):
        got = regs[idx]
        want = fr[k]
        if k == "flags":
            if (got & mask_flags) != (want & mask_flags):
                bad.append("flags %04x!=%04x" % (got, want))
        elif got != want:
            bad.append("%s %04x!=%04x" % (k, got, want))
    for (addr, want), got in zip(t["final"]["ram"], vals):
        if want != got:
            bad.append("ram[%05x] %02x!=%02x" % (addr, got, want))
            break
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ops", help="試す命令（例: 00,01,80.0）。省くと代表セット")
    ap.add_argument("--limit", type=int, default=200, help="1 命令あたりの試しの数（0 = 全部）")
    a = ap.parse_args()
    build()
    ops = [o.strip().upper() for o in a.ops.split(",")] if a.ops else [o.upper() for o in DEFAULT_OPS]
    ng_ops = []
    for op in ops:
        try:
            tests = fetch(op)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                print("SKIP %-6s (404)" % op)
                continue
            raise
        if a.limit:
            tests = tests[:a.limit]
        # ページ表あり・関数のみの両方で実行して比較
        r_page = run(tests, "page")
        r_func = run(tests, "func")
        fails = 0
        first_msg = ""
        for t, rp, rf in zip(tests, r_page, r_func):
            if rp != rf:
                fails += 1
                if not first_msg:
                    first_msg = "page!=func on %s" % t.get("name", "?")
                continue
            bad = compare(t, rp)
            if bad:
                fails += 1
                if not first_msg:
                    first_msg = "%s: %s" % (t.get("name", "?"), ", ".join(bad))
        if fails:
            print("NG  %-6s  %d/%d  %s" % (op, fails, len(tests), first_msg))
            ng_ops.append(op)
        else:
            print("OK  %-6s  %d/%d" % (op, len(tests), len(tests)))
    print("RESULT: %d/%d ops OK" % (len(ops) - len(ng_ops), len(ops)))
    return 1 if ng_ops else 0


if __name__ == "__main__":
    sys.exit(main())
