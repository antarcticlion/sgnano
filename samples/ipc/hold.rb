# POSIX IPC の見本（2026-12-12）: "cntlock" を取ったまま SEC 秒眠り、外さずに終わる。
# 終わったらファームが返すので、待っていたほかのプログラム（どの言語でも）が進めること
sec = (ARGV[0] || 3).to_f
m = Machine::Mutex.open("cntlock")
m.lock
puts "ruby: holding cntlock for #{sec} s (not unlocking)"
sleep sec
