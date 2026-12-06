# A-1: Mode round-trip + sandwich allocation fragmentation test
M = Machine
puts "[A-1] start mode=#{M.mode}"

# 1. Mode 1 -> Mode 2 -> alloc A -> Mode 1 -> alloc B -> free A -> Mode 2
M.mode = 1
M.vsync(2)
M.mode = 2
M.vsync(2)
M.heap_reserve(2 * 1024 * 1024)
buf_a = "A" * (512 * 1024)
M.mode = 1
M.vsync(2)
buf_b = "B" * (256 * 1024)
buf_a = nil
GC.start
begin
  M.mode = 2
  M.vsync(2)
  puts "[A-1] step4 Mode 2 re-alloc OK pages=#{M.pages}"
rescue => e
  puts "[A-1] step4 Mode 2 safe error: #{e.class}: #{e.message}"
end
buf_b = nil
GC.start

# 2. 24 rounds of Mode 2 / 4 / 5 / 1 + alloc/free
modes = [2, 4, 5, 1, 2, 5, 4, 1, 2, 1, 4, 2, 5, 2, 1, 4, 5, 2, 1, 2, 4, 1, 5, 2]
ok_cnt = 0
err_cnt = 0
held = []
modes.each_with_index do |md, i|
  if (i % 3) == 0
    held << ("X" * (128 * 1024))
  elsif (i % 3) == 2 && !held.empty?
    held.shift
    GC.start
  end
  begin
    M.mode = md
    M.vsync(2)
    if md == 2 || md == 4
      fb = M.fb
      fb.fill_rect(0, 0, 64, 64, (i * 31) & 0x7FFF) if fb
    end
    ok_cnt += 1
  rescue => e
    err_cnt += 1
    puts "[A-1] iter #{i} mode=#{md} safe-err: #{e.message}"
  end
end

held.clear
GC.start
M.mode = 2
M.vsync(2)
final_pages = M.pages
M.mode = 1
M.vsync(2)
puts "[A-1] DONE ok=#{ok_cnt} err=#{err_cnt} final_mode2_pages=#{final_pages}"
