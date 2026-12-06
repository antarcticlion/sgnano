# C-1 / C-2: Mode 5 heavy BG 2-plane scroll + 8 overlapping sprites
M = Machine
M.mode = 5
lr = M.lowres
pat = ([0x12, 0x34, 0x56, 0x78] * 32).pack("C*")
lr.pattern(1, pat)
lr.fill_map(0, 1)
lr.fill_map(1, 1)
lr.bg_visible(0, true)
lr.bg_visible(1, true)
lr.obj_visible = true
# obj(id, x, y, w, h, tile)
8.times { |i| lr.obj(i, 100 + i * 4, 80, 16, 16, 1) }
t0 = M.ms
f = 0
while (M.ms - t0) < 4000
  lr.scroll(0, f * 2, f)
  lr.scroll(1, -f, f * 2)
  8.times { |i| lr.obj_move(i, 80 + ((f + i * 6) % 120), 80) }
  M.vsync(1)
  f += 1
end
M.mode = 1
M.vsync(2)
puts "[C1/C2] DONE frames=#{f}"
