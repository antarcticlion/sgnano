#!/usr/bin/env python3
"""起動バナーのオブジェクト（星のアイコン）の回転パターンを作る（2026-11-16）。

元の絵: ~/Project/sgnano_remote/resources/icons/sgnano_remote_{64,32,16}.png（MIT）。
各大きさについて 15 度ずつ右（時計回り）に回した 24 枚を作り、ローレゾのオブジェクトの形式
（CLUT7: 1 画素 1 バイト、bit7 = 透過 0x80、色 0..126。行優先 W バイト x H 行）にする。

回す中心は絵の重心（アルファの重み）で、それを出力の真ん中に置く（星の見た目の中心は絵の真ん中より下にあり、
絵の真ん中で回すと揺れるため）。8x8 の副標本で双一次に引いて平均し、アルファ 50% 以上を不透明にする。
元の絵の白いキラキラは消し、各枚でいちばん大きい連結成分だけを残す。走るのに 6 分ほどかかる。

副標本の格子は出力の中心について点対称で、θ+180° の向きは θ の cos / sin の符号を反転して求めるので、
**k+12 番の絵は k 番の絵の上下左右の反転（OAM の HFLIP|VFLIP）とバイト単位で同じ**になる（ここで確かめる）。
ファームには 0〜11 番だけを置き、12〜23 番は反転で出す（パターン RAM 64,512 B -> 64KB に入る）。

出力:
  src/app/banner_objs.inc … C の配列（パレット 127 色の RGB555 の成分、パターン 64,512 B、各大きさの先頭の番号）
  resources/banner/preview.png       … 24 x 3 の見本（パレットを当てた後の絵、3 倍）
  resources/banner/frames_<N>.png    … 大きさごとの 24 枚の横並び（等倍、透過つき）

使い方: python3 scripts/make_banner_objs.py [--icons DIR] [--out DIR] [--inc FILE] [--rotated | --all24]
  既定     【2026-12-04】回していない 1 枚だけ（重心を真ん中に置いた形）を出す。向きはファームがオブジェクトの
           回転（ABI 5.32 の lr_obj_set_transform、240 段）で付ける。パターン 5,376 B。数秒で終わる
  --rotated  以前の形: 15 度ずつ回した 0〜11 番を置く（64,512 B。12〜23 番は反転で出す）
  --all24  ファームに 24 枚とも置く形で出す（126KB。パターン RAM 128KB が要る。ふつうは使わない）
"""
import argparse
import math
import os
import sys

from PIL import Image

SIZES = (64, 32, 16)
STEPS = 24                    # 15 度ずつ
SS = 8                        # 副標本の数（1 辺）
ALPHA_CUT = 0.5
TRANSPARENT = 0x80
NCOLORS = 127                 # 0..126（127 は空けておく）


def load_rgba(path):
    im = Image.open(path).convert("RGBA")
    w, h = im.size
    px = list(im.getdata()) if not hasattr(im, "get_flattened_data") else list(im.get_flattened_data())
    # 元の絵には星の外に白いキラキラ（64: 3 か所、32: 3 か所）がある。回すと星の縁に付いたゴミに見えるので消す
    # （白に近い画素 = RGB の最小が 0xE0 以上。星の本体は黄色で B が低いので当たらない）
    px = [(0, 0, 0, 0) if min(r, g, b) >= 0xE0 else (r, g, b, a) for (r, g, b, a) in px]
    # 前掛けのアルファ（premultiplied）、0..1 の浮動小数で
    data = [((r * a) / 65025.0, (g * a) / 65025.0, (b * a) / 65025.0, a / 255.0) for (r, g, b, a) in px]
    return w, h, data


def centroid(w, h, data):
    sx = sy = sa = 0.0
    for y in range(h):
        for x in range(w):
            a = data[y * w + x][3]
            sx += (x + 0.5) * a
            sy += (y + 0.5) * a
            sa += a
    return sx / sa, sy / sa, sa


def sample(w, h, data, x, y):
    """双一次（画素の中心は i+0.5）。外は透明"""
    fx, fy = x - 0.5, y - 0.5
    x0, y0 = math.floor(fx), math.floor(fy)
    tx, ty = fx - x0, fy - y0
    acc = [0.0, 0.0, 0.0, 0.0]
    for (xx, yy, wt) in ((x0, y0, (1 - tx) * (1 - ty)), (x0 + 1, y0, tx * (1 - ty)),
                         (x0, y0 + 1, (1 - tx) * ty), (x0 + 1, y0 + 1, tx * ty)):
        if wt == 0.0 or xx < 0 or yy < 0 or xx >= w or yy >= h:
            continue
        p = data[yy * w + xx]
        for c in range(4):
            acc[c] += p[c] * wt
    return acc


def cos_sin(k):
    """k 番（15 度 x k、時計回り）の cos / sin。k >= 12 は k-12 の符号を反転して、180 度の対称を厳密にする"""
    base = k % 12
    a = math.radians(15.0 * base)
    c, s = math.cos(a), math.sin(a)
    if k >= 12:
        c, s = -c, -s
    return c, s


def rotate(w, h, data, cx, cy, n, k):
    """出力 n x n。前掛けの RGBA（0..1）の並びを返す"""
    c, s = cos_sin(k)
    oc = n / 2.0
    # 元の絵の大きさと出力の大きさは同じ（n == w == h）。拡大縮小はしない
    out = []
    inv = 1.0 / (SS * SS)
    offs = [(i + 0.5) / SS for i in range(SS)]
    for oy in range(n):
        for ox in range(n):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in offs:
                for sx in offs:
                    dx, dy = ox + sx - oc, oy + sy - oc
                    # 画面（y 下向き）で時計回りに θ 回した絵 = 出力の点を -θ 回して元を引く
                    qx = cx + dx * c + dy * s
                    qy = cy - dx * s + dy * c
                    p = sample(w, h, data, qx, qy)
                    for q in range(4):
                        acc[q] += p[q]
            out.append(tuple(v * inv for v in acc))
    return out


def to_rgb_or_none(p):
    r, g, b, a = p
    if a < ALPHA_CUT:
        return None
    # 前掛けを外して 8 ビットに（四捨五入）
    return tuple(max(0, min(255, int(round(v / a * 255.0)))) for v in (r, g, b))


def keep_largest(f, n):
    """不透明の画素のうち、いちばん大きい 8 近傍の連結成分だけを残す（元の絵にある星から離れた点を消す）"""
    seen = [False] * (n * n)
    best = []
    for i in range(n * n):
        if f[i] is None or seen[i]:
            continue
        comp, stack = [], [i]
        seen[i] = True
        while stack:
            j = stack.pop()
            comp.append(j)
            y, x = divmod(j, n)
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    yy, xx = y + dy, x + dx
                    if 0 <= yy < n and 0 <= xx < n:
                        q = yy * n + xx
                        if not seen[q] and f[q] is not None:
                            seen[q] = True
                            stack.append(q)
        if len(comp) > len(best):
            best = comp
    keep = set(best)
    return [p if i in keep else None for i, p in enumerate(f)]


def to555(rgb):
    return tuple(min(31, (v * 31 + 127) // 255) for v in rgb)


def main():
    ap = argparse.ArgumentParser()
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--icons", default=os.path.expanduser("~/Project/sgnano_remote/resources/icons"))
    ap.add_argument("--out", default=os.path.join(here, "..", "resources", "banner"))
    ap.add_argument("--inc", default=os.path.join(here, "..", "src", "app", "banner_objs.inc"))
    ap.add_argument("--all24", action="store_true")
    ap.add_argument("--rotated", action="store_true")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    frames = {}       # n -> [24 x [rgb or None] * n*n]
    report = []
    for n in SIZES:
        w, h, data = load_rgba(os.path.join(args.icons, f"sgnano_remote_{n}.png"))
        assert w == h == n, (w, h, n)
        cx, cy, total = centroid(w, h, data)
        fl = []
        for k in range(STEPS if (args.rotated or args.all24) else 1):
            rot = rotate(w, h, data, cx, cy, n, k)
            kept = sum(p[3] for p in rot)
            fl.append(keep_largest([to_rgb_or_none(p) for p in rot], n))
            report.append((n, k, kept / total))
        frames[n] = fl
        print(f"[{n}x{n}] centroid ({cx:.2f}, {cy:.2f})  alpha kept min {min(r[2] for r in report if r[0]==n)*100:.2f}%")

    # 180 度の対称（k+12 == k の上下左右の反転）を確かめる。色は量子化の前の 8 ビット
    for n in (SIZES if len(frames[SIZES[0]]) == STEPS else ()):
        for k in range(12):
            a, b = frames[n][k], frames[n][k + 12]
            flipped = a[::-1]           # 行優先で全体を逆順 = 上下左右の反転
            if flipped != b:
                diff = sum(1 for x, y in zip(flipped, b) if x != y)
                print(f"!! {n}x{n} k={k}: {diff} pixels differ from the H+V flip of k+12", file=sys.stderr)
                sys.exit(1)
    if len(frames[SIZES[0]]) == STEPS:
        print("180-degree symmetry: frames 12..23 == H+V flip of 0..11 (all sizes)")

    # パレット: 不透明の画素をすべて集め、RGB555 にしてから 127 色に（メディアンカット・ディザなし）
    pix = [to555(p) for n in SIZES for f in frames[n] for p in f if p is not None]
    uniq = sorted(set(pix))
    print(f"opaque pixels {len(pix)}, unique RGB555 colors {len(uniq)}")
    if len(uniq) <= NCOLORS:
        pal = uniq
        index = {c: i for i, c in enumerate(pal)}
        def q(c):
            return index[c]
    else:
        img = Image.new("RGB", (len(pix), 1))
        img.putdata([(r * 255 // 31, g * 255 // 31, b * 255 // 31) for (r, g, b) in pix])
        qi = img.quantize(colors=NCOLORS, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
        raw = qi.getpalette()[:NCOLORS * 3]
        pal = [to555((raw[i * 3], raw[i * 3 + 1], raw[i * 3 + 2])) for i in range(NCOLORS)]
        # 色 -> 番号は近い色で（量子化の結果と一致させるため、同じ規則で引き直す）
        cache = {}
        def q(c):
            if c not in cache:
                cache[c] = min(range(len(pal)), key=lambda i: sum((a - b) ** 2 for a, b in zip(pal[i], c)))
            return cache[c]

    def encode(f):
        return bytes(TRANSPARENT if p is None else q(to555(p)) for p in f)

    keep = STEPS if args.all24 else (12 if args.rotated else 1)
    blob = bytearray()
    first_unit = {}
    for n in SIZES:
        first_unit[n] = len(blob) // 64
        for k in range(keep):
            e = encode(frames[n][k])
            assert len(e) == n * n and len(e) % 64 == 0
            blob += e
    assert len(blob) % 64 == 0
    print(f"pattern bytes {len(blob)} ({len(blob) // 64} units of 64 B), frames per size {keep}")

    # 量子化した後でも 180 度の対称が保たれていること
    for n in (SIZES if keep > 1 else ()):
        for k in range(12):
            assert encode(frames[n][k])[::-1] == encode(frames[n][k + 12])

    # ---- C の配列 ----
    inc = args.inc
    with open(inc, "w") as fp:
        fp.write("// 起動バナーのオブジェクト（星のアイコン）の回転パターン。scripts/make_banner_objs.py が作る。手で直さない。\n")
        fp.write("// 元の絵: sgnano_remote/resources/icons/sgnano_remote_{64,32,16}.png（MIT, Copyright (c) 2026 sgnano_remote contributors）\n")
        fp.write("// 形式: ローレゾのオブジェクト（CLUT7、0x80 = 透過、色 0..126）。行優先 N バイト x N 行。\n")
        if keep == 1:
            fp.write("// 1 つの大きさに 1 枚（回していない絵。重心を真ん中に置く）。向きはオブジェクトの回転（lr_obj_set_transform）で付ける。\n")
        else:
            fp.write(f"// 1 つの大きさに {keep} 枚（15 度ずつ時計回り）。" +
                     ("" if keep == STEPS else "12〜23 番は 0〜11 番を HFLIP|VFLIP で出す（バイト単位で同じことを確かめてある）。") + "\n")
        fp.write("// パターン RAM の先頭から BANNER_OBJ_BYTES バイトをそのまま写す。番号は 64 バイト単位（lr_obj_t.pattern）。\n\n")
        fp.write(f"#define BANNER_OBJ_STEPS        {STEPS}u     // 1 周の向きの数（15 度ずつ）\n")
        fp.write(f"#define BANNER_OBJ_STORED       {keep}u     // 大きさごとに置いた枚数\n")
        fp.write(f"#define BANNER_OBJ_BYTES        {len(blob)}u\n")
        fp.write(f"#define BANNER_OBJ_COLORS       {len(pal)}u\n")
        for n in SIZES:
            fp.write(f"#define BANNER_OBJ_UNIT_{n:<2}     {first_unit[n]}u     // {n}x{n} の 0 番の番号。k 番 = 先頭 + k * {n * n // 64}\n")
        fp.write("\n// パレット（RGB555 の各成分 0..31）。RGB(r, g, b) でネイティブの形にしてから lr_palette[pal][i] へ\n")
        fp.write("static const uint8_t banner_obj_pal[BANNER_OBJ_COLORS][3] __in_flash(\"banner_obj\") = {\n")
        for i in range(0, len(pal), 6):
            fp.write("    " + " ".join("{%2d,%2d,%2d}," % c for c in pal[i:i + 6]) + "\n")
        fp.write("};\n\n")
        fp.write("static const uint8_t banner_obj_pattern[BANNER_OBJ_BYTES] __attribute__((aligned(64))) __in_flash(\"banner_obj\") = {\n")
        for i in range(0, len(blob), 32):
            fp.write("    " + "".join("0x%02x," % b for b in blob[i:i + 32]) + "\n")
        fp.write("};\n")
    print("wrote", os.path.relpath(inc))

    # ---- 見本 ----
    def frame_img(n, f):
        im = Image.new("RGBA", (n, n), (0, 0, 0, 0))
        im.putdata([(0, 0, 0, 0) if p is None else
                    tuple(v * 255 // 31 for v in pal[q(to555(p))]) + (255,) for p in f])
        return im

    for n in SIZES:
        nf = len(frames[n])
        strip = Image.new("RGBA", (n * nf, n), (0, 0, 0, 0))
        for k in range(nf):
            strip.paste(frame_img(n, frames[n][k]), (k * n, 0))
        strip.save(os.path.join(args.out, f"frames_{n}.png"))

    scale = 3
    pad = 4
    W = (64 + pad) * len(frames[SIZES[0]]) + pad
    H = (64 + pad) * len(SIZES) + pad
    sheet = Image.new("RGBA", (W, H), (0, 0, 66, 255))      # 濃い青（起動時の背景 RGB(0,0,8) に近い）
    y = pad
    for n in SIZES:
        for k in range(len(frames[n])):
            im = frame_img(n, frames[n][k])
            x = pad + k * (64 + pad) + (64 - n) // 2
            sheet.alpha_composite(im, (x, y + (64 - n) // 2))
        y += 64 + pad
    sheet = sheet.resize((W * scale // 2, H * scale // 2), Image.NEAREST)
    sheet.save(os.path.join(args.out, "preview.png"))
    print("wrote preview.png, frames_{64,32,16}.png")


if __name__ == "__main__":
    main()
