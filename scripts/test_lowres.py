#!/usr/bin/env python3
# ローレゾ面（SPEC_lowres_2core.md §5）の参照モデルと実装モデルを突き合わせる。
#
#   使い方: python3 scripts/test_lowres.py [試行回数]
#
# 参照モデル (reference):
#   §5 の定義をそのまま1画素ずつ計算する素朴な実装。奥から順に塗る画家のアルゴリズム。
#   最適化を一切含めない。
# 実装モデル (implementation):
#   C 側と同じ手順。512エントリのラインバッファ、表示範囲 [64,384)、41タイルを
#   64-fine の位置から並べる、手前から奥へ sadd8/sel 相当の合成、非整列の書き込み。
#
# 一致を確認する対象: 全240ライン x 320画素の「画素値(CLUT7)」と「パレット番号」。
import sys, random

LR_W, LR_H = 320, 240
MAP_W = MAP_H = 64
MAP_PIX = MAP_W * 8          # 512
BUF = 512
VIEW = 64                    # 表示範囲は [VIEW, VIEW+LR_W)
TILES_PER_LINE = 41          # 320画素 + 端数 を覆うのに必要なタイル数
UNDET = 0x80                 # 未確定（= 透過）
OBJ_N = 128                  # OAM の数
PATTERN_BYTES = 128 * 1024
PATTERN_UNITS_LAST = PATTERN_BYTES // 64 - 1   # はみ出し試験用

# ---- OAM（§5.6）----
#   attr:  bit0-7 高さ-1 / bit8-9 幅(0=8,1=16,2=32,3=64) / bit10-11 優先度 /
#          bit12 横反転 / bit13 縦反転 / bit14 表示
#   attr2: bit0-5 パレット番号
# 【2026-11-29、α3】bit15 = 優先度の拡張（立っていれば 3 + bit10-11、2・3 は描画しない）。pri は 0〜4
def obj_attr(h, w_code, pri, hflip, vflip, show):
    pe = (pri << 10) if pri < 3 else (0x8000 | ((pri - 3) << 10)) if pri < 5 else (3 << 10)
    return (((h - 1) & 0xFF) | ((w_code & 3) << 8) | pe
            | (0x1000 if hflip else 0) | (0x2000 if vflip else 0) | (0x4000 if show else 0))

def oa_h(a):     return (a & 0xFF) + 1
def oa_w(a):     return 8 << ((a >> 8) & 3)
PRI_N = 5           # 優先度の段数（0〜4）。描画しないものは PRI_NONE
PRI_NONE = 5
def oa_pri(a):
    b = (a >> 10) & 3
    if a & 0x8000:
        return 3 + b if b < 2 else PRI_NONE
    return b if b < 3 else PRI_NONE
def oa_hflip(a): return (a >> 12) & 1
def oa_vflip(a): return (a >> 13) & 1
def oa_show(a):  return (a >> 14) & 1

# ---- マップエントリ（§5.5）----
#   16 ビット（2026-10-31）: bit0-9 タイル番号 / bit10 横反転 / bit11 縦反転 / bit12-15 パレット番号
ME_TILES = 1024      # BG から指せるタイルの数
ME_PALS = 16         # BG から指せるパレットの数
def map_entry(tile, pal, hflip, vflip):
    return (tile & 0x3FF) | (0x400 if hflip else 0) | (0x800 if vflip else 0) | ((pal & 0xF) << 12)

def me_tile(e):  return e & 0x3FF
def me_hflip(e): return (e >> 10) & 1
def me_vflip(e): return (e >> 11) & 1
def me_pal(e):   return (e >> 12) & 0xF


class Scene:
    """乱数で作った場面。pattern はバイト列、map は面ごとの 64x64。"""

    def __init__(s, rnd, pattern_units=64, palettes=4, transparent_ratio=0.3):
        s.pattern = bytearray(pattern_units * 64)
        for i in range(len(s.pattern)):
            s.pattern[i] = UNDET if rnd.random() < transparent_ratio else rnd.randrange(0x80)
        s.planes = 2                          # BG の面の数（0〜4。2026-11-29 から 3・4 も）
        s.map = [[0] * (MAP_W * MAP_H) for _ in range(4)]
        for p in range(4):
            for i in range(MAP_W * MAP_H):
                s.map[p][i] = map_entry(rnd.randrange(min(pattern_units, ME_TILES)), rnd.randrange(min(palettes, ME_PALS)),
                                        rnd.random() < 0.5, rnd.random() < 0.5)
        s.sx = [0, 0, 0, 0]
        s.sy = [0, 0, 0, 0]
        s.bg_enable = [True, True, True, True]
        s.obj_enable = False
        s.oam = [(0, 0, 0, 0, 0)] * OBJ_N      # (x, y, pattern, attr, attr2)
        # M7（画面モード 8・9、2026-11-29）。既定は無効（既存の試験はそのまま）
        s.palettes = min(palettes, 64)        # ローレゾ面のパレットの本数（M7 の頭打ちに使う）
        s.pattern_bytes = PATTERN_BYTES       # C 側のパターン RAM の大きさ（M7 の試験は 32KB に変える）
        s.m7 = False
        s.m7_plane = 0                        # アフィン変換する BG 面（0〜3）
        s.m7_over = 0                         # 0 = wrap、1 = transparent
        s.m7_clut = 0
        s.m7_lines = [[0, L << 8, 256, 0] for L in range(LR_H)]   # (u0,v0,du,dv)、24.8

    def gen_objects(s, rnd, pattern_units, palettes, count=OBJ_N, big=False, pris=3):
        """乱数でオブジェクトを作る。big=True なら幅64・高さ64を重ねる（負荷試験）。"""
        s.obj_enable = True
        oam = []
        for i in range(OBJ_N):
            if i >= count:
                oam.append((0, 0, 0, 0, 0))
                continue
            wc = 3 if big else rnd.randrange(4)
            w = 8 << wc
            h = 64 if big else rnd.choice([1, 2, 7, 8, 16, 31, 64, 128, 256])
            # パターンRAMに収まる番号だけを使う（収まらないものは別の試験で扱う）。
            # C 側のパターン RAM の大きさ（M7 の試験は 32KB）を使う。
            max_unit = (s.pattern_bytes - w * h) // 64
            if max_unit < 0:
                h = 1
                max_unit = (s.pattern_bytes - w * h) // 64
            unit = rnd.randrange(min(pattern_units, max_unit + 1))
            x = rnd.randrange(-w + 1, LR_W)
            y = rnd.randrange(-h + 1, LR_H)
            attr = obj_attr(h, wc, rnd.randrange(pris), rnd.random() < 0.5, rnd.random() < 0.5, True)
            oam.append((x, y, unit, attr, rnd.randrange(palettes)))
        s.oam = oam

    def obj_row(s, o, L):
        """オブジェクト o がローレゾライン L に載るなら (開始位置, バイト列, パレット) を返す。"""
        x, y, unit, attr, pal = o
        if not oa_show(attr):
            return None
        if oa_pri(attr) == PRI_NONE:           # 描画しない（従来の 3、拡張の 2・3）
            return None
        h, w = oa_h(attr), oa_w(attr)
        r = L - y
        if r < 0 or r >= h:
            return None
        if x <= -w or x >= LR_W:
            return None
        if unit * 64 + h * w > s.pattern_bytes:  # 範囲外は描画しない（C の lr_pattern_bytes と同じ）
            return None
        if oa_vflip(attr):
            r = h - 1 - r
        base = unit * 64 + r * w
        line = list(s.pattern[base:base + w])
        if len(line) < w:
            line += [UNDET] * (w - len(line))   # 場面のパターンの後ろは C 側で 0x80 に埋めてある
        if oa_hflip(attr):
            line.reverse()
        return (x, line, pal)

    def tile_pixel(s, plane, mx, my):
        """マップ座標 (mx,my)（0..511）の画素と、そのパレット番号を返す。"""
        e = s.map[plane][(my >> 3) * MAP_W + (mx >> 3)]
        row, col = my & 7, mx & 7
        if me_vflip(e): row = 7 - row
        if me_hflip(e): col = 7 - col
        return s.pattern[me_tile(e) * 64 + row * 8 + col], me_pal(e)


# ============================ 参照モデル ============================
def _ref_bg(sc, plane, L, pix, pal):
    for x in range(LR_W):
        mx = (x + sc.sx[plane]) & (MAP_PIX - 1)
        my = (L + sc.sy[plane]) & (MAP_PIX - 1)
        v, p = sc.tile_pixel(plane, mx, my)
        if v & 0x80:                          # 透過画素は下を残す
            continue
        pix[x] = v
        pal[x] = p

def _ref_m7(sc, L, pix, pal, clut=0):
    """選んだ BG 面の M7（アフィン面）。SPEC_lowres_m7.md §4 の定義を 1 画素ずつ。"""
    u, v, du, dv = sc.m7_lines[L]
    pmax = sc.palettes - 1 if sc.palettes > 0 else 0
    for x in range(LR_W):
        mx, my = u >> 8, v >> 8
        if sc.m7_over == 1:
            if mx < 0 or my < 0 or mx >= MAP_PIX or my >= MAP_PIX:
                u += du; v += dv
                continue
        else:
            mx &= MAP_PIX - 1
            my &= MAP_PIX - 1
        e = sc.map[sc.m7_plane][(my >> 3) * MAP_W + (mx >> 3)]
        tile = me_tile(e)
        if tile >= len(sc.pattern) // 64:
            u += du; v += dv
            continue
        row, col = my & 7, mx & 7
        if me_vflip(e): row = 7 - row
        if me_hflip(e): col = 7 - col
        c = sc.pattern[tile * 64 + row * 8 + col]
        if not (c & 0x80):
            p = me_pal(e) + clut
            if p > pmax: p = pmax
            pix[x] = c
            pal[x] = p
        u += du; v += dv

def _ref_obj(sc, pri, L, pix, pal):
    """優先度 pri のオブジェクトを、OAM 番号の大きいものから塗る
       （小さいものが手前なので、最後に塗られるようにする）。"""
    for i in range(OBJ_N - 1, -1, -1):
        o = sc.oam[i]
        if oa_pri(o[3]) != pri:
            continue
        got = sc.obj_row(o, L)
        if got is None:
            continue
        x0, line, p = got
        for k, v in enumerate(line):
            x = x0 + k
            if x < 0 or x >= LR_W or (v & 0x80):
                continue
            pix[x] = v
            pal[x] = p

def layer_order(sc):
    """手前から奥への層の並び（2026-11-29、α3）。T = max(面数, 2) として
       OBJ(4..T) > BG0 > OBJ(T-1) > BG1 > ... > BG(T-1) > OBJ(0)。面数 2 以下は OBJ(4,3,2) > BG0 > OBJ(1) > BG1 > OBJ(0)"""
    T = max(sc.planes, 2)
    order = [("obj", k) for k in range(PRI_N - 1, T - 1, -1)]
    for p in range(T):
        order.append(("bg", p))
        order.append(("obj", T - 1 - p))
    return order

def bg_on(sc, p):
    return p < sc.planes and p < len(sc.bg_enable) and sc.bg_enable[p]

def reference_line(sc, L, clut=0):
    """奥から手前へ 1画素ずつ塗る（画家のアルゴリズム）。塗る順は layer_order の逆。
       clut は BG0 の M7 にだけ足す（naive は 0）。"""
    pix = [UNDET] * LR_W
    pal = [0] * LR_W
    for kind, n in reversed(layer_order(sc)):
        if kind == "bg":
            if bg_on(sc, n):
                if n == sc.m7_plane and sc.m7: _ref_m7(sc, L, pix, pal, clut)
                else: _ref_bg(sc, n, L, pix, pal)
        elif sc.obj_enable:
            _ref_obj(sc, n, L, pix, pal)
    return pix, pal

def reference_m7_only(sc, L, clut=0):
    """first=true の直接呼び出し用。選んだ BG 面の M7 だけを、未確定（0x80）から塗る。"""
    pix = [UNDET] * LR_W
    pal = [0] * LR_W
    _ref_m7(sc, L, pix, pal, clut)
    return pix, pal


# ============================ 実装モデル ============================
def blend4(dst_pix, dst_pal, pos, src4, pal4):
    """C の lr_blend4()（sadd8 + sel 2つ）と同じ動作。pos は非整列でもよい。"""
    for k in range(4):
        d = dst_pix[pos + k]
        if d & 0x80:                          # 未確定なら src を書く（src が透過なら未確定のまま）
            dst_pix[pos + k] = src4[k]
            dst_pal[pos + k] = pal4[k]
        # 確定済み（bit7=0）はそのまま残す

def draw_bg(sc, plane, L, pix, pal):
    """§5.8.1 の手順。41タイルの1行ぶんを 64-fine の位置から並べる。"""
    sy, sx = sc.sy[plane], sc.sx[plane]
    my = (L + sy) & (MAP_PIX - 1)
    ty, row = my >> 3, my & 7
    mx = sx & (MAP_PIX - 1)
    tx, fine = mx >> 3, mx & 7
    pos = VIEW - fine
    for i in range(TILES_PER_LINE):
        e = sc.map[plane][ty * MAP_W + ((tx + i) & (MAP_W - 1))]
        r = 7 - row if me_vflip(e) else row
        base = me_tile(e) * 64 + r * 8
        line = list(sc.pattern[base:base + 8])
        if me_hflip(e):
            line.reverse()
        p = me_pal(e)
        # 4画素単位で合成する（実機は非整列の LDR/STR をそのまま使う）
        for k in (0, 4):
            q = pos + i * 8 + k
            if all((pix[q + j] & 0x80) == 0 for j in range(4)):
                continue                       # 4画素とも確定済みなら src を読まない
            blend4(pix, pal, q, line[k:k + 4], [p] * 4)

VIEW_BLOCKS = range(VIEW // 8, (VIEW + LR_W) // 8)      # ブロック 8..47

def cov_update(pix, cov, p0, p1):
    for b in range(p0 // 8, (p1 + 7) // 8):
        if all((pix[b * 8 + j] & 0x80) == 0 for j in range(8)):
            cov.add(b)

def cov_all(cov, p0, p1):
    return all(b in cov for b in range(p0 // 8, (p1 + 7) // 8))

def line_done(cov):
    return all(b in cov for b in VIEW_BLOCKS)

def draw_obj(sc, o, L, pix, pal, cov):
    got = sc.obj_row(o, L)
    if got is None:
        return
    x0, line, p = got
    p0 = VIEW + x0
    if cov_all(cov, p0, p0 + len(line)):       # 8画素単位: 範囲が全部確定済みなら丸ごと飛ばす
        return
    for k in range(0, len(line), 4):
        if all((pix[p0 + k + j] & 0x80) == 0 for j in range(4)):
            continue                           # 4画素単位: src を読まずに次へ
        blend4(pix, pal, p0 + k, line[k:k + 4], [p] * 4)
    cov_update(pix, cov, p0, p0 + len(line))

def draw_obj_list(sc, pri, L, pix, pal, cov):
    for i in range(OBJ_N):                     # OAM 番号の小さいものが手前
        if oa_pri(sc.oam[i][3]) == pri and oa_show(sc.oam[i][3]):
            draw_obj(sc, sc.oam[i], L, pix, pal, cov)

def implementation_line(sc, L):
    pix = [UNDET] * BUF
    pal = [0] * BUF
    cov = set()
    for kind, n in layer_order(sc):            # 手前から奥へ
        if line_done(cov):                     # ライン単位: 表示範囲が全部確定したら残りは処理しない
            break
        if kind == "bg":
            if not bg_on(sc, n):
                continue
            draw_bg(sc, n, L, pix, pal)
            cov_update(pix, cov, 0, BUF)
        else:
            if not sc.obj_enable:
                continue
            draw_obj_list(sc, n, L, pix, pal, cov)
    return pix[VIEW:VIEW + LR_W], pal[VIEW:VIEW + LR_W]


# ============================ 突き合わせ ============================
def compare(sc, name, lines=range(LR_H)):
    bad = 0
    for L in lines:
        rp, ra = reference_line(sc, L)
        ip, ia = implementation_line(sc, L)
        for x in range(LR_W):
            if rp[x] != ip[x]:
                bad += 1
                if bad <= 3:
                    print("  NG pix L=%d x=%d ref=0x%02X impl=0x%02X" % (L, x, rp[x], ip[x]))
            elif not (rp[x] & 0x80) and ra[x] != ia[x]:
                bad += 1
                if bad <= 3:
                    print("  NG pal L=%d x=%d ref=%d impl=%d" % (L, x, ra[x], ia[x]))
    print("%-54s %s" % (name, "OK" if not bad else "NG (%d 画素)" % bad))
    return bad


def main():
    trials = int(sys.argv[1]) if len(sys.argv) > 1 else 8
    rnd = random.Random(20260924)
    ng = 0

    # --- S4 の範囲: BG1 のみ ---
    sc = Scene(rnd)
    sc.bg_enable = [False, True]
    sc.sx = [0, 0]; sc.sy = [0, 0]
    ng += compare(sc, "S4: BG1 のみ、スクロールなし")

    for sx, sy in ((1, 0), (7, 0), (8, 3), (0, 1), (5, 7), (511, 511), (504, 504), (509, 2)):
        sc.sx = [0, sx]; sc.sy = [0, sy]
        ng += compare(sc, "S4: BG1 のみ、スクロール (%d, %d)" % (sx, sy))

    # 端の折り返しを必ず通す（マップ512画素の境目）
    for sx in range(504, 512):
        sc.sx = [0, sx]; sc.sy = [0, 500]
        ng += compare(sc, "S4: 折り返し sx=%d sy=500" % sx, lines=range(0, LR_H, 7))

    # --- S5 の範囲: BG0 + BG1、パレット64本、反転の全組み合わせ ---
    for t in range(trials):
        sc = Scene(rnd, pattern_units=128, palettes=64)
        sc.bg_enable = [True, True]
        sc.sx = [rnd.randrange(512), rnd.randrange(512)]
        sc.sy = [rnd.randrange(512), rnd.randrange(512)]
        ng += compare(sc, "S5: BG0+BG1 乱数 #%d sx=%s sy=%s" % (t, sc.sx, sc.sy),
                      lines=range(0, LR_H, 3))

    # 反転の全組み合わせを確実に通す（1タイルだけの単純な場面）
    for hf in (False, True):
        for vf in (False, True):
            sc = Scene(rnd, pattern_units=4, palettes=2, transparent_ratio=0.25)
            for i in range(MAP_W * MAP_H):
                sc.map[1][i] = map_entry(i % 4, i % 2, hf, vf)
            sc.bg_enable = [False, True]
            sc.sx = [0, 3]; sc.sy = [0, 5]
            ng += compare(sc, "S5: 反転 hflip=%d vflip=%d" % (hf, vf), lines=range(0, LR_H, 11))

    # 全画素不透明・全画素透過の極端な場面
    for ratio, label in ((0.0, "全画素不透明"), (1.0, "全画素透過")):
        sc = Scene(rnd, pattern_units=8, palettes=8, transparent_ratio=ratio)
        sc.bg_enable = [True, True]
        sc.sx = [3, 6]; sc.sy = [1, 4]
        ng += compare(sc, "S5: %s" % label, lines=range(0, LR_H, 13))

    # --- S6 の範囲: オブジェクト ---
    for t in range(trials):
        sc = Scene(rnd, pattern_units=256, palettes=64)
        sc.gen_objects(rnd, 256, 64)
        sc.bg_enable = [True, True]
        sc.sx = [rnd.randrange(512), rnd.randrange(512)]
        sc.sy = [rnd.randrange(512), rnd.randrange(512)]
        ng += compare(sc, "S6: BG + OBJ128 乱数 #%d" % t, lines=range(0, LR_H, 5))

    sc = Scene(rnd, pattern_units=256, palettes=8)
    sc.gen_objects(rnd, 256, 8)
    sc.bg_enable = [False, False]
    ng += compare(sc, "S6: OBJ のみ（BG なし）", lines=range(0, LR_H, 5))

    # 端・大きさ・反転の境界をひととおり
    sc = Scene(rnd, pattern_units=64, palettes=4, transparent_ratio=0.35)
    oam = []
    i = 0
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
    ng += compare(sc, "S6: 端・幅8〜64・高さ1/2/256・反転4通り", lines=range(LR_H))

    # 負荷試験と同じ場面（幅64・高さ64を128個、同じ範囲に重ねる）
    sc = Scene(rnd, pattern_units=256, palettes=16, transparent_ratio=0.2)
    sc.gen_objects(rnd, 256, 16, big=True)
    sc.oam = [(80 + (i % 8) * 4, 60 + (i % 8) * 4, o[2], o[3], o[4])
              for i, o in enumerate(sc.oam)]
    sc.bg_enable = [True, True]
    ng += compare(sc, "S6: 負荷試験（幅64x高さ64 を128個重ねる）", lines=range(0, LR_H, 5))

    # ライン単位の飛ばしが働く場面（全面不透明の BG0 が手前にある）
    sc = Scene(rnd, pattern_units=8, palettes=8, transparent_ratio=0.0)
    sc.gen_objects(rnd, 8, 8)
    sc.bg_enable = [True, True]
    ng += compare(sc, "S6: 手前が全面不透明（ライン単位の飛ばし）", lines=range(0, LR_H, 5))

    # 優先度 3（予約）は描画しない、表示ビット 0 も描画しない
    sc = Scene(rnd, pattern_units=64, palettes=4)
    sc.gen_objects(rnd, 64, 4)
    sc.oam = [(o[0], o[1], o[2], obj_attr(oa_h(o[3]), (o[3] >> 8) & 3, 3 if i % 2 else 0,
                                          oa_hflip(o[3]), oa_vflip(o[3]), i % 4 != 0), o[4])
              for i, o in enumerate(sc.oam)]
    sc.bg_enable = [False, True]
    ng += compare(sc, "S6: 優先度3（予約）と表示ビット0 は描画しない", lines=range(0, LR_H, 5))

    # パターンRAMからはみ出すオブジェクトは描画しない
    sc = Scene(rnd, pattern_units=64, palettes=4)
    sc.gen_objects(rnd, 64, 4, count=16)
    sc.oam = [(o[0], o[1], PATTERN_UNITS_LAST, obj_attr(256, 3, 0, False, False, True), o[4])
              if i < 8 else o for i, o in enumerate(sc.oam)]
    sc.bg_enable = [False, True]
    ng += compare(sc, "S6: パターンRAMからはみ出すものは描画しない", lines=range(0, LR_H, 5))

    print()
    print("不一致の合計: %d" % ng)
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
