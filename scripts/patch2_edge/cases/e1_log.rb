# E-1 BG1: periodic timer sampling + USB log append (runs 25s)
t0 = Machine.ms
n = 0
File.open("A:/p2test/e1_log.out", "w") do |f|
  while (Machine.ms - t0) < 25000
    f.puts("t=#{Machine.ms - t0} n=#{n}")
    n += 1
    Machine.vsync(15)
  end
end
puts "[E1-BG1] DONE n=#{n}"
