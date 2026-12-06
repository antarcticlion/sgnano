// SGX の FFT（2026-10-30、ABI 1.7）。2〜4096 点。
// 【2026-10-31】計算を src/dsp/fft_f32（radix-2² のアセンブラ、回転子は表）へ移した。以前の radix-2 の C は回転子を毎回
// cosf / sinf で作り、4096 点で 112ms かかっていた
#include "sgx/sgx_fft.h"
#include "dsp/fft_f32.h"

bool sgx_fft_size_ok(uint32_t n) {
    return ((fft_log2(n) != 0));
}

int sgx_fft_core(float *re, float *im, uint32_t n, bool inverse, float *work) {
    return fft_f32_split(re, im, n, inverse, work);
}

int sgx_fft_real_core(const float *in, float *out, uint32_t n, float *work) {
    return fft_f32_real_mag(in, out, n, work);
}
