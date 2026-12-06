# 重い計算（譲りながら回るか・ESC で止まるか）
n = 0
200_000.times { |i| n += i % 7 }
puts "n = #{n}"
x = 0
loop do
  x += 1
  puts "still running #{x}" if x % 100_000 == 0
end
