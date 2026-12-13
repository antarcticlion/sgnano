# POSIX IPC の見本（2026-12-12）: 共有メモリの 4 バイトの数を、名前付きミューテックスで守って N 回足す。
# 終わったらセマフォ "done" を 1 つ上げる。シェルから 3 言語を同時に走らせて、数が合うかを見る:
#   shm create cnt 4; sem create done
#   ruby counter.rb 300 & ; python counter.py 300 & ; sgbasic counter.bas 300 &
#   sem wait done; sem wait done; sem wait done; shm dump cnt   -> 84 03 00 00 (= 900)
n = (ARGV[0] || 300).to_i
shm = Machine::SharedMemory.open("cnt", 4)
mtx = Machine::Mutex.open("cntlock")
done = Machine::Semaphore.open("done", 0)
n.times do
  mtx.synchronize do
    v = shm.read(0, 4).unpack("V")[0]
    shm.write(0, [v + 1].pack("V"))
  end
end
v = shm.read(0, 4).unpack("V")[0]
puts "ruby: added #{n}, now #{v}"
done.post
