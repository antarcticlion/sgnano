#!/usr/bin/env python3
# ローレゾの出力段（lr_to_out -> lr_overlay）をホストで検算する（2026-10-02）。
# src/video/lowres.c そのものをコンパイルし、倍幅・等倍、320/256幅、余白の有無、
# 背景色モード/FB モード、不透明の割合を変えて、スロットの全画素を定義と突き合わせる。
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.join(HERE, "host_lowres")

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "overlay")
        cmd = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
               "-I", HOST, "-I", os.path.join(HERE, "..", "src"), "-o", exe, os.path.join(HOST, "overlay.c"), "-lm"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr); sys.exit(1)
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end="")
        rc = r.returncode
        # 小さい設定（範囲外のタイル・パレット・オブジェクト）で最適化版と素朴版が一致するか（2026-10-03）
        exe2 = os.path.join(d, "smallcfg")
        r = subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
                            "-I", HOST, "-I", os.path.join(HERE, "..", "src"), "-o", exe2,
                            os.path.join(HOST, "smallcfg.c"), "-lm"], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr); sys.exit(1)
        r = subprocess.run([exe2], capture_output=True, text=True)
        print(r.stdout, end="")
        rc = rc or r.returncode
        print("OK" if rc == 0 else "NG")
        sys.exit(rc)

if __name__ == "__main__":
    main()
