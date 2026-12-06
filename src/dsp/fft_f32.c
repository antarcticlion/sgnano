// 単精度の複素 FFT の包み（2026-10-31）。説明は fft_f32.h。段の計算は fft_f32.S
#include "dsp/fft_f32.h"
#include <stddef.h>

unsigned fft_log2(uint32_t n) {
    if ((((n < 2u) || (n > FFT_TAB_N)) || (n & (n - 1u))))
        return 0;
    return ((31u - (unsigned)__builtin_clz(n)));
}

void fft_make_qtab(float *qtab, uint32_t n) {
    const uint32_t step = ((FFT_TAB_N / n));
    for (uint32_t i = 0; (i <= (n / 4u)); (i++))
        qtab[i] = fft_qsin4096[(i * step)];
}

int fft_f32_split(float *re, float *im, uint32_t n, bool inverse, float *work) {
    const unsigned m = fft_log2(n);
    if (((((!m) || (!re)) || (!im)) || (!work)))
        return -1;
    float *const qtab = ((work + (2u * n)));
    fft_make_qtab(qtab, n);
    fft_cf32_load_bitrev(work, re, im, m); // 並べ替えは写すときに済ませる
    fft_cf32_stages(work, m, (inverse ? 1u : 0u), qtab);
    fft_cf32_store(work, re, im, n);
    return 0;
}

int fft_f32_real_mag(const float *in, float *out, uint32_t n, float *work) {
    const unsigned m = fft_log2(n);
    if (((((!m) || (!in)) || (!out)) || (!work)))
        return -1;
    float *const qtab = ((work + (2u * n)));
    fft_make_qtab(qtab, n);
    fft_cf32_load_bitrev(work, in, NULL, m);
    fft_cf32_stages(work, m, 0u, qtab);
    fft_cf32_mag(work, out, ((n / 2u) + 1u));
    return 0;
}
