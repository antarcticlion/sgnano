# POSIX IPC の意地悪な試し（2026-12-13、計画の R11・A7）: 自分が持っているミューテックスを
# system("ipcrm -x ...") で消す。消したあとも返せて、閉じたら名前が消えること
m = Machine::Mutex.open("ab_lk")
puts "ruby: lock #{m.lock(0)}"
system("ipcrm -x ab_lk")
e = Machine::IPC.list.find { |x| x[:name] == "ab_lk" }
puts "ruby: after ipcrm listed=#{!e.nil?} unlinked=#{e && e[:unlinked]}"
begin
  m.unlock
  puts "ruby: unlock ok"
rescue => ex
  puts "ruby: unlock NG #{ex.message}"
end
m.close
system("ipcs")
puts "ruby: gone=#{Machine::IPC.list.none? { |x| x[:name] == 'ab_lk' }}"
