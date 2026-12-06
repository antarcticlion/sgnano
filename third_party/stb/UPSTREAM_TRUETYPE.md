# stb_truetype（vendored）

- Upstream: https://github.com/nothings/stb
- File: `stb_truetype.h` v1.28（2026-12-01 取得。master）
- License: public domain（The Unlicense）または MIT のどちらか（`stb_truetype.h` の末尾の写し）
- Vendored date: 2026-12-01

sgnano では gfx の TrueType / OpenType（CFF を含む）の字の形を読むために使う。
`src/gfx/gfx_ttf.c` が `STB_TRUETYPE_IMPLEMENTATION` を定義して 1 回だけ組み込む。
確保は `STBTT_malloc` / `STBTT_free` で gfx の確保の口（ファームは PSRAM）へ。

## sgnano の手直し（2026-12-01、大きいフォントのページ読み）

大きいフォント（IPA 約 6MB、Noto CJK 約 20MB）を丸ごと PSRAM に載せないため、次の 3 点だけ足した。
上流のコードの流れは変えていない。

1. `stbtt__buf` に `ctx` / `read` / `base` を足し、`data` が NULL のときは `stbtt_read_fn`
   （`void *ctx, uint32_t offset` を渡す）で 1 バイトずつ読む。`buf_range` は base を足して
   部分バッファを作る。CFF の charstring をファイルからページ越しに読むために使う。
2. `stbtt_fontinfo` に `glyph_reader` を足した。TrueType の `stbtt__GetGlyphShapeTT` は、
   これがあれば `glyf` の 1 字を呼び手のバッファへ読んでから解析する（`g = 0` として同じ道）。
3. `stbtt_InitFontPaged(info, data, offset, cff_read, cff_ctx, cff_base, cff_size)` を足した。
   `data` は小さい表だけを詰め直した合成 SFNT、CFF は stream で読む。
   `stbtt_InitFont` は従来どおりメモリのフォント全体を渡す形。

- 2026-12-04（監査 H2-10）: `stbtt__GetGlyphShapeTT` で、`glyph_reader`（ページ読み）から読んだ合成グリフは
  自分の写しを取ってから部品を読む（部品の読み込みが共有の受け場を上書き・取り直しして、`comp` が壊れた所を指していた）。
