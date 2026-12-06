# ベースのプチプチの切り分け（2026-11-07）。段ごとに 4 秒鳴らし、1 秒休む。どの段で左にプチプチが出るかを聴く。
#   1〜4: ポート 0〜3 で、ベースの音（note 40 = 82Hz）を中央・音量を変えずに鳴らし続ける（波形の書き換えなし）
#   5   : ポート 0 で、高い音（note 64 = 330Hz）を同じように
#   6   : ポート 0 で、ベースの音の音量を 50ms ごとに上げ下げする（波形の書き換えが続く）
#   7   : ポート 0 で、ベースの音をパン右（127）で
#   8   : ポート 0 で、ベースの音を 250ms ごとに鳴らし直す（発音・消音のくり返し）
def step(n, text)
  puts format("[%d] %s", n, text)
end

def tone(ch, note, wave = Sound::TRIANGLE, pan = 64)
  Sound.wave(ch, wave)
  Sound.adsr(ch, 0, 0, 127, 0)       # 立ち上がり・減衰・離しは無し、保ちは最大（音量を変えない）
  Sound.volume(ch, 100)
  Sound.expression(ch, 127)
  Sound.pan(ch, pan)
  Sound.note_on(ch, note, 100)
end

def rest
  Sound.all_off
  t = Machine.ms
  Machine.vsync while Machine.ms - t < 1000
end

def hold(ms)
  t = Machine.ms
  Machine.vsync while Machine.ms - t < ms
end

def run_steps
(0..3).each do |p|
  step(p + 1, "port #{p}: note 40 (82 Hz), center, steady")
  tone(p, 40); hold(4000); Sound.note_off(p); rest
end
step(5, "port 0: note 64 (330 Hz), center, steady")
tone(0, 64); hold(4000); Sound.note_off(0); rest
step(6, "port 0: note 40, expression up/down every 50 ms (wave rewrites)")
tone(0, 40)
t = Machine.ms; e = 127; d = -8
while Machine.ms - t < 4000
  Sound.expression(0, e)
  e += d; d = -d if e <= 60 || e >= 127
  hold(50)
end
Sound.note_off(0); rest
step(7, "port 0: note 40, pan right (127), steady")
tone(0, 40, Sound::TRIANGLE, 127); hold(4000); Sound.note_off(0); rest
step(8, "port 0: note 40, retrigger every 250 ms")
Sound.wave(0, Sound::TRIANGLE); Sound.adsr(0, 0, 0, 127, 0); Sound.pan(0, 64)
16.times { Sound.note_on(0, 40, 100); hold(200); Sound.note_off(0); hold(50) }
rest
end

# A: テキストだけ（モード 1）。B: CLUT8 の FB とローレゾ（モード 3、mode3.sgx と同じく FB を出したまま）
puts "bassprobe A: mode 1 (text only). Each step is 4 s."
run_steps
Machine.mode = 3
fb = Machine.fb
fb.clear(0)
200.times { |i| fb.fill_rect(rand(600), rand(440), 40, 40, rand(256)) }
puts "bassprobe B: mode 3 (CLUT8 FB + low-res on screen)."
run_steps
Machine.mode = 1
puts "bassprobe: done"
