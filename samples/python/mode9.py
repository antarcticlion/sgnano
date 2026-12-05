# 画面モード 9（ローレゾ M7 + BG1 文字 + BG2 スクロール遠景 + OBJ）の見本（2026-11-29、α3。docs/lowres_extended_guide.md）
#
# BG 3 面構成: BG0=M7 アフィン面（初期値 3D）、BG1=8x8 固定文字、BG2=スクロール遠景（空・雲・山）、OBJ=16x16 玉 8 個。
# キー: d = 3D 床 / 2D 回転切替、o = wrap / transparent 切替、m = BGM 一時停止、p = 止める・動かす、q / ESC = 終わり
import math

M.lowres_planes = 3
M.mode = 9
lr = M.lowres

FONT8 = (
    "00000000000000003030302020002000505000000000000050f8505050f850002078a07028f0200000c8d02058980000"
    "60a040a0a890780020200000000000003040404040403000601010101010600020a8702070a82000002020f820200000"
    "0000000000101020000000f80000000000000000000010000008102040800000708898a8c8887000206020202020f800"
    "708808708080f800708808700888700030509090f8101000f88080f008887000708880f088887000f808102020202000"
    "708888708888700070888878088870000030300000303000003030000030306010204080402010000000f800f8000000"
    "402010081020400070880830200030007088a8a8b8807800708888f888888800f08888f08888f0007088808080887000"
    "f08888888888f000f88080f08080f800f88080f080808000708880b888887800888888f8888888007020202020207000"
    "08080808088870008890a0c0a0908800808080808080f80088d8a8888888880088c8c8a8989888007088888888887000"
    "f08888f08080800070888888a8906800f08888f0888888007088807008887000f8202020202020008888888888887000"
    "888888505020200088888888a8d8880088885020508888008888502020202000f80810204080f8007040404040407000"
    "888850f820f8200070101010101070002050880000000000000000000000f80080402000000000000000689888887800"
    "8080f0888888f0000000708880887000080878888888780000007088f8807800102020f82020200000007888887808f0"
    "808080f08888880020002020202020000800080808080870808890a0e090880020202020202030000000f0a8a8a8a800"
    "0000f08888888800000070888888700000b0c88888f0808000788888780808060000b8c080808000000078807008f000"
    "2020f82020202000000088888888780000008888885020000000a8a8a8a85800000088502050880000888888780808f0"
    "0000f8102040f80018202040202018002020200020202000c02020102020c000000040a810000000"
)

lr.pattern(0, bytes([1 if ((x // 4 + y // 4) & 1) == 0 else 2 for y in range(8) for x in range(8)]))
lr.pattern(1, bytes([4 if (x == 0 or y == 0 or x == 7 or y == 7) else 3 for y in range(8) for x in range(8)]))
lr.pattern(2, bytes([128] * 64))
sky_s = bytearray([1] * 64)
sky_s[10] = 8
sky_s[46] = 8
lr.pattern(3, sky_s)
lr.pattern(4, bytes([2 if i < 32 else 3 for i in range(64)]))
lr.pattern(5, bytes([4] * 64))
lr.pattern(6, bytes([5 if ((i % 8 - 4) ** 2 + (i // 8 - 4) ** 2 * 2 <= 12) else 3 for i in range(64)]))
lr.pattern(7, bytes([(6 if x == 7 - y else 7) if x >= 7 - y else 4 for y in range(8) for x in range(8)]))
lr.pattern(8, bytes([(6 if x == y else 7) if x <= y else 4 for y in range(8) for x in range(8)]))
lr.pattern(9, bytes([6 if ((x + y) & 3) == 0 else 7 for y in range(8) for x in range(8)]))
lr.pattern(10, bytes([10 if ((x + y) & 7) < 2 else 9 for y in range(8) for x in range(8)]))
lr.pattern(11, bytes([12 if ((x + 8 - y) & 7) < 2 else 11 for y in range(8) for x in range(8)]))
for ci in range(95):
    buf = bytearray(64)
    for y in range(8):
        idx = (ci * 8 + y) * 2
        r = int(FONT8[idx:idx + 2], 16)
        for x in range(8):
            if r & (0x80 >> x):
                buf[y * 8 + x] = 127
    lr.pattern(0x20 + ci, buf)
sp = bytearray(16 * 16)
for y in range(16):
    for x in range(16):
        dx = x - 8
        dy = y - 8
        if dx * dx + dy * dy >= 56:
            sp[y * 16 + x] = 128
        else:
            hd = (x - 5) * (x - 5) + (y - 5) * (y - 5)
            c = 127 - hd * 2
            sp[y * 16 + x] = 24 if c < 24 else c
lr.pattern(128, sp)

lr.palette(0, 0, 0, 0, 0)
lr.palette(0, 1, 255, 220, 48)
lr.palette(0, 2, 28, 92, 224)
lr.palette(0, 3, 216, 56, 56)
lr.palette(0, 4, 248, 248, 248)
for p, r, g, b in ((1, 255, 255, 255), (2, 96, 232, 255), (3, 255, 232, 64)):
    lr.palette(p, 0, 12, 18, 44)
    lr.palette(p, 127, r, g, b)
for i, r, g, b in (
    (0, 8, 12, 32), (1, 10, 18, 52), (2, 24, 56, 136), (3, 52, 112, 196),
    (4, 128, 188, 240), (5, 244, 248, 255), (6, 72, 108, 160), (7, 40, 64, 116), (8, 255, 248, 180),
    (9, 16, 72, 92), (10, 56, 212, 196), (11, 76, 36, 128), (12, 216, 96, 224),
):
    lr.palette(4, i, r, g, b)
for k, (br, bg, bb) in enumerate(((255, 72, 72), (72, 248, 112), (72, 224, 255), (255, 224, 56))):
    for c in range(128):
        hi = (c - 100) * 6 if c > 100 else 0
        lr.palette(5 + k, c, min(br * c // 127 + hi, 255), min(bg * c // 127 + hi, 255), min(bb * c // 127 + hi, 255))

def bg1_puts(tx, ty, s, pal):
    for i, ch in enumerate(s):
        if tx + i >= 40:
            break
        b = ord(ch)
        lr.map(1, tx + i, ty, b if 0x20 <= b <= 0x7E else 0x20, pal)

lr.clear()
for tx in range(64):
    hm = 1 + ((tx * 3) % 4 if (tx * 3) % 7 < 4 else 6 - (tx * 3) % 7)
    top = 8 - hm
    for ty in range(64):
        lx = tx & 7
        ly = ty & 7
        t0 = 1 if (lx == 0 or ly == 0) else (2 if (2 <= lx <= 6 and 2 <= ly <= 6) else 0)
        lr.map(0, tx, ty, t0, 0)
        lr.map(1, tx, ty, 2, 0)
        if ty <= 2:
            t = 3
        elif ty <= 4:
            t = 6 if ((tx % 9 == 2 and ty == 3) or (tx % 11 == 6 and ty == 4)) else 4
        elif ty < top:
            t = 5
        elif ty == top:
            t = 8 if (tx & 1) else 7
        elif ty < 8:
            t = 9
        else:
            t = 10 if (((tx >> 1) + (ty >> 1)) & 1) else 11
        lr.map(2, tx, ty, t, 4)
lr.map(0, 0, 0, 2, 0)
bg1_puts(0, 0,  " MODE 9 M7+BG1 TXT+BG2 SCR+OBJ (PY)     ", 1)
bg1_puts(0, 1,  " d:2D/3D o:WRAP/TR m:BGM p:PAUSE q:QUIT ", 2)
bg1_puts(0, 29, " ABCabc0123456789 !@#$%^&*()_+-= []{}   ", 2)
lr.bg_visible(1, True)
lr.bg_visible(2, True)
for i in range(8):
    lr.obj(i, 152, 120, 128, 16, 16, 5 + (i & 3), 3 if i < 6 else 1)
lr.obj_visible = True

for _s in ("WTF4CH.mid", "S:/testapp/WTF4CH.mid"):
    if File.exist(_s):
        Sound.play(_s, True)
        break

persp = True
pause = False
over = 0
lr.m7_over = over
angle = 0.0
px = 256.0
py = 256.0
frame = 0
dirty = True

while True:
    k = M.key()
    if k == ord("q") or k == 27:
        break
    if k == ord("p"):
        pause = not pause
        dirty = True
    if k == ord("d"):
        persp = not persp
        dirty = True
    if k == ord("m") and Sound.playing():
        if Sound.paused():
            Sound.resume()
        else:
            Sound.pause()
        dirty = True
    if k == ord("o"):
        over = 1 - over
        lr.m7_over = over
        dirty = True
    if dirty:
        dirty = False
        bg1_puts(0, 28, " %-2s  over=%-5s  BGM=SMF  OBJ=8  %s   " % ("3D" if persp else "2D", "trans" if over else "wrap", "PAUSE" if pause else "RUN  "), 3)
    if not pause:
        frame += 1
        angle += 0.008 if persp else 0.014
        if persp:
            ca = math.cos(angle)
            sa = math.sin(angle)
            px -= sa * 1.5
            py += ca * 1.5
            for l in range(240):
                if l < 64 or l >= 224:
                    lr.m7_line(l, 0, 0, 0, 0)
                else:
                    z = (48.0 * 140.0) / (l - 56)
                    step = z / 140.0
                    du = ca * step
                    dv = sa * step
                    u0 = (px - sa * z) - du * 160.0
                    v0 = (py + ca * z) - dv * 160.0
                    lr.m7_line(l, int(u0 * 256.0), int(v0 * 256.0), int(du * 256.0), int(dv * 256.0))
            sx = (int(angle * 162.9747) + (frame >> 1)) & 511
        else:
            scale = 0.75 + 0.25 * math.sin(angle * 0.7)
            c = int(math.cos(angle) * 256.0 / scale)
            s = int(math.sin(angle) * 256.0 / scale)
            lr.m7_set(c, -s, s, c, 160, 120, 0, 0)
            for l in range(16):
                lr.m7_line(l, 0, 0, 0, 0)
            for l in range(224, 240):
                lr.m7_line(l, 0, 0, 0, 0)
            sx = frame & 511
        lr.m7_commit()
        lr.scroll(2, sx, 0)
        t = frame * 0.04
        for i in range(6):
            ph = t + i * 1.0472
            lr.obj_move(i, 152 + int(116.0 * math.cos(ph)), 132 + int(54.0 * math.sin(ph * 1.3)))
        for j in range(2):
            ph = t * 0.7 + j * 3.1416
            lr.obj_move(6 + j, 152 + int(128.0 * math.sin(ph)), 46 + int(26.0 * math.cos(ph * 1.5)))
    M.vsync()
Sound.stop()
