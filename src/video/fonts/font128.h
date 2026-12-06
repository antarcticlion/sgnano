// 8x8 ドット・1バイト/ピクセルのフォント（256文字 x 64バイト）。
// 以前の表示機構（dvi_out_hstx_encoder）で作ったものをそのまま使う。
//
// 1文字が 64 バイトで、ローレゾ面のパターンRAMの単位（64バイト = 8x8 タイル）と一致する。
// バイトの値がそのまま画素。`bold2_alt` は 0x00..0x7F と 0x80 しか使わないので、
// CLUT7（bit7=透過、bit0-6=色番号）としてそのまま読める。
// `normal` は 0x00 と 0xFF の2値なので、読み込み時に色へ割り当て直す。
//
// **フラッシュに置く**（__in_flash）。copy_to_ram ビルドでも SRAM を消費しない。
// 起動時に1回だけ読んでパターンRAMへ展開するので、表示中にフラッシュを触ることはない。
#ifndef SGNANO_VIDEO_FONTS_FONT128_H
#define SGNANO_VIDEO_FONTS_FONT128_H

#include <stdint.h>

#define FONT128_CHARS 256u
#define FONT128_BYTES 64u // 8x8 ドット、1バイト/ピクセル

extern const uint8_t font128_set_normal[FONT128_CHARS][FONT128_BYTES];
extern const uint8_t font128_set_bold2_alt[FONT128_CHARS][FONT128_BYTES];
extern const uint8_t font128_set_bold_italic[FONT128_CHARS][FONT128_BYTES];

#endif
