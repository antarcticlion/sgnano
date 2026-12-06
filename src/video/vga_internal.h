// vga.c と render.c だけで共有する内部データ。ほかのモジュールからは使わない。
#ifndef SGNANO_VIDEO_VGA_INTERNAL_H
#define SGNANO_VIDEO_VGA_INTERNAL_H

#include <stdint.h>
#include "video/vga.h"

// ラインバッファのリング（40KB）。表示ライン y は固定で y % VGA_RING_LINES のスロットを使う。
// 【2026-10-31、ユーザー提案】SGNANO_RING_SPLIT（既定 ON）: リングを SRAM0〜3 と SRAM4〜7 の 2 つのまとまりへ 16 本ずつ分け、
// ペア（2 ライン）ごとに交互に使う（ライン 0,1 -> lo、2,3 -> hi、4,5 -> lo …）。取得の DMA・表示の DMA・2 つのワーカーが同時に動くとき、
// 隣のペアは別のまとまり（別の AHB の口）になるので取り合いが減る。スロットの番地は vga_ring_slot[] から引く
extern uint16_t *vga_ring_slot[VGA_RING_LINES];
#define VGA_RING(slot) (vga_ring_slot[(slot)])

// 表示中ラインの絶対番号（フレームをまたいで単調増加）= frame * VGA_V_TOTAL + line。
// core0 のライン割り込みだけが更新し、両コアの描画側が読む。
extern volatile uint32_t vga_abs_line;

#endif
