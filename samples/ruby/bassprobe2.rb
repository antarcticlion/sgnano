# ポート 3（4 個目の PT8211）の左のノイズの切り分け その 2（2026-11-07）。段ごとに 4 秒鳴らし、1 秒休む。
#   1: 全部無音（ポート 3 の DMA・PIO は 0 を送り続ける）
#   2〜4: ポート 3 で note 64（330Hz）・40（82Hz）・28（41Hz）を中央・音量そのままで
#   5: ポート 3 で note 40 を小さく（volume 30）
#   6: ポート 2 で note 40（比べ）
def hold(ms) t = Machine.ms; Machine.vsync while Machine.ms - t < ms end
def tone(ch, note, vol = 100)
  Sound.wave(ch, Sound::TRIANGLE); Sound.adsr(ch, 0, 0, 127, 0)
  Sound.volume(ch, vol); Sound.expression(ch, 127); Sound.pan(ch, 64)
  Sound.note_on(ch, note, 100)
end
def step(n, text, ch = nil, note = nil, vol = 100)
  puts format("[%d] %s", n, text)
  tone(ch, note, vol) if ch
  hold(4000)
  Sound.all_off
  hold(1000)
end
Sound.master(127)
puts "bassprobe2: listen to the left channel. Each step is 4 s."
step(1, "all silent")
step(2, "port 3: note 64 (330 Hz)", 3, 64)
step(3, "port 3: note 40 (82 Hz)", 3, 40)
step(4, "port 3: note 28 (41 Hz)", 3, 28)
step(5, "port 3: note 40, quiet (volume 30)", 3, 40, 30)
step(6, "port 2: note 40 (82 Hz)", 2, 40)
puts "bassprobe2: done"
