# B-2 hang (to be killed via ends -9)
puts "[B2-HANG] looping..."
loop do
  Machine.vsync(5)
end
