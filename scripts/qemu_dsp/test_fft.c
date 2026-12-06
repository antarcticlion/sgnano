// アセンブラの FFT（src/dsp/fft_f32.S）を QEMU で走らせ、入力と結果を 16 進で書き出す（2026-10-31）。
// 比べるのは scripts/test_dsp_asm.py（numpy の FFT）。入力は 32 ビットの線形合同（Python 側と同じ）
#include "dsp/fft_f32.h"
#include <string.h>

void qput_str(const char *s); void qput_hex(uint32_t v); void qput_dec(uint32_t v); void qput_end(void);

static float re[4096], im[4096], work[FFT_WORK_BYTES(4096) / 4u], mag[2049];
static uint32_t seed;
static float rnd(void) {
    seed = seed * 1664525u + 1013904223u;
    return (float)(seed >> 8) * (1.0f / 8388608.0f) - 1.0f;     // [-1, 1)
}
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void dump(const char *tag, const float *a, uint32_t n) {
    qput_str(tag); qput_str(" ");
    for (uint32_t i = 0; i < n; i++) qput_hex(bits(a[i]));
    qput_end();
}

int main(void) {
    for (unsigned m = 1; m <= 12; m++) {
        const uint32_t n = 1u << m;
        for (unsigned inv = 0; inv < 2; inv++) {
            seed = m * 7919u + inv;
            for (uint32_t i = 0; i < n; i++) { re[i] = rnd(); im[i] = rnd(); }
            qput_str("CASE "); qput_dec(n); qput_dec(inv); qput_end();
            dump("IN_RE", re, n); dump("IN_IM", im, n);
            if (fft_f32_split(re, im, n, inv != 0, work)) { qput_str("FAIL split"); qput_end(); return 1; }
            dump("OUT_RE", re, n); dump("OUT_IM", im, n);
        }
        seed = m * 104729u;
        for (uint32_t i = 0; i < n; i++) re[i] = rnd();
        qput_str("REAL "); qput_dec(n); qput_end();
        dump("IN_RE", re, n);
        if (fft_f32_real_mag(re, mag, n, work)) { qput_str("FAIL real"); qput_end(); return 1; }
        dump("MAG", mag, n / 2u + 1u);
    }
    if (fft_f32_split(re, im, 3, false, work) != -1 || fft_f32_split(re, im, 8192, false, work) != -1) { qput_str("FAIL size check"); qput_end(); return 1; }
    qput_str("END"); qput_end();
    return 0;
}
