// LDREX / STREX が SRAM と PSRAM のどちらで効くかの試し（2026-11-06）。
// SGX のプログラムの .bss・ヒープは PSRAM。STREX を 1000 回までやり直し、成功した回数を数える（無限に回らないように）
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

static int try_strex(volatile uint32_t *p, unsigned *fails) {
    unsigned f = 0;
    for (unsigned i = 0; (i < 1000u); (i++)) {
        uint32_t v, r;
        __asm volatile("ldrex %0, [%2]\n\tadd %0, %0, #1\n\tstrex %1, %0, [%2]"
                       : "=&r"(v), "=&r"(r)
                       : "r"(p)
                       : "memory");
        if ((r == 0)) {
            *fails = f;
            return 1;
        }
        f++;
    }
    *fails = f;
    return 0;
}
static volatile uint32_t in_bss; // .bss（PSRAM）

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    char b[200];
    volatile uint32_t *sr = api->sram_alloc(16, 8),
                      *ps = api->psram_alloc(16, 8);
    unsigned f1 = 0, f2 = 0, f3 = 0;
    const int a = ((sr ? try_strex(sr, (&f1)) : -1)),
              c = ((ps ? try_strex(ps, (&f2)) : -1)),
              d = try_strex((&in_bss), (&f3));
    snprintf(
        b, sizeof b,
        "EXCLTEST SRAM %p: %s (%u fails) / PSRAM %p: %s (%u fails) / .bss %p: %s (%u fails)\n",
        (void *)sr, ((a == 1) ? "ok" : "FAIL"), f1, (void *)ps,
        ((c == 1) ? "ok" : "FAIL"), f2, (void *)(&in_bss),
        ((d == 1) ? "ok" : "FAIL"), f3);
    api->term_write(b, (unsigned)strlen(b));
    api->log(b, (unsigned)strlen(b));
    return 0;
}
