# A7. FB を出したまま（モード 2）、共有メモリへ書き続ける（2026-12-13）。
# 引数 = 秒（既定 20）。PSRAM への書き込みがアプリ時間の外で続いても、表示が乱れない
# （COUNTS の underrun / recover が 0 のまま）ことを見る。終わったら名前を消す
import machine, sys
sec = int(sys.argv[1]) if len(sys.argv) > 1 else 20
M.mode = 2
fb = M.fb
fb.fill_rect(0, 0, 640, 480, M.rgb(0, 8, 16))
fb.fill_rect(100, 100, 440, 280, M.rgb(31, 20, 0))
s = machine.SharedMemory("a7fb", 65536)
blk = bytes(range(256)) * 16
t0 = M.ms()
n = 0
while M.ms() - t0 < sec * 1000:
    for off in range(0, 65536, 4096):
        s.write(off, blk)
    n += 1
ok = s.read(4096 * 7, 4096) == blk
s.close()
machine.SharedMemory.unlink("a7fb")
print("a7fb: %d passes of 64KB in %d s, %s" % (n, sec, "OK" if ok else "NG"))
