// 診断ビルドのループ（2026-10-02 のリファクタリングで main.c から移した）。どちらも戻らない。
//   -DSGNANO_DIAG_PSRAM=ON   … PSRAM の分周 x RXDELAY を掃引して自己検証・帯域測定
//   -DSGNANO_DIAG_NO_VGA=ON  … VGA を起動せず、LED(GP25) 点滅とログのみ
#include "app/app.h"

#include <stdio.h>
#include "pico/stdlib.h"
#if LIB_PICO_STDIO_USB
#include "pico/stdio_usb.h"
#endif
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "psram/psram.h"

// 診断用: VGA を起動せず、PSRAM の分周(3/2) x RXDELAY を掃引して自己検証・帯域測定を行う。
void app_diag_psram_loop(void) {
    // USB 接続ごとに 1 回実行する。分周2は clk_sys=302.4MHz で 151.2MHz（PSRAM 定格 133MHz 超）の試験。
    gpio_init(25);
    gpio_set_dir(25, GPIO_OUT);
    bool ran = false;
    for (unsigned n = 0;; (n++)) {
        gpio_put(25, (n & 1));
#if LIB_PICO_STDIO_USB
        bool cn = stdio_usb_connected();
#else
        bool cn = true;
#endif
        if ((cn && (!ran))) {
            sleep_ms(500);
            printf("\n[psram] sweep: clk_sys=%u Hz\n",
                   (unsigned)clock_get_hz(clk_sys));
            static const uint8_t sweep[][2] = {
                // { clkdiv, rxdelay }
                {3, 3}, {3, 4}, {3, 5}, {2, 1}, {2, 2}, {2, 3}, {2, 4}, {2, 5},
            };
            for (unsigned i = 0; (i < (sizeof(sweep) / sizeof(sweep[0])));
                 (i++)) {
                psram_init_ex(sweep[i][0], sweep[i][1]);
                double mhz = (((clock_get_hz(clk_sys) / 1e6) / sweep[i][0]));
                uint32_t err = psram_selftest();
                uint32_t us = psram_bench_frame_us();
                printf(
                    "[psram] div=%u (%.1f MHz) rxdelay=%u : selftest %s (errors=%u), 480 lines=%u us (%.1f MB/s, %.1f us/line)\n",
                    sweep[i][0], mhz, sweep[i][1], (err ? "NG" : "OK"),
                    (unsigned)err, (unsigned)us, ((480.0 * 1280.0) / us),
                    (us / 480.0));
            }
            printf("[psram] sweep done\n");
        }
        ran = cn;
        sleep_ms(500);
    }
}

// 診断用: VGA を起動せず、LED(GP25)点滅とログ出力のみ行う
void app_diag_no_vga_loop(void) {
    gpio_init(25);
    gpio_set_dir(25, GPIO_OUT);
    for (unsigned n = 0;; (n++)) {
        gpio_put(25, (n & 1));
#if LIB_PICO_STDIO_USB
        if (stdio_usb_connected())
#endif
            printf("[diag] alive %u, clk_sys=%u Hz, vreg=0x%02x\n", n,
                   (unsigned)clock_get_hz(clk_sys),
                   (unsigned)vreg_get_voltage());
        sleep_ms(500);
    }
}
