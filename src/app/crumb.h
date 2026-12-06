// 止まった場所の印（2026-10-04）。ウォッチドッグの再起動をまたいで残るレジスタ（scratch0..3）に、
// いま処理している段階を書いておき、次の起動で出す（app_report.c）。scratch4..7 はブートROM が使うので触らない。
//   scratch0 = アプリのループの段階（CRUMB_*）/ scratch1 = USB の処理の段階 /
//   scratch2 = TinyUSB の中の呼び出し（下位8ビットが番号: 0x40 = 待ち（上位に ms）、0x61.. = hcd_* などの包み
//              （usbfix.c）、上位は呼んだ回数。出口で 0）/ scratch3 = アプリのループの周回数
#ifndef SGNANO_APP_CRUMB_H
#define SGNANO_APP_CRUMB_H

#include "hardware/structs/watchdog.h"

static inline void crumb(unsigned slot, uint32_t v) {
    watchdog_hw->scratch[slot] = v;
}

#endif
