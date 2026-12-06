// テストパターン（カラーバー / グラデーション / 外周白枠）
#ifndef SGNANO_VIDEO_TESTPATTERN_H
#define SGNANO_VIDEO_TESTPATTERN_H

#include <stdint.h>
#include "video/vga.h"

// フレームバッファに、指定した形式でテストパターンを描く。
// CLUT モードのときはパレットも設定する（vga_set_palette_all を呼ぶ）。
// PSRAM の場合は非キャッシュ窓のアドレスを渡すこと。表示中に呼ぶと、その間は画面が乱れる。
void testpattern_render(void *fb, vga_mode_t mode);

#endif
