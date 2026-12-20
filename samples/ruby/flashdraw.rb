# 表示したまま S: へ書いて、表示の乱れを数える（モードごと）
M = Machine
P = "S:/SystemLogs/m8w.tmp"
[5, 8, 9].each do |mode|
  M.lowres_planes = 2
  M.mode = mode
  lr = M.lowres
  lr.clear
  4.times { |k| lr.pattern(k, Array.new(64) { |i| ((i + i / 8 + k) & 3) < 2 ? 128 : 20 + i }) }
  128.times { |c| lr.palette(0, c, c * 2, 255 - c * 2, 128) }
  2.times { |p| 64.times { |y| 64.times { |x| lr.map(p, x, y, (x * 7 + y + p) & 3) } } }
  lr.pattern(128, Array.new(256) { |i| 60 + (i & 31) })
  8.times { |i| lr.obj(i, 10 + i * 38, 100, 128, 16, 16) }
  if mode >= 8
    lr.m7_set(222, -128, 128, 222, 160, 120, 0, 0)
    lr.m7_commit
  end
  M.vsync(30)
  a = M.video_info
  4.times { |n| File.write(P, (n.to_s + mode.to_s) * 1500); M.vsync(5) }
  b = M.video_info
  STDOUT.puts "M8W mode=#{mode} underrun=+#{b[:underrun] - a[:underrun]} fifo_stall=+#{b[:fifo_stall] - a[:fifo_stall]} recover=+#{b[:recover] - a[:recover]} pair=#{b[:pair_max]}"
end
File.delete(P)
puts "M8W end"
