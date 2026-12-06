#include "sgx_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

static volatile uint32_t g_iters = 0;
static volatile int g_stop = 0;
static volatile int g_bad_rc = 999;
static uint32_t *g_psram_buf = NULL;
static const uint32_t BUF_WORDS = 65536; // 256 KB

static void c0_burn(void *arg) {
    (void)arg;
    volatile uint32_t acc = 1;
    volatile float f = 1.0001f;
    while (!g_stop && !sgx->stop_requested()) {
        for (int i = 0; i < 4096; i++) {
            acc = acc * 1664525u + 1013904223u;
            f = f * 1.00001f + 0.00001f;
            if (f > 1000.0f) f = 1.0001f;
        }
        g_iters++;
    }
}

static void c0_psram(void *arg) {
    (void)arg;
    uint32_t *p = g_psram_buf;
    uint32_t v = 0x12345678u;
    while (!g_stop && !sgx->stop_requested()) {
        for (uint32_t i = 0; i < BUF_WORDS; i++) {
            p[i] = v ^ i;
        }
        uint32_t sum = 0;
        for (uint32_t i = 0; i < BUF_WORDS; i++) {
            sum ^= p[i];
        }
        v += sum | 1u;
        g_iters++;
    }
}

static void c0_badapi(void *arg) {
    (void)arg;
    const char *av[] = { "S:/sbin/ps.sgx" };
    g_bad_rc = sgx->spawn("S:/sbin/ps.sgx", 1, av);
    g_iters = 1;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    const char *mode = (argc > 1) ? argv[1] : "burn";
    uint32_t dur_ms = 60000;
    if (argc > 2) {
        dur_ms = 0;
        for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++)
            dur_ms = dur_ms * 10u + (uint32_t)(*p - '0');
    }

    if (strcmp(mode, "badapi") == 0) {
        sgx_task_t *t = sgx->task_create_core0(c0_badapi, NULL, 4096, true, "c0bad");
        if (!t) { printf("[C0-BAD] create failed\n"); return 1; }
        sgx->task_join(t, 3000000u);
        printf("[C0-BAD] spawn_from_c0 rc=%d (expect <0)\n", g_bad_rc);
        return 0;
    }

    if (strcmp(mode, "psram") == 0) {
        g_psram_buf = (uint32_t *)malloc(BUF_WORDS * sizeof(uint32_t));
        if (!g_psram_buf) { printf("[C0-PSRAM] malloc failed\n"); return 1; }
        sgx_task_t *t = sgx->task_create_core0(c0_psram, NULL, 4096, true, "c0psram");
        if (!t) { free(g_psram_buf); printf("[C0-PSRAM] create failed\n"); return 1; }
        uint32_t t0 = sgx->ms();
        while ((sgx->ms() - t0) < dur_ms && !sgx->stop_requested()) sgx->sleep_us(50000u);
        g_stop = 1;
        sgx->task_join(t, 2000000u);
        free(g_psram_buf);
        printf("[C0-PSRAM] DONE iters=%u\n", (unsigned)g_iters);
        return 0;
    }

    const bool use_sram = (strcmp(mode, "burnp") != 0);
    sgx_task_t *t = sgx->task_create_core0(c0_burn, NULL, 4096, use_sram, use_sram ? "c0burn" : "c0burnp");
    if (!t) { printf("[C0-BURN] create failed\n"); return 1; }
    uint32_t t0 = sgx->ms();
    while ((sgx->ms() - t0) < dur_ms && !sgx->stop_requested()) sgx->sleep_us(50000u);
    g_stop = 1;
    sgx->task_join(t, 2000000u);
    printf("[C0-BURN%s] DONE iters=%u\n", use_sram ? "" : "P", (unsigned)g_iters);
    return 0;
}
