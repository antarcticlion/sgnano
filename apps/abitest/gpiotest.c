// GPIO / PIO2（ABI 5.0、2026-11-11）の試し。ファイラーから走らせる。
// `gpiotest.sgx [pin]` の pin（空いているピン。C ボードなら GP34〜41 のどれか）で
// SIO の出力→入力の回り込みを見て、次に PIO2 の SM0 で pull / mov isr, osr / push のプログラムを回し、
// TX→RX の FIFO を確かめる。pin を省くと GPIO は飛ばす（GP44/45 はコンソール、42/43 は MIDI、
// 46/47 は ADC なので、勝手に選ばない）。終わるとキーを待つ（SGX_F_WAIT_KEY）。
#include "sgx_api.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define HAS(field)                                                             \
    (sgx->size >= offsetof(sgx_api_t, field) + sizeof(sgx->field))

static unsigned fails, checks;

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        say(b);
}
static void check(const char *name, bool ok) {
    checks++;
    if ((!ok))
        fails++;
    sayf("  %-24s %s\n", name, (ok ? "ok" : "FAIL"));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    sayf("gpio / PIO2 ABI test (firmware ABI %u.%u, table %lu)\n",
         sgx->abi_major, sgx->abi_minor, (unsigned long)sgx->size);
    if (((!HAS(gpio_init)) || (!HAS(pio2_irq_clear)))) {
        say("this firmware has no GPIO / PIO2 (needs ABI 5.0)\n");
        return 1;
    }

    // ---- GPIO: 引数のピンを出力にして、High / Low が入力に返るか ----
    if ((argc > 1)) {
        const unsigned pin = (unsigned)atoi(argv[1]);
        sayf("gpio pin %u (SIO loopback)\n", pin);
        check("gpio_init", (sgx->gpio_init(pin) == 0));
        check("gpio_set_dir(out)", (sgx->gpio_set_dir(pin, true) == 0));
        sgx->gpio_put(pin, true);
        sgx->sleep_us(10);
        check("gpio high", sgx->gpio_get(pin));
        sgx->gpio_put(pin, false);
        sgx->sleep_us(10);
        check("gpio low", (!sgx->gpio_get(pin)));
        check("gpio back to input", (sgx->gpio_init(pin) == 0));
    } else {
        say("gpio: skipped (give a free pin: gpiotest.sgx 34)\n");
    }

    // ---- PIO2: pull / mov isr,osr / push の 3 語。TX に入れた値が RX から出てくる ----
    check("pio2_available", (sgx->pio2_available() != 0));
    const uint16_t prog[3] = {0x80A0, 0xA0C7,
                              0x8020}; // pull block / mov isr, osr / push block
    const int off = sgx->pio2_load(prog, 3);
    check("pio2_load", (off >= 0));
    if ((off >= 0)) {
        check("pio2_sm_claim", (sgx->pio2_sm_claim(0) == 0));
        check("pio2_sm_config",
              (sgx->pio2_sm_config(0, (unsigned)off, 1, 0, ((unsigned)off + 2u),
                                   (unsigned)off, 0) == 0));
        check("pio2_sm_enable", (sgx->pio2_sm_enable(0, true) == 0));
        check("pio2_sm_put", (sgx->pio2_sm_put(0, 0x12345678u) == 1));
        uint32_t got = 0;
        bool ok = false;
        for (unsigned i = 0; (i < 1000u); (i++)) {
            if ((sgx->pio2_sm_get(0, (&got)) == 1)) {
                ok = true;
                break;
            }
        }
        check("pio2 TX -> RX", (ok && (got == 0x12345678u)));
        sayf("  got 0x%08lx (want 0x12345678)\n", (unsigned long)got);
        sgx->pio2_sm_enable(0, false);
        check("pio2_sm_unclaim", (sgx->pio2_sm_unclaim(0) == 0));
    }

    sayf("%s: %u checks, %u failed\n", (fails ? "FAIL" : "PASS"), checks,
         fails);
    return ((fails ? 1 : 0));
}
