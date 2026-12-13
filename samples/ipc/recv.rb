# POSIX IPC の見本（2026-12-12）: キュー "q" から受ける。ほかの受け手（どの言語でも）と同時でよい。
# 送り手・優先度ごとに番号が増えていくか（同じ優先度は来た順）、優先度が i % 3 かを確かめる。
# 受けた数と end の数は共有メモリ "tot"（0: 受けた数、4: end の数）へ "totlock" で守って足す。
# 引数 = 送り手の数。end がその数だけ届き、キューが空なら終わり
senders = (ARGV[0] || 1).to_i
q = Machine::MessageQueue.open("q")
tot = Machine::SharedMemory.open("tot", 8)
lk = Machine::Mutex.open("totlock")
add = lambda do |off|
  lk.synchronize { tot.write(off, [tot.read(off, 4).unpack("V")[0] + 1].pack("V")) }
end
last = {}
got = 0
bad = 0
loop do
  msg, prio = q.receive(0.2)
  if msg.nil?
    ends = lk.synchronize { tot.read(4, 4).unpack("V")[0] }
    break if ends >= senders && q.attr[:curmsgs] == 0
    next
  end
  who, what = msg.split(" ")
  if what == "end"
    add.call(4)
    next
  end
  add.call(0)
  v = what.to_i
  key = "#{who}/#{prio}"
  bad += 1 if v % 3 != prio || v <= (last[key] || -1)
  last[key] = v
  got += 1
end
puts "ruby: received #{got}, out of order #{bad}"
puts(bad == 0 ? "IPC RECV OK" : "IPC RECV NG")
