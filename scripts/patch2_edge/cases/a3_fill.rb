# A-3: Post-kill Mode 1 + 0xAA fill & verify
M = Machine
M.mode = 1
M.vsync(2)
M.heap_reserve(3 * 1024 * 1024)
pat = "\xAA" * (256 * 1024)
arr = []
8.times { arr << pat.dup }
ok = arr.all? { |s| s.getbyte(0) == 0xAA && s.getbyte(s.bytesize - 1) == 0xAA }
arr.clear
GC.start
puts "[A-3] fill_verify ok=#{ok}"
