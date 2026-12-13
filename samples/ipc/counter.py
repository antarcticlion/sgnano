# POSIX IPC の見本（2026-12-12）: counter.rb と同じ。共有メモリの数をミューテックスで守って N 回足す
import sys
import machine
n = int(sys.argv[1]) if len(sys.argv) > 1 else 300
shm = machine.SharedMemory("cnt", 4)
mtx = machine.Mutex("cntlock")
done = machine.Semaphore("done", 0)
for i in range(n):
    with mtx:
        v = int.from_bytes(shm.read(0, 4), "little")
        shm.write(0, (v + 1).to_bytes(4, "little"))
v = int.from_bytes(shm.read(0, 4), "little")
print("python: added", n, "now", v)
done.post()
