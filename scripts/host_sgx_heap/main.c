// SG BASIC の PSRAM ヒープ（2026-11-03）のホスト試験。
// 実機の sgx_heap.c を、PSRAM の代わりにホストの配列を配る偽の sgx_api_t で動かす。
//   64KB から始まる / 空きが 32KB を切ったら 64KB 増える / 空きが 128KB で 64KB 返す /
//   sgx_heap_reserve(512KB) で最小値を上げる / 大きな 1 つの確保はその大きさの塊を作る
#include "sgx_api.h"
#include "sgx_heap.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned char arena[8u * 1024u * 1024u];
static size_t used;
static void *mock_alloc(uint32_t bytes, uint32_t align) {
    if (align < 8u) align = 8u;
    const size_t p = (used + align - 1u) & ~(size_t)(align - 1u);
    if (p + bytes > sizeof arena) return NULL;
    used = p + bytes;
    return arena + p;
}
static void mock_free(void *p) { (void)p; }   // 返した塊の再利用は実機の pmem がする。ここでは合計だけ見る
static const sgx_api_t api = {
    .size = sizeof(sgx_api_t),
    .psram_alloc = mock_alloc,
    .psram_free = mock_free,
    .psram_largest = NULL,
};
const sgx_api_t *sgx;

int main(void) {
    sgx = &api;
    sgx_heap_reset();
    assert(sgx_heap_total_bytes() == 0);
    assert(sgx_heap_min_bytes() == 64u * 1024u);

    void *p = sgx_heap_malloc(1000);
    assert(p && sgx_heap_total_bytes() == 64u * 1024u);
    void *q = sgx_heap_malloc(60u * 1024u);          // 64KB の塊の残りでは足りない -> +64KB
    assert(q && sgx_heap_total_bytes() == 128u * 1024u);
    sgx_heap_free(q);
    sgx_heap_free(p);
    assert(sgx_heap_total_bytes() == 64u * 1024u);   // 空き 128KB -> 64KB を返す

    assert(sgx_heap_reserve(512u * 1024u) == 512u * 1024u);
    assert(sgx_heap_total_bytes() == 512u * 1024u);
    assert(sgx_heap_min_bytes() == 512u * 1024u);

    void *r = sgx_heap_malloc(300u * 1024u);         // 64KB の塊には入らない -> その大きさの塊
    assert(r && sgx_heap_total_bytes() > 512u * 1024u);
    sgx_heap_free(r);
    assert(sgx_heap_total_bytes() == 512u * 1024u);  // 最小値 512KB までは返す
    assert(sgx_heap_min_bytes() == 512u * 1024u);

    void *s = sgx_heap_malloc(40u * 1024u);
    assert(s);
    void *t = sgx_heap_realloc(s, 80u * 1024u);
    assert(t);
    sgx_heap_free(t);
    assert(sgx_heap_total_bytes() == 512u * 1024u);

    printf("host_sgx_heap: ok (peak %u, total %u, free %u, min %u)\n",
           sgx_heap_peak_bytes(), sgx_heap_total_bytes(), sgx_heap_free_bytes(), sgx_heap_min_bytes());
    return 0;
}
