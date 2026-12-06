#!/usr/bin/env python3
# src/video/lowres.c そのものをホストでコンパイルして走らせ、
# scripts/test_lowres.py の参照モデル（§5 の定義どおりの素朴な実装）と突き合わせる。
#
#   使い方: python3 scripts/test_lowres_c.py [試行回数]
#
# 合成の1関数（lr_blend4）だけは sadd8/sel が ARM 専用なので、ホストでは同じ意味の
# 移植可能な実装に差し替わる（SGNANO_HOST_TEST）。タイルの索引・反転・折り返し・
# 非整列の書き込み・出力への変換は、実機とまったく同じコードを試験している。
# sadd8/sel 自体の確認は、実機での SIMD 版 vs 素朴版の自己検証で行う（SPEC §10.2、S5）。
# 実機自己検証で使う素朴版（src/video/lowres_ref.c）も、ここで同じ参照モデルと突き合わせておく。
# こうしておけば、実機で不一致が出たときに「素朴版が間違っている」可能性を除ける。
import os, random, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from test_lowres import (Scene, reference_line, map_entry, ME_TILES, obj_attr, oa_h, oa_hflip, oa_vflip,
                         LR_W, LR_H, MAP_W, MAP_H, UNDET, OBJ_N, PATTERN_UNITS_LAST)

PATTERN_BYTES = 128 * 1024
PATTERN_UNITS = PATTERN_BYTES // 64


def build():
    exe = os.path.join(tempfile.gettempdir(), "sgnano_host_lowres")
    cmd = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-DSGNANO_HOST_TEST",
           "-I" + os.path.join(HERE, "host_lowres"), "-I" + os.path.join(ROOT, "src"),
           "-o", exe, os.path.join(HERE, "host_lowres", "main.c"), "-lm"]
    subprocess.run(cmd, check=True)
    return exe


def run_c(exe, sc, lines):
    pattern = bytearray(PATTERN_BYTES)
    pattern[:len(sc.pattern)] = sc.pattern
    for i in range(len(sc.pattern), PATTERN_BYTES):
        pattern[i] = UNDET
    buf = bytes(pattern)
    for p in range(4):                                             # 4 面（2026-11-29）
        buf += struct.pack("<%dH" % (MAP_W * MAP_H), *sc.map[p])   # 1 ます 16 ビット（2026-10-31）
    for o in sc.oam:
        buf += struct.pack("<hhHHI", o[0], o[1], o[2], o[3], o[4])
    pad4 = lambda v, d: (list(v) + [d] * 4)[:4]                   # 2 面ぶんで書いた場面は 4 面へ足して埋める
    buf += struct.pack("<14H", *pad4(sc.sx, 0), *pad4(sc.sy, 0), *[1 if e else 0 for e in pad4(sc.bg_enable, False)],
                       1 if sc.obj_enable else 0, sc.planes)
    buf += struct.pack("<H", len(lines))
    for L in lines:
        buf += struct.pack("<H", L)
    out = subprocess.run([exe], input=buf, stdout=subprocess.PIPE, check=True).stdout
    assert len(out) == len(lines) * LR_W * 4, (len(out), len(lines) * LR_W * 4)
    res = {}
    for n, L in enumerate(lines):
        b = n * LR_W * 4
        res[L] = (list(out[b:b + LR_W]), list(out[b + LR_W:b + LR_W * 2]),          # 最適化版
                  list(out[b + LR_W * 2:b + LR_W * 3]), list(out[b + LR_W * 3:b + LR_W * 4]))  # 素朴版
    return res


def compare(exe, sc, name, lines):
    got = run_c(exe, sc, lines)
    bad = 0
    for L in lines:
        rp, ra = reference_line(sc, L)
        ip, ia, np_, na = got[L]
        for x in range(LR_W):
            for who, (p, a) in (("lowres.c", (ip, ia)), ("lowres_ref.c", (np_, na))):
                if rp[x] != p[x]:
                    bad += 1
                    if bad <= 3:
                        print("  NG pix %s L=%d x=%d ref=0x%02X C=0x%02X" % (who, L, x, rp[x], p[x]))
                elif not (rp[x] & 0x80) and ra[x] != a[x]:
                    bad += 1
                    if bad <= 3:
                        print("  NG pal %s L=%d x=%d ref=%d C=%d" % (who, L, x, ra[x], a[x]))
    print("%-52s %s" % (name, "OK" if not bad else "NG (%d 画素)" % bad))
    return bad


def main():
    trials = int(sys.argv[1]) if len(sys.argv) > 1 else 6
    exe = build()
    rnd = random.Random(20260924)
    ng = 0
    allL = list(range(LR_H))

    # --- S4: BG1 のみ ---
    sc = Scene(rnd)
    sc.bg_enable = [False, True]
    ng += compare(exe, sc, "S4: BG1 のみ、スクロールなし", allL)
    for sx, sy in ((1, 0), (7, 0), (8, 3), (0, 1), (5, 7), (511, 511), (504, 504), (509, 2)):
        sc.sx = [0, sx]; sc.sy = [0, sy]
        ng += compare(exe, sc, "S4: BG1 のみ、スクロール (%d, %d)" % (sx, sy), allL)
    for sx in range(504, 512):                       # マップ512画素の折り返し
        sc.sx = [0, sx]; sc.sy = [0, 500]
        ng += compare(exe, sc, "S4: 折り返し sx=%d sy=500" % sx, allL)

    # --- S5: BG0 + BG1、パレット64本、反転 ---
    for t in range(trials):
        sc = Scene(rnd, pattern_units=128, palettes=64)
        sc.bg_enable = [True, True]
        sc.sx = [rnd.randrange(512), rnd.randrange(512)]
        sc.sy = [rnd.randrange(512), rnd.randrange(512)]
        ng += compare(exe, sc, "S5: BG0+BG1 乱数 #%d sx=%s" % (t, sc.sx), allL)
    for hf in (False, True):
        for vf in (False, True):
            sc = Scene(rnd, pattern_units=4, palettes=2, transparent_ratio=0.25)
            for i in range(MAP_W * MAP_H):
                sc.map[1][i] = map_entry(i % 4, i % 2, hf, vf)
            sc.bg_enable = [False, True]
            sc.sx = [0, 3]; sc.sy = [0, 5]
            ng += compare(exe, sc, "S5: 反転 hflip=%d vflip=%d" % (hf, vf), allL)
    for ratio, label in ((0.0, "全画素不透明"), (1.0, "全画素透過")):
        sc = Scene(rnd, pattern_units=8, palettes=8, transparent_ratio=ratio)
        sc.bg_enable = [True, True]
        sc.sx = [3, 6]; sc.sy = [1, 4]
        ng += compare(exe, sc, "S5: %s" % label, allL)

    # BG から指せる最後のタイル（1023 = パターンの 64KB の端、最後の行）。2026-10-31 からマップは 10 ビット（ME_TILES）
    sc = Scene(rnd, pattern_units=PATTERN_UNITS, palettes=64, transparent_ratio=0.2)
    sc.pattern = bytearray(PATTERN_BYTES)
    for i in range(PATTERN_BYTES):
        sc.pattern[i] = UNDET if rnd.random() < 0.2 else rnd.randrange(0x80)
    for i in range(MAP_W * MAP_H):
        sc.map[1][i] = map_entry(ME_TILES - 1 - (i % 3), i % 16, i % 2 == 0, i % 3 == 0)
    sc.bg_enable = [False, True]
    sc.sx = [0, 5]; sc.sy = [0, 7]
    ng += compare(exe, sc, "境界: BG から指せる最後の単位を使う", allL)

    # --- S6: オブジェクト ---
    for t in range(trials):
        sc = Scene(rnd, pattern_units=256, palettes=64)
        sc.gen_objects(rnd, 256, 64)
        sc.bg_enable = [True, True]
        sc.sx = [rnd.randrange(512), rnd.randrange(512)]
        sc.sy = [rnd.randrange(512), rnd.randrange(512)]
        ng += compare(exe, sc, "S6: BG + OBJ128 乱数 #%d" % t, allL)

    sc = Scene(rnd, pattern_units=256, palettes=8)
    sc.gen_objects(rnd, 256, 8)
    sc.bg_enable = [False, False]
    ng += compare(exe, sc, "S6: OBJ のみ（BG なし）", allL)

    # 端・大きさ・反転の境界
    sc = Scene(rnd, pattern_units=64, palettes=4, transparent_ratio=0.35)
    oam, i = [], 0
    for wc in range(4):
        w = 8 << wc
        for h in (1, 2, 256):
            for hf in (0, 1):
                for vf in (0, 1):
                    for x in (-w + 1, 0, LR_W - 1, LR_W - w, 100):
                        if i >= OBJ_N: break
                        unit = i % 32
                        if unit * 64 + w * h > PATTERN_BYTES: unit = 0
                        oam.append((x, (i * 7) % LR_H - 10, unit,
                                    obj_attr(h, wc, i % 3, hf, vf, True), i % 4))
                        i += 1
    while len(oam) < OBJ_N: oam.append((0, 0, 0, 0, 0))
    sc.oam = oam[:OBJ_N]
    sc.obj_enable = True
    sc.bg_enable = [False, True]
    ng += compare(exe, sc, "S6: 端・幅8〜64・高さ1/2/256・反転4通り", allL)

    # 負荷試験と同じ場面
    sc = Scene(rnd, pattern_units=256, palettes=16, transparent_ratio=0.2)
    sc.gen_objects(rnd, 256, 16, big=True)
    sc.oam = [(80 + (i % 8) * 4, 60 + (i % 8) * 4, o[2], o[3], o[4]) for i, o in enumerate(sc.oam)]
    sc.bg_enable = [True, True]
    ng += compare(exe, sc, "S6: 負荷試験（幅64x高さ64 を128個重ねる）", allL)

    # ライン単位の飛ばしが働く場面
    sc = Scene(rnd, pattern_units=8, palettes=8, transparent_ratio=0.0)
    sc.gen_objects(rnd, 8, 8)
    sc.bg_enable = [True, True]
    ng += compare(exe, sc, "S6: 手前が全面不透明（ライン単位の飛ばし）", allL)

    # 優先度3（予約）・表示ビット0
    sc = Scene(rnd, pattern_units=64, palettes=4)
    sc.gen_objects(rnd, 64, 4)
    # 予約の 3 は bit15 なしで bit10-11 = 3（obj_attr の 3 は 2026-11-29 から拡張の優先度 3 なので、ビットで直に作る）
    sc.oam = [(o[0], o[1], o[2], obj_attr(oa_h(o[3]), (o[3] >> 8) & 3, 0,
                                          oa_hflip(o[3]), oa_vflip(o[3]), i % 4 != 0) | ((3 << 10) if i % 2 else 0), o[4])
              for i, o in enumerate(sc.oam)]
    sc.bg_enable = [False, True]
    ng += compare(exe, sc, "S6: 優先度3（予約）と表示ビット0 は描画しない", allL)

    # パターンRAMからはみ出すもの
    sc = Scene(rnd, pattern_units=64, palettes=4)
    sc.gen_objects(rnd, 64, 4, count=16)
    sc.oam = [(o[0], o[1], PATTERN_UNITS_LAST, obj_attr(256, 3, 0, False, False, True), o[4])
              if i < 8 else o for i, o in enumerate(sc.oam)]
    sc.bg_enable = [False, True]
    ng += compare(exe, sc, "S6: パターンRAMからはみ出すものは描画しない", allL)

    # --- S7（2026-11-29、α3、SPEC_lowres_bg4.md）: BG 3・4 面とオブジェクトの優先度 5 段階 ---
    for planes in (3, 4):
        for t in range(trials):
            sc = Scene(rnd, pattern_units=128, palettes=16)
            sc.planes = planes
            sc.sx = [rnd.randrange(512) for _ in range(4)]
            sc.sy = [rnd.randrange(512) for _ in range(4)]
            sc.gen_objects(rnd, 128, 16, count=48, pris=5)
            ng += compare(exe, sc, "S7: %d 面 + 優先度 0〜4 乱数 #%d" % (planes, t), allL)
        for off in range(planes):                     # 面を 1 つずつ止める
            sc = Scene(rnd, pattern_units=64, palettes=8)
            sc.planes = planes
            sc.bg_enable = [p != off for p in range(4)]
            sc.sx = [3 * p + 1 for p in range(4)]; sc.sy = [5 * p for p in range(4)]
            sc.gen_objects(rnd, 64, 8, count=32, pris=5)
            ng += compare(exe, sc, "S7: %d 面、BG%d を止める" % (planes, off), allL)
        for opq in range(planes):                     # 面ごとに全面不透明（それより奥を飛ばす）
            sc = Scene(rnd, pattern_units=16, palettes=8, transparent_ratio=0.3)
            sc.planes = planes
            for i in range(MAP_W * MAP_H):
                sc.map[opq][i] = map_entry(15, 1, False, False)
            for i in range(15 * 64, 16 * 64):
                sc.pattern[i] = 0x11                  # タイル 15 = 不透明
            sc.gen_objects(rnd, 16, 8, count=40, pris=5)
            ng += compare(exe, sc, "S7: %d 面、BG%d が全面不透明（奥を飛ばす）" % (planes, opq), allL)
    # 2 面・1 面・0 面で優先度 3・4 は一番手前（今までの 2 と同じ層の手前）
    for planes in (0, 1, 2):
        sc = Scene(rnd, pattern_units=64, palettes=8)
        sc.planes = planes
        sc.gen_objects(rnd, 64, 8, count=64, pris=5)
        ng += compare(exe, sc, "S7: %d 面 + 優先度 0〜4" % planes, allL)
    # 拡張の印で 2・3（描画しない）と予約の 3
    sc = Scene(rnd, pattern_units=64, palettes=4)
    sc.planes = 4
    sc.gen_objects(rnd, 64, 4, pris=5)
    sc.oam = [(o[0], o[1], o[2], (o[3] & ~0x8C00) | (0x8000 | ((2 + i % 2) << 10) if i % 3 == 0 else (3 << 10) if i % 3 == 1 else (o[3] & 0x8C00)), o[4])
              for i, o in enumerate(sc.oam)]
    ng += compare(exe, sc, "S7: 拡張の 2・3 と予約の 3 は描画しない", allL)
    # BG2・BG3 だけ
    sc = Scene(rnd, pattern_units=64, palettes=8)
    sc.planes = 4
    sc.bg_enable = [False, False, True, True]
    sc.sx = [0, 0, 7, 509]; sc.sy = [0, 0, 1, 504]
    ng += compare(exe, sc, "S7: BG2・BG3 だけ（折り返し）", allL)

    print()
    print("不一致の合計: %d" % ng)
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
