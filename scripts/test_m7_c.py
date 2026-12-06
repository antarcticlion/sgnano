#!/usr/bin/env python3
# M7（画面モード 8・9、SPEC_lowres_m7.md）のホスト試験。
# scripts/host_lowres/m7.c をコンパイルして走らせ、scripts/test_lowres.py の参照モデルと
# 最適化版・first=true の直接呼び出し・素朴版を全画素で突き合わせる。
import os, random, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from test_lowres import (Scene, reference_line, reference_m7_only, map_entry,
                         LR_W, LR_H, MAP_W, MAP_H, UNDET, PATTERN_BYTES)

M7_PATTERN_BYTES = 32 * 1024
LINE_BYTES = LR_W * 6 + 1          # opt pix/pal + first pix/pal + rem + naive pix/pal


def build():
    exe = os.path.join(tempfile.gettempdir(), "sgnano_host_m7")
    cmd = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
           "-I" + os.path.join(HERE, "host_lowres"), "-I" + os.path.join(ROOT, "src"),
           "-o", exe, os.path.join(HERE, "host_lowres", "m7.c"), "-lm"]
    subprocess.run(cmd, check=True)
    return exe


def run_c(exe, sc, lines):
    pattern = bytearray(M7_PATTERN_BYTES)
    pattern[:min(len(sc.pattern), M7_PATTERN_BYTES)] = sc.pattern[:M7_PATTERN_BYTES]
    for i in range(len(sc.pattern), M7_PATTERN_BYTES):
        pattern[i] = UNDET
    buf = bytes(pattern)
    for p in range(4):                                             # 4 面（BG0〜BG3）
        buf += struct.pack("<%dH" % (MAP_W * MAP_H), *sc.map[p])
    for o in sc.oam:
        buf += struct.pack("<hhHHI", o[0], o[1], o[2], o[3], o[4])
    buf += bytes([1 if sc.m7 else 0, 1 if sc.m7_over else 0, sc.m7_clut & 0xFF,
                  1 if sc.obj_enable else 0, 1 if sc.bg_enable[0] else 0,
                  1 if sc.bg_enable[1] else 0, 1 if sc.bg_enable[2] else 0,
                  1 if sc.bg_enable[3] else 0, sc.m7_plane & 0xFF,
                  sc.planes & 0xFF])
    buf += struct.pack("<8H", *[v & 0xFFFF for v in sc.sx],
                       *[v & 0xFFFF for v in sc.sy])
    flat = []
    for t in sc.m7_lines:
        flat.extend(t)
    buf += struct.pack("<960i", *flat)
    buf += struct.pack("<H", len(lines))
    for L in lines:
        buf += struct.pack("<H", L)
    out = subprocess.run([exe], input=buf, stdout=subprocess.PIPE, check=True).stdout
    assert len(out) == len(lines) * LINE_BYTES, (len(out), len(lines) * LINE_BYTES)
    res = {}
    for n, L in enumerate(lines):
        b = n * LINE_BYTES
        res[L] = (list(out[b:b + LR_W]), list(out[b + LR_W:b + 2 * LR_W]),
                  list(out[b + 2 * LR_W:b + 3 * LR_W]), list(out[b + 3 * LR_W:b + 4 * LR_W]),
                  out[b + 4 * LR_W],
                  list(out[b + 4 * LR_W + 1:b + 5 * LR_W + 1]), list(out[b + 5 * LR_W + 1:b + 6 * LR_W + 1]))
    return res


def cmp_pixels(who, rp, ra, p, a):
    bad = 0
    for x in range(LR_W):
        if (rp[x] & 0x80) and (p[x] & 0x80):
            continue
        if rp[x] != p[x] or (not (rp[x] & 0x80) and ra[x] != a[x]):
            bad += 1
            if bad <= 3:
                print("  NG %s x=%d ref=0x%02X/%d C=0x%02X/%d" % (who, x, rp[x], ra[x], p[x], a[x]))
    return bad


def compare(exe, sc, name, lines):
    got = run_c(exe, sc, lines)
    bad = 0
    for L in lines:
        op, oa, fp, fa, rem, np_, na = got[L]
        rp, ra = reference_line(sc, L, sc.m7_clut)
        bad += cmp_pixels("opt", rp, ra, op, oa)
        fp_ref, fa_ref = reference_m7_only(sc, L, sc.m7_clut)
        bad += cmp_pixels("first", fp_ref, fa_ref, fp, fa)
        want_rem = 1 if any(v & 0x80 for v in fp_ref) else 0
        if rem != want_rem:
            bad += 1
            if bad <= 3:
                print("  NG rem L=%d ref=%d C=%d" % (L, want_rem, rem))
        np_ref, na_ref = reference_line(sc, L, 0)
        bad += cmp_pixels("naive", np_ref, na_ref, np_, na)
    print("%-60s %s" % (name, "OK" if not bad else "NG (%d 画素)" % bad))
    return bad


def new_scene(rnd, transparent_ratio=0.15):
    sc = Scene(rnd, pattern_units=M7_PATTERN_BYTES // 64, palettes=64, transparent_ratio=transparent_ratio)
    sc.pattern_bytes = M7_PATTERN_BYTES
    sc.planes = 2
    sc.bg_enable = [True, False, False, False]
    sc.obj_enable = False
    sc.sx = [0, 0, 0, 0]
    sc.sy = [0, 0, 0, 0]
    sc.m7 = True
    sc.m7_plane = 0
    sc.m7_over = 0
    sc.m7_clut = 0
    return sc


def set_affine(sc, a, b, c, d, tx, ty):
    sc.m7_lines = [[tx + b * L, ty + d * L, a, c] for L in range(LR_H)]


def set_center(sc, a, b, c, d, cx=160, cy=120, shx=0, svy=0):
    tx = a * (shx - cx) + b * (svy - cy) + cx * 256
    ty = c * (shx - cx) + d * (svy - cy) + cy * 256
    set_affine(sc, a, b, c, d, tx, ty)


def main():
    exe = build()
    rnd = random.Random(20261129)
    allL = list(range(LR_H))
    someL = [0, 1, 7, 63, 119, 120, 121, 200, 239]
    ng = 0

    # 1. 単位行列・平行移動（整数と小数）
    sc = new_scene(rnd)
    set_affine(sc, 256, 0, 0, 256, 0, 0)
    ng += compare(exe, sc, "M7: 単位行列", allL)
    set_affine(sc, 256, 0, 0, 256, 3 * 256 + 64, -2 * 256 + 128)
    ng += compare(exe, sc, "M7: 平行移動（小数）", allL)

    # 2. 回転・拡大縮小・せん断
    for name, a, b, c, d in (
        ("回転 90", 0, -256, 256, 0),
        ("回転 180", -256, 0, 0, -256),
        ("回転 270", 0, 256, -256, 0),
        ("拡大 2x", 512, 0, 0, 512),
        ("縮小 1/2", 128, 0, 0, 128),
        ("せん断 b", 256, 64, 0, 256),
        ("せん断 c", 256, 0, 64, 256),
        ("反転", -256, 0, 0, 256),
    ):
        set_center(sc, a, b, c, d)
        ng += compare(exe, sc, "M7: " + name, someL)

    # 3. 折り返しの境目（512 の前後、負の座標）
    for tx in (511 * 256 + 128, -3 * 256, -511 * 256 - 64, 1024 * 256 + 7):
        set_affine(sc, 256, 0, 0, 256, tx, 500 * 256 + 32)
        ng += compare(exe, sc, "M7: wrap tx=%d" % tx, someL)

    # 4. 範囲外を透過
    sc.m7_over = 1
    set_affine(sc, 256, 0, 0, 256, -2 * 256, 0)
    ng += compare(exe, sc, "M7: transparent（負の外）", allL)
    set_affine(sc, 256, 0, 0, 256, 513 * 256, 0)
    ng += compare(exe, sc, "M7: transparent（正の外）", allL)
    sc.m7_over = 0

    # 5. 反転・パレット・範囲外のタイル・clut
    sc = new_scene(rnd, transparent_ratio=0.2)
    for i in range(MAP_W * MAP_H):
        sc.map[0][i] = map_entry(600 if i % 17 == 0 else (i % 512), 15 if i % 3 else 0,
                                 i % 2 == 0, i % 5 == 0)
    for clut in (0, 1, 3):
        sc.m7_clut = clut
        set_affine(sc, 256, 0, 0, 256, 0, 0)
        ng += compare(exe, sc, "M7: 反転・パレット・範囲外 clut=%d" % clut, someL)
    sc.m7_clut = 0

    # 6. 走査線ごとの遠近（床）
    sc = new_scene(rnd, transparent_ratio=0.1)
    lines = []
    for L in range(LR_H):
        dy = max(1, L - 80)
        scale = (100 * 256) // dy
        lines.append([(-160 * scale) & 0x7FFFFFFF, (80 * scale) & 0x7FFFFFFF, scale, 0])
    # 上の式は 24.8 のつもり。負は signed へ直す
    sc.m7_lines = [[u - (1 << 32) if u >= (1 << 31) else u,
                    v - (1 << 32) if v >= (1 << 31) else v, du, dv] for u, v, du, dv in lines]
    sc.m7_over = 1
    ng += compare(exe, sc, "M7: 走査線ごとの遠近（床）", allL)

    # 7. BG1 と OBJ の合成（wrap / transparent）
    for over in (0, 1):
        sc = new_scene(rnd, transparent_ratio=0.2)
        sc.bg_enable = [True, True, False, False]
        sc.sx = [123, 0, 0, 0]
        sc.sy = [45, 0, 0, 0]
        sc.m7_over = over
        sc.m7_clut = 2
        sc.gen_objects(rnd, M7_PATTERN_BYTES // 64, 8, count=24)
        set_center(sc, 256, 32, -32, 256)
        ng += compare(exe, sc, "M7: BG1 + OBJ over=%d" % over, allL)

    # 8. アフィン面の選択（BG0〜BG3。2026-12-03）
    for plane in range(4):
        sc = new_scene(rnd, transparent_ratio=0.15)
        sc.planes = 4
        sc.bg_enable = [p == plane for p in range(4)]
        sc.m7_plane = plane
        sc.m7_clut = plane + 1
        for p in range(4):                     # 面ごとに違うマップ（取り違えを見つける）
            for i in range(MAP_W * MAP_H):
                sc.map[p][i] = map_entry((i * (p + 1) + p * 13) % 512,
                                         (p * 3 + i) % 16, (i + p) % 2 == 0,
                                         (i // 7 + p) % 3 == 0)
        set_center(sc, 256, 64, -64, 256)
        ng += compare(exe, sc, "M7: アフィン面 BG%d" % plane, allL)

    # 9. 4 面を重ね、選んだ面だけアフィン（BG2）＋ OBJ
    sc = new_scene(rnd, transparent_ratio=0.2)
    sc.planes = 4
    sc.bg_enable = [True, True, True, True]
    sc.m7_plane = 2
    sc.m7_clut = 3
    sc.sx = [11, 123, 37, 77]
    sc.sy = [3, 45, 91, 9]
    sc.gen_objects(rnd, M7_PATTERN_BYTES // 64, 8, count=24)
    set_center(sc, 128, 64, -32, 192)
    ng += compare(exe, sc, "M7: BG2 アフィン + 4面 + OBJ", allL)

    print("不一致の合計: %d" % ng)
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
