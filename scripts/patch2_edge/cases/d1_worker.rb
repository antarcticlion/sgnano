# D-1 worker: increments counter and appends to file every ~100ms
i = 0
t0 = Machine.ms
while (Machine.ms - t0) < 30000
  File.open("A:/p2test/d1_cnt.out", "a") { |f| f.puts(i) }
  i += 1
  Machine.vsync(6)
end
puts "[D1-WORK] natural exit i=#{i}"
