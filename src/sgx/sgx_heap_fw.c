// SGX のヒープの中身（2026-12-19、ABI 5.49、sgx_heap_abi.h）。SDK の sgx_libc.c から移した。
// PSRAM の置き場。64KB から始め、空きが 32KB を切ったら 64KB 増やし、空きが 128KB に
// なったら空いた 64KB の塊を返す。状態（h）は呼び手の SGX の .bss にある。呼ぶのは SGX の
// タスク（Core 1）と Core 0 のサブタスクだけ。コードはフラッシュ（SGX の像のある PSRAM と
// 同じく QMI を通るので、走ってよい時の決まりは変わらない）
#include "sgx_heap_abi.h"

#include <stdio.h>
#include <string.h>

#include "sgnano_heap.h"

static bool sgx_on_core0(sgx_heap_t *h) {
#ifdef SGNANO_SGCORE
    // SMP 版では Core 0 も RTOS タスクなので制限しない
    (void)h;
    return false;
#else
    return ((h->api->core_id && (h->api->core_id() == 0u)));
#endif
}
// 同じ優先度のタスクどうし（2026-11-06）・Core 0 のサブタスクと（2026-11-24）取り合うので、
// SRAM のスピンロックで守る（PSRAM では不可分の命令が効かない）。64 回スピンしたら 50us
// 譲る。SRAM が取れなかったプログラムはミューテックスで
static void heap_lock(sgx_heap_t *h) {
    if ((!h->min_bytes)) // はじめて使う（状態は 0 で始まる）
        h->min_bytes = SGNANO_HEAP_MIN;
    volatile uint8_t *lk = h->lock;
    if (lk) {
        unsigned spins = 0;
        while ((__atomic_exchange_n((&lk[0]), 1u, __ATOMIC_ACQUIRE) != 0u)) {
            if (((++spins) >= 64u)) {
                spins = 0;
                h->api->sleep_us(50u);
            }
        }
        return;
    }
    if (((!h->mx) && (!h->mx_tried))) {
        h->mx_tried = true;
        h->mx = h->api->mutex_new();
    }
    if (h->mx)
        (void)h->api->mutex_lock(h->mx, SGX_WAIT_FOREVER);
}
static void heap_unlock(sgx_heap_t *h) {
    volatile uint8_t *lk = h->lock;
    if (lk) {
        __atomic_store_n((&lk[0]), 0u, __ATOMIC_RELEASE);
        return;
    }
    if (h->mx)
        h->api->mutex_unlock(h->mx);
}

// 空きの数え直し（全部の塊をたどる）。ふだんは malloc / free が free_bytes を差分で直す
// （2026-11-06: 毎回たどっていて、余りのページ 1.8MB を足した POV-Ray では malloc が core1 の
// 時間の 2 割を使っていた）。塊を返したときだけ呼ぶ
static void heap_stats(sgx_heap_t *h) {
    uint32_t fr = 0;
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if ((!h->chunks[c].mem))
            continue;
        uint8_t *p = h->chunks[c].mem;
        const uint8_t *end = ((p + h->chunks[c].size));
        while ((p < end)) {
            const sgx_heap_blk_t *b = (const sgx_heap_blk_t *)p;
            if (((b->size < sizeof(sgx_heap_blk_t)) ||
                 (b->size > (uint32_t)(end - p))))
                break;
            if ((!b->used))
                fr += ((b->size - sizeof(sgx_heap_blk_t)));
            p += b->size;
        }
    }
    h->free_bytes = fr;
}
static bool heap_add(sgx_heap_t *h, uint32_t bytes) {
    if (sgx_on_core0(h))
        return false;
    bytes =
        ((((bytes + SGNANO_HEAP_CHUNK) - 1u) & (~(SGNANO_HEAP_CHUNK - 1u))));
    if ((bytes < SGNANO_HEAP_CHUNK))
        bytes = SGNANO_HEAP_CHUNK;
    if (((bytes > SGNANO_HEAP_MAX) || (h->total > (SGNANO_HEAP_MAX - bytes))))
        return false;
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if (h->chunks[c].mem)
            continue;
        uint8_t *mem = h->api->psram_alloc(bytes, 8);
        if ((!mem))
            return false;
        ((sgx_heap_blk_t *)mem)->size = bytes;
        ((sgx_heap_blk_t *)mem)->used = 0;
        h->chunks[c].mem = mem;
        h->chunks[c].size = bytes;
        h->chunks[c].used_blocks = 0;
        h->chunks[c].fixed = false;
        h->total += bytes;
        h->free_bytes += ((bytes - (uint32_t)sizeof(sgx_heap_blk_t)));
        return true;
    }
    return false;
}
static bool heap_up(sgx_heap_t *h) {
    if (h->total)
        return true;
    while ((h->total < h->min_bytes))
        if ((!heap_add(h, SGNANO_HEAP_CHUNK)))
            return false;
    return true;
}
static uint32_t heap_reserve_unlocked(sgx_heap_t *h, uint32_t bytes) {
    if ((bytes < SGNANO_HEAP_MIN))
        bytes = SGNANO_HEAP_MIN;
    if ((bytes > SGNANO_HEAP_MAX))
        bytes = SGNANO_HEAP_MAX;
    if ((bytes > h->min_bytes))
        h->min_bytes = bytes;
    if ((!heap_up(h)))
        return h->total;
    while ((h->total < h->min_bytes))
        if ((!heap_add(h, SGNANO_HEAP_CHUNK)))
            break;
    return (((h->total < h->min_bytes) ? h->total : h->min_bytes));
}
static void heap_shrink(sgx_heap_t *h) {
    if (sgx_on_core0(h))
        return;
    while (((h->total > h->min_bytes) &&
            ((h->total - h->in_use) >= SGNANO_HEAP_HIGH))) {
        int pick = -1;
        for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
            if ((((!h->chunks[c].mem) || h->chunks[c].used_blocks) ||
                 h->chunks[c].fixed))
                continue;
            if (((h->total - h->chunks[c].size) < h->min_bytes))
                continue;
            if ((pick < 0))
                pick = (int)c;
            if ((h->chunks[c].size == SGNANO_HEAP_CHUNK)) {
                pick = (int)c;
                break;
            }
        }
        if ((pick < 0))
            break;
        h->api->psram_free(h->chunks[pick].mem);
        h->total -= h->chunks[pick].size;
        h->chunks[pick].mem = NULL;
        h->chunks[pick].size = 0;
        heap_stats(h);
    }
}
// 前もって伸ばす（空きが SGNANO_HEAP_LOW を切ったとき）のに失敗したら、0.5 秒は前もって
// 伸ばさない（2026-11-06）。PSRAM が尽きると malloc のたびにファームの psram_alloc が断って
// UART に知らせを書き（1 回 約 1ms）、POV-Ray の受け手のタスクが 1 秒に 9 ブロックまで遅く
// なった。入る空きが本当に無いときは今までどおり毎回伸ばしてみる（足りないのに NULL を
// 返さない）
static bool heap_grow_ahead(sgx_heap_t *h) {
    if (sgx_on_core0(h))
        return false;
    if ((h->grow_fail_ms && ((h->api->ms() - h->grow_fail_ms) < 500u)))
        return false;
    if (heap_add(h, SGNANO_HEAP_CHUNK)) {
        h->grow_fail_ms = 0;
        return true;
    }
    h->grow_fail_ms = ((h->api->ms() | 1u));
    return false;
}
static void *malloc_unlocked(sgx_heap_t *h, size_t n) {
    if (((!heap_up(h)) || (n > 0x7FFFFFF0u))) {
        return NULL;
    }
    const uint32_t need =
        (((((uint32_t)n + sizeof(sgx_heap_blk_t)) + 7u) & (~7u)));
    while ((h->free_bytes < SGNANO_HEAP_LOW))
        if ((!heap_grow_ahead(h)))
            break;
    for (;;) {
        for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
            if ((!h->chunks[c].mem))
                continue;
            uint8_t *p = h->chunks[c].mem;
            const uint8_t *end = ((p + h->chunks[c].size));
            while ((p < end)) {
                sgx_heap_blk_t *b = (sgx_heap_blk_t *)p;
                if (((b->size < sizeof(sgx_heap_blk_t)) ||
                     (b->size > (uint32_t)(end - p))))
                    break;
                if (b->used) {
                    p += b->size;
                    continue;
                }
                while ((((p + b->size) < end) &&
                        (!((sgx_heap_blk_t *)(p + b->size))->used))) {
                    b->size += ((sgx_heap_blk_t *)(p + b->size))->size;
                    h->free_bytes += (uint32_t)sizeof(sgx_heap_blk_t);
                } // うしろの空きとつなぐ
                if ((b->size < need)) {
                    p += b->size;
                    continue;
                }
                if (((b->size - need) >= 32u)) {
                    sgx_heap_blk_t *r = (sgx_heap_blk_t *)(p + need);
                    r->size = ((b->size - need));
                    r->used = 0;
                    b->size = need;
                    h->free_bytes -= need;
                } else
                    h->free_bytes -=
                        ((b->size - (uint32_t)sizeof(sgx_heap_blk_t)));
                b->used = 1;
                h->chunks[c].used_blocks++;
                h->in_use += b->size;
                if ((h->in_use > h->peak))
                    h->peak = h->in_use;
                if ((h->free_bytes < SGNANO_HEAP_LOW))
                    (void)heap_grow_ahead(h);
                return ((p + sizeof(sgx_heap_blk_t)));
            }
        }
        const uint32_t add =
            (((need > SGNANO_HEAP_CHUNK) ? need : SGNANO_HEAP_CHUNK));
        if ((!heap_add(h, add))) {
            return NULL;
        }
    }
}
static void free_unlocked(sgx_heap_t *h, void *q) {
    if ((!q))
        return;
    sgx_heap_blk_t *b =
        (sgx_heap_blk_t *)((uint8_t *)q - sizeof(sgx_heap_blk_t));
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if ((!h->chunks[c].mem))
            continue;
        uint8_t *mem = h->chunks[c].mem;
        const uint8_t *end = ((mem + h->chunks[c].size));
        if ((((uint8_t *)b < mem) || ((uint8_t *)b >= end)))
            continue;
        const uint32_t sz = b->size;
        b->used = 0;
        if (h->chunks[c].used_blocks)
            h->chunks[c].used_blocks--;
        h->in_use -= sz;
        h->free_bytes += ((sz - (uint32_t)sizeof(sgx_heap_blk_t)));
        heap_shrink(h);
        return;
    }
}
// 切り分け用: 大きな malloc を、呼び出しの道筋（SGX の側の sgx_heap_backtrace があれば）
// つきでログへ。番地は像の頭からの位置なので、nm の値と比べられる
static void heap_trace(sgx_heap_t *h, size_t n, const void *p) {
    uintptr_t pc[8];
    const unsigned bn = (h->backtrace ? h->backtrace(pc, 8u) : 0u);
    char line[200];
    int k = snprintf(line, sizeof line,
                     "[heap] malloc %lu -> %p in use %lu:", (unsigned long)n, p,
                     (unsigned long)h->in_use);
    for (unsigned i = 0;
         (((i < bn) && (k > 0)) && (k < ((int)sizeof line - 12))); (i++))
        k += snprintf((line + k), (sizeof line - (size_t)k), " %lx",
                      (unsigned long)(pc[i] - h->image_base));
    if (((k > 0) && (k < ((int)sizeof line - 1)))) {
        line[(k++)] = '\n';
        h->api->log(line, (unsigned)k);
    }
}
// ---- 小さい確保の速い道（2026-11-07）----
// 頭も入れて 512 バイトまでは、16 バイトごとの大きさの組（32 組）に分け、返されたものを組
// ごとの鎖に積んで次に使う。新しいものは 16KB の塊（malloc_unlocked から取る）を頭から
// 切り出す。塊は返さない（組の鎖に戻るだけ）。それより大きいものは塊の頭から探す。
// POV-Ray は小さな確保が非常に多く（ホストで 1 枚に 270 万回）、余りのページ 1.8MB を
// ヒープに足すと頭から探す道が数千の塊をたどり、core1 の時間の 7 割が malloc だった
#define SM_SLAB (16u * 1024u)
// blk の used: 今までの道は 1 / 0、小さい道は使っている 3・返されて鎖にいる 5
#define SM_USED 3u
#define SM_FREE 5u
static void *small_alloc(sgx_heap_t *h, uint32_t need) {
    const unsigned c = (((need / SGX_HEAP_SM_STEP) - 1u));
    sgx_heap_blk_t *b = h->sm_list[c];
    if (b) {
        h->sm_list[c] = (*(sgx_heap_blk_t **)(void *)(b + 1));
        b->used = SM_USED;
        h->sm_live += need;
        h->sm_cached -= need;
        return ((b + 1));
    }
    if ((h->sm_left < need)) {
        uint8_t *slab = malloc_unlocked(h, (SM_SLAB - sizeof(sgx_heap_blk_t)));
        if ((!slab))
            return NULL;
        h->sm_cur = slab;
        h->sm_left = (((SM_SLAB - (uint32_t)sizeof(sgx_heap_blk_t)) &
                       (~(SGX_HEAP_SM_STEP - 1u))));
        h->sm_slabs++;
    }
    b = (sgx_heap_blk_t *)(void *)h->sm_cur;
    h->sm_cur += need;
    h->sm_left -= need;
    b->size = need;
    b->used = SM_USED;
    h->sm_live += need;
    return ((b + 1));
}
void *sgx_hf_malloc(sgx_heap_t *h, size_t n) {
    const uint32_t need =
        (((n <= SGX_HEAP_SM_MAX)
              ? (((((uint32_t)n + (uint32_t)sizeof(sgx_heap_blk_t)) +
                   SGX_HEAP_SM_STEP) -
                  1u) &
                 (~(SGX_HEAP_SM_STEP - 1u)))
              : 0u));
    heap_lock(h);
    void *p = (((need && (need <= SGX_HEAP_SM_MAX)) ? small_alloc(h, need)
                                                    : malloc_unlocked(h, n)));
    heap_unlock(h);
    if ((h->trace_min && (n >= h->trace_min)))
        heap_trace(h, n, p);
    return p;
}
void sgx_hf_free(sgx_heap_t *h, void *q) {
    if ((!q))
        return;
    sgx_heap_blk_t *b =
        (sgx_heap_blk_t *)((uint8_t *)q - sizeof(sgx_heap_blk_t));
    heap_lock(h);
    if ((b->used == SM_USED)) { // 小さい道: 組の鎖に積む
        const unsigned c = (((b->size / SGX_HEAP_SM_STEP) - 1u));
        b->used = SM_FREE;
        h->sm_live -= b->size;
        h->sm_cached += b->size;
        *(sgx_heap_blk_t **)(void *)(b + 1) = h->sm_list[c];
        h->sm_list[c] = b;
    } else
        free_unlocked(h, q);
    heap_unlock(h);
}
// 置き場をヒープに足す（2026-11-06）。fb_lend_spare で借りたページなど、プログラムの終わりまで
// 持つものに使う。返さないので、終わる前に元へ返すときはその前に使い終えること
int sgx_hf_add_region(sgx_heap_t *h, void *p, uint32_t bytes) {
    uint8_t *m = (uint8_t *)(((uintptr_t)p + 7u) & (~(uintptr_t)7u));
    if (((!p) || (bytes < ((uint32_t)(m - (uint8_t *)p) + 256u))))
        return -1;
    bytes = (((bytes - (uint32_t)(m - (uint8_t *)p)) & (~7u)));
    heap_lock(h);
    int rc = -1;
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if (h->chunks[c].mem)
            continue;
        ((sgx_heap_blk_t *)m)->size = bytes;
        ((sgx_heap_blk_t *)m)->used = 0;
        h->chunks[c].mem = m;
        h->chunks[c].size = bytes;
        h->chunks[c].used_blocks = 0;
        h->chunks[c].fixed = true;
        h->total += bytes;
        h->free_bytes += ((bytes - (uint32_t)sizeof(sgx_heap_blk_t)));
        rc = 0;
        break;
    }
    heap_unlock(h);
    return rc;
}
void *sgx_hf_realloc(sgx_heap_t *h, void *q, size_t n) {
    if ((!q))
        return sgx_hf_malloc(h, n);
    if ((!n)) {
        sgx_hf_free(h, q);
        return NULL;
    }
    const sgx_heap_blk_t *b =
        (const sgx_heap_blk_t *)((uint8_t *)q - sizeof(sgx_heap_blk_t));
    const size_t old = ((b->size - sizeof(sgx_heap_blk_t)));
    if ((old >= n))
        return q;
    void *p = sgx_hf_malloc(h, n);
    if (p) {
        memcpy(p, q, old);
        sgx_hf_free(h, q);
    }
    return p;
}
uint32_t sgx_hf_reserve(sgx_heap_t *h, uint32_t bytes) {
    heap_lock(h);
    const uint32_t r = heap_reserve_unlocked(h, bytes);
    heap_unlock(h);
    return r;
}
