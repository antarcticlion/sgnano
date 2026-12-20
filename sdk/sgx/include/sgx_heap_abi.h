// SGX のヒープの状態と、ファームにある手続き（2026-12-19、ABI 5.49）。
// 中身（malloc の探し方など）はファームの src/sgx/sgx_heap_fw.c に 1 つだけ置き、状態は各
// SGX が .bss に持つ。以前は手続きも SDK の sgx_libc.c にあり、malloc を使う SGX ごとに
// 約 2KB の写しが入っていた。
// 【並びを変えない】古い SGX と新しいファームが同じ構造体を見る。欄を足すときは末尾に
// （struct_size で見分ける）
#ifndef SGX_HEAP_ABI_H
#define SGX_HEAP_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sgx_api.h"

#define SGX_HEAP_MAX_CHUNKS 48u
#define SGX_HEAP_SM_STEP 16u // 小さい確保の組の刻み
#define SGX_HEAP_SM_MAX 512u // 小さい確保の上限（頭も入れて）

// size は頭も入れた大きさ（8 の倍数）
typedef struct sgx_heap_blk {
    uint32_t size;
    uint32_t used;
} sgx_heap_blk_t;
// fixed = sgx_heap_add_region で渡された置き場（返さない）
typedef struct {
    uint8_t *mem;
    uint32_t size, used_blocks;
    bool fixed;
} sgx_heap_chunk_t;

typedef struct {
    uint32_t struct_size; // sizeof(sgx_heap_t)
    const sgx_api_t *api;
    volatile uint8_t *lock; // SRAM のスピンロック（無ければ mx を使う）
    sgx_mutex_t *mx;
    bool mx_tried;
    uint32_t total, free_bytes, peak, in_use;
    uint32_t min_bytes; // 0 なら SGNANO_HEAP_MIN
    uint32_t grow_fail_ms;
    sgx_heap_chunk_t chunks[SGX_HEAP_MAX_CHUNKS];
    // 小さい確保の速い道
    sgx_heap_blk_t *sm_list[SGX_HEAP_SM_MAX / SGX_HEAP_SM_STEP];
    uint8_t *sm_cur;
    uint32_t sm_left;
    uint32_t sm_live, sm_cached, sm_slabs; // 切り分け用
    // 切り分け用: trace_min 以上の malloc をログへ（0 = 出さない）
    uint32_t trace_min;
    unsigned (*backtrace)(uintptr_t *pc, unsigned max);
    uintptr_t image_base;
} sgx_heap_t;

// どれも、足りなければ NULL・false の形で返す（errno は呼び手が書く）
void *sgx_hf_malloc(sgx_heap_t *h, size_t n);
void sgx_hf_free(sgx_heap_t *h, void *q);
void *sgx_hf_realloc(sgx_heap_t *h, void *q, size_t n);
uint32_t sgx_hf_reserve(sgx_heap_t *h, uint32_t bytes);
int sgx_hf_add_region(sgx_heap_t *h, void *p, uint32_t bytes);

#endif
