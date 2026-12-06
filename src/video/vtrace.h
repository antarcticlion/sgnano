// 表示の切り分け用の時刻つきの記録（2026-10-18、CLUT8・CLUT4 の fifo_stall の出どころを探すため）。
// SRAM の環に {時刻（µs）| 種類, 値} を書く。fifo_stall が出たら VTRACE_POST 件だけ書いて止める（その前後が残る）。
// SWD で vtrace_arm = 1 を書くと始め、vtrace_frozen が 1 になったら vtrace_buf と vtrace_n を読む（scripts/vtrace.py）。
// SGNANO_VTRACE が 0 なら何もしない（既定 0。調べるときだけ 1 で組む）
#ifndef SGNANO_VIDEO_VTRACE_H
#define SGNANO_VIDEO_VTRACE_H

#include <stdint.h>
#include "hardware/structs/timer.h"

#ifndef SGNANO_VTRACE
#define SGNANO_VTRACE 0
#endif

enum {
    VT_STALL =
        1, // ライン割り込みで fifo_stall を見つけた（値 = ライン）。止まったのは 1 つ前のライン割り込みからここまでの間
    VT_FE_START,    // 取得を始めた（値 = 表示ライン）
    VT_FE_DONE,     // 取得を終えた
    VT_PAIR0_START, // core0 のワーカーがペアを始めた（値 = y0）
    VT_PAIR0_END,
    VT_PAIR1_START, // core1 の手伝い
    VT_PAIR1_END,
    VT_TICK_IN, // Ruby の tick の割り込みに入った（core1）
    VT_TICK_OUT,
    VT_PARK_IN, // core1 が待たされ始めた
    VT_PARK_OUT,
    VT_LINE, // ライン割り込み（値 = ライン。VT_STALL のときだけでなく、記録の幅を知るために 8 ラインごと）
    VT_USB_IN, // core1 の USB の割り込み
    VT_USB_OUT,
};

#if SGNANO_VTRACE
#define VTRACE_N 512u
#define VTRACE_POST 96u
extern volatile uint32_t vtrace_buf[VTRACE_N][2];
extern volatile uint32_t vtrace_n, vtrace_arm, vtrace_frozen, vtrace_left;
static inline void vtrace(uint32_t type, uint32_t v) {
    if (((!vtrace_arm) || vtrace_frozen))
        return;
    const uint32_t i =
        ((__atomic_fetch_add((uint32_t *)(&vtrace_n), 1u, __ATOMIC_RELAXED) %
          VTRACE_N));
    vtrace_buf[i][0] = (((timer0_hw->timerawl << 4) | (type & 15u)));
    vtrace_buf[i][1] = ((v | ((type >> 4) << 28)));
    if ((vtrace_left && (!(--vtrace_left))))
        vtrace_frozen = 1u;
}
static inline void vtrace_trigger(void) {
    if (((vtrace_arm && (!vtrace_frozen)) && (!vtrace_left)))
        vtrace_left = VTRACE_POST;
}
#else
static inline void vtrace(uint32_t type, uint32_t v) {
    (void)type;
    (void)v;
}
static inline void vtrace_trigger(void) {
}
#endif

#endif
