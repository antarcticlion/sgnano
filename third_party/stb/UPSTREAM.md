# stb_image（vendored）

- Upstream: https://github.com/nothings/stb
- File: `stb_image.h` v2.30, commit `f58f558c120e9b32c217290b80bad1a0729fbb2c`
- License: public domain（The Unlicense）または MIT のどちらか（`LICENSE` は `stb_image.h` の末尾の写し）
- Vendored date: 2026-11-13

sgnano では gfx の画像の読み込み（`src/gfx/gfx_image.c`）が **JPEG と GIF だけ**を組む（`STBI_ONLY_JPEG`・`STBI_ONLY_GIF`、
`STBI_NO_STDIO`）。確保は `STBI_MALLOC` などで gfx の確保の口（ファームは PSRAM）へ。手直しはしていない。

# stb_image_write（vendored、2026-12-05）

- Upstream: https://github.com/nothings/stb の `stb_image_write.h` v1.19（master、2026-12-05 に取得）
- License: public domain（The Unlicense）または MIT のどちらか（ファイルの末尾）
- sgnano では gfx の画像の書き出し（`src/gfx/gfx_save.c`）が PNG と JPEG だけに使う（`STBI_WRITE_NO_STDIO`、
  コールバックで PSRAM の受け場へ）。確保は `STBIW_MALLOC` などで gfx の確保の口へ。手直しはしていない。

## sgnano の手直し（2026-12-05）

- `stb_image.h` の `stbi__gif_load`: 約 34KB の `stbi__gif`（LZW の表）をスタックではなくヒープ（`STBI_MALLOC` = gfx の口、PSRAM）に取る。
  スタックに置くと、SGX のプログラム（16KB）と Ruby（32KB）のタスクのスタックがあふれた（UsageFault / STKOF。GIF を読むと再起動）。
  アニメの GIF をまとめて読む `stbi__load_gif_main` はファームでは使わないので手を入れていない。

## stb_truetype.h（v1.28）の sgnano の手直し

- 2026-12-01〜04: 大きいフォントをページで読む口（`stbtt_InitFontPaged`・`stbtt__buf` の `read` / `ctx` / `base`、
  字を外から読む `glyph_reader`）、複合字で読み手の受け場を写す（監査 H2-10）。印は `// sgnano`。
- 2026-12-05（全件テストの意地悪テスト。壊したフォントを ASan で読ませて範囲外の読み出し・SEGV が出た。
  stb_truetype は「信頼できないフォントに使うな」とされているが、sgnano は持ち込んだフォントを入れて使うため）:
  - `stbtt_CheckFont(data, size, offset, paged)` を足した: 表の目次・cmap の副表（形式 0 / 4 / 6 / 12 / 13、形式 4 の
    idRangeOffset の先も）・head・hhea・maxp が `size` の中にあること。`gfx_ttf.c`（ファイルごと・ページで読む両方）と
    PDF ビュアーの `pdf_font.c` が `stbtt_InitFont*` の前に呼ぶ。
  - fontinfo に loca・glyf・hmtx の長さ（`sg_*_len`）を覚え、`stbtt__GetGlyfOffset`・`stbtt_GetGlyphHMetrics` はその中だけを読む
    （cmap はどんな字の番号でも返しうる）。
  - 字の形（`stbtt__GetGlyphShapeTT`）を読む前に、字の長さの中で輪郭・フラグ・座標・複合字の部品を数える（`stbtt__sg_glyph_ok`）。
    複合字の入れ子は 8 段まで（自分を指す字で終わらなかった）。部品の引数が座標でない複合字は断る（読み手が引数を読み飛ばさない）。
  - cmap の形式 4 は、ファイルの searchRange / entrySelector / rangeShift を使わず、区間の数で二分探索する。形式 0 は 256 個まで。
  - CFF をファイルごと読むとき、`stbtt__buf` の大きさを 512MB の決め打ちから表の長さに。
  - `ttULONG` / `ttLONG` の上位バイトのシフトを符号なしで（0x80 以上で未定義動作）。
