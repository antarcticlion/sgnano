# bzip2 / libbzip2（2026-11-17 に取り込んだ）

- 版: **1.0.8**
- 取得元: <https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz>
- SHA-256: `ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269`（公式の配布と一致）
- 取り込んだもの: ライブラリの部分（`blocksort.c`・`huffman.c`・`crctable.c`・`randtable.c`・`compress.c`・`decompress.c`・`bzlib.c`・`bzlib.h`・`bzlib_private.h`）と `LICENSE`・`README`・`CHANGES`。コマンドの `bzip2.c`・`bzip2recover.c` と試しのデータは持ち込まない
- **ライセンス: bzip2 のライセンス（BSD 系、`LICENSE`）**。コピーレフトではない
- 組み方: `BZ_NO_STDIO` で組む（`bz_internal_error` は呼び手が持つ）。メモリは `bzalloc` / `bzfree` で PSRAM から
- 手直し: なし（あればここに書く）
