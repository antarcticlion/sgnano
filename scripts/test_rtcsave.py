#!/usr/bin/env python3
"""時刻を S: に残す部品（src/app/rtcsave.c・rtc.c）をホストで試す（2026-11-16）。
フラッシュの決まり（1 -> 0 だけ・消すと 0xFF）をまねた 3 クラスタの S: で、起動をまたいで:
  - 何も無い S: ではファイルを作り、時刻は戻さない
  - 手で合わせると、指していない方（TIME2）に書いてからインデックスが TIME2 を指す。次の起動でその時刻に戻る
  - 15 分ごとに TIME1 / TIME2 を交互に。消すのは 4KB が埋まったときだけ（128 回に 1 回）。長く回しても最後の時刻に戻る
  - 時刻を書いた直後・インデックスの前に電源が切れても、前の正しい時刻に戻る（新しい時刻は使わない）
  - 書きかけの記録（CRC が合わない）は読み飛ばし、その後ろにも書かない"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
fails = 0
def ng(m):
    global fails; fails += 1; print("NG " + m)
with tempfile.TemporaryDirectory() as d:
    exe = os.path.join(d, "rt")
    r = subprocess.run(["gcc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "scripts/host_s2stub"), "-I", os.path.join(ROOT, "src"), "-o", exe,
                        os.path.join(ROOT, "scripts/host_rtcsave/main.c"), os.path.join(ROOT, "src/app/rtcsave.c"), os.path.join(ROOT, "src/app/rtc.c")],
                       capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    img = os.path.join(d, "s.img")
    def rt(*a):
        r = subprocess.run([exe, img, *map(str, a)], capture_output=True, text=True)
        if r.returncode: ng(f"rt {a}: rc {r.returncode} {r.stderr}")
        return r.stdout
    def boot():
        for l in rt("boot").splitlines():
            if l.startswith("BOOT"): return l
        return ""
    def dump():
        p = [l for l in rt("dump").splitlines() if l.startswith("DUMP")][0].split()
        return list(map(int, p[2:5])), list(map(int, p[6:9]))
    T0 = 1794800000                                     # 2026-11-15 ごろ
    rt("new")
    if boot() != "BOOT none": ng("an empty S: must not restore a time")
    rec, er = dump()
    if rec != [0, 0, 0]: ng(f"fresh files must be empty: {rec}")
    rt("set", T0)
    rec, er = dump()
    if rec != [1, 0, 1]: ng(f"after setting the clock: index 1 record, TIME2 1 record, got {rec}")
    b = boot()
    if not b.startswith("BOOT restored ") or abs(int(b.split()[2]) - T0) > 2: ng(f"restore after set: {b}")
    # 15 分ごと: 100 分で 6 回 + 交互
    rt("set", T0)
    rt("run", 100)
    rec, er = dump()
    if rec[0] < 7 or abs(rec[1] - rec[2]) > 1: ng(f"15-minute saves should alternate: {rec}")
    if any(er): ng(f"no erase expected yet: {er}")
    # 長く回す: 200 回以上の書き込みで、消すのは埋まったときだけ
    for _ in range(30): rt("run", 120)                  # 30 回の起動 x 2 時間
    rec, er = dump()
    if not (1 <= er[0] <= 3) or er[1] > 2 or er[2] > 2: ng(f"erases should be rare (once per 128 records): {er} records {rec}")
    b = boot()
    if not b.startswith("BOOT restored "): ng(f"restore after long run: {b}")
    # 時刻を書いた直後に電源が切れる: インデックスはまだ前の方を指す -> 前の時刻に戻る
    rt("set", T0 + 100000)
    rt("half", T0 + 999999)
    b = boot()
    if not b.startswith("BOOT restored ") or abs(int(b.split()[2]) - (T0 + 100000)) > 5: ng(f"power loss before the index: expected the previous time, got {b}")
    # 書きかけの記録（インデックスと時刻ファイルの両方）は読み飛ばす
    rt("set", T0 + 200000)
    rt("tear", 0, 13); rt("tear", 1, 20); rt("tear", 2, 7)
    b = boot()
    if not b.startswith("BOOT restored ") or abs(int(b.split()[2]) - (T0 + 200000)) > 5: ng(f"torn records must be skipped: {b}")
    rt("set", T0 + 300000)                              # 書きかけの後ろに書けて、次の起動でそれを使う
    b = boot()
    if not b.startswith("BOOT restored ") or abs(int(b.split()[2]) - (T0 + 300000)) > 5: ng(f"after a torn record the next save must win: {b}")
    print("OK" if not fails else f"NG ({fails})")
    sys.exit(1 if fails else 0)
