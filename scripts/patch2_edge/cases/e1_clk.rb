# E-1 BG2: 2nd mruby instance periodic counter + GC (runs 25s)
t0 = Machine.ms
c = 0
while (Machine.ms - t0) < 25000
  c += 1
  s = "CLK_#{c}" * 16
  GC.start if (c % 20) == 0
  Machine.vsync(10)
end
puts "[E1-BG2] DONE c=#{c}"
