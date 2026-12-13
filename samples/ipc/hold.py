# POSIX IPC の見本（2026-12-12）: hold.rb と同じ
import sys
import time
import machine
sec = float(sys.argv[1]) if len(sys.argv) > 1 else 3
m = machine.Mutex("cntlock")
m.lock()
print("python: holding cntlock for", sec, "s (not unlocking)")
time.sleep(sec)
