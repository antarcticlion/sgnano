# A-4: Verify Mode 2 4-page draw right after heavy SGX
M = Machine
M.mode = 2
M.vsync(2)
fb = M.fb
n = M.pages
n.times do |p|
  M.write_page = p
  fb.fill_rect(0, 0, 640, 480, (p + 1) * 0x1084)
  M.display_page = p
  M.vsync(2)
end
M.mode = 1
M.vsync(2)
puts "[A-4] Mode 2 4-page draw OK pages=#{n}"
