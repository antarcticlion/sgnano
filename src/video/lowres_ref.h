// ローレゾ面の「素朴な版」（実機自己検証用）。SPEC_lowres_2core.md §10.2
#ifndef SGNANO_VIDEO_LOWRES_REF_H
#define SGNANO_VIDEO_LOWRES_REF_H

#include <stdint.h>

// ローレゾライン L を、§5 の定義どおり1画素ずつ計算する（奥から手前へ）。
// pix / pal は LR_BUF エントリ。表示範囲は [LR_VIEW, LR_VIEW + LR_W)。
// 速度は一切考えていないので、表示を止めてから呼ぶこと。
void lr_render_line_naive(uint8_t *pix, uint8_t *pal, unsigned L);

#endif
