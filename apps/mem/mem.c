// mem.sgx（2026-11-02）: メモリの使用状況。S:/sbin/mem から PATH で呼ぶ。
// SRAM・PSRAM のアリーナ、アプリが借りている量、sgsh のヒープとバックログを出す。
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static void out(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}

static unsigned percent(uint32_t used, uint32_t total) {
    if ((!total))
        return 0;
    return (unsigned)((((uint64_t)used * 100u) + (total / 2u)) / total);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    sgx_mem_info_t m;
    api->mem_info((&m));
    char b[256];

    out("Memory\n");
    if (m.sram_total) {
        const uint32_t used = ((m.sram_total - m.sram_free));
        snprintf(b, sizeof b,
                 "  SRAM   %8lu / %8lu B (%3u%%)  free %8lu (largest %8lu)\n",
                 (unsigned long)used, (unsigned long)m.sram_total,
                 percent(used, m.sram_total), (unsigned long)m.sram_free,
                 (unsigned long)m.sram_largest);
        out(b);
    }
    if (m.psram_total) {
        const uint32_t used = ((m.psram_total - m.psram_free));
        snprintf(b, sizeof b,
                 "  PSRAM  %8lu / %8lu B (%3u%%)  free %8lu (largest %8lu)\n",
                 (unsigned long)used, (unsigned long)m.psram_total,
                 percent(used, m.psram_total), (unsigned long)m.psram_free,
                 (unsigned long)m.psram_largest);
        out(b);
    }
    snprintf(b, sizeof b, "  apps   %lu blocks: SRAM %lu B, PSRAM %lu B\n",
             (unsigned long)m.app_count, (unsigned long)m.app_sram_bytes,
             (unsigned long)m.app_psram_bytes);
    out(b);
    if (m.shell_heap_total) {
        const uint32_t used = ((m.shell_heap_total - m.shell_heap_free));
        snprintf(b, sizeof b,
                 "  sgsh   heap %8lu / %8lu B (%3u%%)  backlog %lu lines\n",
                 (unsigned long)used, (unsigned long)m.shell_heap_total,
                 percent(used, m.shell_heap_total),
                 (unsigned long)m.shell_backlog_lines);
    } else {
        snprintf(b, sizeof b, "  sgsh   not running (backlog %lu lines)\n",
                 (unsigned long)m.shell_backlog_lines);
    }
    out(b);
    return 0;
}
