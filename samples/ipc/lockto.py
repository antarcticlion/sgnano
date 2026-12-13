# POSIX IPC の意地悪な試し（2026-12-13）: "cntlock" を決まった秒数だけ待って取る（abuse2.csh）
import sys
import machine
t = float(sys.argv[1]) if len(sys.argv) > 1 else 0.5
m = machine.Mutex("cntlock")
ok = m.lock(t)
print("python: lock", "got" if ok else "TIMEDOUT")
if ok:
    m.unlock()
