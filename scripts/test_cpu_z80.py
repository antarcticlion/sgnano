#!/usr/bin/env python3
"""Z80 の共通 CPU 部品（apps/lib/cpu/cpu_z80.c）を Tom Harte の SingleStepTests（Z80、MIT）に当てる（2026-12-15）。

    python3 scripts/test_cpu_z80.py [--ops 00,01,80,...] [--limit N]

- 試しのデータ（1 命令 1 ファイル、各 1,000 通り）はリポジトリに入れず、build_tools/singlestep/z80 に取ってくる。
- レジスタ・代替レジスタ・フラグ・WZ/Q/P/EI/IFF/IM・メモリ・サイクル数・I/O を比べる。
- `--skip-wz` で WZ（MEMPTR）の比較を外せる。
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "build_tools", "singlestep", "z80")
HOST = os.path.join(ROOT, "build_tools", "ss_z80")
URL = "https://raw.githubusercontent.com/SingleStepTests/z80/main/v1/%s.json"

DEFAULT_OPS = [
    "00", "01", "02", "03", "04", "05", "06", "07", "08", "09", "0a", "0b", "0c", "0d", "0e", "0f",
    "10", "12", "18", "20", "21", "22", "27", "28", "2a", "2f", "30", "32", "34", "36", "37", "38", "3a", "3f",
    "40", "46", "47", "70", "74", "76", "78", "7e",
    "80", "86", "87", "90", "a0", "a8", "b0", "b8", "be",
    "c0", "c1", "c2", "c3", "c4", "c5", "c6", "c7", "c9", "cc", "cd",
    "d3", "d9", "db", "e3", "e9", "eb", "f1", "f3", "f9", "fb",
    "cb%2000", "cb%2006", "cb%2030", "cb%2046", "cb%2086", "cb%20c6",
    "dd%2000", "dd%2009", "dd%2021", "dd%2036", "dd%207e", "dd%20cb%20__%2000", "dd%20cb%20__%2046",
    "ed%2040", "ed%2042", "ed%2043", "ed%2057", "ed%2067", "ed%2070", "ed%20a0", "ed%20a2", "ed%20a3", "ed%20b0", "ed%20b1",
]

REG_FIELDS = ("pc", "sp", "ix", "iy", "wz")


def build():
    src = [
        os.path.join(ROOT, "scripts", "host_cpu", "ss_z80.c"),
        os.path.join(ROOT, "apps", "lib", "cpu", "cpu_z80.c"),
    ]
    if os.path.exists(HOST) and all(os.path.getmtime(HOST) > os.path.getmtime(s) for s in src):
        return
    os.makedirs(os.path.dirname(HOST), exist_ok=True)
    subprocess.run(
        ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I",
         os.path.join(ROOT, "apps", "lib", "cpu"), "-o", HOST] + src,
        check=True,
    )


def fetch(op):
    path = os.path.join(DATA, urllib.parse.unquote(op) + ".json")
    if not os.path.exists(path):
        os.makedirs(DATA, exist_ok=True)
        tmp = path + ".part"
        with urllib.request.urlopen(URL % op, timeout=120) as r, open(tmp, "wb") as f:
            f.write(r.read())
        os.replace(tmp, path)
    with open(path, "rb") as f:
        return json.load(f)


def pack_tests(tests):
    buf = bytearray()
    wants = []
    for t in tests:
        i, fi = t["initial"], t["final"]
        buf += struct.pack("<5H", i["pc"], i["sp"], i["ix"], i["iy"], i["wz"])
        buf += struct.pack("<16B", i["a"], i["b"], i["c"], i["d"], i["e"], i["f"],
                           i["h"], i["l"], i["i"], i["r"], i["ei"], i["p"], i["q"],
                           i["iff1"], i["iff2"], i["im"])
        buf += struct.pack("<4H", i["af_"], i["bc_"], i["de_"], i["hl_"])
        ram = i["ram"]
        buf += struct.pack("<H", len(ram))
        for a, v in ram:
            buf += struct.pack("<HB", a, v)
        reads = []
        exp_writes = []
        for p in sorted(t.get("ports", []), key=lambda x: 0 if x[2] == "r" else 1):
            if p[2] == "r":
                reads.append((p[0], p[1]))
            else:
                exp_writes.append((p[0], p[1]))
        buf += struct.pack("<B", len(reads))
        for port, val in reads:
            buf += struct.pack("<HB", port, val)
        fw = [a for a, _ in fi["ram"]]
        wants.append((fw, exp_writes))
        buf += struct.pack("<H", len(fw)) + b"".join(struct.pack("<H", a) for a in fw)
    return bytes(buf), wants


def run(tests, mode):
    data, wants = pack_tests(tests)
    out = subprocess.run([HOST, mode], input=data, capture_output=True, check=True).stdout
    res, p = [], 0
    for fw, exp_writes in wants:
        w = struct.unpack_from("<5H", out, p); p += 10
        b = out[p:p + 16]; p += 16
        alt = struct.unpack_from("<4H", out, p); p += 8
        cyc = struct.unpack_from("<H", out, p)[0]; p += 2
        nw = out[p]; p += 1
        writes = []
        for _ in range(nw):
            addr, val = struct.unpack_from("<HB", out, p); p += 3
            writes.append((addr, val))
        vals = list(out[p:p + len(fw)]); p += len(fw)
        res.append((w, b, alt, cyc, writes, vals, exp_writes))
    return res


def compare(t, r, skip_wz=False):
    w, b, alt, cyc, writes, vals, exp_writes = r
    fi = t["final"]
    bad = []
    names16 = ("pc", "sp", "ix", "iy", "wz")
    for idx, k in enumerate(names16):
        if k == "wz" and skip_wz:
            continue
        if fi[k] != w[idx]:
            bad.append("%s %04x!=%04x" % (k, w[idx], fi[k]))
    names8 = ("a", "b", "c", "d", "e", "f", "h", "l", "i", "r", "ei", "p", "q", "iff1", "iff2", "im")
    for idx, k in enumerate(names8):
        if k == "ei":
            # テストでは 0/1、コアは bool
            pass
        if fi[k] != b[idx]:
            bad.append("%s %02x!=%02x" % (k, b[idx], fi[k]))
    for idx, k in enumerate(("af_", "bc_", "de_", "hl_")):
        if fi[k] != alt[idx]:
            bad.append("%s %04x!=%04x" % (k, alt[idx], fi[k]))
    if cyc != len(t["cycles"]):
        bad.append("cycles %d!=%d" % (cyc, len(t["cycles"])))
    if sorted(writes) != sorted(exp_writes):
        bad.append("ports %r!=%r" % (writes, exp_writes))
    for (addr, want), got in zip(fi["ram"], vals):
        if want != got:
            bad.append("ram[%04x] %02x!=%02x" % (addr, got, want))
            break
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ops", help="試す命令（例: 00,01,cb%%2000,ed%%20a0）。省くと代表セット")
    ap.add_argument("--limit", type=int, default=50, help="1 命令あたりの試しの数（0 = 全部）")
    ap.add_argument("--skip-wz", action="store_true")
    a = ap.parse_args()
    build()
    ops = a.ops.split(",") if a.ops else DEFAULT_OPS
    ng = 0
    for op in ops:
        op = op.strip().replace(" ", "%20")
        try:
            tests = fetch(op)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                print("SKIP %-12s (404)" % op)
                continue
            print("ERR %-12s %s" % (op, e))
            ng += 1
            continue
        except Exception as e:
            print("ERR %-12s %s" % (op, e))
            ng += 1
            continue
        if a.limit:
            tests = tests[:a.limit]
        rp = run(tests, "page")
        rf = run(tests, "func")
        fails = 0
        first = ""
        for t, p, f in zip(tests, rp, rf):
            if p != f:
                fails += 1
                if not first:
                    first = "page!=func on %s" % t["name"]
                continue
            bad = compare(t, p, a.skip_wz)
            if bad:
                fails += 1
                if not first:
                    first = "%s: %s" % (t["name"], ", ".join(bad[:6]))
        if fails:
            print("NG  %-12s %d/%d wrong  %s" % (op, fails, len(tests), first))
            ng += 1
        else:
            print("OK  %-12s %d" % (op, len(tests)), flush=True)
    print("\n%d opcodes NG" % ng)
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
