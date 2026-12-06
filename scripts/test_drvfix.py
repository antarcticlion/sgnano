#!/usr/bin/env python3
"""ドライブ文字の固定の表（src/filer/fdrvfix.c）をホストで試す（2026-11-16）。
書き足し・読み書きの往復・有効は 8 つまで・文字のぶつかり・シリアル / 容量での見分け・区画を調べている間の仮の文字・
手で書いたファイル（9 つ目・ぶつかりは無効として読む）・読み直しの途中の書き足し（実機で見つけた不具合）"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with tempfile.TemporaryDirectory() as d:
    exe = os.path.join(d, "drvfix")
    r = subprocess.run(["gcc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "scripts/host_s2stub"), "-I", os.path.join(ROOT, "src"),
                        "-o", exe, os.path.join(ROOT, "scripts/host_drvfix/main.c"), os.path.join(ROOT, "src/filer/fdrvfix.c")], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    r = subprocess.run([exe], capture_output=True, text=True)
    out = r.stdout.splitlines()
    for l in out:
        if l.startswith("NG"): print(l)
    print(out[-1] if out else "no output")
    sys.exit(r.returncode)
