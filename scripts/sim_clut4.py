"""testpattern.c の CLUT4 生成 と vga.c の expand_clut4 を通しで再現し、画面を文字で描く。"""
W, H = 640, 480
def RGB(r,g,b):                       # ネイティブ形式（2026-10-03 の基板: R が下位、B が上位）
    return (r&31)|((g&31)<<5)|((b&31)<<10)

bars = [(31,31,31),(31,31,0),(0,31,31),(0,31,0),(31,0,31),(31,0,0),(0,0,31),(0,0,0)]
pal = [RGB(*c) for c in bars] + [RGB(i*31//7, i*31//7, i*31//7) for i in range(8)]
assert len(pal) == 16

def pat_index(x, y):
    if y == 0 or y == H-1: return 0
    if x == 0 or x == W-1: return 0
    if y < H//2: return x // (W//8)
    return x // (W//16)

def render_line(y):                   # testpattern.c の CLUT4 パッキング
    lb = bytearray(W//2)
    for x in range(0, W, 2):
        lb[x//2] = ((pat_index(x,y) << 4) | (pat_index(x+1,y) & 15)) & 0xff
    return bytes(lb)

def expand(packed):                   # vga.c の expand_clut4（スロット内前方展開）
    slot = bytearray(W*2)
    slot[960:960+len(packed)] = packed
    p4x2 = [pal[(b>>4)&15] | (pal[b&15]<<16) for b in range(256)]
    for i in range(W//8):
        w = int.from_bytes(slot[960+4*i:964+4*i], 'little')
        for k in range(4):
            slot[16*i+4*k:16*i+4*k+4] = p4x2[(w>>(8*k))&0xff].to_bytes(4,'little')
    return [int.from_bytes(slot[2*x:2*x+2],'little') for x in range(W)]

sym = {}
for i,c in enumerate(pal): sym.setdefault(c, '0123456789abcdef'[i])
print('パレット(ネイティブ16進):', ' '.join('%04x'%c for c in pal))
print()
for y in (0, 1, 120, 239, 240, 300, 479):
    line = expand(render_line(y))
    s = ''.join(sym.get(c, '?') for c in line)
    # 40文字ごとに圧縮表示
    print('y=%3d: %s' % (y, ''.join(s[i] for i in range(0, W, 16))))
print()
print('凡例: 0=白 1=黄 2=シアン 3=緑 4=マゼンタ 5=赤 6=青 7=黒 8..f=グレー階調')
