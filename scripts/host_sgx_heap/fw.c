// ファームの SGX のヒープ（src/sgx/sgx_heap_fw.c、ABI 5.49）のホスト試験（2026-12-19）。
// PSRAM の代わりに malloc を配る偽の表で、乱数の確保・伸ばす・返すをし、中身の番兵と数の帳尻、
// 取れないときの NULL、足した置き場、塊を返すことを見る
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgx_heap_abi.h"

static uint32_t budget = 3u * 1024u * 1024u;
static unsigned n_alloc, n_free, n_log;
static uint32_t now;
static struct {
    void *p;
    uint32_t n;
} held[64];
static void *mk(uint32_t bytes, uint32_t align) {
    (void)align;
    if ((bytes > budget))
        return NULL;
    for (unsigned i = 0; (i < 64u); (i++))
        if ((!held[i].p)) {
            held[i].p = malloc(bytes);
            held[i].n = bytes;
            memset(held[i].p, 0xA5, bytes); // 実機と同じく 0 ではない
            budget -= bytes;
            n_alloc++;
            return held[i].p;
        }
    return NULL;
}
static void rm(void *p) {
    for (unsigned i = 0; (i < 64u); (i++))
        if ((held[i].p == p)) {
            budget += held[i].n;
            held[i].p = NULL;
            free(p);
            n_free++;
            return;
        }
    abort(); // 知らない番地を返した
}
static uint32_t ms(void) {
    return (now += 7u);
}
static void lg(const char *s, unsigned n) {
    (void)s;
    (void)n;
    n_log++;
}
static void slp(uint32_t us) {
    (void)us;
    abort(); // 取り合いは無いはず（印の下ろし忘れ）
}
static unsigned core(void) {
    return 1u;
}

static uint32_t st = 12345u;
static uint32_t rnd(void) {
    st ^= (st << 13);
    st ^= (st >> 17);
    st ^= (st << 5);
    return st;
}

int main(void) {
    static sgx_api_t api;
    static sgx_heap_t h;
    static uint8_t lock[4];
    api.size = sizeof api;
    api.psram_alloc = mk;
    api.psram_free = rm;
    api.ms = ms;
    api.log = lg;
    api.sleep_us = slp;
    api.core_id = core;
    h.struct_size = sizeof h;
    h.api = &api;
    h.lock = lock;
    enum { N = 600 };
    static uint8_t *p[N];
    static uint32_t len[N];
    static uint8_t tag[N];
    unsigned fails = 0;
    for (unsigned it = 0; (it < 400000u); (it++)) {
        const unsigned i = (rnd() % N);
        for (uint32_t k = 0; (p[i] && (k < len[i])); (k += ((len[i] / 7u) + 1u)))
            assert(p[i][k] == tag[i]);
        assert((!p[i]) || (p[i][len[i] - 1u] == tag[i]));
        const uint32_t n = (((rnd() & 7u) ? (rnd() % 700u) : (rnd() % 30000u)) + 1u);
        uint8_t *q;
        if ((rnd() & 1u)) {
            q = sgx_hf_realloc(&h, p[i], n);
            if ((!q)) {
                fails++;
                continue;
            }
            if (p[i])
                assert(q[((n < len[i]) ? n : len[i]) - 1u] == tag[i]);
        } else {
            sgx_hf_free(&h, p[i]);
            p[i] = NULL;
            if ((rnd() % 3u) == 0u)
                continue;
            q = sgx_hf_malloc(&h, n);
            if ((!q)) {
                fails++;
                continue;
            }
        }
        assert(((uintptr_t)q & 7u) == 0u);
        p[i] = q;
        len[i] = n;
        tag[i] = (uint8_t)rnd();
        memset(q, tag[i], n);
        assert(!lock[0]);
    }
    const uint32_t peak = h.peak;
    for (unsigned i = 0; (i < N); (i++))
        sgx_hf_free(&h, p[i]);
    assert((h.sm_live == 0u) && (n_free > 0u) && (fails > 0u));
    assert(sgx_hf_malloc(&h, 0x7FFFFFFFu) == NULL);
    // 最小値・足した置き場・知らせ
    static uint8_t extra[200000];
    assert(sgx_hf_reserve(&h, (1024u * 1024u)) >= (1024u * 1024u));
    const uint32_t t0 = h.total;
    assert(sgx_hf_add_region(&h, (extra + 1), (sizeof extra - 1u)) == 0);
    assert(h.total > t0);
    h.trace_min = 1000u;
    void *a = sgx_hf_malloc(&h, 2000u);
    assert(a && (n_log == 1u));
    sgx_hf_free(&h, a);
    printf("host_sgx_heap_fw: ok (peak %u, chunks +%u -%u, refused %u)\n",
           (unsigned)peak, n_alloc, n_free, fails);
    return 0;
}
