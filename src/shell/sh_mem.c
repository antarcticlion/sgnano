// sgsh のメモリ（2026-11-01）。PSRAM から 1 つの塊を取り、その中を先頭から探す素朴な確保で配る（もっさりでよい）。
// 塊は終わるときにファームがまとめて返す（SGX の psram_alloc の決まり）
#include "sh.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#ifdef SGNANO_SGCORE
#include <m33beatos.h>
static mb_mutex_t sh_mem_mx;
static bool sh_mem_mx_ready;
static void mlock(void) {
    if (sh_mem_mx_ready)
        mb_mutex_lock_always((&sh_mem_mx));
}
static void munlock(void) {
    if (sh_mem_mx_ready)
        (void)mb_mutex_unlock((&sh_mem_mx));
}
#else
static void mlock(void) {
}
static void munlock(void) {
}
#endif

typedef struct {
    uint32_t size;
    uint32_t used;
} hdr_t; // size は頭を含めた大きさ（8 の倍数）

static uint8_t *pool;
static uint32_t pool_size, free_bytes;
// いちばん前の空きの位置（これより前はすべて使用中）。探すのはここから
// （2026-12-19。先頭から探すと、8,192 行の sort -u が実機で 18 秒かかった）
static uint32_t first_free;

static bool sh_mem_open(void *p, uint32_t bytes) {
    if (((!p) || (bytes < (sizeof(hdr_t) + 32u))))
        return false;
#ifdef SGNANO_SGCORE
    if ((!sh_mem_mx_ready)) {
        mb_mutex_init((&sh_mem_mx), "sh_mem");
        sh_mem_mx_ready = true;
    }
#endif
    mlock();
    bytes &= (~7u);
    pool = p;
    pool_size = bytes;
    hdr_t *h = (hdr_t *)pool;
    h->size = bytes;
    h->used = 0;
    free_bytes = ((bytes - sizeof(hdr_t)));
    first_free = 0;
    munlock();
    return true;
}

bool sh_mem_init(uint32_t bytes) {
    bytes &= (~7u);
    return sh_mem_open(SA->psram_alloc(bytes, 8), bytes);
}

// 一時的な文脈（Kernel#system）のヒープを返す（2026-11-03）。SGX のシェルはプログラムの終わりに
// ファームがまとめて返すので、こちらは呼ばない
void sh_mem_close(void) {
    if ((!pool))
        return;
    if ((SA && SA->psram_free))
        SA->psram_free(pool);
    pool = NULL;
    pool_size = ((free_bytes = 0));
}

// 画面を持たない文脈用: 用意した置き場を使う
bool sh_mem_open_pool(void *p, uint32_t bytes) {
    return sh_mem_open(p, bytes);
}

void *sh_alloc(size_t n) {
    mlock();
    if ((!pool)) {
        munlock();
        return NULL;
    }
    const uint32_t need =
        (uint32_t)(((n + sizeof(hdr_t)) + 7u) & (~(size_t)7u));
    uint32_t off = first_free;
    bool seen = false;
    while ((off < pool_size)) {
        hdr_t *h = (hdr_t *)(pool + off);
        if ((!h->used)) {
            const bool lowest = (!seen);
            if (lowest)
                first_free = off;
            seen = true;
            // 続く空きをまとめる（解放のときはまとめないので、ここで）
            while (((off + h->size) < pool_size)) {
                const hdr_t *nx = (const hdr_t *)((pool + off) + h->size);
                if (nx->used)
                    break;
                h->size += nx->size;
            }
            if ((h->size >= need)) {
                if (((h->size - need) >= 32u)) {
                    hdr_t *rest = (hdr_t *)((pool + off) + need);
                    rest->size = ((h->size - need));
                    rest->used = 0;
                    h->size = need;
                }
                h->used = 1;
                if (lowest)
                    first_free = ((off + h->size));
                free_bytes -= h->size;
                munlock();
                return ((h + 1));
            }
        }
        off += h->size;
    }
    munlock();
    return NULL;
}

void *sh_xalloc(size_t n) {
    void *p = sh_alloc(n);
    if ((!p))
        sh_oom();
    return p;
}

void sh_free(void *p) {
    if ((!p))
        return;
    mlock();
    hdr_t *h = (((hdr_t *)p - 1));
    if ((!h->used)) {
        munlock();
        return;
    }
    h->used = 0;
    free_bytes += h->size;
    const uint32_t off = (uint32_t)((uint8_t *)h - pool);
    if ((off < first_free))
        first_free = off;
    munlock();
}

// 後ろが空いていれば、写さずにその場で伸ばす（2026-12-19。写すと、いまの分と
// 新しい分の両方が要り、2MB の置き場で約 1MB までしか伸ばせなかった）
static bool grow_in_place(hdr_t *h, size_t n) {
    const uint32_t need =
        (uint32_t)(((n + sizeof(hdr_t)) + 7u) & (~(size_t)7u));
    const uint32_t off = (uint32_t)((uint8_t *)h - pool);
    uint32_t room = h->size;
    while (((room < need) && ((off + room) < pool_size))) {
        const hdr_t *nx = (const hdr_t *)((pool + off) + room);
        if (nx->used)
            break;
        room += nx->size;
    }
    if ((room < need))
        return false;
    free_bytes += h->size;
    h->size = room;
    if (((room - need) >= 32u)) {
        hdr_t *rest = (hdr_t *)((pool + off) + need);
        rest->size = (room - need);
        rest->used = 0;
        h->size = need;
    }
    free_bytes -= h->size;
    // 取り込んだ空きがいちばん前の空きだったら、その後ろから
    if (((first_free > off) && (first_free < (off + h->size))))
        first_free = ((off + h->size));
    return true;
}

void *sh_realloc(void *p, size_t n) {
    if ((!p))
        return sh_xalloc(n);
    mlock();
    hdr_t *h = (((hdr_t *)p - 1));
    const size_t have = ((h->size - sizeof(hdr_t)));
    if ((have >= n)) {
        munlock();
        return p;
    }
    if (grow_in_place(h, n)) {
        munlock();
        return p;
    }
    munlock();
    void *q = sh_xalloc(n);
    memcpy(q, p, have);
    sh_free(p);
    return q;
}

char *sh_strndup(const char *s, size_t n) {
    char *d = sh_xalloc((n + 1u));
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}
char *sh_strdup(const char *s) {
    return sh_strndup(s, strlen(s));
}
uint32_t sh_mem_free_bytes(void) {
    return free_bytes;
}
uint32_t sh_mem_total_bytes(void) {
    return pool_size;
}
uint32_t sh_mem_walk(sgx_mem_block_t *out, uint32_t max, uint32_t *base_out,
                     uint32_t *limit_out) {
    if (base_out)
        *base_out = (uint32_t)(uintptr_t)pool;
    if (limit_out)
        *limit_out = (uint32_t)(pool ? ((uintptr_t)pool + pool_size) : 0u);
    if (((!pool) || (!pool_size)))
        return 0;
    uint32_t total = 0;
    uint32_t off = 0;
    while ((off < pool_size)) {
        const hdr_t *h = (const hdr_t *)(pool + off);
        if (((h->size < sizeof(hdr_t)) || ((off + h->size) > pool_size)))
            break;
        if ((out && (total < max))) {
            sgx_mem_block_t *e = (&out[total]);
            memset(e, 0, sizeof *e);
            e->addr = (uint32_t)(uintptr_t)(pool + off);
            e->size = h->size;
            e->kind = (uint16_t)(h->used ? SGX_MEM_BLK_USED : SGX_MEM_BLK_FREE);
            snprintf(e->name, sizeof e->name, "%s",
                     (h->used ? "used" : "(free)"));
        }
        total++;
        off += h->size;
    }
    return total;
}

// ---- 伸びる文字列 ----
void sb_add(sbuf_t *b, const char *s, uint32_t n) {
    if ((((b->n + n) + 1u) > b->cap)) {
        uint32_t c = ((b->cap ? b->cap : 64u));
        while ((c < ((b->n + n) + 1u)))
            c += ((c < (256u * 1024u)) ? c : (128u * 1024u));
        b->p = sh_realloc(b->p, c);
        b->cap = c;
    }
    memcpy((b->p + b->n), s, n);
    b->n += n;
    if (b->spill)
        sh_spill(b);
    b->p[b->n] = 0;
}
void sb_adds(sbuf_t *b, const char *s) {
    sb_add(b, s, (uint32_t)strlen(s));
}
void sb_addc(sbuf_t *b, char c) {
    sb_add(b, (&c), 1);
}
void sb_printf(sbuf_t *b, const char *fmt, ...) {
    char t[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    sb_add(b, t, (uint32_t)((n < (int)sizeof t) ? n : ((int)sizeof t - 1)));
}
void sb_free(sbuf_t *b) {
    sh_spill_drop(b);
    sh_free(b->p);
    b->p = NULL;
    b->n = ((b->cap = 0));
}
const char *sb_str(sbuf_t *b) {
    return ((b->p ? b->p : ""));
}

// 並べ替え（libc の qsort は SRAM に 1.6KB 入るので使わない。数が少ないので挿入で、もっさりでよい）
void sh_sort(void *base, size_t n, size_t sz,
             int (*cmp)(const void *, const void *)) {
    uint8_t *b = base;
    uint8_t t[64];
    if ((sz > sizeof t))
        return;
    for (size_t i = 1; (i < n); (i++)) {
        memcpy(t, (b + (i * sz)), sz);
        size_t j = i;
        while (((j > 0) && (cmp((b + ((j - 1u) * sz)), t) > 0))) {
            memcpy((b + (j * sz)), (b + ((j - 1u) * sz)), sz);
            j--;
        }
        memcpy((b + (j * sz)), t, sz);
    }
}
