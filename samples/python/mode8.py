# 画面モード 8（テキスト + ローレゾ M7 + BG1 スクロール遠景 + OBJ）の見本（2026-11-29、α3。docs/lowres_extended_guide.md）
#
# BG0 のアフィン面を 3D 遠近法フロア（初期値）/ 2D 回転で表示し、
# BG1 にスクロール遠景（空・雲・山）、OBJ に 16x16 の玉 8 個（手前 6・奥 2）を重ねる。
# キー: d = 3D 床 / 2D 回転切替、o = wrap / transparent 切替、m = BGM 一時停止、p = 止める・動かす、q / ESC = 終わり
import math

M.mode = 8
lr = M.lowres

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

lr.clear()
for tx in range(64):
    hm = 1 + ((tx * 3) % 4 if (tx * 3) % 7 < 4 else 6 - (tx * 3) % 7)
    top = 8 - hm
    for ty in range(64):
        lx = tx & 7
        ly = ty & 7
        t0 = 1 if (lx == 0 or ly == 0) else (2 if (2 <= lx <= 6 and 2 <= ly <= 6) else 0)
        lr.map(0, tx, ty, t0, 0)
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
        lr.map(1, tx, ty, t, 4)
lr.map(0, 0, 0, 2, 0)
lr.bg_visible(1, True)
for i in range(8):
    lr.obj(i, 152, 120, 128, 16, 16, 5 + (i & 3), 2 if i < 6 else 1)
lr.obj_visible = True

M.text_clear()
M.text_put(1, 0, "MODE 8  M7+BG1 scroll+OBJ   d:2D/3D  o:wrap/tr  m:BGM  p:pause  q:quit")
M.text_put(1, 1, "sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ", M.tattr(11, 0, M.TEXT_BG_TRANSPARENT))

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
        M.text_put(1, 26, "%-2s  over=%-5s  BGM=SMF  OBJ=8  %s   " % ("3D" if persp else "2D", "trans" if over else "wrap", "PAUSE" if pause else "RUN  "), M.tattr(14, 0, M.TEXT_BG_TRANSPARENT))
    if not pause:
        frame += 1
        angle += 0.008 if persp else 0.014
        if persp:
            ca = math.cos(angle)
            sa = math.sin(angle)
            px -= sa * 1.5
            py += ca * 1.5
            for l in range(240):
                if l < 64:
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
            sx = frame & 511
        lr.m7_commit()
        lr.scroll(1, sx, 0)
        t = frame * 0.04
        for i in range(6):
            ph = t + i * 1.0472
            lr.obj_move(i, 152 + int(116.0 * math.cos(ph)), 132 + int(54.0 * math.sin(ph * 1.3)))
        for j in range(2):
            ph = t * 0.7 + j * 3.1416
            lr.obj_move(6 + j, 152 + int(128.0 * math.sin(ph)), 46 + int(26.0 * math.cos(ph * 1.5)))
    M.vsync()
Sound.stop()
