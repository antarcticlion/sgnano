// FFT の作業場を取る・返す（2026-10-31、実機だけ）。説明は fft_work.h
#include "dsp/fft_work.h"
#include "dsp/fft_f32.h"
#include "mem/vmem.h"
#include "input/usbkbd.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"
#include "hardware/regs/addressmap.h"

static bool in_psram(const void *p) {
    return ((((uintptr_t)p >= PSRAM_CACHED_BASE) &&
             ((uintptr_t)p < (PSRAM_CACHED_BASE + 0x01000000u))));
}
#ifndef SGNANO_SGCORE
static uint32_t lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
#endif

float *fft_work_get(uint32_t n) {
    const uint32_t bytes = FFT_WORK_BYTES(n);
    usb_lock(); // アリーナはアプリもアプリ時間に触る（アプリは usb_lock を持っている）
    void *p = vmem_alloc(bytes, 8, VMEM_PLANE, "fft work");
    if ((!p)) {
        void *u = pmem_alloc(bytes, 32, VMEM_PLANE, "fft work");
        if (u) {
#ifdef SGNANO_SGCORE
            p = u; // sgcore の pmem_alloc はすでにキャッシュ窓（または SRAM）を返す
#else
            p = (void *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) +
                         PSRAM_CACHED_BASE); // キャッシュを通る窓で使う
            xip_cache_invalidate_range(((uintptr_t)p - XIP_BASE), lines(bytes));
#endif
        }
    }
    usb_unlock();
    return p;
}

void fft_work_put(float *w, uint32_t n) {
    if ((!w))
        return;
    usb_lock();
    if (in_psram(w)) {
#ifdef SGNANO_SGCORE
        (void)n;
        pmem_free(w);
#else
        xip_cache_invalidate_range(
            ((uintptr_t)w - XIP_BASE),
            lines(FFT_WORK_BYTES(
                n))); // 書いた行を捨てる（あとで別の持ち主の上へ書き戻さない）
        pmem_free(
            (void *)(((uintptr_t)w - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
#endif
    } else
        vmem_free(w);
    usb_unlock();
}
