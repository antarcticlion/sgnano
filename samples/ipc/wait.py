# POSIX IPC の意地悪な試し（2026-12-13）: キュー "q" でいつまでも待つ（abuse1.csh で消される・止められる）
import machine
q = machine.MessageQueue("q")
print("python: wait returned", q.receive())
