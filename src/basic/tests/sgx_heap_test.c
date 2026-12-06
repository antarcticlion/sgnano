/* Host-side test for the sgnano 256 KiB heap. */
#include "sgx_api.h"
#include "sgx_heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOCK_CHUNK (256u * 1024u)
#define MOCK_SLOTS 32

static unsigned char arena[MOCK_CHUNK * MOCK_SLOTS];
static uint32_t arena_used;
const sgx_api_t *sgx;

static void *mock_psram_alloc(uint32_t bytes, uint32_t align) {
    (void)align;
    bytes = (((bytes + 7u) & (~7u)));
    if (((arena_used + bytes) > sizeof(arena)))
        return NULL;
    void *p = ((arena + arena_used));
    arena_used += bytes;
    return p;
}

static void mock_psram_free(void *p) {
    (void)p;
}

static sgx_api_t mock_api = {
    .psram_alloc = mock_psram_alloc,
    .psram_free = mock_psram_free,
};

int main(void) {
    sgx = (&mock_api);
    void *a = sgx_heap_malloc(1000);
    if (((!a) || (sgx_heap_total_bytes() != (512u * 1024u)))) {
        printf("initial heap: %u\n", sgx_heap_total_bytes());
        return 1;
    }
    void *b = sgx_heap_malloc((450u * 1024u));
    if (((!b) || (sgx_heap_total_bytes() < (768u * 1024u)))) {
        printf("growth: %u free=%u\n", sgx_heap_total_bytes(),
               sgx_heap_free_bytes());
        return 1;
    }
    memset(b, 0x5A, (450u * 1024u));
    sgx_heap_free(b);
    if ((sgx_heap_total_bytes() != (512u * 1024u))) {
        printf("shrink: %u free=%u\n", sgx_heap_total_bytes(),
               sgx_heap_free_bytes());
        return 1;
    }
    unsigned char *c = sgx_heap_malloc((300u * 1024u));
    if ((!c))
        return 1;
    memset(c, 0xA5, (300u * 1024u));
    unsigned char *d = sgx_heap_realloc(c, (500u * 1024u));
    if ((((!d) || (d[0] != 0xA5)) || (d[(299u * 1024u)] != 0xA5)))
        return 1;
    sgx_heap_free(d);
    sgx_heap_free(a);
    if ((sgx_heap_total_bytes() != (512u * 1024u))) {
        printf("final: %u free=%u\n", sgx_heap_total_bytes(),
               sgx_heap_free_bytes());
        return 1;
    }
    printf("heap ok: total=%u free=%u peak=%u\n", sgx_heap_total_bytes(),
           sgx_heap_free_bytes(), sgx_heap_peak_bytes());
    return 0;
}
