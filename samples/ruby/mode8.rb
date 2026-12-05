# 画面モード 8（テキスト + ローレゾ M7 + BG1 スクロール遠景 + OBJ）の見本（2026-11-29、α3。docs/lowres_extended_guide.md）
#
# BG0 のアフィン面を 3D 遠近法フロア（初期値）/ 2D 回転で表示し、
# BG1 にスクロール遠景（空・雲・山）、OBJ に 16x16 の玉 8 個（手前 6・奥 2）を重ねる。
# キー: d = 3D 床 / 2D 回転切替、o = wrap / transparent 切替、m = BGM 一時停止、p = 止める・動かす、q / ESC = 終わり
M = Machine
M.mode = 8
lr = M.lowres

# タイル 0: 市松、1: 枠付きブロック、2: 透過
lr.pattern(0, Array.new(64) { |i| ((i % 8) / 4 + (i / 8) / 4).even? ? 1 : 2 })
lr.pattern(1, Array.new(64) { |i| x = i % 8; y = i / 8; (x == 0 || y == 0 || x == 7 || y == 7) ? 4 : 3 })
lr.pattern(2, [128] * 64)
# タイル 3..9: スクロール遠景（空・星・雲・山）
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
# タイル 128..131: 16x16 オブジェクト（光る玉）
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

lr.clear
64.times do |tx|
  hm = 1 + ((tx * 3) % 7 < 4 ? (tx * 3) % 4 : 6 - (tx * 3) % 7)
  top = 8 - hm
  64.times do |ty|
    lx = tx & 7; ly = ty & 7
    t0 = (lx == 0 || ly == 0) ? 1 : (lx >= 2 && lx <= 6 && ly >= 2 && ly <= 6) ? 2 : 0
    lr.map(0, tx, ty, t0, 0)
    t = if ty <= 2 then 3
        elsif ty <= 4 then ((tx % 9 == 2 && ty == 3) || (tx % 11 == 6 && ty == 4)) ? 6 : 4
        elsif ty < top then 5
        elsif ty == top then tx.odd? ? 8 : 7
        elsif ty < 8 then 9
        else (((tx >> 1) + (ty >> 1)) & 1) == 1 ? 10 : 11
        end
    lr.map(1, tx, ty, t, 4)
  end
end
lr.map(0, 0, 0, 2, 0)
lr.bg_visible(1, true)
8.times { |i| lr.obj(i, 152, 120, 128, 16, 16, 5 + (i & 3), i < 6 ? 2 : 1) }
lr.obj_visible = true

M.text_clear
M.text_put(1, 0, "MODE 8  M7+BG1 scroll+OBJ   d:2D/3D  o:wrap/tr  m:BGM  p:pause  q:quit")
M.text_put(1, 1, "sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ", M.tattr(11, 0, M::TEXT_BG_TRANSPARENT))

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
    M.text_put(1, 26, format("%-2s  over=%-5s  BGM=SMF  OBJ=8  %s   ", persp ? "3D" : "2D", over == 1 ? "trans" : "wrap", pause ? "PAUSE" : "RUN  "), M.tattr(14, 0, M::TEXT_BG_TRANSPARENT))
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
        if l < 64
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
      sx = frame & 511
    end
    lr.m7_commit
    lr.scroll(1, sx, 0)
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
