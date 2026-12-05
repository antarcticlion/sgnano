# ローレゾ面の BG 4 面・オブジェクトの優先度 5 段階のデモ（2026-11-29、α3。apps/lr4demo の Ruby 版）
#
# Machine.lowres_planes = 4 にしてから画面モード 5 にすると、BG を 4 面で開く。
#   BG3（いちばん奥）: 空の帯。10 列ごとのすき間から、その奥の優先度 0 の玉が見える
#   BG2: 山（r でラスタの波）  BG1: 丘  BG0（いちばん手前）: 柵
# 4 面を違う速さで横に流し、優先度 0〜4 の玉を 1 つずつ左右に動かす。
# 手前から: 優先度 4 > BG0 > 優先度 3 > BG1 > 優先度 2 > BG2 > 優先度 1 > BG3 > 優先度 0
# キー: 1〜4 = BG0〜BG3 の表示、r = BG2 のラスタの波、p = 止める・動かす、q / ESC = 終わり
M = Machine
M.lowres_planes = 4
M.mode = 5
lr = M.lowres
raise "the lowres plane did not open with 4 BG planes" if lr.planes < 4

T_EMPTY = 0; T_MTN = 2; T_MTN_L = 3; T_MTN_R = 4; T_HILL = 5; T_HILL_TOP = 6; T_POST = 7; T_RAIL = 8
T_SKY0 = 10; T_BALL = 32

def ramp(lr, pal, r, g, b)
  128.times { |c| lr.palette(pal, c, r * 255 / 31 * c / 127, g * 255 / 31 * c / 127, b * 255 / 31 * c / 127) }
end

lr.clear
lr.pattern(T_EMPTY, [128] * 64)
lr.pattern(T_MTN, [70] * 64)
lr.pattern(T_MTN_L, Array.new(64) { |i| (i % 8) >= 7 - i / 8 ? 90 : 128 })
lr.pattern(T_MTN_R, Array.new(64) { |i| (i % 8) <= i / 8 ? 90 : 128 })
lr.pattern(T_HILL, [60] * 64)
lr.pattern(T_HILL_TOP, Array.new(64) { |i| i / 8 < 3 ? ((i * 7) % 5 == 0 ? 110 : 128) : 110 - (i / 8) * 4 })
lr.pattern(T_POST, Array.new(64) { |i| x = i % 8; (x == 3 || x == 4) ? 100 - x * 6 : 128 })
lr.pattern(T_RAIL, Array.new(64) { |i| y = i / 8; (y == 2 || y == 3) ? 90 : 128 })
8.times { |k| lr.pattern(T_SKY0 + k, [30 + k * 12] * 64) }
lr.pattern(T_BALL, Array.new(32 * 32) { |i|
  x = i % 32 - 16; y = i / 32 - 16; d = x * x + y * y
  d >= 256 ? 128 : 127 - d * 100 / 256
})
ramp(lr, 0, 31, 31, 31); ramp(lr, 1, 12, 20, 31); ramp(lr, 2, 22, 18, 28); ramp(lr, 3, 10, 28, 12); ramp(lr, 4, 28, 18, 8)
[[31, 31, 31], [31, 10, 10], [31, 24, 4], [8, 31, 12], [10, 16, 31]].each_with_index { |c, i| ramp(lr, 5 + i, c[0], c[1], c[2]) }

# マップ（見えている 30 行だけ。ほかの行はタイル 0 = 透過のまま）
puts "lowres4: making the maps..."
64.times do |tx|
  hm = 10 + (4 * Math.sin(2 * Math::PI * tx / 21.0)).to_i
  hh = 6 + (2 * Math.sin(2 * Math::PI * tx / 13.0 + 1.0)).to_i
  30.times do |row|
    lr.map(3, tx, row, tx % 10 == 9 ? T_EMPTY : T_SKY0 + row * 8 / 30, 1)
    top = 30 - hm
    lr.map(2, tx, row, row > top ? T_MTN : row == top ? (tx.odd? ? T_MTN_R : T_MTN_L) : T_EMPTY, 2)
    ht = 30 - hh
    lr.map(1, tx, row, row > ht ? T_HILL : row == ht ? T_HILL_TOP : T_EMPTY, 3)
    lr.map(0, tx, row, (row >= 23 && tx % 6 == 0) ? T_POST : (row == 24 || row == 27) ? T_RAIL : T_EMPTY, 4)
  end
end

WAVE = Array.new(256) { |i| (128 + 6 * Math.sin(2 * Math::PI * i / 64.0)).to_i }.pack("C*")
on = [true, true, true, true]
raster = false
pause = false
sx = [0, 0, 0, 0]
frame = 0
phase = 0
t = 0.0
M.text_clear
M.text_put(1, 0, "LOWRES4  BG 4 planes / priorities 0-4   1-4: BG  r: raster  p: pause  q: quit")
5.times { |pri| lr.obj(pri, 0, 40 + pri * 36, T_BALL, 32, 32, 5 + pri, pri) }
lr.obj_visible = true
loop do
  k = M.key || -1
  break if k == 113 || k == 27
  on[k - 49] = !on[k - 49] if k >= 49 && k <= 52
  pause = !pause if k == 112
  if k == 114
    raster = !raster
    lr.raster_clear unless raster
  end
  unless pause
    frame += 1
    t += 1.0 / 60
    sx[0] = (sx[0] + 2) & 511
    sx[1] = (sx[1] + 1) & 511
    sx[2] = (sx[2] + 1) & 511 if frame.even?
    sx[3] = (sx[3] + 1) & 511 if frame % 4 == 0
    5.times { |pri| lr.obj_move(pri, 144 + (140 * Math.sin(t * (0.6 + pri * 0.13) + pri)).to_i, 40 + pri * 36) }
  end
  4.times do |p|
    lr.scroll(p, sx[p], 0)
    lr.bg_visible(p, on[p])
  end
  if raster
    lr.raster_wave(2, WAVE, phase)
    phase = (phase + 1) & 255
  end
  M.text_put(0, 27, " BG0:#{on[0] ? 'on ' : 'off'} BG1:#{on[1] ? 'on ' : 'off'} BG2:#{on[2] ? 'on ' : 'off'} BG3:#{on[3] ? 'on ' : 'off'}  raster:#{raster ? 'on ' : 'off'}  #{pause ? 'pause' : '     '}")
  M.vsync
end
lr.clear
M.mode = 1
puts "lowres4: bye"
