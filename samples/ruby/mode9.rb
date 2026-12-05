# 画面モード 9（ローレゾ M7 + BG1 文字 + BG2 スクロール遠景 + OBJ）の見本（2026-11-29、α3。docs/lowres_extended_guide.md）
#
# BG 3 面構成: BG0=M7 アフィン面（初期値 3D）、BG1=8x8 固定文字、BG2=スクロール遠景（空・雲・山）、OBJ=16x16 玉 8 個。
# キー: d = 3D 床 / 2D 回転切替、o = wrap / transparent 切替、m = BGM 一時停止、p = 止める・動かす、q / ESC = 終わり
M = Machine
M.lowres_planes = 3
M.mode = 9
lr = M.lowres

FONT8 =
  "00000000000000003030302020002000505000000000000050f8505050f850002078a07028f0200000c8d02058980000" \
  "60a040a0a890780020200000000000003040404040403000601010101010600020a8702070a82000002020f820200000" \
  "0000000000101020000000f80000000000000000000010000008102040800000708898a8c8887000206020202020f800" \
  "708808708080f800708808700888700030509090f8101000f88080f008887000708880f088887000f808102020202000" \
  "708888708888700070888878088870000030300000303000003030000030306010204080402010000000f800f8000000" \
  "402010081020400070880830200030007088a8a8b8807800708888f888888800f08888f08888f0007088808080887000" \
  "f08888888888f000f88080f08080f800f88080f080808000708880b888887800888888f8888888007020202020207000" \
  "08080808088870008890a0c0a0908800808080808080f80088d8a8888888880088c8c8a8989888007088888888887000" \
  "f08888f08080800070888888a8906800f08888f0888888007088807008887000f8202020202020008888888888887000" \
  "888888505020200088888888a8d8880088885020508888008888502020202000f80810204080f8007040404040407000" \
  "888850f820f8200070101010101070002050880000000000000000000000f80080402000000000000000689888887800" \
  "8080f0888888f0000000708880887000080878888888780000007088f8807800102020f82020200000007888887808f0" \
  "808080f08888880020002020202020000800080808080870808890a0e090880020202020202030000000f0a8a8a8a800" \
  "0000f08888888800000070888888700000b0c88888f0808000788888780808060000b8c080808000000078807008f000" \
  "2020f82020202000000088888888780000008888885020000000a8a8a8a85800000088502050880000888888780808f0" \
  "0000f8102040f80018202040202018002020200020202000c02020102020c000000040a810000000"

lr.pattern(0, Array.new(64) { |i| ((i % 8) / 4 + (i / 8) / 4).even? ? 1 : 2 })
lr.pattern(1, Array.new(64) { |i| x = i % 8; y = i / 8; (x == 0 || y == 0 || x == 7 || y == 7) ? 4 : 3 })
lr.pattern(2, [128] * 64)
sky_s = Array.new(64, 1); sky_s[10] = 8; sky_s[46] = 8
lr.pattern(3, sky_s)
lr.pattern(4, Array.new(64) { |i| i < 32 ? 2 : 3 })
lr.pattern(5, [4] * 64)
lr.pattern(6, Array.new(64) { |i| dx = i % 8 - 4; dy = i / 8 - 4; (dx * dx + dy * dy * 2 <= 12) ? 5 : 3 })
lr.pattern(7, Array.new(64) { |i| x = i % 8; y = i / 8; x >= 7 - y ? (x == 7 - y ? 6 : 7) : 4 })
lr.pattern(8, Array.new(64) { |i| x = i % 8; y = i / 8; x <= y ? (x == y ? 6 : 7) : 4 })
lr.pattern(9, Array.new(64) { |i| ((i % 8 + i / 8) & 3) == 0 ? 6 : 7 })
lr.pattern(10, Array.new(64) { |i| ((i % 8 + i / 8) & 7) < 2 ? 10 : 9 })
lr.pattern(11, Array.new(64) { |i| ((i % 8 + 8 - i / 8) & 7) < 2 ? 12 : 11 })
95.times do |ci|
  buf = Array.new(64, 0)
  8.times do |y|
    r = FONT8[(ci * 8 + y) * 2, 2].to_i(16)
    8.times { |x| buf[y * 8 + x] = 127 if (r & (0x80 >> x)) != 0 }
  end
  lr.pattern(0x20 + ci, buf)
end
lr.pattern(128, Array.new(16 * 16) { |i|
  x = i % 16; y = i / 16; dx = x - 8; dy = y - 8
  if dx * dx + dy * dy >= 56
    128
  else
    hd = (x - 5) * (x - 5) + (y - 5) * (y - 5)
    c = 127 - hd * 2
    c < 24 ? 24 : c
  end
})

lr.palette(0, 0, 0, 0, 0)
lr.palette(0, 1, 255, 220, 48)
lr.palette(0, 2, 28, 92, 224)
lr.palette(0, 3, 216, 56, 56)
lr.palette(0, 4, 248, 248, 248)
[[1, 255, 255, 255], [2, 96, 232, 255], [3, 255, 232, 64]].each do |p, r, g, b|
  lr.palette(p, 0, 12, 18, 44)
  lr.palette(p, 127, r, g, b)
end
[[0, 8, 12, 32], [1, 10, 18, 52], [2, 24, 56, 136], [3, 52, 112, 196],
 [4, 128, 188, 240], [5, 244, 248, 255], [6, 72, 108, 160], [7, 40, 64, 116], [8, 255, 248, 180],
 [9, 16, 72, 92], [10, 56, 212, 196], [11, 76, 36, 128], [12, 216, 96, 224]].each do |i, r, g, b|
  lr.palette(4, i, r, g, b)
end
[[255, 72, 72], [72, 248, 112], [72, 224, 255], [255, 224, 56]].each_with_index do |rgb, k|
  128.times do |c|
    hi = c > 100 ? (c - 100) * 6 : 0
    r = [rgb[0] * c / 127 + hi, 255].min
    g = [rgb[1] * c / 127 + hi, 255].min
    b = [rgb[2] * c / 127 + hi, 255].min
    lr.palette(5 + k, c, r, g, b)
  end
end

def bg1_puts(lr, tx, ty, str, pal)
  str.bytes.each_with_index do |b, i|
    break if tx + i >= 40
    lr.map(1, tx + i, ty, (b >= 0x20 && b <= 0x7e) ? b : 0x20, pal)
  end
end

lr.clear
64.times do |tx|
  hm = 1 + ((tx * 3) % 7 < 4 ? (tx * 3) % 4 : 6 - (tx * 3) % 7)
  top = 8 - hm
  64.times do |ty|
    lx = tx & 7; ly = ty & 7
    t0 = (lx == 0 || ly == 0) ? 1 : (lx >= 2 && lx <= 6 && ly >= 2 && ly <= 6) ? 2 : 0
    lr.map(0, tx, ty, t0, 0)
    lr.map(1, tx, ty, 2, 0)
    t = if ty <= 2 then 3
        elsif ty <= 4 then ((tx % 9 == 2 && ty == 3) || (tx % 11 == 6 && ty == 4)) ? 6 : 4
        elsif ty < top then 5
        elsif ty == top then tx.odd? ? 8 : 7
        elsif ty < 8 then 9
        else (((tx >> 1) + (ty >> 1)) & 1) == 1 ? 10 : 11
        end
    lr.map(2, tx, ty, t, 4)
  end
end
lr.map(0, 0, 0, 2, 0)
bg1_puts(lr, 0, 0,  " MODE 9 M7+BG1 TXT+BG2 SCR+OBJ (RB)     ", 1)
bg1_puts(lr, 0, 1,  " d:2D/3D o:WRAP/TR m:BGM p:PAUSE q:QUIT ", 2)
bg1_puts(lr, 0, 29, " ABCabc0123456789 !@#$%^&*()_+-= []{}   ", 2)
lr.bg_visible(1, true)
lr.bg_visible(2, true)
8.times { |i| lr.obj(i, 152, 120, 128, 16, 16, 5 + (i & 3), i < 6 ? 3 : 1) }
lr.obj_visible = true

song = ["WTF4CH.mid", "S:/testapp/WTF4CH.mid"].find { |p| File.exist?(p) }
Sound.play(song, true) if song

persp = true
pause = false
over = 0
lr.m7_over = over
angle = 0.0
px = 256.0
py = 256.0
frame = 0
dirty = true

loop do
  k = M.key || -1
  break if k == 113 || k == 27
  if k == 112; pause = !pause; dirty = true; end
  if k == 100; persp = !persp; dirty = true; end
  if k == 109 && Sound.playing?
    Sound.paused? ? Sound.resume : Sound.pause
    dirty = true
  end
  if k == 111
    over = 1 - over
    lr.m7_over = over
    dirty = true
  end
  if dirty
    dirty = false
    bg1_puts(lr, 0, 28, format(" %-2s  over=%-5s  BGM=SMF  OBJ=8  %s   ", persp ? "3D" : "2D", over == 1 ? "trans" : "wrap", pause ? "PAUSE" : "RUN  "), 3)
  end
  unless pause
    frame += 1
    angle += persp ? 0.008 : 0.014
    if persp
      ca = Math.cos(angle)
      sa = Math.sin(angle)
      px -= sa * 1.5
      py += ca * 1.5
      240.times do |l|
        if l < 64 || l >= 224
          lr.m7_line(l, 0, 0, 0, 0)
        else
          z = (48.0 * 140.0) / (l - 56)
          step = z / 140.0
          du = ca * step
          dv = sa * step
          u0 = (px - sa * z) - du * 160.0
          v0 = (py + ca * z) - dv * 160.0
          lr.m7_line(l, (u0 * 256.0).to_i, (v0 * 256.0).to_i, (du * 256.0).to_i, (dv * 256.0).to_i)
        end
      end
      sx = ((angle * 162.9747).to_i + frame / 2) & 511
    else
      scale = 0.75 + 0.25 * Math.sin(angle * 0.7)
      c = (Math.cos(angle) * 256.0 / scale).to_i
      s = (Math.sin(angle) * 256.0 / scale).to_i
      lr.m7_set(c, -s, s, c, 160, 120, 0, 0)
      16.times { |l| lr.m7_line(l, 0, 0, 0, 0) }
      (224..239).each { |l| lr.m7_line(l, 0, 0, 0, 0) }
      sx = frame & 511
    end
    lr.m7_commit
    lr.scroll(2, sx, 0)
    t = frame * 0.04
    6.times do |i|
      ph = t + i * 1.0472
      lr.obj_move(i, 152 + (116.0 * Math.cos(ph)).to_i, 132 + (54.0 * Math.sin(ph * 1.3)).to_i)
    end
    2.times do |j|
      ph = t * 0.7 + j * 3.1416
      lr.obj_move(6 + j, 152 + (128.0 * Math.sin(ph)).to_i, 46 + (26.0 * Math.cos(ph * 1.5)).to_i)
    end
  end
  M.vsync
end
Sound.stop
