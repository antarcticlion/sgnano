// FFT の作業場（FFT_WORK_BYTES(n)）を取る・返す（2026-10-31）。SRAM のアリーナに取れればそこ（速い）、だめなら PSRAM（キャッシュを通る窓）。
// アリーナは usb_lock の中で触る（SGX の a_psram_alloc と同じ）。SGX・MicroPython のタスクから呼ぶ（アプリ時間の外）
#ifndef SGNANO_DSP_FFT_WORK_H
#define SGNANO_DSP_FFT_WORK_H

#include <stdint.h>

float *fft_work_get(uint32_t n); // 取れなければ NULL
void fft_work_put(float *w, uint32_t n);

#endif
