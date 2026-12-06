# A-2: Intentional PSRAM OOM -> Mode 2 / Mode 3 switch rollback test
M = Machine
M.mode = 5
M.vsync(2)
puts "[A-2] start mode=#{M.mode}"

# Grow mruby heap via heap_reserve to consume PSRAM until < 512KB left
# Start from 1MB up to 7.5MB in 256KB steps
reserved_kb = 0
step = 256 * 1024
target = 1024 * 1024
while target <= 7680 * 1024
  begin
    M.heap_reserve(target)
    reserved_kb = target / 1024
    target += step
  rescue => e
    puts "[A-2] heap_reserve stopped at #{reserved_kb} KB: #{e.class}: #{e.message}"
    break
  end
end
puts "[A-2] heap_total=#{M.heap_total} heap_free=#{M.heap_free}"

# Try Mode 2 under OOM (needs ~2.46MB contiguous)
m2_res = "unexpected_ok"
begin
  M.mode = 2
  M.vsync(2)
rescue => e
  m2_res = "err(#{e.class}: #{e.message})"
end
puts "[A-2] Mode 2 under OOM: #{m2_res}, cur_mode=#{M.mode}"

# Try Mode 3 under OOM (needs ~1.23MB)
m3_res = "unexpected_ok"
begin
  M.mode = 3
  M.vsync(2)
rescue => e
  m3_res = "err(#{e.class}: #{e.message})"
end
puts "[A-2] Mode 3 under OOM: #{m3_res}, cur_mode=#{M.mode}"

# Verify Mode 5 still works after failed switches
puts "[A-2] after_oom_mode=#{M.mode} (expect 5)"
M.vsync(2)
puts "[A-2] DONE"
