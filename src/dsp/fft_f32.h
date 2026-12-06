// 単精度の複素 FFT（2026-10-31）。段の計算はアセンブラ（fft_f32.S、Cortex-M33 の FPU: VFMA）。
// 作業場は複素数を (実部, 虚部) の順に並べた float の列（x[2i] = 実部、x[2i+1] = 虚部）。
// 段は radix-2²（2 つの radix-2 の段を 1 回の読み書きにまとめ、複素数の掛け算は 3 回）、回転子は 4096 点の sin の 1/4 周期の表（fft_tab.c、フラッシュ）を間引いて作業場（SRAM）に写したものを引く。
// 結果は radix-2 の DIT（src/sgx/sgx_fft.c の以前の C）と数学的に同じで、違いは丸めだけ。逆変換は 1/n を掛けない。
// SGX（ABI 1.7）・MicroPython の fft・CD のスペクトログラムが使う。
#ifndef SGNANO_DSP_FFT_F32_H
#define SGNANO_DSP_FFT_F32_H

#include <stdbool.h>
#include <stdint.h>

#define FFT_TAB_N 4096u // 表の周期（点の数の上限）
#define FFT_QTAB_LEN                                                           \
    (FFT_TAB_N / 4u + 1u) // sin(2πk/4096) の 1/4 周期（1025 個、フラッシュ）
extern const float fft_qsin4096[FFT_QTAB_LEN];
// 作業場の大きさ（バイト）: 複素数 n 個（8n）と、その n 用の 1/4 周期の表（n/4+1 個）
#define FFT_WORK_BYTES(n) (8u * (n) + 4u * ((n) / 4u + 1u))

// ---- アセンブラ（fft_f32.S、SRAM）----
// re[i] / im[i] を x の位置 bitrev(i) へ写す（im が NULL なら虚部は 0）。log2n = 1..12
void fft_cf32_load_bitrev(float *x, const float *re, const float *im,
                          uint32_t log2n);
// その場で全段を計算する（入力はビット反転の順、出力は自然な順）。inverse = 1 で逆変換
void fft_cf32_stages(
    float *x, uint32_t log2n, uint32_t inverse,
    const float *qtab); // qtab[i] = sin(2πi/n)、i = 0..n/4（fft_make_qtab）
// x を re / im へ分けて写す（n 点）
void fft_cf32_store(const float *x, float *re, float *im, uint32_t n);
// 先頭 count 点の大きさ sqrt(re² + im²) を out へ
void fft_cf32_mag(const float *x, float *out, uint32_t count);

// ---- C ----
// 2〜4096 の 2 のべき乗なら log2(n)、そうでなければ 0
unsigned fft_log2(uint32_t n);
// n 用の 1/4 周期の表（n/4+1 個）を qtab へ作る（フラッシュの表を間引いて写す）
void fft_make_qtab(float *qtab, uint32_t n);
// 分かれた re / im の FFT（その場）。work は FFT_WORK_BYTES(n)（4 バイト整列。SRAM なら速い）。0 = 成功
int fft_f32_split(float *re, float *im, uint32_t n, bool inverse, float *work);
// 実数の入力 in の大きさ |X[k]|（k = 0..n/2）を out へ。work は FFT_WORK_BYTES(n)
int fft_f32_real_mag(const float *in, float *out, uint32_t n, float *work);

#endif
