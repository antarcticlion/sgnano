// PSRAM（APS6404L 系 8MB、QSPI、CS=GP0）の初期化（psram/psram.h）。
// QMI をメモリウィンドウ M1 に割り当て、分周と RXDELAY を clk_sys から決める。
// 【注意】QMI のダイレクトモード中は XIP（フラッシュを含む）へのアクセスが止まる。
// その間に実行するコードはすべて SRAM に置き、フラッシュ上の関数
// （clock_get_hz・64bit 除算・busy_wait_us など）を呼ばないこと。
#include "psram/psram.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/sync.h"

static uint32_t g_clkdiv, g_rxdelay;

uint32_t psram_clkdiv(void) {
    return g_clkdiv;
}
uint32_t psram_rxdelay(void) {
    return g_rxdelay;
}

// ---- 注意 ----
// QMI がダイレクトモードの間は XIP（フラッシュ含む）へのアクセスが止まる。
// そのためダイレクトモード中に実行するコードはすべて SRAM に置き、
// フラッシュ上の関数（clock_get_hz・64bit除算・busy_wait_us 等）は呼ばない。

// ダイレクトモードで 1 コマンド（8bit）を送る。iwidth: 0=SPI(1bit幅), 2=QPI(4bit幅)
static inline __attribute__((always_inline)) void direct_cmd(uint8_t cmd,
                                                             uint32_t iwidth) {
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = ((((QMI_DIRECT_TX_NOPUSH_BITS | QMI_DIRECT_TX_OE_BITS) |
                           (iwidth << QMI_DIRECT_TX_IWIDTH_LSB)) |
                          cmd));
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS))
        tight_loop_contents();
    qmi_hw->direct_csr &= (~QMI_DIRECT_CSR_ASSERT_CS1N_BITS);
    (void)qmi_hw->direct_rx; // 受信データは読み捨てる
}

static void
__no_inline_not_in_flash_func(psram_qmi_setup)(uint32_t timing,
                                               uint32_t reset_wait_cycles) {
    uint32_t irq = save_and_disable_interrupts();

    // ---- ダイレクトモード（低速クロックで安全に）----
    qmi_hw->direct_csr =
        (((10u << QMI_DIRECT_CSR_CLKDIV_LSB) | QMI_DIRECT_CSR_EN_BITS));
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS))
        tight_loop_contents();

    // 前回の実行で QPI に入ったままの場合に備え、4bit幅で QPI 脱出(0xF5)を送る。
    // SPI モードの PSRAM には 2 クロックだけ届いて未完了コマンドとして無視される。
    direct_cmd(0xF5, 2);
    // SPI モードでリセット(0x66,0x99)してから QPI 移行(0x35)
    direct_cmd(0x66, 0);
    direct_cmd(0x99, 0);
    busy_wait_at_least_cycles(reset_wait_cycles); // tRST 待ち（約200µs）
    direct_cmd(0x35, 0);

    qmi_hw->m[1].timing = timing;

    // 読み出し: 0xEB（Fast Read Quad）。コマンド8bit(4bit幅) + アドレス24bit + ダミー24bit + データ
    qmi_hw->m[1].rfmt =
        ((((((((QMI_M0_RFMT_PREFIX_WIDTH_VALUE_Q
                << QMI_M0_RFMT_PREFIX_WIDTH_LSB) |
               (QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_RFMT_ADDR_WIDTH_LSB)) |
              (QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q
               << QMI_M0_RFMT_SUFFIX_WIDTH_LSB)) |
             (QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_RFMT_DUMMY_WIDTH_LSB)) |
            (QMI_M0_RFMT_DATA_WIDTH_VALUE_Q << QMI_M0_RFMT_DATA_WIDTH_LSB)) |
           (QMI_M0_RFMT_PREFIX_LEN_VALUE_8 << QMI_M0_RFMT_PREFIX_LEN_LSB)) |
          (QMI_M0_RFMT_DUMMY_LEN_VALUE_24 << QMI_M0_RFMT_DUMMY_LEN_LSB)));
    qmi_hw->m[1].rcmd = ((0xEBu << QMI_M0_RCMD_PREFIX_LSB));

    // 書き込み: 0x38（Quad Write）。ダミーなし
    qmi_hw->m[1].wfmt = ((
        (((((QMI_M0_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_PREFIX_WIDTH_LSB) |
            (QMI_M0_WFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_WFMT_ADDR_WIDTH_LSB)) |
           (QMI_M0_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_SUFFIX_WIDTH_LSB)) |
          (QMI_M0_WFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_WFMT_DUMMY_WIDTH_LSB)) |
         (QMI_M0_WFMT_DATA_WIDTH_VALUE_Q << QMI_M0_WFMT_DATA_WIDTH_LSB)) |
        (QMI_M0_WFMT_PREFIX_LEN_VALUE_8 << QMI_M0_WFMT_PREFIX_LEN_LSB)));
    qmi_hw->m[1].wcmd = ((0x38u << QMI_M0_WCMD_PREFIX_LSB));

    qmi_hw->direct_csr =
        0; // ダイレクトモード終了（ここからフラッシュに戻れる）
    hw_set_bits((&xip_ctrl_hw->ctrl),
                XIP_CTRL_WRITABLE_M1_BITS); // M1 窓への書き込みを許可

    restore_interrupts(irq);
}

bool psram_init(void) {
    return psram_init_ex(SGNANO_PSRAM_CLKDIV, SGNANO_PSRAM_RXDELAY);
}

bool psram_init_ex(uint32_t clkdiv, uint32_t rxdelay_in) {
    gpio_set_function(PSRAM_CS_PIN, GPIO_FUNC_XIP_CS1);

    // ---- タイミング計算（APS6404L: 最大 133MHz）。ダイレクトモードに入る前に済ませる ----
    uint32_t sys = clock_get_hz(clk_sys);
    uint32_t div = ((((sys + PSRAM_MAX_HZ) - 1) / PSRAM_MAX_HZ));
    if (((div == 1) && (sys > 100000000u)))
        div = 2;
    uint32_t rxdelay = div;
    if (((sys / div) > 100000000u))
        rxdelay += 1;
    if (clkdiv)
        div = clkdiv; // 検証用の上書き
    if (rxdelay_in)
        rxdelay = rxdelay_in;
    g_clkdiv = div;
    g_rxdelay = rxdelay;

    const uint64_t period_fs = ((1000000000000000ull / sys));
    const uint32_t max_select =
        (uint32_t)((125ull * 1000000ull) / period_fs); // tCEM 8µs の 1/64 単位
    const uint32_t min_deselect =
        (((uint32_t)(((18ull * 1000000ull) + (period_fs - 1)) / period_fs) -
          ((div + 1) / 2)));

    const uint32_t timing =
        (((((((1u << QMI_M1_TIMING_COOLDOWN_LSB) |
              (QMI_M1_TIMING_PAGEBREAK_VALUE_1024
               << QMI_M1_TIMING_PAGEBREAK_LSB)) |
             (max_select << QMI_M1_TIMING_MAX_SELECT_LSB)) |
            (min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB)) |
           (rxdelay << QMI_M1_TIMING_RXDELAY_LSB)) |
          (div << QMI_M1_TIMING_CLKDIV_LSB)));

    psram_qmi_setup(timing, (sys / 5000)); // 200µs 相当のサイクル数
    return true;
}

uint32_t psram_selftest(void) {
    volatile uint32_t *p = (volatile uint32_t *)PSRAM_NOCACHE_BASE;
    const uint32_t words = ((PSRAM_SIZE_BYTES / 4));
    uint32_t errors = 0;
    for (uint32_t i = 0; (i < words); (i++))
        p[i] = ((i * 2654435761u)); // アドレス依存パターン
    for (uint32_t i = 0; (i < words); (i++)) {
        if (((p[i] != (i * 2654435761u)) && ((++errors) >= 16)))
            break; // 16件で打ち切り
    }
    return errors;
}

// DMA で「1ライン(1280B)」または「1フレーム分」を SRAM へ読み出し、所要時間を測る
static uint32_t dma_copy_us(uint32_t src, uint32_t words_per_xfer,
                            uint32_t xfers, bool advance_src) {
    static uint32_t dst[320] __attribute__((aligned(4)));
    int ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size((&c), DMA_SIZE_32);
    channel_config_set_read_increment((&c), true);
    channel_config_set_write_increment((&c), true);
    uint64_t t0 = time_us_64();
    for (uint32_t i = 0; (i < xfers); (i++)) {
        dma_channel_configure(
            ch, (&c), dst,
            (const void *)(src +
                           (advance_src ? ((i * words_per_xfer) * 4) : 0)),
            words_per_xfer, true);
        dma_channel_wait_for_finish_blocking(ch);
    }
    uint32_t us = (uint32_t)(time_us_64() - t0);
    dma_channel_unclaim(ch);
    return us;
}

uint32_t psram_bench_frame_us(void) {
    return dma_copy_us(PSRAM_NOCACHE_BASE, 320, 480, true);
}

void psram_bench(void) {
    printf("[psram] bench: DMA 1280B/line copy, 480 lines (=1 frame)\n");
    const struct {
        const char *name;
        uint32_t base;
    } win[] = {
        {"nocache 0x15..", PSRAM_NOCACHE_BASE},
        {"cached  0x11..", PSRAM_CACHED_BASE},
    };
    for (unsigned w = 0; (w < 2); (w++)) {
        uint32_t line_us = dma_copy_us(win[w].base, 320, 1, false);
        uint32_t frame_us = dma_copy_us(win[w].base, 320, 480, true);
        printf(
            "[psram]   %s: 1 line=%u us (budget 31.7us), 480 lines=%u us (%.1f MB/s)\n",
            win[w].name, (unsigned)line_us, (unsigned)frame_us,
            ((480.0 * 1280.0) / frame_us));
    }
}
