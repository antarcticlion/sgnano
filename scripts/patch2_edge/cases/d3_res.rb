# D-3 resource holder: opens file & blocks on wait_key
f = File.open("A:/p2test/d3_hold.out", "w")
f.puts("HOLDING")
f.flush
puts "[D3-HOLD] waiting key..."
k = Machine.wait_key
f.puts("KEY=#{k}")
f.close
puts "[D3-HOLD] done"
