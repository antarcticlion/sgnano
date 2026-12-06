#!/usr/bin/env python3
# PNG の解読（src/image/png.c）をホストで検査する（2026-10-04）。
# 色の種類 0/2/3/4/6、深さ 1/2/4/8/16、行ごとに違うフィルタ（0〜4）、圧縮のしかた（無圧縮・固定ハフマン・
# 既定・最大）、IDAT の分割、パレットの透明度を組み合わせた PNG を作り、png.c が返す RGB888 を1画素ずつ比べる。
# 期待値: 16 ビットは上位バイト、1/2/4 ビットのグレーは 255 へ伸ばす、αは黒の上に重ねる（x*a/255 の切り捨て）。
import os, random, struct, subprocess, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__))

def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

def paeth(a, b, c):
    p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c

def filt(ft, row, prev, bpp):
    out = bytearray(len(row))
    for i in range(len(row)):
        a = row[i - bpp] if i >= bpp else 0; b = prev[i]; c = prev[i - bpp] if i >= bpp else 0
        pr = [0, a, b, (a + b) >> 1, paeth(a, b, c)][ft]
        out[i] = (row[i] - pr) & 255
    return bytes(out)

def make(w, h, color, depth, rng, comp, split, trns):
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    bits = ch * depth
    rowbytes = (w * bits + 7) // 8
    bpp = max(1, bits // 8)
    maxv = (1 << depth) - 1
    pal = [(rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(256)] if color == 3 else None
    alpha = [rng.randrange(256) for _ in range(256)] if (color == 3 and trns) else None
    vals = []                                   # 各画素の各チャンネルの値
    raw = bytearray(); prev = bytes(rowbytes); expect = bytearray()
    for y in range(h):
        px = []
        for x in range(w):
            if color == 3: px.append([rng.randrange(min(256, maxv + 1))])
            else: px.append([rng.randrange(maxv + 1) for _ in range(ch)])
        # 詰める
        if depth >= 8:
            row = bytearray()
            for p in px:
                for v in p: row += v.to_bytes(depth // 8, "big")
        else:
            row = bytearray(rowbytes); bit = 0
            for p in px:
                for v in p:
                    row[bit >> 3] |= v << (8 - depth - (bit & 7)); bit += depth
        row = bytes(row)
        ft = (y * 7 + 3) % 5
        raw += bytes([ft]) + filt(ft, row, prev, bpp); prev = row
        # 期待値
        for p in px:
            hi = (lambda v: v >> 8) if depth == 16 else (lambda v: v)
            if color == 0:
                g = hi(p[0]) if depth >= 8 else p[0] * 255 // maxv; r = gg = b = g; a = 255
            elif color == 2: r, gg, b, a = hi(p[0]), hi(p[1]), hi(p[2]), 255
            elif color == 3:
                r, gg, b = pal[p[0]]; a = alpha[p[0]] if alpha else 255
            elif color == 4: r = gg = b = hi(p[0]); a = hi(p[1])
            else: r, gg, b, a = hi(p[0]), hi(p[1]), hi(p[2]), hi(p[3])
            if a != 255: r, gg, b = r * a // 255, gg * a // 255, b * a // 255
            expect += bytes([r, gg, b])
    if comp == "stored": z = zlib.compress(bytes(raw), 0)
    elif comp == "fixed":
        o = zlib.compressobj(9, zlib.DEFLATED, 15, 9, zlib.Z_FIXED); z = o.compress(bytes(raw)) + o.flush()
    else: z = zlib.compress(bytes(raw), 9 if comp == "best" else 6)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, color, 0, 0, 0))
    png += chunk(b"tEXt", b"Comment\x00sgnano test")
    if pal: png += chunk(b"PLTE", bytes(sum(pal, ())))
    if alpha: png += chunk(b"tRNS", bytes(alpha))
    step = max(1, len(z) // split)
    for i in range(0, len(z), step): png += chunk(b"IDAT", z[i:i + step])
    png += chunk(b"IEND", b"")
    return png, bytes(expect)

def main():
    rng = random.Random(1)
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "png")
        r = subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(HERE, "host_png"),
                            "-I", os.path.join(HERE, "..", "src"), "-o", exe, os.path.join(HERE, "host_png", "main.c")],
                           capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        cases = []
        for color, depths in ((0, (1, 2, 4, 8, 16)), (2, (8, 16)), (3, (1, 2, 4, 8)), (4, (8, 16)), (6, (8, 16))):
            for depth in depths:
                for comp in ("stored", "fixed", "default", "best"):
                    cases.append((color, depth, comp))
        fails = 0
        for k, (color, depth, comp) in enumerate(cases):
            w, h = rng.randrange(1, 70), rng.randrange(1, 40)
            png, expect = make(w, h, color, depth, rng, comp, 1 + k % 4, trns=(k % 2 == 0))
            path = os.path.join(d, "t.png")
            open(path, "wb").write(png)
            r = subprocess.run([exe, path], capture_output=True)
            ok = r.returncode == 0 and r.stdout == expect
            if not ok:
                fails += 1
                print(f"NG color {color} depth {depth} {comp} {w}x{h}: rc {r.returncode} {r.stderr.decode().strip()}"
                      f" ({len(r.stdout)} of {len(expect)} bytes)")
        # 大きめの1枚（窓 32KB をまたぐ距離の参照）
        png, expect = make(600, 120, 2, 8, rng, "best", 3, False)
        open(os.path.join(d, "big.png"), "wb").write(png)
        r = subprocess.run([exe, os.path.join(d, "big.png")], capture_output=True)
        if r.returncode or r.stdout != expect: fails += 1; print("NG big image", r.stderr.decode().strip())
        # 断る形
        bad = make(8, 8, 2, 8, rng, "default", 1, False)[0]
        il = bytearray(bad); il[28] = 1                     # インターレース
        crc = zlib.crc32(bytes(il[12:29])) & 0xFFFFFFFF; il[29:33] = struct.pack(">I", crc)
        open(os.path.join(d, "il.png"), "wb").write(il)
        r = subprocess.run([exe, os.path.join(d, "il.png")], capture_output=True)
        if r.returncode != 1: fails += 1; print("NG: interlaced was not refused")
        print(f"png: {len(cases) + 2} cases, {fails} failed")
        print("OK" if not fails else "NG")
        sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
