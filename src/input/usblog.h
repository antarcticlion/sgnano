// TinyUSB のログを RAM に貯める（列挙の失敗を追うため、2026-09-24）
//
// UART への printf は送り終わるまで待つので、TinyUSB のログをそのまま出すと
// 列挙のタイミングが変わってしまい、**失敗が再現しなくなる**（実測: レベル2 では 5/5 成功）。
// そこで出力先をこの環状バッファに差し替え、あとからまとめて吐き出す。
//
// `-DSGNANO_USB_LOG_RAM=ON` のときだけ有効（SRAM を使うため既定は OFF）。
#ifndef SGNANO_INPUT_USBLOG_H
#define SGNANO_INPUT_USBLOG_H

#include <stdbool.h>
#include <stdint.h>

#if SGNANO_USB_LOG_RAM

// TinyUSB から呼ばれる（`tusb_config.h` の CFG_TUSB_DEBUG_PRINTF）
int sgnano_usb_log(const char *fmt, ...);
// 貯めた内容を UART へ吐き出す（最後に消す）
void usblog_dump(const char *why);
// 貯めた内容を捨てる
void usblog_clear(void);
void usblog_boot(
    bool
        after_watchdog); // 起動時に: ウォッチドッグの再起動なら前回のログを出す
void usblog_assert_hook(
    const char *msg); // TinyUSB の assert を受け取る（weak。usbfix.c）
extern volatile uint32_t
    usblog_attach_ms; // 最後に TinyUSB が機器の接続を処理した時刻（ms、0 = まだ）
// 何バイト貯まっているか
unsigned usblog_used(void);

#else

#define usblog_dump(why) ((void)0)
#define usblog_clear() ((void)0)
#define usblog_boot(w) ((void)(w))
#define usblog_used() 0u
#define sgnano_usb_log(...) ((void)0)
#define usblog_attach_ms 0u

#endif

#endif
