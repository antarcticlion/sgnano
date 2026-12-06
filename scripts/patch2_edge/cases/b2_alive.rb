# B-2 survivor (Ruby): writes 60 lines over ~6 seconds
t0 = Machine.ms
n = 0
File.open("A:/p2test/b2_alive.out", "w") do |f|
  60.times do |i|
    f.puts("ALIVE #{i}")
    n += 1
    Machine.vsync(6)
  end
end
puts "[B2-ALIVE-RB] DONE n=#{n} dt=#{Machine.ms - t0}ms"
