#!/usr/bin/env python3
# オブジェクトの回転・拡大縮小（2026-12-03）のホスト試験。
# scripts/host_lowres/objxform.c をコンパイルし、最適化版と素朴版の画素を全ラインで比べる。
import os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from test_lowres import LR_W, LR_H, MAP_W, MAP_H, UNDET

PATTERN_BYTES = 32 * 1024
OBJ_N = 128
LINE_BYTES = LR_W * 4


def build():
    exe = os.path.join(tempfile.gettempdir(), "sgnano_host_objxform")
    cmd = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
           "-I" + os.path.join(HERE, "host_lowres"),
           "-I" + os.path.join(ROOT, "src"),
           "-o", exe, os.path.join(HERE, "host_lowres", "objxform.c"), "-lm"]
    subprocess.run(cmd, check=True)
    return exe


def make_pattern():
    p = bytearray([UNDET]) * PATTERN_BYTES
    # タイル 1 は透過（背景に使う）
    p[64:128] = bytes([UNDET]) * 64
    # 64x64 のオブジェクト（パターン 0）。四隅と中央を違う色にして向きを見えるようにする
    for y in range(64):
        for x in range(64):
            if x < 2 or y < 2 or x >= 62 or y >= 62:
                c = 1
            elif 28 <= x < 36 and 28 <= y < 36:
                c = 2
            elif (x // 8 + y // 8) & 1:
                c = 3
            else:
                c = 4
            p[y * 64 + x] = c
    # 向きを見る目印: 左上を 5、左下を 6（回転でどちらへ動くか）
    for y in range(2, 8):
        for x in range(2, 8):
            p[y * 64 + x] = 5
    for y in range(56, 62):
        for x in range(2, 8):
            p[y * 64 + x] = 6
    return bytes(p)


def make_map():
    # 全部タイル 1（透過）
    return struct.pack("<%dH" % (MAP_W * MAP_H), *([1] * (MAP_W * MAP_H)))


def make_oam(rot, scale, x=128, y=80, w=64, h=64, pal=7, pri=2,
             hflip=False, vflip=False, show=True):
    wc = {8: 0, 16: 1, 32: 2, 64: 3}[w]
    attr = ((h - 1) & 0xFF) | (wc << 8) | (pri << 10)
    if hflip:
        attr |= 0x1000
    if vflip:
        attr |= 0x2000
    if show:
        attr |= 0x4000
    attr2 = ((pal & 0x3F) | ((rot & 0xFF) << 6) |
             (((scale & 0xFFFF) << 14) & 0x3FFFC000))
    oam = [(x, y, 0, attr, attr2)]
    oam += [(0, 0, 0, 0, 0)] * (OBJ_N - 1)
    return b"".join(struct.pack("<hhHHI", *o) for o in oam)


def run(exe, rot, scale, lines, **kw):
    buf = make_pattern() + make_map() + make_oam(rot, scale, **kw)
    buf += struct.pack("<H", len(lines))
    for L in lines:
        buf += struct.pack("<H", L)
    out = subprocess.run([exe], input=buf, stdout=subprocess.PIPE,
                         check=True).stdout
    assert len(out) == len(lines) * LINE_BYTES, (len(out), len(lines) * LINE_BYTES)
    res = {}
    for n, L in enumerate(lines):
        b = n * LINE_BYTES
        res[L] = (list(out[b:b + LR_W]), list(out[b + LR_W:b + 2 * LR_W]),
                  list(out[b + 2 * LR_W:b + 3 * LR_W]),
                  list(out[b + 3 * LR_W:b + 4 * LR_W]))
    return res


def compare(exe, name, rot, scale, lines, **kw):
    got = run(exe, rot, scale, lines, **kw)
    bad = 0
    for L in lines:
        op, oa, np_, na = got[L]
        for x in range(LR_W):
            if (op[x] & 0x80) and (np_[x] & 0x80):
                continue
            if op[x] != np_[x] or (not (op[x] & 0x80) and oa[x] != na[x]):
                bad += 1
                if bad <= 5:
                    print("  NG %s L=%d x=%d opt=0x%02X/%d naive=0x%02X/%d" %
                          (name, L, x, op[x], oa[x], np_[x], na[x]))
    print("%-46s %s" % (name, "OK" if not bad else "NG (%d 画素)" % bad))
    return bad


def check_at(got, L, want, name):
    """1 ラインの画素値（色番号）を確かめる。want は {x: color}。"""
    op, oa, np_, na = got[L]
    bad = 0
    for x, c in want.items():
        if op[x] != c:
            print("  NG %s L=%d x=%d want=%d opt=0x%02X" % (name, L, x, c, op[x]))
            bad += 1
    return bad


def main():
    exe = build()
    allL = list(range(LR_H))
    someL = [0, 1, 39, 79, 80, 111, 112, 143, 159, 200, 239]
    ng = 0

    # 0. 目印の位置で、回転の向きと中心・拡大の倍率を確かめる
    got = run(exe, 60, 0, [84])
    ng += check_at(got, 84, {188: 5, 132: 6}, "90 度回転の向き")
    got = run(exe, 0, 8192, [112])
    ng += check_at(got, 112, {160: 2, 84: 4}, "4.76 倍の位置")
    got = run(exe, 0, 0, [84])
    ng += check_at(got, 84, {132: 5, 188: 3}, "等倍の位置")

    # 1. 等倍・回転なし（従来の道）と、240..255 が 0 と同じこと
    ng += compare(exe, "回転なし・等倍", 0, 0, allL)
    ng += compare(exe, "回転 240 は 0 と同じ", 240, 0, someL)
    ng += compare(exe, "回転 255 は 0 と同じ", 255, 0, someL)

    # 2. 回転（90 度 = 60 段。60 段 = 1/4 回転）
    for rot in (15, 30, 60, 90, 120, 180, 239):
        ng += compare(exe, "回転 %d/240" % rot, rot, 0, someL)

    # 3. 拡大縮小（0 = 1 倍、32767 = 512 倍、-32768 = 1/512 倍）
    for scale in (0, 256, 4096, 16384, -4096, -16384, 32767, -32768):
        ng += compare(exe, "拡大率 %d" % scale, 0, scale, someL)

    # 4. 回転＋拡大縮小、反転
    ng += compare(exe, "回転 60 + 2 倍", 60, 8192, allL)
    ng += compare(exe, "回転 30 + 縮小", 30, -8192, someL)
    ng += compare(exe, "回転 45 + 横反転", 45, 0, someL, hflip=True)
    ng += compare(exe, "回転 45 + 縦反転", 45, 0, someL, vflip=True)
    ng += compare(exe, "回転 45 + 両反転", 45, 0, someL, hflip=True, vflip=True)

    # 5. 画面の外・一部だけ見える位置
    ng += compare(exe, "左上にはみ出す", 20, 4096, someL, x=-40, y=-30)
    ng += compare(exe, "右下にはみ出す", 200, 4096, someL, x=300, y=200)
    ng += compare(exe, "完全に画面の外", 60, 0, someL, x=-200, y=-200)

    print("不一致の合計: %d" % ng)
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
