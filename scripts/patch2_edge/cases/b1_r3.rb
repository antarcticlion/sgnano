$g_cnt = 100
$buf = ""
def calc(x); x + 100; end
200.times do |i|
  $g_cnt = calc($g_cnt)
  $buf = "R3_" * 128 if (i % 10) == 0
  GC.start if (i % 40) == 0
  Machine.vsync(1) if (i % 20) == 0
end
File.open("A:/p2test/b1_r3.out", "w") { |f| f.puts("R3=#{$g_cnt}") }
puts "[B1-R3] DONE #{$g_cnt}"
