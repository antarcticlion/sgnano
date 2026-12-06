# 1 秒ごとに数える（ESC で止める）。sleep の間はアプリのループへ譲る
10.times do |i|
  puts "count #{i}"
  sleep 1
end
puts "done"
