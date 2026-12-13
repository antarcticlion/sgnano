# POSIX IPC の Ruby の口を 1 つのプログラムの中で確かめる（2026-12-12）。ホストの test_mruby と実機で同じ
# 画面に収まるよう、出すのは NG の項目と最後のまとめだけ（実機は画面を読んで合否を見る）
$ng = 0
$n = 0
def ck(name, ok)
  $n += 1
  return if ok
  puts "NG #{name}"
  $ng += 1
end
IPC = Machine::IPC
# 共有メモリ
a = Machine::SharedMemory.open("t_shm", 64)
b = Machine::SharedMemory.open("t_shm")
ck "shm size", a.size == 64 && b.size == 64
ck "shm same address", a.address == b.address && a.address != 0
a.write(10, "hello")
ck "shm shared", b.read(10, 5) == "hello"
ck "shm zero", b.read(0, 4) == "\0\0\0\0"
ck "shm range", (begin; a.write(62, "abc"); false; rescue ArgumentError; true; end)
ck "shm excl", (begin; Machine::SharedMemory.open("t_shm", 64, IPC::CREAT | IPC::EXCL); false; rescue RuntimeError; true; end)
# 境目の値（2026-12-12）: 32 ビットに切ると通ってしまう数・数でない flags・NaN の待ち
def raises?
  yield
  false
rescue ArgumentError, RangeError, TypeError
  true
end
ck "shm offset 2**32+5", raises? { a.read(2**32 + 5, 1) }
ck "shm write 2**32", raises? { a.write(2**32, "x") }
ck "shm length 2**32+1", raises? { a.read(0, 2**32 + 1) }
ck "shm size 2**32+16", raises? { Machine::SharedMemory.open("t_big", 2**32 + 16) }
ck "shm flags string", raises? { Machine::SharedMemory.open("t_big", 16, "x") }
ck "shm negative offset", raises? { a.read(-1, 1) }
ck "shm noent", (begin; Machine::SharedMemory.open("t_none"); false; rescue RuntimeError; true; end)
# キュー（優先度の高い順、同じ優先度は来た順）
q = Machine::MessageQueue.open("t_mq", 4, 16)
ck "mq send", q.send("a", 0) && q.send("b", 5) && q.send("c", 5) && q.send("d", 9)
ck "mq full", q.send("e", 0, 0) == false
ck "mq attr", q.attr[:curmsgs] == 4 && q.attr[:maxmsg] == 4 && q.attr[:msgsize] == 16
got = 4.times.map { q.receive(0) }
ck "mq order", got == [["d", 9], ["b", 5], ["c", 5], ["a", 0]]
ck "mq empty", q.receive(0.01).nil?
ck "mq NaN timeout", q.receive(0.0 / 0.0).nil?
ck "mq bad prio", raises? { q.send("x", 32) }
ck "mq too long", (begin; q.send("x" * 17); false; rescue RuntimeError; true; end)
# セマフォ
s = Machine::Semaphore.open("t_sem", 2)
ck "sem wait", s.wait(0) && s.wait(0) && !s.wait(0)
s.post
ck "sem value", s.value == 1
u = Machine::Semaphore.open(nil, 1)
ck "sem unnamed", u.wait(0) && !u.wait(0)
# ミューテックス
m = Machine::Mutex.open("t_mtx")
m2 = Machine::Mutex.open("t_mtx")
ck "mutex lock", m.lock(0)
r = m2.synchronize { 42 } rescue r = :err
ck "mutex synchronize", r == 42 || r == :err
m.unlock
ck "mutex relock", m.lock(0)
m.unlock
# 一覧と消す
names = IPC.list.map { |e| e[:name] }
ck "ipc list", %w[t_shm t_mq t_sem t_mtx].all? { |n| names.include?(n) }
# 文書（docs/machine_api.md）の定数と一覧の欄（R12、2026-12-13）
ks = [IPC::SHM, IPC::MQ, IPC::SEM, IPC::MUTEX]
ck "ipc constants", ks.uniq.size == 4 && ks.all? { |k| k.is_a?(Integer) && k > 0 }
e = IPC.list.find { |x| x[:name] == "t_mq" }
ck "ipc list fields", e && e[:kind] == :mq && e[:refs] >= 1 && e[:unlinked] == false &&
                      %i[size maxmsg curmsgs value].all? { |k| e.key?(k) }
ck "unlink", Machine::SharedMemory.unlink("t_shm") && Machine::MessageQueue.unlink("t_mq") &&
             Machine::Semaphore.unlink("t_sem") && IPC.unlink("t_mtx", IPC::MUTEX)
ck "unlinked still usable", b.read(10, 5) == "hello"
[a, b, q, s, u, m, m2].each(&:close)
ck "closed", a.closed? && (begin; a.read; false; rescue RuntimeError; true; end)
ck "gone", IPC.list.none? { |e| e[:name].start_with?("t_") }
puts "ruby: #{$n} checks"
puts($ng == 0 ? "ipctest: all ok" : "ipctest: #{$ng} NG")
