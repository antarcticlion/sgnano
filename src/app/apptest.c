// 試験用の仕掛け（2026-10-02 のリファクタリングで main.c から移した）
//   - アプリ時間の PSRAM 書き込み試験（SPEC §3.5 の実測用。p キーで量を巡回）
//   - 開始をわざと遅らせる試験（late_start の確認用。L キーで巡回）
//   - [vga] state を毎秒出すかどうか（s キー）
#include "mem/vmem.h"
#include "app/app.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "video/vga.h"
#include "video/video.h"
#include "psram/psram.h"

bool app_vga_state_always;

// 「描画終了から開始までは取得 DMA が1本も動いていないので、表示期間中でも PSRAM へ書けるはず」を確かめる。
// 書く場所は PSRAM のアリーナから、試験をしているあいだだけ取る（2026-10-04、P6。以前は 4MB 目に決め打ち）
#define PSRAM_TEST_MAX_KB 256u
#define PSRAM_TEST_CHUNK_KB                                                    \
    1u // 1KB = 約16us。強制開始のあと速く手を引くため小さくする
unsigned app_psram_test_kb; // 0 = 行わない
static unsigned
    psram_test_done_kb; // 実際に書けた量（描画が始まったら途中で止める）
static uint32_t psram_test_us, psram_test_line, psram_test_end_line;

uint32_t app_delay_us;

// アプリ時間の PSRAM 書き込み試験（SPEC §3.5）。描画が始まったら途中で止める（§3.3 の決まり）
static uint32_t *psram_test_buf;
void app_psram_write_test(void) {
    if ((!app_psram_test_kb)) { // 試験をやめたら返す
        if (psram_test_buf) {
            pmem_free(psram_test_buf);
            psram_test_buf = NULL;
        }
        return;
    }
    if ((!psram_test_buf))
        psram_test_buf = pmem_alloc((PSRAM_TEST_MAX_KB * 1024u), 32,
                                    VMEM_HEAP_HIGH, "psram write test");
    if ((!psram_test_buf)) {
        app_psram_test_kb = 0;
        return;
    }
    // VGA_MODE_NONE では表示用の取得 DMA が PSRAM に一切触れないので、描画中でも書いてよい。
    // それ以外のモードでは、描画が始まったら手を引く（SPEC §3.3）。
    const bool always_ok = ((vga_get_mode() == VGA_MODE_NONE));
    volatile uint32_t *dst = psram_test_buf;
    const unsigned chunk_words = ((PSRAM_TEST_CHUNK_KB * 256u));
    const unsigned total_words = ((app_psram_test_kb * 256u));
    psram_test_line = vga_line_index;
    const uint32_t t0 = time_us_32();
    unsigned w = 0;
    while ((w < total_words)) {
        if (((!always_ok) && video_render_active()))
            break; // 描画が始まったら PSRAM に触れない
        const unsigned n =
            ((((total_words - w) < chunk_words) ? (total_words - w)
                                                : chunk_words));
        for (unsigned i = 0; (i < n); (i++))
            dst[(w + i)] = 0x5A5A5A5Au;
        w += n;
    }
    psram_test_us = ((time_us_32() - t0));
    psram_test_end_line = vga_line_index;
    psram_test_done_kb = ((w / 256u));
}

// 開始をわざと遅らせて late_start を確認する
void app_delay_before_start(void) {
    if ((!app_delay_us))
        return;
    const uint32_t t0 = time_us_32();
    while (((time_us_32() - t0) < app_delay_us))
        tight_loop_contents();
}

void app_test_report(void) {
    if (app_psram_test_kb)
        printf(
            "[run] psram write test: %u KB requested, %u KB done in %u us (%.1f MB/s), line %u -> %u\n",
            app_psram_test_kb, psram_test_done_kb, (unsigned)psram_test_us,
            (psram_test_us ? ((psram_test_done_kb * 1024.0) / psram_test_us)
                           : 0.0),
            (unsigned)psram_test_line, (unsigned)psram_test_end_line);
    if (app_delay_us)
        printf("[run] app delay: %u us before start\n", (unsigned)app_delay_us);
}
