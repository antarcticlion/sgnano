# POSIX IPC の試しの結果を出す（2026-12-12）: 共有メモリ "cnt"（4 バイト）と "tot"（受けた数・end の数）
def val(name, off)
  s = Machine::SharedMemory.open(name)
  v = s.read(off, 4).unpack("V")[0]
  s.close
  v
rescue RuntimeError
  nil
end
puts "cnt=#{val('cnt', 0).inspect} tot=#{val('tot', 0).inspect} ends=#{val('tot', 4).inspect}"
