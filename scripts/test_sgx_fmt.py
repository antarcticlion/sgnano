#!/usr/bin/env python3
"""SGX の vsnprintf / strtod / strtof（ABI の口）を glibc と照らす（2026-12-18）。

  python3 scripts/test_sgx_fmt.py

src/sgx/sgx_fmt.c・sgx_strtod.c をホストで組み（ASan + UBSan）、決まった値・乱数のビット・
丸めの境目で、書いた文字と読んだ値が glibc と同じことを見る。
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SRC = os.path.join(REPO, "src")


def main():
    ng = 0
    with tempfile.TemporaryDirectory() as tmp:
        for t, c in (("fmtcmp", "sgx_fmt.c"), ("stcmp", "sgx_strtod.c")):
            exe = os.path.join(tmp, t)
            subprocess.run(
                ["gcc", "-O1", "-w", "-funsigned-char", "-fsanitize=address,undefined",
                 "-fno-sanitize-recover=undefined", "-I", SRC,
                 os.path.join(HERE, "host_sgxfmt", t + ".c"),
                 os.path.join(SRC, "sgx", c), "-o", exe, "-lm"], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            print(f"{c}: {r.stdout.strip()}")
            if r.returncode != 0:
                print(r.stderr[-2000:])
                ng += 1
    print("test_sgx_fmt: " + ("OK" if ng == 0 else "NG"))
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
