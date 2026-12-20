// sgcore のメモリ（2026-12-19）。src/mem/vmem.h・appmem.h の口だけを同じにし
// た、2 つの塊（SRAM・PSRAM）の先頭適合。ふつうのファームの vmem.c は「RTOS
// は core1だけ」「PSRAM は必ずある」の作りなので使わない。
// PSRAM が無ければ、PSRAM の口（pmem_*・app_alloc_psram*）も SRAM から出す
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "pico.h"
#include "psram/psram.h"

#define MAGIC_USED 0x55534544u
#define MAGIC_FREE 0x46524545u
typedef struct blk {
    uint32_t magic, size; // size は見出しを除く
    struct blk *prev, *next;
    const char *name;
    uint32_t pad[3]; // 中身を 32 バイトにそろえる
} blk_t;
_Static_assert(((sizeof(blk_t) % 32u) == 0), "block header keeps 32 B");

typedef struct {
    blk_t *first;
    uint32_t total;
} heap_t;
static heap_t sram, psram;
static bool have_psram, locking;
static mb_mutex_t mx;
static const char *last_err = "";

static void lock(void) {
    if (locking)
        mb_mutex_lock_always((&mx));
}
static void unlock(void) {
    if (locking)
        (void)mb_mutex_unlock((&mx));
}
void mem_start_lock(void) {
    mb_mutex_init((&mx), "memory");
    locking = true;
}

static void heap_init(heap_t *h, uintptr_t a, uintptr_t e) {
    a = (((a + 31u) & (~(uintptr_t)31u)));
    e &= (~(uintptr_t)31u);
    blk_t *b = (blk_t *)a;
    memset(b, 0, sizeof *b);
    b->magic = MAGIC_FREE;
    b->size = (uint32_t)((e - a) - sizeof *b);
    h->first = b;
    h->total = (uint32_t)(e - a);
}
static void bad(const char *what, const void *p) {
    printf("[mem] %s at %p\n", what, p);
}
// b を n バイトに縮めて、残りを空きにする
static void split(blk_t *b, uint32_t n) {
    if ((b->size < ((n + sizeof(blk_t)) + 32u)))
        return;
    blk_t *r = (blk_t *)((uint8_t *)(b + 1) + n);
    r->magic = MAGIC_FREE;
    r->size = (uint32_t)((b->size - n) - sizeof(blk_t));
    r->prev = b;
    r->next = b->next;
    r->name = NULL;
    if (b->next)
        b->next->prev = r;
    b->next = r;
    b->size = n;
}
// high: 空きの上の端から取る（長く持つ小さいものを寄せ、下の空きを割らない）
static void *take(heap_t *h, size_t bytes, size_t align, bool high,
                  const char *name) {
    if ((((!h->first) || (!bytes)) || (align > 32u)))
        return NULL;
    const uint32_t n = (uint32_t)(((bytes + 31u) & (~(size_t)31u)));
    lock();
    blk_t *hit = NULL;
    for (blk_t *b = h->first; b; (b = b->next)) {
        if (((b->magic != MAGIC_FREE) && (b->magic != MAGIC_USED))) {
            bad("broken header", b);
            break;
        }
        if (((b->magic == MAGIC_FREE) && (b->size >= n))) {
            hit = b;
            if ((!high))
                break;
        }
    }
    void *p = NULL;
    if (hit) {
        if ((high && (hit->size >= ((n + sizeof(blk_t)) + 32u)))) {
            split(hit, (uint32_t)((hit->size - n) - sizeof(blk_t)));
            hit = hit->next;
        } else
            split(hit, n);
        hit->magic = MAGIC_USED;
        hit->name = name;
        p = ((hit + 1));
    } else {
        last_err = "no contiguous space";
        printf("[mem] cannot allocate %s: %u bytes\n", (name ? name : "?"),
               (unsigned)bytes);
    }
    unlock();
    return p;
}
static bool give(void *p) {
    if ((!p))
        return false;
    blk_t *b = (((blk_t *)p - 1));
    lock();
    const bool ok = ((b->magic == MAGIC_USED));
    if (ok) {
        b->magic = MAGIC_FREE;
        b->name = NULL;
        blk_t *n = b->next;
        if ((n && (n->magic == MAGIC_FREE))) {
            b->size += (uint32_t)(n->size + sizeof(blk_t));
            b->next = n->next;
            if (n->next)
                n->next->prev = b;
            n->magic = 0;
        }
        blk_t *q = b->prev;
        if ((q && (q->magic == MAGIC_FREE))) {
            q->size += (uint32_t)(b->size + sizeof(blk_t));
            q->next = b->next;
            if (b->next)
                b->next->prev = q;
            b->magic = 0;
        }
    } else
        bad("free of an unknown block", p);
    unlock();
    return ok;
}
static heap_t *heap_of(bool ps) {
    return (((ps && have_psram) ? (&psram) : (&sram)));
}
static void stat_of(heap_t *h, mem_stat_t *o) {
    memset(o, 0, sizeof *o);
    o->total = h->total;
    lock();
    for (const blk_t *b = h->first; b; (b = b->next)) {
        if ((b->magic == MAGIC_FREE)) {
            o->free += b->size;
            if ((b->size > o->largest))
                o->largest = b->size;
        } else
            o->blocks++;
    }
    unlock();
}
void mem_stat(bool ps, mem_stat_t *o) {
    if ((ps && (!have_psram))) {
        memset(o, 0, sizeof *o);
        return;
    }
    stat_of(heap_of(ps), o);
}
void mem_walk(bool ps,
              void (*fn)(void *user, uintptr_t addr, uint32_t bytes,
                         const char *name),
              void *user) {
    if ((ps && (!have_psram)))
        return;
    lock();
    for (const blk_t *b = heap_of(ps)->first; b; (b = b->next))
        fn(user, (uintptr_t)(b + 1), b->size,
           ((b->magic == MAGIC_FREE) ? NULL : (b->name ? b->name : "?")));
    unlock();
}

void mem_init(void) {
    extern char __end__, __StackLimit;
    heap_init((&sram), (uintptr_t)(&__end__), (uintptr_t)(&__StackLimit));
}
void mem_add_psram(void) {
    // 両コアは同じ XIP のキャッシュを通るので、キャッシュの窓でよい
    heap_init((&psram), PSRAM_CACHED_BASE, (PSRAM_CACHED_BASE + psram_bytes));
    have_psram = true;
}

// newlib の malloc（strtod などが使う）は、決まった 16KB の中だけ
void *_sbrk(int incr);
void *_sbrk(int incr) {
    static char pool[16384] __attribute__((aligned(8)));
    static int used;
    if ((((used + incr) < 0) || ((used + incr) > (int)sizeof pool)))
        return (void *)-1;
    void *p = ((pool + used));
    used += incr;
    return p;
}

// ---- src/mem/vmem.h・appmem.h の口 ----
void *vmem_alloc(size_t n, size_t align, vmem_life_t life, const char *name) {
    return take((&sram), n, align, (life != VMEM_PLANE), name);
}
size_t vmem_block_size(const void *p) {
    if ((!p))
        return 0;
    const blk_t *b = (((const blk_t *)p) - 1);
    lock();
    const size_t sz = ((b->magic == MAGIC_USED) ? b->size : 0u);
    unlock();
    return sz;
}
size_t pmem_block_size(const void *p) {
    return vmem_block_size(p);
}
bool vmem_free(void *p) {
    return give(p);
}
size_t vmem_free_total(void) {
    mem_stat_t s;
    stat_of((&sram), (&s));
    return s.free;
}
size_t vmem_free_largest(void) {
    mem_stat_t s;
    stat_of((&sram), (&s));
    return s.largest;
}
const char *vmem_last_error(void) {
    return last_err;
}
void *pmem_alloc(size_t n, size_t align, vmem_life_t life, const char *name) {
    return take(heap_of(true), n, align, (life != VMEM_PLANE), name);
}
bool pmem_free(void *p) {
    return give(p);
}
size_t pmem_free_total(void) {
    mem_stat_t s;
    stat_of(heap_of(true), (&s));
    return s.free;
}
size_t pmem_free_largest(void) {
    mem_stat_t s;
    stat_of(heap_of(true), (&s));
    return s.largest;
}
void *app_alloc(size_t n, size_t align, const char *name) {
    return take((&sram), n, align, false, name);
}
void *app_alloc_high(size_t n, size_t align, const char *name) {
    return take((&sram), n, align, true, name);
}
bool app_free(void *p) {
    return give(p);
}
void *app_alloc_psram(size_t n, size_t align, const char *name) {
    return take(heap_of(true), n, align, false, name);
}
void *app_alloc_psram_high(size_t n, size_t align, const char *name) {
    return take(heap_of(true), n, align, true, name);
}
void *app_alloc_psram_any(size_t n, size_t align, const char *name) {
    return take(heap_of(true), n, align, true, name);
}
bool app_free_psram(void *p) {
    return give(p);
}
size_t app_sram_largest(void) {
    return vmem_free_largest();
}
bool app_sram_reclaim(void) {
    return false; // 返してもらえる持ち主（ファイラーの一覧など）がいない
}
