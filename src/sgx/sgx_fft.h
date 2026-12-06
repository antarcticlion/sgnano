// SGX の FFT（2026-10-30、ABI 1.7）。2026-10-31 から計算は src/dsp/fft_f32（アセンブラ）。作業場の確保は呼び手（sgx.c）がする。
#ifndef SGNANO_SGX_FFT_H
#define SGNANO_SGX_FFT_H

#include <stdbool.h>
#include <stdint.h>

#define SGX_FFT_MAX 4096u

// 2 のべき乗か（2〜4096）
bool sgx_fft_size_ok(uint32_t n);

// 複素 FFT（その場）。work は FFT_WORK_BYTES(n) バイト（fft_work_get）。逆変換は 1/n を掛けない。戻り値 0 = 成功、-1 = 引数が悪い
int sgx_fft_core(float *re, float *im, uint32_t n, bool inverse, float *work);

// 実数入力の FFT の振幅。out[0..n/2] に |X[k]| が入る。work は FFT_WORK_BYTES(n) バイト。戻り値 0 = 成功、-1 = 引数が悪い
int sgx_fft_real_core(const float *in, float *out, uint32_t n, float *work);

#endif
