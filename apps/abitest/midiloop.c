// DIN MIDI のループバック（GP42 -> GP43）を確かめる（2026-11-11）。
// MIDI ケーブルで OUT と IN を繋いだ状態で走らせる。送ったバイトがそのまま戻るかを見る。
#include "sgx_api.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define HAS(field)                                                             \
    (sgx->size >= offsetof(sgx_api_t, field) + sizeof(sgx->field))

static unsigned fails, checks;

static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        sgx->term_write(b, (unsigned)n);
}
static void hex(char *out, const uint8_t *p, unsigned n) {
    static const char d[] = "0123456789ABCDEF";
    unsigned o = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        out[(o++)] = d[(p[i] >> 4)];
        out[(o++)] = d[(p[i] & 15)];
        out[(o++)] = ' ';
    }
    out[(o ? (o - 1u) : 0)] = 0;
}
static void check_msg(const char *name, const uint8_t *msg, unsigned len) {
    uint8_t got[64];
    while (sgx->midi_available_bytes())
        sgx->midi_read(got, sizeof got);

    const unsigned wr = sgx->midi_write(msg, len);
    unsigned gotn = 0;
    for (unsigned t = 0; ((t < 300) && (gotn < len));
         (t++)) { // 31250 baud で 1 バイト約 0.32ms
        const unsigned n = sgx->midi_read((got + gotn), (sizeof got - gotn));
        gotn += n;
        if ((gotn < len))
            sgx->sleep_us(1000);
    }
    char a[3 * 64], b[3 * 64];
    hex(a, msg, len);
    hex(b, got, gotn);
    const bool ok =
        ((((wr == len) && (gotn == len)) && (memcmp(msg, got, len) == 0)));
    checks++;
    if ((!ok))
        fails++;
    sayf("  %-22s %s  sent [%s] got [%s]\n", name, (ok ? "ok" : "FAIL"), a, b);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    if ((!HAS(midi_available))) {
        sayf("this firmware has no MIDI (needs ABI 4.13)\n");
        return 1;
    }
    if ((!sgx->midi_available())) {
        sayf("DIN MIDI is not available on this board\n");
        return 1;
    }

    const unsigned in_save = sgx->midi_input_route();
    const unsigned out_save = sgx->midi_output_route();
    sgx->midi_set_route(1, 1); // DIN だけ（ループバック）
    // GP42/43 は RP2350 では UART_AUX（11）。ファームの midi_init が AF2 にしていた場合の回避。
    // 引数 "noaf" を付けるとアプリ側では触らず、ファームの設定だけを試す。
    const bool set_af = (!((argc > 1) && (strcmp(argv[1], "noaf") == 0)));
    if ((set_af && HAS(gpio_set_function))) {
        sgx->gpio_set_function(42, SGX_GPIO_FUNC_UART_AUX);
        sgx->gpio_set_function(43, SGX_GPIO_FUNC_UART_AUX);
    }
    sayf("  AF: %s\n",
         (set_af ? "set by this app (UART_AUX)" : "left to the firmware"));

    uint8_t junk[64];
    while (sgx->midi_available_bytes())
        sgx->midi_read(junk, sizeof junk);
    sayf("DIN MIDI loopback (GP42 -> GP43, 31250 8N1), ABI %u.%u\n",
         sgx->abi_major, sgx->abi_minor);
    sayf("  routes: in %u out %u (saved %u/%u)\n", sgx->midi_input_route(),
         sgx->midi_output_route(), in_save, out_save);

    static const uint8_t note_on[] = {0x90, 0x3C, 0x64};
    static const uint8_t note_off[] = {0x80, 0x3C, 0x40};
    static const uint8_t cc[] = {0xB0, 0x07, 0x7F};
    static const uint8_t program[] = {0xC0, 0x05};
    static const uint8_t bend[] = {0xE0, 0x00, 0x40};
    static const uint8_t clock[] = {0xF8};
    static const uint8_t sysex[] = {0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7};
    check_msg("note on", note_on, sizeof note_on);
    check_msg("note off", note_off, sizeof note_off);
    check_msg("control change", cc, sizeof cc);
    check_msg("program change", program, sizeof program);
    check_msg("pitch bend", bend, sizeof bend);
    check_msg("clock", clock, sizeof clock);
    check_msg("GM reset (sysex)", sysex, sizeof sysex);

    // 連続で送って環（256 バイト）が詰まらないか
    uint8_t burst[48];
    for (unsigned i = 0; (i < 16); (i++)) {
        burst[(i * 3)] = 0x99;
        burst[((i * 3) + 1)] = (uint8_t)(36 + i);
        burst[((i * 3) + 2)] = (uint8_t)(i * 4);
    }
    check_msg("16 note-ons (48 B)", burst, sizeof burst);

    // UART を通さず、GP42（TX）と GP43（MIDI IN の出力）を GPIO として見る。ケーブルと回路の切り分け用。
    if ((HAS(gpio_init) && HAS(gpio_set_function))) {
        // GP42 は UART の TX のまま。SIO の入力はパッドのレベルを読める。
        unsigned e42 = 0, samples42 = 0;
        bool last42 = sgx->gpio_get(42);
        for (unsigned i = 0; (i < 24); (i++)) {
            const uint8_t b = 0x55;
            sgx->midi_write((&b), 1);
            for (unsigned t = 0; (t < 250); (t++)) {
                const bool v = sgx->gpio_get(42);
                if ((v != last42)) {
                    e42++;
                    last42 = v;
                }
                samples42++;
                sgx->sleep_us(1);
            }
        }
        sayf(
            "  GP42 (TX) edges %u / %u samples -- 0 means the UART is not driving the pin\n",
            e42, samples42);

        sgx->gpio_init(43);
        sgx->gpio_set_dir(43, false);
        sgx->gpio_set_pull(43, SGX_GPIO_PULL_UP);
        unsigned edges = 0, high = 0, samples = 0;
        bool last = sgx->gpio_get(43);
        for (unsigned i = 0; (i < 24); (i++)) {
            const uint8_t b = 0x55; // 交互のビット
            sgx->midi_write((&b), 1);
            for (unsigned t = 0; (t < 250); (t++)) {
                const bool v = sgx->gpio_get(43);
                if ((v != last)) {
                    edges++;
                    last = v;
                }
                if (v)
                    high++;
                samples++;
                sgx->sleep_us(1);
            }
        }
        sayf(
            "  GP43 edges %u / %u samples (high %u) -- 0 means no signal from the cable\n",
            edges, samples, high);
        sgx->gpio_set_function(43, SGX_GPIO_FUNC_UART_AUX); // UART RX に戻す
        sgx->gpio_set_pull(43, SGX_GPIO_PULL_NONE);

        // UART を使わず、GP42 を SIO の出力にして 500Hz の矩形波を出す。
        // MIDI OUT -> ケーブル -> MIDI IN が繋がっていれば GP43 が追従する。
        sgx->gpio_init(42);
        sgx->gpio_set_dir(42, true);
        sgx->gpio_set_pull(42, SGX_GPIO_PULL_NONE);
        sgx->gpio_init(43);
        sgx->gpio_set_dir(43, false);
        sgx->gpio_set_pull(43, SGX_GPIO_PULL_UP);
        unsigned e43b = 0, high43b = 0, samples43b = 0;
        bool last43b = sgx->gpio_get(43);
        for (unsigned i = 0; (i < 40); (i++)) {
            sgx->gpio_put(42, ((i & 1u) != 0));
            for (unsigned t = 0; (t < 100); (t++)) {
                const bool v = sgx->gpio_get(43);
                if ((v != last43b)) {
                    e43b++;
                    last43b = v;
                }
                if (v)
                    high43b++;
                samples43b++;
                sgx->sleep_us(1);
            }
        }
        sayf(
            "  GP42->GP43 direct edges %u / %u samples (high %u) -- 0 means the MIDI path is open\n",
            e43b, samples43b, high43b);
        sgx->gpio_set_function(42, SGX_GPIO_FUNC_UART_AUX); // UART TX に戻す
        sgx->gpio_set_function(43, SGX_GPIO_FUNC_UART_AUX);
        sgx->gpio_set_pull(42, SGX_GPIO_PULL_NONE);
        sgx->gpio_set_pull(43, SGX_GPIO_PULL_NONE);
    }

    sgx->midi_set_route(in_save, out_save);
    sayf("%s: %u checks, %u failed\n", (fails ? "FAIL" : "PASS"), checks,
         fails);
    return ((fails ? 1 : 0));
}
