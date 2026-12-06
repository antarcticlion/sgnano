$g_cnt = 1
$buf = ""
def calc(x); x + 1; end
200.times do |i|
  $g_cnt = calc($g_cnt)
  $buf = "R1_" * 128 if (i % 10) == 0
  GC.start if (i % 40) == 0
  Machine.vsync(1) if (i % 20) == 0
end
File.open("A:/p2test/b1_r1.out", "w") { |f| f.puts("R1=#{$g_cnt}") }
puts "[B1-R1] DONE #{$g_cnt}"
