#!/usr/bin/env python3
"""c-testsuite (220 本) に対する sgcc 評価ハーネス。

使い方:
  python3 scripts/eval_c_testsuite.py [--list-pass] [--show-err N] [--run-device N]
"""

import argparse
import collections
import glob
import os
import re
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUITE_DIR = os.path.join(REPO, "build_tools", "c-testsuite", "tests", "single-exec")
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")

SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))


def classify_err(stderr_text):
    for line in stderr_text.splitlines():
        if "error:" in line:
            msg = line.split("error:", 1)[1].strip()
            # 識別子名・ファイル名を一般化して集計しやすくする
            msg = re.sub(r"'[^']*'", "'...'", msg)
            return msg
    return stderr_text.strip()[:80] or "(no message)"


def build_host_sgcc(td):
    exe = os.path.join(td, "sgcc_eval")
    r = subprocess.run([
        "gcc", "-O1", "-g", "-fsanitize=address,undefined",
        "-DSGCC_HOST_TEST", f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
        *SGCC_SRCS, "-o", exe,
    ], capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write("Failed to build sgcc_eval:\n" + r.stderr)
        sys.exit(1)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list-pass", action="store_true", help="List compiled test names")
    ap.add_argument("--show-err", type=int, default=0, help="Show first N error details")
    ap.add_argument("--out-dir", default="", help="Keep compiled .sgx binaries in this dir")
    args = ap.parse_args()

    if not os.path.isdir(SUITE_DIR):
        sys.stderr.write(f"c-testsuite not found at {SUITE_DIR}\n")
        return 1

    tests = sorted(glob.glob(os.path.join(SUITE_DIR, "*.c")))
    with tempfile.TemporaryDirectory(prefix="sgcc_eval_") as td:
        sgcc = build_host_sgcc(td)
        out_dir = args.out_dir if args.out_dir else os.path.join(td, "out")
        os.makedirs(out_dir, exist_ok=True)

        compiled = []
        crashes = []
        errors = []
        err_cats = collections.Counter()

        for cpath in tests:
            name = os.path.basename(cpath)
            sgx_out = os.path.join(out_dir, name.replace(".c", ".sgx"))
            try:
                r = subprocess.run([sgcc, cpath, "-o", sgx_out],
                                   capture_output=True, text=True, timeout=5)
            except subprocess.TimeoutExpired:
                crashes.append((name, "TIMEOUT"))
                continue

            if r.returncode == 0 and os.path.exists(sgx_out):
                data = open(sgx_out, "rb").read()
                magic = struct.unpack_from("<I", data, 0)[0] if len(data) >= 4 else 0
                if magic == 0x31584753:
                    compiled.append(name)
                else:
                    crashes.append((name, "BAD_MAGIC"))
            elif r.returncode < 0 or "AddressSanitizer" in r.stderr or "runtime error:" in r.stderr:
                crashes.append((name, r.stderr.strip()[:200]))
            else:
                cat = classify_err(r.stderr)
                err_cats[cat] += 1
                errors.append((name, r.stderr.strip()))

        total = len(tests)
        pct = (len(compiled) * 100.0 / total) if total else 0.0
        print(f"=== c-testsuite evaluation ({total} tests) ===")
        print(f"  COMPILED : {len(compiled):3d} / {total} ({pct:.1f}%)")
        print(f"  ERROR    : {len(errors):3d} / {total}")
        print(f"  CRASH/UB : {len(crashes):3d} / {total}")

        if crashes:
            print("\n--- CRASH / ASan / UBSan ---")
            for nm, msg in crashes[:10]:
                print(f"  {nm}: {msg}")

        print("\n--- Top error categories ---")
        for cat, cnt in err_cats.most_common(15):
            print(f"  {cnt:3d}  {cat}")

        if args.list_pass:
            print("\n--- Compiled tests ---")
            print("  " + " ".join(compiled))

        if args.show_err > 0:
            print(f"\n--- First {args.show_err} errors ---")
            for nm, msg in errors[:args.show_err]:
                print(f"  [{nm}] {msg}")

    return 0 if len(crashes) == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
