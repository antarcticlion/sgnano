# BG4 + M7 + オブジェクト変形のデモ（2026-12-03、SGX ABI 5.31/5.32）
# 画面モード 8。BG3 = 空、BG2 = 山、BG1 = 雲、BG0 = M7 の 3D 遠近法の床、
# その上に 16x16 の星のオブジェクト（それぞれ中央を軸に回転・拡大）。+/- で 0〜16 個。
#
# キー: b = M7 のアフィン面を BG0→BG1→BG2→BG3、d = 停止/再開、o = wrap/transparent、
#       +/- = オブジェクトの数を増減、q/ESC = 終了
import math

M.lowres_planes = 4
M.mode = 8
lr = M.lowres

# ---- タイル ----
# グリッドの線（色 1）。透過はタイル 512（範囲外 = 全画素透過の速い道）を使う
lr.pattern(0, bytes([1] * 64))
star = bytearray([128] * 256)
for y in range(16):
    for x in range(16):
        if abs(x - 8) <= 1 or abs(y - 8) <= 1:
            star[y * 16 + x] = 1
star[12 * 16 + 12] = 2
lr.pattern(2, star)
sky = bytearray([1] * 64)
sky[11] = 2
sky[37] = 2
sky[46] = 2
lr.pattern(6, sky)
lr.pattern(7, bytes([1] * 64))
lr.pattern(8, bytes([1] * 64))

# ---- パレット ----
lr.palette(0, 0, 0, 0, 0)
lr.palette(0, 1, 0, 200, 220)
lr.palette(0, 2, 30, 90, 220)
lr.palette(1, 0, 0, 0, 0)
lr.palette(1, 1, 40, 60, 200)
lr.palette(1, 2, 255, 255, 255)
lr.palette(2, 1, 110, 50, 200)
lr.palette(2, 2, 200, 150, 255)
lr.palette(3, 1, 245, 250, 255)
lr.palette(4, 0, 0, 0, 0)
lr.palette(4, 1, 255, 220, 48)
lr.palette(4, 2, 255, 120, 60)

# ---- マップ ----
# BG0: 上半分透過、下半分は太いグリッド（升の内側は透過で BG1〜3 が見える）
cell = 8
line = 2
for ty in range(64):
    for tx in range(64):
        if ty >= 30 and (tx % cell < line or ty % cell < line):
            t0 = 0
        else:
            t0 = 512
        lr.map(0, tx, ty, t0, 0)
        on = ty >= 3 and ty <= 6 and ((tx + ty * 3) % 11) < 4
        if on:
            t1 = 8
        else:
            t1 = 512
        lr.map(1, tx, ty, t1, 3)
        lr.map(3, tx, ty, 6, 1)
for tx in range(64):
    top = 28 + (tx * 7) % 5
    for ty in range(64):
        if ty > top:
            t2 = 7
        else:
            t2 = 512
        lr.map(2, tx, ty, t2, 2)

# ---- オブジェクト ----
# 16 個ぶんをあらかじめ作っておき、+/- で n（0〜16）個だけ見せる
n = 3
for i in range(16):
    lr.obj(i, 160, 100, 2, 16, 16, 4, 4)
for i in range(n, 16):
    lr.obj_hide(i)
lr.obj_visible = True

M.text_clear()
M.text_put(1, 0, "XFDEMO(PY) BG4+M7  b:plane d:pause o:over +/-:obj q:quit", M.tattr(15, 0, M.TEXT_BG_TRANSPARENT))

plane = 0
pause = False
over = 0
lr.m7_plane = 0
lr.m7_over = over
angle = 0.0
px = 256.0
py = 260.0
frame = 0

while True:
    k = M.key()
    if k == 113 or k == 27:
        break
    if k == 98:
        plane = (plane + 1) % 4
        lr.m7_plane = plane
    if k == 100:
        pause = not pause
    if k == 111:
        over = 1 - over
        lr.m7_over = over
    if (k == 43 or k == 61 or k == 59) and n < 16:  # + = ; : 増やす
        n += 1
    if (k == 45 or k == 95) and n > 0:  # - _ : 減らす
        n -= 1
        for i in range(n, 16):
            lr.obj_hide(i)

    if not pause:
        frame += 1
        angle += 0.002
        px -= math.sin(angle) * 1.2
        py += math.cos(angle) * 1.2

    ca = math.cos(angle)
    sa = math.sin(angle)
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
    lr.m7_commit()

    for i in range(n):
        ph = i * 6.2831853 / n + frame * 0.018
        x = 160 + int(105.0 * math.cos(ph)) - 8
        y = 120 + int(60.0 * math.sin(ph * 1.3)) - 8
        rot = (frame * 2 + i * 19) % 240
        scale = int(7282.0 * math.sin(frame * 0.02 + i * 0.7))
        lr.obj(i, x, y, 2, 16, 16, 4, 4, False, False, rot, scale)

    if pause:
        st = "STOP"
    else:
        st = "RUN"
    if over == 1:
        ov = "trans"
    else:
        ov = "wrap"
    M.text_put(1, 1, "plane=BG%d %s over=%s obj=%d/16" % (plane, st, ov, n), M.tattr(11, 0, M.TEXT_BG_TRANSPARENT))
    M.vsync()
