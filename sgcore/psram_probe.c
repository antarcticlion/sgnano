// PSRAM があるかを、初期化して実際に使えるかで決める（2026-12-19、ユーザー指
// 示）。1) ID を読む（AP Memory の KGD 0x5D）。2) ふつうの初期化。3) 1KB ごと
// に番地に依る値を書いて読み返す。どれかがだめなら「無し」として SRAM だけで
// 動く
#include "sgcore.h"
#include <stdio.h>
#include "hardware/gpio.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"
#include "pico/stdlib.h"
#include "psram/psram.h"

uint8_t psram_id[3]; // 製造元・KGD・EID
uint32_t psram_bytes;
uint8_t sgcore_psram_cs = 0;

static void __no_inline_not_in_flash_func(read_id)(uint8_t *id) {
    const uint32_t irq = save_and_disable_interrupts();
    qmi_hw->direct_csr =
        (((30u << QMI_DIRECT_CSR_CLKDIV_LSB) | QMI_DIRECT_CSR_EN_BITS));
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS))
        ;
    // 前の起動で QPI に入ったままかもしれないので、4 ビット幅で抜ける
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = (((QMI_DIRECT_TX_OE_BITS |
                           (QMI_DIRECT_TX_IWIDTH_VALUE_Q
                            << QMI_DIRECT_TX_IWIDTH_LSB)) |
                          0xF5u));
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS))
        ;
    (void)qmi_hw->direct_rx;
    qmi_hw->direct_csr &= (~QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    for (volatile int i = 0; (i < 200); (i++))
        ;
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    for (unsigned i = 0; (i < 7u); (i++)) { // 0x9F・番地 3 バイト・ID 3 バイト
        qmi_hw->direct_tx = ((i ? 0xFFu : 0x9Fu));
        while ((!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)))
            ;
        while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS))
            ;
        const uint8_t b = (uint8_t)qmi_hw->direct_rx;
        if ((i >= 4u))
            id[(i - 4u)] = b;
    }
    qmi_hw->direct_csr = 0;
    restore_interrupts(irq);
}

#define STEP 1024u
static uint32_t pattern(uint32_t a) {
    return (((a * 2654435761u) ^ 0xA5C3F00Fu));
}

static unsigned try_range(uint32_t size) {
    volatile uint32_t *p = (volatile uint32_t *)PSRAM_NOCACHE_BASE;
    for (uint32_t a = 0; (a < size); (a += STEP)) {
        p[(a / 4u)] = pattern(a);
        p[((a / 4u) + 1u)] = (~pattern(a));
    }
    unsigned errs = 0;
    for (uint32_t a = 0; (a < size); (a += STEP))
        if (((p[(a / 4u)] != pattern(a)) ||
             (p[((a / 4u) + 1u)] != (~pattern(a)))))
            errs++;
    return errs;
}

// 実績のある速さを越えるときの確かめ: 256KB を隙間なく書き、キャッシュを通して
// （ふだんの使い方と同じ 8 バイトの連続で）読み返す
static unsigned try_dense(void) {
    volatile uint32_t *w = (volatile uint32_t *)PSRAM_NOCACHE_BASE;
    const volatile uint32_t *r = (const volatile uint32_t *)PSRAM_CACHED_BASE;
    unsigned errs = 0;
    for (uint32_t inv = 0; (inv < 2u); (inv++)) {
        const uint32_t x = ((inv ? 0xFFFFFFFFu : 0u));
        for (uint32_t i = 0; (i < 65536u); (i++))
            w[i] = ((pattern(i) ^ x));
        xip_cache_invalidate_all();
        for (uint32_t i = 0; (i < 65536u); (i++))
            if ((r[i] != (pattern(i) ^ x)))
                errs++;
    }
    xip_cache_invalidate_all();
    return errs;
}

bool psram_div_fell_back;
// 読み取りの遅れ（RXDELAY）は、クロックで変わるので、短い試しで通る範囲を探し
// て真ん中を使う（302.4MHz の 1/3 では 2〜6 が通る）。通らなければ false
static bool set_timing(uint32_t div, uint32_t size) {
    unsigned lo = 0, hi = 0;
    const bool fast = ((div < clock_qspi_div(clock_khz())));
    for (unsigned rx = 1; (rx <= 7u); (rx++)) {
        psram_init_ex(div, rx);
        if (((!try_range((256u * 1024u))) && ((!fast) || (!try_dense())))) {
            if ((!lo))
                lo = rx;
            hi = rx;
        } else if (lo)
            break;
    }
    if (lo)
        psram_init_ex(div, ((lo + hi) / 2u));
    const unsigned errs = ((lo ? try_range(size) : 0u));
    printf("[psram] CS GP%u id %02x %02x %02x, %u MB, 1/%u rx %u "
           "(%u-%u), errors %u%s\n",
           PSRAM_CS_PIN, psram_id[0], psram_id[1], psram_id[2],
           (unsigned)(size >> 20), (unsigned)div, (unsigned)psram_rxdelay(),
           lo, hi, errs, (lo ? "" : ", no working timing"));
    return ((lo && (!errs)));
}

static const char *why = "";
const char *psram_why(void) {
    return why;
}
// 使わないなら CS は High のままにして、PSRAM を黙らせておく
static bool give_up(const char *reason) {
    why = reason;
    printf("[psram] CS GP%u: %s; running from SRAM only\n", PSRAM_CS_PIN,
           reason);
    gpio_set_function(PSRAM_CS_PIN, GPIO_FUNC_NULL);
    gpio_pull_up(PSRAM_CS_PIN);
    return false;
}

// 動かすのは設定で選んだピンだけ。もう 1 つのピンには別の物がつながっている
// かもしれないので、勝手に探しに行かない
bool psram_probe(void) {
    const int cs = psram_cs_setting();
#ifdef SGCORE_NO_PSRAM // SRAM だけの試し
    why = "off by the build option";
#endif
    if ((cs == PSRAM_CS_NONE))
        why = "off in sgcore.cfg";
    else if ((cs < 0))
        why = "psram in sgcore.cfg must be " PSRAM_CS_CHOICES;
    else if (psram_trial_failed())
        why = "the last start with it stopped";
    if ((*why)) {
        printf("[psram] not used: %s\n", why);
        return false;
    }
    sgcore_psram_cs = (uint8_t)cs;
    psram_trial_begin(); // ここで止まったら、次の起動は PSRAM なし
    gpio_set_function(PSRAM_CS_PIN, GPIO_FUNC_XIP_CS1);
#ifdef SGCORE_TEST_PSRAM_HANG // 止まったときの戻り方の試し
    for (;;)
        tight_loop_contents();
#endif
    read_id(psram_id);
    if ((psram_id[1] != 0x5Du)) {
        printf("[psram] id %02x %02x %02x\n", psram_id[0], psram_id[1],
               psram_id[2]);
        return give_up("no PSRAM answered");
    }
    // EID の上の 3 ビットが大きさ（0 = 2MB、1 = 4MB、2 = 8MB）
    const uint32_t d = ((psram_id[2] >> 5));
    uint32_t size = (((d >= 2u) ? (8u << 20) : ((2u << 20) << d)));
    const uint32_t safe = clock_qspi_div(clock_khz());
    const int want = psram_div_setting();
    if ((want < 0))
        printf("[psram] psram_div must be " PSRAM_DIV_CHOICES "\n");
    const uint32_t div = (((want > 0) ? (uint32_t)want : safe));
    if (((want < 0) || (!set_timing(div, size)))) {
        // 選んだ分周でだめなら、無しにする前に auto の分周で試す
        if ((want == 0))
            return give_up("it did not keep the data");
        psram_div_fell_back = true;
        if ((!set_timing(safe, size)))
            return give_up("it did not keep the data");
    }
    psram_bytes = size;
    return true;
}
