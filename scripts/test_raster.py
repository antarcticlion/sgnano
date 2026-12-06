#!/usr/bin/env python3
# ラスタオペレーションリスト（2026-10-28）のホスト試験。scripts/host_lowres/raster.c を組んで走らせる。
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.join(HERE, "host_lowres")

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "raster")
        cmd = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
               "-I", HOST, "-I", os.path.join(HERE, "..", "src"), "-o", exe,
               os.path.join(HOST, "raster.c"), "-lm"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            sys.exit(1)
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end="")
        sys.exit(r.returncode)

if __name__ == "__main__":
    main()
