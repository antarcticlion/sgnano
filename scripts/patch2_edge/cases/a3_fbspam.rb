# A-3: Mode 2 4-page fill_rect + display_page spammer (to be killed externally)
M = Machine
M.mode = 2
fb = M.fb
n = M.pages
i = 0
t0 = M.ms
while (M.ms - t0) < 30000
  p = i % n
  M.write_page = p
  fb.fill_rect(0, 0, 640, 480, ((i * 73) & 0x7FFF))
  M.display_page = p
  M.vsync(1)
  i += 1
end
puts "[A-3] spammer natural exit i=#{i}"
