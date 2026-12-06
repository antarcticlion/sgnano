/*
 * sgx_heap.c - sgnano PSRAM heap with 64 KiB growth/shrink chunks
 *
 * The heap starts at 64 KiB.  It grows by 64 KiB when free space falls below
 * 32 KiB, and returns a completely free chunk when free space is at least
 * 128 KiB.  A script can raise the minimum with sgx_heap_reserve() (for
 * example 512 KiB before loading a large file).  A single unusually large
 * allocation may create a larger dedicated chunk; that is the only case where
 * a chunk is not exactly 64 KiB.
 */
#include "sgx_api.h"
#include "sgnano_heap.h"
#include "sgx_heap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define SGX_HEAP_MAX_CHUNKS 64u
#define SGX_ALIGN8(x) (((x) + 7u) & ~7u)

typedef struct blk {
    uint32_t size;
    uint32_t used;
} blk_t;
typedef struct chunk {
    uint8_t *mem;
    uint32_t size;
    uint32_t used_blocks;
    bool live;
} chunk_t;

/* The chunk table itself lives in PSRAM (sgnano firmware build: the firmware's
 * SRAM is scarce, and the table must start empty on every run).  It is taken
 * on first use and dropped by sgx_heap_reset(); the PSRAM blocks are returned
 * by the firmware when the program ends. */
typedef struct {
    chunk_t *chunks;
    uint32_t heap_total;
    uint32_t heap_free_bytes;
    uint32_t heap_used_bytes;
    uint32_t heap_peak_bytes;
    uint32_t heap_min_bytes;
} sgx_heap_state_t;

#ifdef SGB_MULTI_INST
static sgx_heap_state_t sgx_heaps[SGB_MAX_INST];
static inline sgx_heap_state_t *cur_heap(void) {
    return (&sgx_heaps[sgb_slot()]);
}
#else
static sgx_heap_state_t sgx_heap_one = {.heap_min_bytes = SGNANO_HEAP_MIN};
static inline sgx_heap_state_t *cur_heap(void) {
    return (&sgx_heap_one);
}
#endif

void sgx_heap_reset(void) {
    sgx_heap_state_t *h = cur_heap();
    memset(h, 0, sizeof *h);
    h->heap_min_bytes = SGNANO_HEAP_MIN;
}

uint32_t sgx_heap_min_bytes(void) {
    const sgx_heap_state_t *h = cur_heap();
    return ((h->heap_min_bytes ? h->heap_min_bytes : SGNANO_HEAP_MIN));
}

static void heap_stats_recalc(sgx_heap_state_t *h) {
    uint32_t freeb = 0, usedb = 0;
    if ((!h->chunks))
        return;
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if ((!h->chunks[c].live))
            continue;
        uint8_t *p = h->chunks[c].mem;
        const uint8_t *end = ((p + h->chunks[c].size));
        while ((p < end)) {
            const blk_t *b = (blk_t *)p;
            if (((b->size < sizeof(blk_t)) || (b->size > (uint32_t)(end - p))))
                break;
            if ((!b->used))
                freeb += ((b->size - sizeof(blk_t)));
            else
                usedb += b->size;
            p += b->size;
        }
    }
    h->heap_free_bytes = freeb;
    h->heap_used_bytes = usedb;
    if ((h->heap_total > h->heap_peak_bytes))
        h->heap_peak_bytes = h->heap_total;
}

static bool heap_add_chunk(sgx_heap_state_t *h, uint32_t bytes) {
    bytes =
        ((((bytes + SGNANO_HEAP_CHUNK) - 1u) & (~(SGNANO_HEAP_CHUNK - 1u))));
    if ((bytes < SGNANO_HEAP_CHUNK))
        bytes = SGNANO_HEAP_CHUNK;
    if (((bytes > SGNANO_HEAP_MAX) ||
         (h->heap_total > (SGNANO_HEAP_MAX - bytes))))
        return false;
    for (unsigned i = 0; (i < SGX_HEAP_MAX_CHUNKS); (i++)) {
        if (h->chunks[i].live)
            continue;
        uint8_t *mem = sgx->psram_alloc(bytes, 8);
        if ((!mem))
            return false;
        blk_t *b = (blk_t *)mem;
        b->size = bytes;
        b->used = 0;
        h->chunks[i].mem = mem;
        h->chunks[i].size = bytes;
        h->chunks[i].used_blocks = 0;
        h->chunks[i].live = true;
        h->heap_total += bytes;
        heap_stats_recalc(h);
        return true;
    }
    return false;
}

static bool heap_grow(sgx_heap_state_t *h) {
    return heap_add_chunk(h, SGNANO_HEAP_CHUNK);
}

static bool heap_init(sgx_heap_state_t *h) {
    if ((!h->heap_min_bytes))
        h->heap_min_bytes = SGNANO_HEAP_MIN;
    if (h->heap_total)
        return true;
    if ((!h->chunks)) {
        h->chunks =
            sgx->psram_alloc((sizeof(chunk_t) * SGX_HEAP_MAX_CHUNKS), 8);
        if ((!h->chunks))
            return false;
        memset(h->chunks, 0, (sizeof(chunk_t) * SGX_HEAP_MAX_CHUNKS));
    }
    while ((h->heap_total < h->heap_min_bytes)) {
        if ((!heap_add_chunk(h, SGNANO_HEAP_CHUNK)))
            return false;
    }
    return true;
}

/* Raise the guaranteed minimum.  Returns the minimum (the requested value if
 * it could be reached, otherwise the value that is guaranteed now). */
uint32_t sgx_heap_reserve(uint32_t bytes) {
    sgx_heap_state_t *h = cur_heap();
    if ((!h->heap_min_bytes))
        h->heap_min_bytes = SGNANO_HEAP_MIN;
    if ((bytes < SGNANO_HEAP_MIN))
        bytes = SGNANO_HEAP_MIN;
    if ((bytes > SGNANO_HEAP_MAX))
        bytes = SGNANO_HEAP_MAX;
    if ((bytes > h->heap_min_bytes))
        h->heap_min_bytes = bytes;
    if ((!heap_init(h)))
        return h->heap_total;
    while ((h->heap_total < h->heap_min_bytes)) {
        if ((!heap_grow(h)))
            break;
    }
    return (((h->heap_total < h->heap_min_bytes) ? h->heap_total
                                                 : h->heap_min_bytes));
}

static void heap_shrink(sgx_heap_state_t *h) {
    if ((!h->chunks))
        return;
    while (((h->heap_total > h->heap_min_bytes) &&
            ((h->heap_total - h->heap_used_bytes) >= SGNANO_HEAP_HIGH))) {
        int pick = -1;
        for (unsigned i = 0; (i < SGX_HEAP_MAX_CHUNKS); (i++)) {
            if (((!h->chunks[i].live) || (h->chunks[i].used_blocks != 0)))
                continue;
            if (((h->heap_total - h->chunks[i].size) < h->heap_min_bytes))
                continue;
            if ((pick < 0))
                pick = (int)i;
            /* Prefer returning an ordinary 64 KiB chunk. */
            if ((h->chunks[i].size == SGNANO_HEAP_CHUNK)) {
                pick = (int)i;
                break;
            }
        }
        if ((pick < 0))
            break;
        sgx->psram_free(h->chunks[pick].mem);
        h->heap_total -= h->chunks[pick].size;
        h->chunks[pick].live = false;
        h->chunks[pick].mem = NULL;
        heap_stats_recalc(h);
    }
}

void *sgx_heap_malloc(size_t n) {
    sgx_heap_state_t *h = cur_heap();
    if ((!heap_init(h)))
        return NULL;
    if ((n == 0))
        n = 1;
    if ((n > 0x7FFFFFF0u))
        return NULL;
    uint32_t need = SGX_ALIGN8(((uint32_t)n + sizeof(blk_t)));

    while ((h->heap_free_bytes < SGNANO_HEAP_LOW)) {
        if ((!heap_grow(h)))
            break;
    }

    for (;;) {
        for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
            if ((!h->chunks[c].live))
                continue;
            uint8_t *p = h->chunks[c].mem;
            const uint8_t *end = ((p + h->chunks[c].size));
            while ((p < end)) {
                blk_t *b = (blk_t *)p;
                if (((b->size < sizeof(blk_t)) ||
                     (b->size > (uint32_t)(end - p))))
                    break;
                if (((!b->used) && (b->size >= need))) {
                    if (((b->size - need) >= 32u)) {
                        blk_t *r = (blk_t *)(p + need);
                        r->size = ((b->size - need));
                        r->used = 0;
                        b->size = need;
                    }
                    b->used = 1;
                    h->chunks[c].used_blocks++;
                    heap_stats_recalc(h);
                    if ((h->heap_free_bytes < SGNANO_HEAP_LOW))
                        heap_grow(h);
                    return ((p + sizeof(blk_t)));
                }
                p += b->size;
            }
        }
        uint32_t add =
            (((need > SGNANO_HEAP_CHUNK) ? need : SGNANO_HEAP_CHUNK));
        if ((!heap_add_chunk(h, add)))
            return NULL;
    }
}

void sgx_heap_free(void *q) {
    sgx_heap_state_t *h = cur_heap();
    if (((!q) || (!h->chunks)))
        return;
    uint8_t *p = (((uint8_t *)q - sizeof(blk_t)));
    for (unsigned c = 0; (c < SGX_HEAP_MAX_CHUNKS); (c++)) {
        if ((!h->chunks[c].live))
            continue;
        uint8_t *mem = h->chunks[c].mem;
        const uint8_t *end = ((mem + h->chunks[c].size));
        if (((p < mem) || (p >= end)))
            continue;
        blk_t *b = (blk_t *)p;
        b->used = 0;
        if (h->chunks[c].used_blocks)
            h->chunks[c].used_blocks--;
        uint8_t *scan = mem;
        while ((scan < end)) {
            blk_t *x = (blk_t *)scan;
            if (((x->size < sizeof(blk_t)) ||
                 (x->size > (uint32_t)(end - scan))))
                break;
            if ((!x->used)) {
                blk_t *next = (blk_t *)(scan + x->size);
                while ((((uint8_t *)next < end) && (!next->used))) {
                    x->size += next->size;
                    next = (blk_t *)((uint8_t *)next + next->size);
                }
            }
            scan += x->size;
        }
        heap_stats_recalc(h);
        heap_shrink(h);
        return;
    }
    heap_stats_recalc(h);
}

void *sgx_heap_calloc(size_t a, size_t b) {
    if ((a && (b > (SIZE_MAX / a))))
        return NULL;
    size_t n = ((a * b));
    void *p = sgx_heap_malloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

void *sgx_heap_realloc(void *q, size_t n) {
    if ((!q))
        return sgx_heap_malloc(n);
    if ((!n)) {
        sgx_heap_free(q);
        return NULL;
    }
    const blk_t *b = (blk_t *)((uint8_t *)q - sizeof(blk_t));
    uint32_t old =
        (((b->size >= sizeof(blk_t)) ? (b->size - sizeof(blk_t)) : 0));
    if (((old >= n) && ((old - n) < 32u)))
        return q;
    void *p = sgx_heap_malloc(n);
    if ((!p))
        return NULL;
    memcpy(p, q, ((old < n) ? old : n));
    sgx_heap_free(q);
    return p;
}

uint32_t sgx_heap_peak_bytes(void) {
    return cur_heap()->heap_peak_bytes;
}
uint32_t sgx_heap_total_bytes(void) {
    return cur_heap()->heap_total;
}
uint32_t sgx_heap_free_bytes(void) {
    return cur_heap()->heap_free_bytes;
}
