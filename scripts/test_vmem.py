#!/usr/bin/env python3
# 表示用メモリのアロケータ（src/mem/vmem.c）をホストで検査する（2026-10-03）。
# 乱数で確保と解放を繰り返し、区画が隙間なく覆うこと・重ならないこと・整列・中身と見張りの語・
# 全部返したら1区画に戻ることを確かめる。2026-10-29 に、低位/高位のヒープの取得、
# realloc による拡大・縮小・移動・失敗、SRAM の見張り語を含む経路も足した。2026-10-29 に、低位/高位のヒープの取得、
# realloc による拡大・縮小・移動・失敗、SRAM の見張り語を含む経路も足した。
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "vmem")
        r = subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
                            "-I", os.path.join(HERE, "..", "src"), "-o", exe,
                            os.path.join(HERE, "host_vmem", "main.c")], capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end="")
        print("OK" if r.returncode == 0 else "NG")
        sys.exit(r.returncode)
if __name__ == "__main__":
    main()
