# POSIX IPC の見本（2026-12-12）: recv.rb と同じ
import sys
import machine
senders = int(sys.argv[1]) if len(sys.argv) > 1 else 1
q = machine.MessageQueue("q")
tot = machine.SharedMemory("tot", 8)
lk = machine.Mutex("totlock")

def get(off):
    return int.from_bytes(tot.read(off, 4), "little")

def add(off):
    with lk:
        tot.write(off, (get(off) + 1).to_bytes(4, "little"))

last = {}
got = bad = 0
while True:
    r = q.receive(0.2)
    if r is None:
        with lk:
            ends = get(4)
        if ends >= senders and q.attr()["curmsgs"] == 0:
            break
        continue
    who, what = r[0].decode().split(" ")
    if what == "end":
        add(4)
        continue
    add(0)
    v = int(what)
    key = (who, r[1])
    if v % 3 != r[1] or v <= last.get(key, -1):
        bad += 1
    last[key] = v
    got += 1
print("python: received", got, "out of order", bad)
print("IPC RECV OK" if bad == 0 else "IPC RECV NG")
