# 全体の音量（Sound.master）だけを変えて WTF4CH.mid を鳴らし、ベースの左のプチプチを聴き比べる（2026-11-07）。
# mode3.sgx（testapp）は master を変えずに 127、jumps.sgx は 100（約 -4dB）で鳴らしている。曲は同じ。
#   [1] master 127 / [2] master 100 / [3] master 80 / [4] master 127（もう一度）  各 15 秒、画面はモード 3（mode3.sgx と同じ）
def hold(ms) t = Machine.ms; Machine.vsync while Machine.ms - t < ms end
Machine.mode = 3
fb = Machine.fb
fb.clear(0)
200.times { fb.fill_rect(rand(600), rand(440), 40, 40, rand(256)) }
Sound.play("WTF4CH.mid", true)
[[1, 127], [2, 100], [3, 80], [4, 127]].each do |n, m|
  Sound.master(m)
  puts format("[%d] master %d", n, m)
  hold(15000)
end
Sound.stop
Machine.mode = 1
puts "masterprobe: done"
