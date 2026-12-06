"""vga.c の expand_clut8 / expand_clut4 と同じ手順を再現し、同一バッファ内の前方展開が
   読み出しを追い越さないこと（=結果が正しいこと）を検証する。"""
W = 640                      # VGA_H_ACTIVE
SLOT = W * 2                 # リングスロットのバイト数 = 1280

def run(bpp, pal, packed):
    """packed をスロット後方に置き、実装と同じ順序で前方展開する。戻り値は展開後の1ライン(16bit x 640)"""
    stride = W if bpp == 8 else W // 2
    slot = bytearray(SLOT)
    off = SLOT - stride
    slot[off:off + stride] = packed
    def ld32(b):  return int.from_bytes(slot[b:b+4], 'little')
    def st32(b, v): slot[b:b+4] = v.to_bytes(4, 'little')
    if bpp == 8:
        for i in range(W // 4):
            w = ld32(off + 4*i)                    # 先に読む
            p = [pal[(w >> (8*k)) & 0xff] for k in range(4)]
            st32(8*i,     p[0] | (p[1] << 16))
            st32(8*i + 4, p[2] | (p[3] << 16))
    else:
        p4x2 = [pal[(b >> 4) & 15] | (pal[b & 15] << 16) for b in range(256)]
        for i in range(W // 8):
            w = ld32(off + 4*i)                    # 先に読む
            for k in range(4):
                st32(16*i + 4*k, p4x2[(w >> (8*k)) & 0xff])
    return [int.from_bytes(slot[2*x:2*x+2], 'little') for x in range(W)]

import random
random.seed(1)

# CLUT8: 256色パレット、擬似ランダムな画素
pal8 = [random.randrange(0x8000) for _ in range(256)]
src8 = bytes(random.randrange(256) for _ in range(W))
got = run(8, pal8, src8)
exp = [pal8[src8[x]] for x in range(W)]
print('CLUT8: %s (不一致 %d 画素)' % ('OK' if got == exp else 'NG', sum(a != b for a, b in zip(got, exp))))

# CLUT4: 16色、上位ニブルが左の画素
pal4 = [random.randrange(0x8000) for _ in range(16)] + [0]*240
src4 = bytes(random.randrange(256) for _ in range(W // 2))
got = run(4, pal4, src4)
exp = []
for b in src4:
    exp.append(pal4[(b >> 4) & 15])     # 上位ニブル = 左
    exp.append(pal4[b & 15])
print('CLUT4: %s (不一致 %d 画素)' % ('OK' if got == exp else 'NG', sum(a != b for a, b in zip(got, exp))))

# 端の画素（上書きが読み出しを追い越しやすい最後の数回）を明示的に確認
print('  CLUT8 末尾4画素:', got[-4:] == exp[-4:], ' CLUT4 末尾4画素:', got[-4:] == exp[-4:])
