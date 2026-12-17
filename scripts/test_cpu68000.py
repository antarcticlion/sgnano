#!/usr/bin/env python3
"""68000 の共通 CPU 部品（apps/lib/cpu/cpu68000.c）を SingleStepTests/m68000 に当てる。

    python3 scripts/test_cpu68000.py [--ops ADD.w,...] [--limit N] [--full]

- 試しのデータ（1 命令 1 ファイル、.json.bin）はリポジトリに入れず、
  build_tools/singlestep/m68000 に取ってくる。
- レジスタ・SR・USP/SSP・PC・先取り語・メモリを比べる。サイクル数とバス取引は
  コア側がまだ粗いので比べない。
- 既定は代表セット、--ops all ですべてのファイル。--limit 0 で 1 ファイルの全件。
"""
import argparse
import os
import struct
import subprocess
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "build_tools", "singlestep", "m68000")
HOST = os.path.join(ROOT, "build_tools", "ss_m68000")
URL = "https://raw.githubusercontent.com/SingleStepTests/m68000/main/v1/%s.json.bin"

ALL_FILES = [
    "ABCD", "ADD.b", "ADD.l", "ADD.w", "ADDA.l", "ADDA.w", "ADDX.b", "ADDX.l",
    "ADDX.w", "AND.b", "AND.l", "AND.w", "ANDItoCCR", "ANDItoSR", "ASL.b",
    "ASL.l", "ASL.w", "ASR.b", "ASR.l", "ASR.w", "BCHG", "BCLR", "BSET", "BSR",
    "BTST", "Bcc", "CHK", "CLR.b", "CLR.l", "CLR.w", "CMP.b", "CMP.l", "CMP.w",
    "CMPA.l", "CMPA.w", "DBcc", "DIVS", "DIVU", "EOR.b", "EOR.l", "EOR.w",
    "EORItoCCR", "EORItoSR", "EXG", "EXT.l", "EXT.w", "ILLEGAL_LINEA",
    "ILLEGAL_LINEF", "JMP", "JSR", "LEA", "LINK", "LSL.b", "LSL.l", "LSL.w",
    "LSR.b", "LSR.l", "LSR.w", "MOVE.b", "MOVE.l", "MOVE.q", "MOVE.w", "MOVEA.l",
    "MOVEA.w", "MOVEM.l", "MOVEM.w", "MOVEP.l", "MOVEP.w", "MOVEfromSR",
    "MOVEfromUSP", "MOVEtoCCR", "MOVEtoSR", "MOVEtoUSP", "MULS", "MULU", "NBCD",
    "NEG.b", "NEG.l", "NEG.w", "NEGX.b", "NEGX.l", "NEGX.w", "NOP", "NOT.b",
    "NOT.l", "NOT.w", "OR.b", "OR.l", "OR.w", "ORItoCCR", "ORItoSR", "PEA",
    "RESET", "ROL.b", "ROL.l", "ROL.w", "ROR.b", "ROR.l", "ROR.w", "ROXL.b",
    "ROXL.l", "ROXL.w", "ROXR.b", "ROXR.l", "ROXR.w", "RTE", "RTR", "RTS",
    "SBCD", "STOP", "SUB.b", "SUB.l", "SUB.w", "SUBA.l", "SUBA.w", "SUBX.b",
    "SUBX.l", "SUBX.w", "SWAP", "Scc", "TAS", "TRAP", "TRAPV", "TST.b", "TST.l",
    "TST.w", "UNLINK",
]
DEFAULT = [
    "NOP", "MOVE.w", "MOVEA.w", "MOVE.q", "ADD.w", "SUB.w", "AND.w", "OR.w",
    "EOR.w", "CMP.w", "ADDX.b", "SUBX.b", "NEG.w", "NEGX.w", "CLR.w", "NOT.w",
    "TST.w", "ASL.w", "ASR.w", "LSL.w", "LSR.w", "ROL.w", "ROR.w", "ROXL.w",
    "ROXR.w", "BTST", "BSET", "LEA", "PEA", "LINK", "UNLINK", "JMP", "JSR",
    "BSR", "Bcc", "DBcc", "Scc", "MULU", "MULS", "DIVU", "DIVS", "ABCD",
    "SBCD", "NBCD", "BTST", "MOVEM.w", "MOVEP.w", "TRAP", "RTE", "RTS",
]
REG_NAMES = ["d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
             "a0", "a1", "a2", "a3", "a4", "a5", "a6",
             "usp", "ssp", "sr", "pc"]


def build():
    src = [os.path.join(ROOT, "scripts", "host_cpu", "ss_m68000.c"),
           os.path.join(ROOT, "apps", "lib", "cpu", "cpu68000.c")]
    hdr = os.path.join(ROOT, "apps", "lib", "cpu", "cpu68000.h")
    src.append(hdr)
    if os.path.exists(HOST) and all(os.path.getmtime(HOST) > os.path.getmtime(s) for s in src):
        return
    os.makedirs(os.path.dirname(HOST), exist_ok=True)
    subprocess.run(
        ["gcc", "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-I",
         os.path.join(ROOT, "apps", "lib", "cpu"), "-o", HOST,
         src[0], src[1]],
        check=True)


def read_name(c, p):
    nb, m = struct.unpack_from("<II", c, p)
    p += 8
    assert m == 0x89ABCDEF
    n = struct.unpack_from("<I", c, p)[0]
    p += 4
    s = c[p:p + n].decode()
    return p + n, s


def read_trans(c, p):
    nb, m = struct.unpack_from("<II", c, p)
    p += 8
    assert m == 0x456789AB
    nc, nt = struct.unpack_from("<II", c, p)
    p += 8
    tr = []
    for _ in range(nt):
        tw, cy = struct.unpack_from("<BI", c, p)
        p += 5
        if tw == 0:
            tr.append(["n", cy])
            continue
        fc, ad, db, uds, lds = struct.unpack_from("<IIIII", c, p)
        p += 20
        bw = uds + lds
        kind = {1: "w", 2: "r", 3: "t", 4: "re", 5: "we"}[tw]
        tr.append([kind, cy, fc, ad, ".w" if bw == 2 else ".b", db, uds, lds])
    return p, tr, nc


def read_state(c, p):
    nb, m = struct.unpack_from("<II", c, p)
    p += 8
    assert m == 0x01234567
    st = {}
    for a in REG_NAMES:
        st[a] = struct.unpack_from("<I", c, p)[0]
        p += 4
    st["prefetch"] = list(struct.unpack_from("<II", c, p))
    p += 8
    n = struct.unpack_from("<I", c, p)[0]
    p += 4
    st["ram"] = []
    for _ in range(n):
        ad, d = struct.unpack_from("<IH", c, p)
        p += 6
        st["ram"].append([ad, (d >> 8) & 255])
        st["ram"].append([ad | 1, d & 255])
    return p, st


def load_file(fn, limit=None, offset=0):
    c = open(fn, "rb").read()
    p = 0
    m, n = struct.unpack_from("<II", c, p)
    assert m == 0x1A3F5D71
    p += 8
    out = []
    for i in range(n):
        nb, m = struct.unpack_from("<II", c, p)
        assert m == 0xABC12367
        p += 8
        p, name = read_name(c, p)
        p, ini = read_state(c, p)
        p, fin = read_state(c, p)
        p, tr, ln = read_trans(c, p)
        if i >= offset and (limit is None or len(out) < limit):
            out.append({"name": name, "initial": ini, "final": fin,
                        "transactions": tr, "length": ln})
    return out


def pack_tests(tests):
    buf = bytearray()
    for t in tests:
        i = t["initial"]
        buf += struct.pack("<19I", *[i[k] for k in REG_NAMES])
        buf += struct.pack("<2H", i["prefetch"][0] & 0xFFFF, i["prefetch"][1] & 0xFFFF)
        ram = i["ram"]
        buf += struct.pack("<H", len(ram))
        for a, v in ram:
            buf += struct.pack("<IB", a, v)
        check = [a for a, _ in t["final"]["ram"]]
        buf += struct.pack("<H", len(check))
        for a in check:
            buf += struct.pack("<I", a)
    return bytes(buf)


def run(tests):
    data = pack_tests(tests)
    out = subprocess.run([HOST], input=data, capture_output=True, check=True).stdout
    res = []
    p = 0
    for t in tests:
        regs = list(struct.unpack_from("<19I", out, p))
        p += 76
        pf = list(struct.unpack_from("<2H", out, p))
        p += 4
        n = len(t["final"]["ram"])
        mem = list(out[p:p + n])
        p += n
        res.append((regs, pf, mem))
    return res


def compare(t, r):
    regs, pf, mem = r
    fi = t["final"]
    bad = []
    for k, v in zip(REG_NAMES, regs):
        if fi[k] != v:
            bad.append("%s %08x!=%08x" % (k, v, fi[k]))
    if fi["prefetch"][0] != pf[0] or fi["prefetch"][1] != pf[1]:
        bad.append("pf %04x,%04x!=%04x,%04x" % (pf[0], pf[1],
                                                fi["prefetch"][0] & 0xFFFF,
                                                fi["prefetch"][1] & 0xFFFF))
    for (a, want), got in zip(fi["ram"], mem):
        if want != got:
            bad.append("ram[%06x] %02x!=%02x" % (a, got, want))
            break
    return bad


def fetch(name):
    path = os.path.join(DATA, name + ".json.bin")
    if not os.path.exists(path):
        os.makedirs(DATA, exist_ok=True)
        tmp = path + ".part"
        with urllib.request.urlopen(URL % name, timeout=120) as r, open(tmp, "wb") as f:
            f.write(r.read())
        os.replace(tmp, path)
    return path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ops", help="試す命令（カンマ区切り、all ですべて）")
    ap.add_argument("--limit", type=int, default=20, help="1 命令あたりの数（0 = 全部）")
    ap.add_argument("--offset", type=int, default=0)
    ap.add_argument("--max-fail-print", type=int, default=3)
    ap.add_argument("--skip-ae", action="store_true", help="アドレスエラーの試しを飛ばす")
    a = ap.parse_args()
    build()
    if not a.ops:
        ops = DEFAULT
    elif a.ops == "all":
        ops = ALL_FILES
    else:
        ops = [x.strip() for x in a.ops.split(",") if x.strip()]
    total_ok = 0
    total_ng = 0
    fail_files = 0
    for op in ops:
        path = fetch(op)
        tests = load_file(path, None if a.limit == 0 else None, a.offset)
        if a.skip_ae:
            tests = [t for t in tests if not any(x[0] in ("re", "we") for x in t["transactions"])]
        if a.limit:
            tests = tests[:a.limit]
        res = run(tests)
        fails = 0
        printed = 0
        for t, r in zip(tests, res):
            bad = compare(t, r)
            if bad:
                fails += 1
                if printed < a.max_fail_print:
                    print("  NG %s: %s" % (t["name"], ", ".join(bad[:8])))
                    printed += 1
        if fails:
            fail_files += 1
            print("NG  %-14s %d/%d wrong" % (op, fails, len(tests)), flush=True)
        else:
            print("OK  %-14s %d" % (op, len(tests)), flush=True)
        total_ok += len(tests) - fails
        total_ng += fails
    print("\n%d OK, %d NG (%d files NG)" % (total_ok, total_ng, fail_files))
    return 1 if total_ng else 0


if __name__ == "__main__":
    sys.exit(main())
