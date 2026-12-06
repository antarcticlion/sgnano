# A-2 FG OOM tester (runs while a2_hog.rb holds 3MB)
M = Machine
M.mode = 5
M.vsync(2)
# Reserve as much remaining PSRAM as possible
step = 256 * 1024
target = 512 * 1024
last_ok = 0
while target <= 6 * 1024 * 1024
  begin
    M.heap_reserve(target)
    last_ok = target
    target += step
  rescue => e
    puts "[A-2] reserve stopped at #{last_ok / 1024} KB: #{e.class}"
    break
  end
end
puts "[A-2] mode=#{M.mode} heap_total=#{M.heap_total}"

m2_err = nil
begin
  M.mode = 2
rescue => e
  m2_err = "#{e.class}: #{e.message}"
end
puts "[A-2] Mode2 result=#{m2_err || 'OK'} cur_mode=#{M.mode}"

m3_err = nil
begin
  M.mode = 3
rescue => e
  m3_err = "#{e.class}: #{e.message}"
end
puts "[A-2] Mode3 result=#{m3_err || 'OK'} cur_mode=#{M.mode}"
M.vsync(2)
puts "[A-2] STILL_ALIVE mode=#{M.mode}"
