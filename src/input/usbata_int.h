// usbata.c（フラッシュ）と usbata_hook.c（SRAM）で分け合うもの（2026-10-09）
#ifndef SGNANO_INPUT_USBATA_INT_H
#define SGNANO_INPUT_USBATA_INT_H

#include <stdbool.h>
#include <stdint.h>
#include "tusb.h"

#define USBATA_ADDR_MAX (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB + 1)
typedef struct {
    uint8_t itf, ep_in, ep_out;
} usbata_bot_t;
extern usbata_bot_t usbata_bot
    [USBATA_ADDR_MAX]; // アドレスごとのインターフェース番号と bulk EP（msch_open の包みが覚える）
extern volatile bool usbata_on; // IDENTIFY を出している（転送完了の包みが見る）
extern volatile uint8_t usbata_daddr;
bool usbata_hook_xfer(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t event,
                      uint32_t xferred_bytes);
bool __real_msch_xfer_cb(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t event,
                         uint32_t xferred_bytes);

#endif
