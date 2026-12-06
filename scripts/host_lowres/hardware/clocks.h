// ホスト試験用のスタブ。実機の clk_sys を固定値で返す（周波数の計算に使うだけ）
#ifndef SGNANO_HOST_CLOCKS_H
#define SGNANO_HOST_CLOCKS_H
#include <stdint.h>
enum clock_index { clk_sys = 0 };
static inline uint32_t clock_get_hz(enum clock_index i) { (void)i; return 302400000u; }
#endif
