// TinyUSB のログを RAM に貯める。詳細は usblog.h を参照。

#include "input/usblog.h"

#if SGNANO_USB_LOG_RAM

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "pico.h"
#include "pico/time.h"

#ifndef SGNANO_USB_LOG_BYTES
#define SGNANO_USB_LOG_BYTES 49152
#endif

// 【2026-10-04】ウォッチドッグの再起動をまたいで残す（__uninitialized_ram は起動時に 0 にされない）。
// 止まった直前の TinyUSB の経過（ASSERT FAILED など）を次の起動で読むため。電源投入時は中身が不定なので、
// 印（LOG_MAGIC）と書く位置の範囲で確かめ、合わなければ消す
#define LOG_MAGIC 0x55534C47u // "USLG"
typedef struct {
    uint32_t magic;
    unsigned head;    // 次に書く位置
    bool wrapped;     // 一周したか（古い分を捨てている）
    unsigned dropped; // 長すぎて切り捨てた回数
    char ring[SGNANO_USB_LOG_BYTES];
} usblog_keep_t;
static usblog_keep_t __uninitialized_ram(usblog_keep);
#define ring usblog_keep.ring
#define head usblog_keep.head
#define wrapped usblog_keep.wrapped
#define dropped usblog_keep.dropped

static void put(const char *s, unsigned n) {
    for (unsigned i = 0; (i < n); (i++)) {
        ring[head] = s[i];
        if (((++head) == sizeof(ring))) {
            head = 0;
            wrapped = true;
        }
    }
}

int sgnano_usb_log(const char *fmt, ...) {
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return 0;
    unsigned len = (unsigned)n;
    if ((len >= sizeof(buf))) {
        len = ((sizeof(buf) - 1));
        dropped++;
    } // 切り捨てた
    put(buf, len);
    if (strstr(buf, "ASSERT FAILED"))
        usblog_assert_hook(buf); // TinyUSB の assert（usbfix.c が見る）
    if (strstr(buf,
               "USBH Device Attach")) { // 列挙の始まり（epx を控える。usbhw.c）
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        usblog_attach_ms = ((now ? now : 1u));
    }
    return n;
}

// TinyUSB の assert のメッセージ（"関数名 行: ASSERT FAILED"）を受け取る。既定は何もしない
__attribute__((weak)) void usblog_assert_hook(const char *msg) {
    (void)msg;
}
volatile uint32_t
    usblog_attach_ms; // 最後に TinyUSB が機器の接続を処理した時刻（0 = まだ）

unsigned usblog_used(void) {
    return ((wrapped ? (unsigned)sizeof(ring) : head));
}

void usblog_clear(void) {
    head = 0;
    wrapped = false;
    dropped = 0;
    usblog_keep.magic = LOG_MAGIC;
}

// 起動時に呼ぶ。ウォッチドッグで再起動したなら前回のログを出す（読んだら消す）。それ以外は消すだけ
void usblog_boot(bool after_watchdog) {
    const bool valid =
        (((usblog_keep.magic == LOG_MAGIC) && (head < sizeof(ring))));
    if (((valid && after_watchdog) && usblog_used()))
        usblog_dump("the USB log of the boot that the WATCHDOG ended");
    usblog_clear();
}

void usblog_dump(const char *why) {
    const unsigned used = usblog_used();
    printf("\n[usblog] ---- begin (%s), %u bytes%s, truncated=%u ----\n",
           (why ? why : "dump"), used, (wrapped ? " (oldest lost)" : ""),
           dropped);
    // 一周していれば head から、していなければ先頭から順に出す
    const unsigned start = ((wrapped ? head : 0));
    for (unsigned i = 0; (i < used); (i++)) {
        const char c = ring[((start + i) % sizeof(ring))];
        if ((c == '\r'))
            continue; // TinyUSB は CRLF で出す
        putchar(((c == '\0') ? ' ' : c));
    }
    printf("\n[usblog] ---- end ----\n");
    usblog_clear();
}

#endif
