# A-2 BG hog: reserve 3MB PSRAM and wait up to 25s
M = Machine
M.heap_reserve(3 * 1024 * 1024)
s = "H" * (2 * 1024 * 1024)
puts "[A-2-HOG] reserved 3MB, waiting..."
t0 = M.ms
while (M.ms - t0) < 25000
  M.vsync(10)
end
puts "[A-2-HOG] exit #{s.bytesize}"
