# POSIX IPC の見本（2026-12-12）: send.rb と同じ
import sys
import machine
n = int(sys.argv[1]) if len(sys.argv) > 1 else 100
q = machine.MessageQueue("q")
for i in range(n):
    q.send("python %d" % i, i % 3)
q.send("python end", 0)
print("python: sent", n)
