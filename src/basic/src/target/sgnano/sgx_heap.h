// SG BASIC をファーム内で走らせるときのヒープ（PSRAM）。
// SGX のプログラムと同じセッションのヒープを使い、走らせるたびに前の回の
// ポインタを忘れないよう、確保・解放の入口をここにまとめる。
// 実装は src/basic/src/target/sgnano/target_sgnano.c。
#ifndef SGBASIC_SGX_HEAP_H
#define SGBASIC_SGX_HEAP_H

#include <stddef.h>
#include <stdint.h>

void *sgx_heap_malloc(size_t n);
void sgx_heap_free(void *p);
void *sgx_heap_calloc(size_t a, size_t b);
void *sgx_heap_realloc(void *p, size_t n);
uint32_t sgx_heap_total_bytes(void);
uint32_t sgx_heap_free_bytes(void);
uint32_t sgx_heap_peak_bytes(void);
uint32_t sgx_heap_min_bytes(void);
uint32_t sgx_heap_reserve(
    uint32_t bytes); /* raise the minimum; returns the guaranteed size */
void sgx_heap_reset(
    void); /* forget everything (start of a run; the firmware frees the PSRAM) */

#endif
