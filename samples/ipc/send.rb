# POSIX IPC の見本（2026-12-12）: キュー "q" へ "ruby <i>" を優先度 i % 3 で N 個、最後に "ruby end"（優先度 0）。
# recv.* と ipctest.sgx recv が受ける（どの言語の送り手・受け手を混ぜてもよい。scripts/ipc_device.md）
n = (ARGV[0] || 100).to_i
q = Machine::MessageQueue.open("q")
n.times { |i| q.send("ruby #{i}", i % 3) }
q.send("ruby end", 0)
puts "ruby: sent #{n}"
