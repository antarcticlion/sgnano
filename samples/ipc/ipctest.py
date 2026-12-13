# POSIX IPC の Python の口を 1 つのプログラムの中で確かめる（2026-12-12）。ipctest.rb と同じ項目
import machine
# 画面に収まるよう、出すのは NG の項目と最後のまとめだけ
ng = 0
n = 0


def ck(name, ok):
    global ng, n
    n += 1
    if not ok:
        print("NG " + name)
        ng += 1


def raises(f, kinds=(ValueError, OSError, TypeError, OverflowError)):
    try:
        f()
    except kinds:
        return True
    return False


IPC = machine.IPC
# 共有メモリ
a = machine.SharedMemory("t_shm", 64)
b = machine.SharedMemory("t_shm")
ck("shm size", a.size() == 64 and b.size() == 64)
ck("shm same address", a.address() == b.address() and a.address() != 0)
a.write(10, b"hello")
ck("shm shared", b.read(10, 5) == b"hello")
ck("shm zero", b.read(0, 4) == b"\0\0\0\0")
ck("shm range", raises(lambda: a.write(62, b"abc"), (ValueError,)))
ck("shm excl", raises(lambda: machine.SharedMemory("t_shm", 64, IPC.CREAT | IPC.EXCL), (OSError,)))
# 境目の値: 32 ビットに切ると通ってしまう数・数でない flags・NaN の待ち
ck("shm offset 2**32+5", raises(lambda: a.read(2**32 + 5, 1)))
ck("shm write 2**32", raises(lambda: a.write(2**32, b"x")))
ck("shm length 2**32+1", raises(lambda: a.read(0, 2**32 + 1)))
ck("shm size 2**32+16", raises(lambda: machine.SharedMemory("t_big", 2**32 + 16)))
ck("shm flags string", raises(lambda: machine.SharedMemory("t_big", 16, "x")))
ck("shm negative offset", raises(lambda: a.read(-1, 1)))
ck("shm noent", raises(lambda: machine.SharedMemory("t_none"), (OSError,)))
# キュー（優先度の高い順、同じ優先度は来た順）
q = machine.MessageQueue("t_mq", 4, 16)
ck("mq send", q.send("a", 0) and q.send("b", 5) and q.send("c", 5) and q.send("d", 9))
ck("mq full", q.send("e", 0, 0) is False)
at = q.attr()
ck("mq attr", at["curmsgs"] == 4 and at["maxmsg"] == 4 and at["msgsize"] == 16)
got = [q.receive(0) for _ in range(4)]
ck("mq order", got == [(b"d", 9), (b"b", 5), (b"c", 5), (b"a", 0)])
ck("mq empty", q.receive(0.01) is None)
ck("mq NaN timeout", q.receive(float("nan")) is None)
ck("mq bad prio", raises(lambda: q.send("x", 32)))
ck("mq too long", raises(lambda: q.send("x" * 17), (OSError,)))
# セマフォ
s = machine.Semaphore("t_sem", 2)
ck("sem wait", s.wait(0) and s.wait(0) and not s.wait(0))
s.post()
ck("sem value", s.value() == 1)
u = machine.Semaphore(None, 1)
ck("sem unnamed", u.wait(0) and not u.wait(0))
# ミューテックス
m = machine.Mutex("t_mtx")
m2 = machine.Mutex("t_mtx")
ck("mutex lock", m.lock(0))
with m2:  # 同じタスクは入れ子で取れる
    pass
m.unlock()
ck("mutex relock", m.lock(0))
m.unlock()
ck("mutex not owner", raises(lambda: m.unlock(), (OSError,)))
# 一覧と消す
names = [e["name"] for e in IPC.list()]
ck("ipc list", all(n in names for n in ("t_shm", "t_mq", "t_sem", "t_mtx")))
# 文書（docs/machine_api.md）の定数と一覧の欄（R12、2026-12-13）
ks = [IPC.SHM, IPC.MQ, IPC.SEM, IPC.MUTEX]
ck("ipc constants", len(set(ks)) == 4 and all(isinstance(k, int) and k > 0 for k in ks))
e = [x for x in IPC.list() if x["name"] == "t_mq"]
e = e[0] if e else None
ck("ipc list fields", e is not None and e["kind"] == "mq" and e["refs"] >= 1
   and e["unlinked"] is False and all(k in e for k in ("size", "maxmsg", "curmsgs", "value")))
ck("unlink", machine.SharedMemory.unlink("t_shm") and machine.MessageQueue.unlink("t_mq")
   and machine.Semaphore.unlink("t_sem") and IPC.unlink("t_mtx", IPC.MUTEX))
ck("unlinked still usable", b.read(10, 5) == b"hello")
for o in (a, b, q, s, u, m, m2):
    o.close()
ck("closed", raises(lambda: a.read(), (OSError,)))
ck("gone", not any(e["name"].startswith("t_") for e in IPC.list()))
print("python: %d checks" % n)
print("ipctest: all ok" if ng == 0 else "ipctest: %d NG" % ng)
