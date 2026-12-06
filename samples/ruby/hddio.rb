# File I/O on each kind of drive (sgnano). Writes rbt.txt / rbt.bin to the root of each drive and deletes them.
def t(d)
  puts "== #{d}"
  f = d + "rbt.txt"
  File.write(f, "hello\n" * 1000)
  p File.size(f)
  p File.read(f).size
  File.open(f, "a") { |x| x.puts "tail" }
  p File.readlines(f).last
  data = ""
  300.times { |i| data << (i & 255).chr }
  File.binwrite(d + "rbt.bin", data)
  p File.binread(d + "rbt.bin") == data
  p Dir.children(d).select { |n| n.start_with?("rbt") }.sort
  begin
    Dir.mkdir(d + "rbtdir")
    puts "mkdir ok"
    Dir.rmdir(d + "rbtdir")
  rescue NotImplementedError => e
    puts "mkdir: #{e.message}"
  end
  begin
    File.rename(f, d + "rbt2.txt")
    puts "rename ok"
    f = d + "rbt2.txt"
  rescue NotImplementedError => e
    puts "rename: #{e.message}"
  end
  File.delete(f, d + "rbt.bin")
  p File.exist?(f), File.exist?(d + "rbt.bin")
rescue => e
  puts "ERROR #{e.class} #{e.message}"
end
t("B:/")
t("C:/")
t("A:/")
puts "done"
