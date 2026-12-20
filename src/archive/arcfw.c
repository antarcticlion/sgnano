// 圧縮と書庫のファームの口（2026-11-17、arcfw.h）
//
// 作業場: PSRAM をキャッシュの窓で（音楽の層の p_alloc と同じ。取ったら行を捨て、返す前に書き戻す）。SRAM は使わない。
// 読み: rbfs の好きな位置から読む口（FAT・exFAT・NTFS。CD はまだ）。
// 書き: 出力はまず PSRAM に貯め、入れば rbfs_write の 1 回で書く。入らなければその回は大きさを数えるだけにし、
//       2 回目にその大きさのファイルを作って（0 で埋める）その場へ書く（SGX の create_file + ra_write と同じ形）。
//       ZIP・7z の頭の書き直しは、貯めているときはその場で、2 回とおしのときは 1 回目の記録で（arc_create の memo）。
#include <stdio.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）
#include <string.h>
#include "archive/arcfw.h"
#include "archive/arc_int.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#ifndef SGNANO_HOST_TEST
#include "filer/filer.h"
#include "input/usbkbd.h"
#include "mem/appmem.h"
#include "rtos/m33beatos.h"
#endif
#ifndef SGNANO_HOST_TEST
#include "hardware/xip_cache.h"
#include "psram/psram.h"
#endif

#define RESERVE (512u * 1024u) // PSRAM に残す（ファイラーの一覧・ほかのタスク）
#define WCHUNK 16384u          // その場へ書く単位（512 の倍数）
#define SMALL_FILE                                                             \
    (1024u * 1024u) // 展開でこれ以下のファイルは PSRAM に貯めて 1 回で書く

static char why[96];
const char *arcfw_last_why(void) {
    return ((why[0] ? why : NULL));
}
static int fail_io(const char *what, const char *path, rbfs_err_t e) {
    const char *w = rbfs_last_why();
    snprintf_clip(why, sizeof why, "%s %s: %s", what, path,
                  (w ? w : rbfs_strerror(e)));
    return (((e == RBFS_ENOMEM) ? ARC_ENOMEM
                                : ((e == RBFS_ENOENT) ? ARC_ENOENT : ARC_EIO)));
}

// ---- 作業場（キャッシュの窓） ----
#define AM_MAGIC 0x41524346u // "FCRA"
#ifndef SGNANO_HOST_TEST
#ifdef SGNANO_SGCORE
#include "app/app.h"
static void pool_release(void) {
}
static size_t pool_avail(void) {
    return 0;
}
static void *a_alloc(void *u, size_t n) {
    (void)u;
    uint32_t *p = (uint32_t *)pmem_alloc((n + 8u), 8, VMEM_PLANE, "archive");
    if ((!p))
        return NULL;
    p[0] = AM_MAGIC;
    p[1] = (uint32_t)n;
    return (((uint8_t *)p + 8u));
}
static void a_free(void *u, void *q) {
    (void)u;
    if ((!q))
        return;
    uint32_t *p = (uint32_t *)((uint8_t *)q - 8u);
    pmem_free(p);
}
#else
#include "app/app.h"
#include "sgx/sgx.h"
#include "video/vga.h"
static uintptr_t c_off(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t c_lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
// FB のページを作業場に借りる（2026-11-17）: Ruby などが走っている間は PSRAM の空きが 1MB ほどで、bzip2・LZMA・xz の作業場（1.2〜2MB）が
// 取れなかった。FB を出していない（隠している・FB の無い画面モード）間は 4 ページ（2.4MB）が空いているので、PSRAM のふつうの空きで
// 足りないときだけ借りる。プログラムが自分で借りていれば借りない。返すときは 0 で消す（FB の中身は残らない。ファイラーの FB は黒）。
// 借りた所は頭（大きさ・使用中）を付けた区画の並びで、先頭から合う所を使う
typedef struct {
    uint32_t size, used;
} pblk_t;
static uint8_t *pool;
static uint32_t pool_size; // キャッシュの窓
static bool pool_try(void) {
    if (pool)
        return true;
    if ((vga_fb_visible() || sgx_fb_borrowed()))
        return false;
    const unsigned n = app_fb_pages();
    if ((!n))
        return false;
    const size_t fb_pb = app_fb_page_bytes();
    uintptr_t lo = UINTPTR_MAX,
              hi =
                  0; // ページは上の端から続けて取ってある: 続いた範囲だけを使う
    for (unsigned i = 0; (i < n); (i++)) {
        const uintptr_t a = (uintptr_t)app_fb_page(i);
        if ((!a))
            return false;
        if ((a < lo))
            lo = a;
        if (((a + fb_pb) > hi))
            hi = ((a + fb_pb));
    }
    if (((hi - lo) != ((uintptr_t)n * fb_pb))) {
        lo = (uintptr_t)app_fb_page(0);
        hi = ((lo + fb_pb));
    }
    pool = (uint8_t *)((lo - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    pool_size = (uint32_t)(hi - lo);
    xip_cache_invalidate_range(c_off(pool), c_lines(pool_size));
    pblk_t *b = (pblk_t *)(void *)pool;
    b->size = ((pool_size - sizeof *b));
    b->used = 0;
    printf("[arc] borrowed the FB pages (%lu KB) as the work area\n",
           (unsigned long)(pool_size / 1024u));
    return true;
}
static void *pool_alloc(size_t n) {
    if ((!pool_try()))
        return NULL;
    n = (((n + 7u) & (~(size_t)7u)));
    for (uint32_t o = 0; ((o + sizeof(pblk_t)) <= pool_size);) {
        pblk_t *b = (pblk_t *)(void *)(pool + o);
        if ((!b->used)) { // 後ろの空きとつなぐ
            for (;;) {
                const uint32_t nx = (((o + (uint32_t)sizeof *b) + b->size));
                if (((nx + sizeof(pblk_t)) > pool_size))
                    break;
                const pblk_t *c = (const pblk_t *)(const void *)(pool + nx);
                if (c->used)
                    break;
                b->size += (((uint32_t)sizeof *c + c->size));
            }
            if ((b->size >= n)) {
                if ((b->size >= ((n + sizeof(pblk_t)) + 64u))) {
                    pblk_t *r =
                        (pblk_t *)(void *)(((pool + o) + sizeof *b) + n);
                    r->size = (((b->size - (uint32_t)n) - (uint32_t)sizeof *r));
                    r->used = 0;
                    b->size = (uint32_t)n;
                }
                b->used = 1;
                return (((uint8_t *)b + sizeof *b));
            }
        }
        o += (((uint32_t)sizeof *b + b->size));
    }
    return NULL;
}
static bool in_pool(const void *p) {
    return (((pool && ((const uint8_t *)p >= pool)) &&
             ((const uint8_t *)p < (pool + pool_size))));
}
static void pool_release(void) { // 仕事の終わり: 0 で消して FB へ返す
    if ((!pool))
        return;
    memset(pool, 0, pool_size);
    xip_cache_clean_range(c_off(pool), c_lines(pool_size));
    xip_cache_invalidate_range(c_off(pool), c_lines(pool_size));
    pool = NULL;
    pool_size = 0;
}
static size_t pool_avail(void) { // 借りられそうな大きさ（借りる前の見積もり）
    if (pool)
        return pool_size;
    if ((vga_fb_visible() || sgx_fb_borrowed()))
        return 0;
    return (((size_t)app_fb_pages() * app_fb_page_bytes()));
}
static void *a_alloc(void *u, size_t n) {
    (void)u;
    uint32_t *p = (uint32_t *)pmem_alloc((n + 8u), 8, VMEM_PLANE, "archive");
    if ((!p)) {
        uint32_t *q = (uint32_t *)pool_alloc((n + 8u));
        if ((!q))
            return NULL;
        q[0] = AM_MAGIC;
        q[1] = (uint32_t)n;
        return (((uint8_t *)q + 8u));
    }
    p[0] = AM_MAGIC;
    p[1] = (uint32_t)n;
    void *c = (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(c_off(c), c_lines(((uint32_t)n + 8u)));
    return (((uint8_t *)c + 8u));
}
static void a_free(void *u, void *q) {
    (void)u;
    if ((!q))
        return;
    uint32_t *c = (uint32_t *)((uint8_t *)q - 8u);
    if (in_pool(c)) {
        ((pblk_t *)(void *)((uint8_t *)c - sizeof(pblk_t)))->used = 0;
        return;
    }
    const uint32_t n = ((c[1] + 8u));
    xip_cache_clean_range(c_off(c), c_lines(n));
    xip_cache_invalidate_range(c_off(c), c_lines(n));
    pmem_free(
        (void *)(((uintptr_t)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}
#endif
#else
#include <stdlib.h>
static void *a_alloc(void *u, size_t n) {
    (void)u;
    return malloc(n);
}
static void a_free(void *u, void *q) {
    (void)u;
    free(q);
}
#endif
#ifndef SGNANO_HOST_TEST
size_t arcfw_mem_limit(void) {
    const size_t t = pmem_free_total();
    return ((((t > RESERVE) ? (t - RESERVE) : 0) + pool_avail()));
}
#else
size_t arcfw_mem_limit(void) {
    const size_t t = pmem_free_total();
    return (((t > RESERVE) ? (t - RESERVE) : 0));
}
#endif

typedef struct {
    arcfw_tick_fn fn;
    void *u;
    const char *name;
} tick_t;
static bool env_tick(void *tu, uint64_t in, uint64_t out) {
    tick_t *t = (tick_t *)tu;
    return (((!t->fn) || t->fn(t->u, in, out, t->name)));
}
static size_t env_max_block(void) {
#ifndef SGNANO_HOST_TEST
    const size_t big = pmem_free_largest(), pa = pool_avail();
    const size_t m = (((big > pa) ? big : pa));
    return (((m > 65536u) ? (m - 65536u) : 0));
#else
    return 0;
#endif
}
static void env_init(arc_env_t *e, tick_t *t) {
    memset(e, 0, sizeof *e);
    e->alloc = a_alloc;
    e->free = a_free;
    e->tick = env_tick;
    e->tu = t;
    e->mem_limit = arcfw_mem_limit();
    e->tz_offset = ((9 * 3600));
    e->max_block =
        env_max_block(); // 頭と区切りの分を引いた、連続した最大の空き（FB を借りられればその大きさ）
}

// ---- 読み ----
typedef struct {
    rbfs_ra_t h;
    bool open;
} ra_t;
static int ra_pread(void *u, uint64_t off, void *dst, size_t n) {
    ra_t *r = (ra_t *)u;
    if (((off + n) > r->h.size))
        return -1;
    return ((rbfs_ra_read((&r->h), (uint32_t)off, (uint8_t *)dst, (uint32_t)n)
                 ? -1
                 : 0));
}
static int ra_open(const arc_env_t *env, const char *abs, ra_t **out,
                   arc_ra_t *ra) {
    ra_t *r = (ra_t *)arc_alloc(env, sizeof *r);
    if ((!r))
        return ARC_ENOMEM;
    memset(r, 0, sizeof *r);
    const rbfs_err_t e = rbfs_ra_open_psram(abs, (&r->h));
    if (e) {
        arc_free(env, r);
        return fail_io("cannot open", abs, e);
    }
    r->open = true;
    ra->pread = ra_pread;
    ra->size = r->h.size;
    ra->u = r;
    *out = r;
    return ARC_OK;
}
static void ra_close(const arc_env_t *env, ra_t *r) {
    if ((!r))
        return;
    if (r->open)
        rbfs_ra_close((&r->h));
    arc_free(env, r);
}

// ---- 書き: PSRAM に貯める（入らなければ数えるだけ） ----
typedef struct {
    uint8_t *buf;
    size_t cap;
    uint64_t n;
    bool over;
} msink_t;
static int ms_write(void *u, const void *src, size_t n) {
    msink_t *m = (msink_t *)u;
    if (((!m->over) && ((m->n + n) <= m->cap)))
        memcpy((m->buf + m->n), src, n);
    else
        m->over = true;
    m->n += n;
    return 0;
}
static int ms_patch(void *u, uint64_t off, const void *src, size_t n) {
    msink_t *m = (msink_t *)u;
    if (((!m->over) && ((off + n) <= m->n)))
        memcpy((m->buf + off), src, n);
    return 0;
}
// 書き: 決まった大きさのファイルを作ってその場へ（WCHUNK ずつ）
static uint32_t cf_left;
static uint32_t
cf_pull(uint8_t *dst,
        uint32_t max) { // USB のタスクから呼ばれる（0 を写すだけ）
    const uint32_t n = (((cf_left < max) ? cf_left : max));
    for (uint32_t i = 0; (i < n); (i++))
        dst[i] = 0;
    cf_left -= n;
    return n;
}
static rbfs_err_t create_sized(const char *abs, uint32_t size) {
    if (((abs[0] == 'S') || (abs[0] == 's')))
        return RBFS_EROFS; // S: はその場へ書けない（アプリ時間だけ）。小さいものは貯めて書く
    cf_left = size;
    rbfs_err_t e = rbfs_write_stream_begin(abs, size, cf_pull);
    if ((!e))
        e = rbfs_write_stream_end();
    return e;
}
typedef struct {
    const arc_env_t *env;
    ra_t *f;
    uint8_t *buf;
    uint32_t fill;
    uint64_t off, total;
    int err;
    const char *path;
} fsink_t;
static int fs_flush(fsink_t *s, bool last) {
    if ((!s->fill))
        return 0;
    if (((!last) && (s->fill < WCHUNK)))
        return 0;
    const rbfs_err_t e =
        rbfs_ra_write((&s->f->h), (uint32_t)s->off, s->buf, s->fill);
    if (e) {
        s->err = fail_io("cannot write", s->path, e);
        return -1;
    }
    s->off += s->fill;
    s->fill = 0;
    return 0;
}
static int fs_write(void *u, const void *src, size_t n) {
    fsink_t *s = (fsink_t *)u;
    const uint8_t *p = (const uint8_t *)src;
    if (s->err)
        return -1;
    if ((((s->off + s->fill) + n) > s->total)) {
        snprintf(why, sizeof why, "the output grew on the second pass");
        s->err = ARC_EDATA;
        return -1;
    }
    while (n) {
        const uint32_t k =
            ((((WCHUNK - s->fill) < n) ? (WCHUNK - s->fill) : (uint32_t)n));
        memcpy((s->buf + s->fill), p, k);
        s->fill += k;
        p += k;
        n -= k;
        if (((s->fill == WCHUNK) && fs_flush(s, false)))
            return -1;
    }
    return 0;
}
static int fs_open(const arc_env_t *env, fsink_t *s, const char *abs,
                   uint64_t total) {
    memset(s, 0, sizeof *s);
    s->env = env;
    s->total = total;
    s->path = abs;
    if ((total > 0xFFFFFFFFull)) {
        snprintf(why, sizeof why, "the output is 4 GB or more");
        return ARC_EINVAL;
    }
    rbfs_err_t e = create_sized(abs, (uint32_t)total);
    if (e)
        return fail_io("cannot create", abs, e);
    s->buf = (uint8_t *)arc_alloc(env, WCHUNK);
    if ((!s->buf))
        return ARC_ENOMEM;
    arc_ra_t dummy;
    const int r = ra_open(env, abs, (&s->f), (&dummy));
    if (r) {
        arc_free(env, s->buf);
        s->buf = NULL;
        return r;
    }
    return ARC_OK;
}
static int fs_close(fsink_t *s) {
    int r = s->err;
    if (((!r) && fs_flush(s, true)))
        r = s->err;
    if (((!r) && (s->off != s->total))) {
        snprintf(why, sizeof why, "the output is shorter on the second pass");
        r = ARC_EDATA;
    }
    ra_close(s->env, s->f);
    s->f = NULL;
    arc_free(s->env, s->buf);
    s->buf = NULL;
    return r;
}
static size_t buf_cap(
    size_t
        need) { // 貯める大きさ: 連続した空きから、作業場の見込みと残しを引いた分
    const size_t big = pmem_free_largest();
    // 作業場は FB のページを借りられればそちらへ（貯める所はふつうの PSRAM から）。借りられなければふつうの空きに作業場と読み書きの受け場を残す
    const size_t keep =
        (((((pool_avail() >= (need + (256u * 1024u))) ? 0u : need) + RESERVE) +
          (256u * 1024u)));
    return (((big > (keep + 65536u)) ? (big - keep) : 0));
}
static int write_mem(const char *abs, const uint8_t *p, uint64_t n) {
    static const uint8_t zero = 0;
    const rbfs_err_t e = rbfs_write(abs, (n ? p : (&zero)), (uint32_t)n);
    return ((e ? fail_io("cannot write", abs, e) : ARC_OK));
}

// ---- メモリどうし ----
static int arcfw_mem_impl(bool compress, arc_fmt_t fmt, int level,
                          const void *src, uint32_t n, void *dst, uint32_t cap,
                          uint32_t *out_n) {
    tick_t t = {NULL, NULL, NULL};
    arc_env_t env;
    env_init((&env), (&t));
    size_t got = 0;
    const int r =
        ((compress
              ? arc_compress_mem(fmt, level, (&env), src, n, dst, cap, (&got))
              : arc_decompress_mem(fmt, (&env), src, n, dst, cap, (&got))));
    if (out_n)
        *out_n = (uint32_t)got;
    return r;
}

// ---- 1 つのファイル ----
typedef struct {
    arc_ra_t ra;
    uint64_t pos;
} seq_t;
static long seq_read(void *u, void *dst, size_t n) {
    seq_t *s = (seq_t *)u;
    if (((uint64_t)n > (s->ra.size - s->pos)))
        n = (size_t)(s->ra.size - s->pos);
    if ((!n))
        return 0;
    if (s->ra.pread(s->ra.u, s->pos, dst, n))
        return -1;
    s->pos += n;
    return (long)n;
}
typedef struct {
    arc_out_t out;
} single_t;
static int single_entry(void *u, const arc_entry_t *e, arc_out_t *o) {
    (void)e;
    *o = ((single_t *)u)->out;
    return 0;
}
static int run_file(const arc_env_t *env, bool compress, int fmt, int level,
                    const char *in_abs, arc_out_t out) {
    ra_t *r;
    arc_ra_t ra;
    int e = ra_open(env, in_abs, (&r), (&ra));
    if (e)
        return e;
    if (compress) {
        seq_t sq = {ra, 0};
        e = arc_compress((arc_fmt_t)fmt, level, env,
                         (arc_in_t){seq_read, (&sq)}, out);
    } else if ((fmt >= 0)) {
        seq_t sq = {ra, 0};
        e = arc_decompress((arc_fmt_t)fmt, env, (arc_in_t){seq_read, (&sq)},
                           out);
    } else {
        single_t s = {out};
        e = arc_walk(
            env, ra, in_abs, single_entry, NULL,
            (&s)); // 名前と頭のバイトから（xz の辞書を縮める読み手もここで）
    }
    ra_close(env, r);
    return e;
}
static int arcfw_file_impl(bool compress, int fmt, int level,
                           const char *in_abs, const char *out_abs,
                           arcfw_tick_fn tick, void *tu) {
    why[0] = 0;
    tick_t t = {tick, tu, in_abs};
    arc_env_t env;
    env_init((&env), (&t));
    const size_t need =
        ((compress ? arc_mem_compress(
                         (arc_fmt_t)fmt, level,
                         ((env.max_block && (env.max_block < env.mem_limit))
                              ? env.max_block
                              : env.mem_limit))
                   : (size_t)((3u * 1024u) * 1024u)));
    msink_t m = {NULL, 0, 0, false};
    size_t cap = buf_cap(need);
    if ((cap > ((8u * 1024u) * 1024u)))
        cap = (((8u * 1024u) * 1024u));
    if (cap)
        m.buf = (uint8_t *)arc_alloc((&env), cap);
    m.cap = ((m.buf ? cap : 0));
    env.mem_limit = arcfw_mem_limit();
    env.max_block = env_max_block();
    int e = run_file((&env), compress, fmt, level, in_abs,
                     (arc_out_t){ms_write, (&m)});
    if (((!e) && (!m.over)))
        e = write_mem(out_abs, m.buf, m.n);
    arc_free((&env), m.buf);
    m.buf = NULL;
    if (((!e) && m.over)) { // 2 回目: 大きさの決まったファイルへ
        fsink_t
            s; // 上限は 1 回目のまま（変えると LZMA の段が変わり、出力の大きさが違ってしまう）
        if ((!(e = fs_open((&env), (&s), out_abs, m.n)))) {
            e = run_file((&env), compress, fmt, level, in_abs,
                         (arc_out_t){fs_write, (&s)});
            const int c = fs_close((&s));
            if ((!e))
                e = c;
        }
    }
    if ((e && (e != ARC_ENOENT)))
        (void)rbfs_delete(out_abs); // 途中までの出力を残さない
    return e;
}

// ---- 一覧 ----
typedef struct {
    arcfw_list_fn fn;
    void *u;
    arcfw_entry_t x;
} list_t;
static int list_entry(void *u, const arc_entry_t *e, arc_out_t *o) {
    (void)o;
    list_t *l = (list_t *)u;
    const size_t n = strlen(e->name);
    l->x.truncated = ((n >= sizeof l->x.name));
    memcpy(l->x.name, e->name,
           (l->x.truncated ? (sizeof l->x.name - 1u) : (n + 1u)));
    l->x.name[(sizeof l->x.name - 1u)] = 0;
    l->x.size = e->size;
    l->x.csize = e->csize;
    l->x.mtime = e->mtime;
    l->x.crc = e->crc;
    l->x.method = e->method;
    l->x.attr = e->attr;
    l->x.is_dir = e->is_dir;
    return l->fn(l->u, (&l->x));
}
static int arcfw_list_impl(const char *abs, arcfw_list_fn fn, void *u) {
    why[0] = 0;
    tick_t t = {NULL, NULL, NULL};
    arc_env_t env;
    env_init((&env), (&t));
    ra_t *r;
    arc_ra_t ra;
    int e = ra_open((&env), abs, (&r), (&ra));
    if (e)
        return e;
    list_t *l = (list_t *)arc_alloc((&env), sizeof *l);
    if ((!l)) {
        ra_close((&env), r);
        return ARC_ENOMEM;
    }
    l->fn = fn;
    l->u = u;
    e = arc_walk((&env), ra, abs, list_entry, NULL, l);
    arc_free((&env), l);
    ra_close((&env), r);
    return e;
}

// ---- 展開 ----
static void clean_component(char *s) { // FAT・exFAT・NTFS に置けない字を '_' に
    for (; (*s); (s++)) {
        const unsigned char c = (unsigned char)(*s);
        if ((((((((((c < 0x20) || (c == '\\')) || (c == ':')) || (c == '*')) ||
                 (c == '?')) ||
                (c == '"')) ||
               (c == '<')) ||
              (c == '>')) ||
             (c == '|')))
            *s = '_';
    }
}
// 書庫の中の名前を行き先のパスに（".." と "." と空の部分を落とす）。flat なら最後の名前だけ。空なら false
static bool out_path(const char *dest, const char *name, bool flat, char *out,
                     size_t cap) {
    char tmp[ARC_NAME_MAX];
    size_t o = 0;
    const char *p = name;
    if (flat) {
        const char *b = strrchr(name, '/');
        p = ((b ? (b + 1) : name));
    }
    while ((*p)) {
        const char *q = p;
        while (((*q) && ((*q) != '/')))
            q++;
        const size_t k = (size_t)(q - p);
        if ((((k && (!((k == 1) && (p[0] == '.')))) &&
              (!(((k == 2) && (p[0] == '.')) && (p[1] == '.')))) &&
             (((o + k) + 2) < sizeof tmp))) {
            if (o)
                tmp[(o++)] = '/';
            memcpy((tmp + o), p, k);
            o += k;
        }
        p = (((*q) ? (q + 1) : q));
    }
    tmp[o] = 0;
    if ((!o))
        return false;
    clean_component(tmp);
    const size_t dl = strlen(dest);
    if (((((dl + 1) + o) + 1) > cap))
        return false;
    memcpy(out, dest, dl);
    size_t w = dl;
    if ((w && (out[(w - 1)] != '/')))
        out[(w++)] = '/';
    memcpy((out + w), tmp, (o + 1));
    return true;
}
static void
mkdirs(const char *abs,
       bool include_last) { // 途中のフォルダを作る（もうあればそのまま）
    char b[300];
    const size_t n = strlen(abs);
    if ((n >= sizeof b))
        return;
    memcpy(b, abs, (n + 1));
    for (size_t i = 3; (i <= n); (i++)) { // "A:/" の後ろから
        if (((b[i] == '/') || (include_last && (b[i] == 0)))) {
            const char c = b[i];
            b[i] = 0;
            bool is_dir = false;
            uint32_t sz = 0;
            if ((rbfs_stat(b, (&is_dir), (&sz)) != RBFS_OK))
                (void)rbfs_mkdir(b);
            b[i] = c;
        }
    }
}
typedef struct {
    const arc_env_t *env;
    tick_t *t;
    const char *dest, *only;
    size_t only_len;
    bool flat;
    char path[300];
    // いまのファイル
    bool on;
    bool mem;
    uint8_t *buf;
    uint64_t got, size;
    uint32_t mtime;
    fsink_t fs;
    bool fs_on;
    unsigned files;
    int err;
} xs_t;
static int xs_data(void *u, const void *src, size_t n) {
    xs_t *x = (xs_t *)u;
    if (x->mem) {
        if (((x->got + n) > x->size)) {
            snprintf_clip(why, sizeof why,
                          "%s is longer than the directory says", x->path);
            return ((x->err = ARC_EDATA));
        }
        memcpy((x->buf + x->got), src, n);
        x->got += n;
        return 0;
    }
    x->got += n;
    return ((fs_write((&x->fs), src, n)
                 ? (x->err = ((x->fs.err ? x->fs.err : ARC_EIO)))
                 : 0));
}
static bool wanted(const xs_t *x, const char *name) {
    if ((!x->only))
        return true;
    return (((!strncmp(name, x->only, x->only_len)) &&
             ((name[x->only_len] == 0) || (name[x->only_len] == '/'))));
}
static int xs_entry(void *u, const arc_entry_t *e, arc_out_t *o) {
    xs_t *x = (xs_t *)u;
    if ((!wanted(x, e->name)))
        return 0;
    if (e->encrypted) {
        snprintf_clip(why, sizeof why, "%s is encrypted", e->name);
        return ARC_EUNSUP;
    }
    if ((!out_path(x->dest, e->name, x->flat, x->path, sizeof x->path)))
        return 0;
    x->t->name = e->name;
    if (e->is_dir) {
        if ((!x->flat))
            mkdirs(x->path, true);
        return 0;
    }
    if ((!x->flat))
        mkdirs(x->path, false);
    x->on = true;
    x->got = 0;
    x->size = e->size;
    x->mtime = e->mtime;
    x->mem = ((e->size <= SMALL_FILE));
    if (x->mem) {
        x->buf = (uint8_t *)arc_alloc(x->env, (e->size ? (size_t)e->size : 1u));
        if ((!x->buf))
            return ARC_ENOMEM;
    } else {
        const int r = fs_open(x->env, (&x->fs), x->path, e->size);
        if (r)
            return r;
        x->fs_on = true;
    }
    o->write = xs_data;
    o->u = x;
    return 0;
}
static int xs_end(void *u, const arc_entry_t *e) {
    xs_t *x = (xs_t *)u;
    if ((!x->on))
        return 0;
    x->on = false;
    int r = ARC_OK;
    if (x->mem) {
        if ((x->got != x->size)) {
            snprintf_clip(why, sizeof why,
                          "%s is shorter than the directory says", e->name);
            r = ARC_EDATA;
        } else
            r = write_mem(x->path, x->buf, x->got);
        arc_free(x->env, x->buf);
        x->buf = NULL;
    } else {
        r = fs_close((&x->fs));
        x->fs_on = false;
    }
    if (r) {
        (void)rbfs_delete(x->path);
        return ((x->err = r));
    }
    if (x->mtime)
        (void)rbfs_set_meta(x->path, 0xFF, x->mtime, 0, 0);
    x->files++;
    return 0;
}
static bool is_container(const char *abs, const arc_ra_t *ra) {
    uint8_t h[512];
    const size_t n = (((ra->size < sizeof h) ? (size_t)ra->size : sizeof h));
    if ((n && ra->pread(ra->u, 0, h, n)))
        return true;
    const int m = arc_detect(h, n);
    if ((((m == ARC_KIND_ZIP) || (m == ARC_KIND_7Z)) || (m == ARC_KIND_TAR)))
        return true;
    bool tar = false;
    const int k = arc_detect_name(abs, (&tar));
    return ((((tar || (k == ARC_KIND_ZIP)) || (k == ARC_KIND_7Z)) ||
             (k == ARC_KIND_TAR)));
}
static int arcfw_extract_impl(const char *abs, const char *dest_dir,
                              const char *only, unsigned flags,
                              arcfw_tick_fn tick, void *tu,
                              unsigned *files_out) {
    why[0] = 0;
    if (files_out)
        *files_out = 0;
    tick_t t = {tick, tu, NULL};
    arc_env_t env;
    env_init((&env), (&t));
    ra_t *r;
    arc_ra_t ra;
    int e = ra_open((&env), abs, (&r), (&ra));
    if (e)
        return e;
    mkdirs(dest_dir, true);
    if ((!is_container(abs, (&ra)))) { // 1 つだけの圧縮: 拡張子を落とした名前で
        ra_close((&env), r);
        const char *b = strrchr(abs, '/');
        b = ((b ? (b + 1) : abs));
        char nm[ARC_NAME_MAX];
        snprintf(nm, sizeof nm, "%s", b);
        char *dot = strrchr(nm, '.');
        if ((dot && (dot != nm)))
            *dot = 0;
        else
            strncat(nm, ".out", ((sizeof nm - strlen(nm)) - 1u));
        char out[300];
        if ((!out_path(dest_dir, nm, true, out, sizeof out)))
            return ARC_EINVAL;
        e = arcfw_file_impl(false, -1, 0, abs, out, tick, tu);
        if (((!e) && files_out))
            *files_out = 1;
        return e;
    }
    xs_t *x = (xs_t *)arc_alloc((&env), sizeof *x);
    if ((!x)) {
        ra_close((&env), r);
        return ARC_ENOMEM;
    }
    memset(x, 0, sizeof *x);
    x->env = (&env);
    x->t = (&t);
    x->dest = dest_dir;
    x->only = only;
    x->only_len = ((only ? strlen(only) : 0));
    x->flat = (((flags & ARCFW_X_FLAT) != 0));
    e = arc_walk((&env), ra, abs, xs_entry, xs_end, x);
    if ((x->err && ((e == ARC_EIO) || (!e))))
        e = x->err;
    if (x->on) { // 途中で止まった: 書きかけを消す
        if (x->mem)
            arc_free((&env), x->buf);
        else if (x->fs_on)
            (void)fs_close((&x->fs));
        (void)rbfs_delete(x->path);
    }
    if (files_out)
        *files_out = x->files;
    if ((((!e) && only) && (!x->files))) {
        bool d = false;
        uint32_t s = 0;
        e = ((rbfs_stat(dest_dir, (&d), (&s)) ? ARC_ENOENT : ARC_OK));
    }
    arc_free((&env), x);
    ra_close((&env), r);
    return e;
}

// ---- 作成 ----
typedef struct {
    uint32_t abs_off, name_off;
    uint32_t size, mtime;
    uint8_t attr;
    bool dir;
} item_t;
typedef struct {
    const arc_env_t *env;
    tick_t *t;
    item_t *it;
    unsigned n, cap;
    char *pool;
    uint32_t plen, pcap;
    const char *skip; // 書庫そのもの（中に入れない）
    unsigned i;
    ra_t *cur;
    seq_t sq;
    int err;
} cs_t;
static int cs_add(cs_t *c, const char *abs, size_t prefix,
                  const rbfs_entry_t *st_e, bool dir, uint32_t size,
                  uint32_t mtime, uint8_t attr) {
    (void)st_e;
    if ((c->skip && (!strcmp(abs, c->skip))))
        return 0;
    const size_t n = strlen(abs);
    if ((c->n == c->cap)) {
        const unsigned nc = ((c->cap ? (c->cap * 2u) : 256u));
        item_t *ni = (item_t *)arc_alloc(c->env, (nc * sizeof *ni));
        if ((!ni))
            return ARC_ENOMEM;
        if (c->n)
            memcpy(ni, c->it, (c->n * sizeof *ni));
        arc_free(c->env, c->it);
        c->it = ni;
        c->cap = nc;
    }
    if ((((c->plen + n) + 1u) > c->pcap)) {
        uint32_t nc = ((c->pcap ? (c->pcap * 2u) : 16384u));
        while ((nc < ((c->plen + n) + 1u)))
            nc *= 2u;
        char *np = (char *)arc_alloc(c->env, nc);
        if ((!np))
            return ARC_ENOMEM;
        if (c->plen)
            memcpy(np, c->pool, c->plen);
        arc_free(c->env, c->pool);
        c->pool = np;
        c->pcap = nc;
    }
    item_t *x = (&c->it[(c->n++)]);
    x->abs_off = c->plen;
    x->name_off = ((c->plen + (uint32_t)prefix));
    memcpy((c->pool + c->plen), abs, (n + 1u));
    c->plen += (((uint32_t)n + 1u));
    x->size = size;
    x->mtime = mtime;
    x->attr = attr;
    x->dir = dir;
    return 0;
}
typedef struct {
    cs_t *c;
    char (*names)[260];
    bool *dirs;
    uint32_t *sizes, *mtimes;
    uint8_t *attrs;
    unsigned n, cap;
    bool over;
} kids_t;
static void kid_cb(const rbfs_entry_t *e, void *u) {
    kids_t *k = (kids_t *)u;
    if ((k->n >= k->cap)) {
        k->over = true;
        return;
    }
    const unsigned l = (((e->name_len < 259u) ? e->name_len : 259u));
    memcpy(k->names[k->n], e->name, l);
    k->names[k->n][l] = 0;
    if (((!strcmp(k->names[k->n], ".")) || (!strcmp(k->names[k->n], ".."))))
        return;
    k->dirs[k->n] = e->is_dir;
    k->sizes[k->n] = e->size;
    k->mtimes[k->n] = e->mtime;
    k->attrs[k->n] = e->attr;
    k->n++;
}
#define KIDS_MAX 1024u
static int walk_dir(cs_t *c, char *abs, size_t prefix, unsigned depth) {
    // 2026-12-18: 深すぎるフォルダ・長すぎるパスを黙って飛ばすと、中身の欠けた書庫が「成功」で
    // できていた。項目の数が多すぎるときと同じく、理由を書いて断る
    if ((depth > 32u)) {
        // 理由を先に（パスが長いと後ろが切れる）
        snprintf(why, sizeof why, "nested more than 32 folders deep: %s", abs);
        return ARC_EUNSUP;
    }
    kids_t k;
    memset((&k), 0, sizeof k);
    k.c = c;
    k.cap = KIDS_MAX;
    k.names = (char (*)[260])arc_alloc(c->env, (KIDS_MAX * 260u));
    k.dirs = (bool *)arc_alloc(c->env, KIDS_MAX);
    k.sizes = (uint32_t *)arc_alloc(c->env, (KIDS_MAX * 4u));
    k.mtimes = (uint32_t *)arc_alloc(c->env, (KIDS_MAX * 4u));
    k.attrs = (uint8_t *)arc_alloc(c->env, KIDS_MAX);
    int e = (((((((!k.names) || (!k.dirs)) || (!k.sizes)) || (!k.mtimes)) ||
               (!k.attrs))
                  ? ARC_ENOMEM
                  : ARC_OK));
    bool trunc = false;
    if ((!e)) {
        const rbfs_err_t le = rbfs_list_ex(abs, kid_cb, (&k), (&trunc));
        if (le)
            e = fail_io("cannot list", abs, le);
    }
    if (((!e) && (k.over || trunc))) {
        snprintf(why, sizeof why, "more than %u entries: %s", KIDS_MAX, abs);
        e = ARC_EUNSUP;
    }
    // 2026-12-18: 子をすべて並びに足し、子の一覧（約 270KB）を返してから子のフォルダへ下りる。
    // 下りる前に返さないと 1 段ごとに積み重なり、32 段の検査に届く前に PSRAM が尽きて
    // 「not enough memory」で断っていた（実機、35 段のフォルダ）
    const size_t n0 = strlen(abs);
    const unsigned first = c->n;
    for (unsigned i = 0; ((!e) && (i < k.n)); (i++)) {
        if ((((n0 + 1u) + strlen(k.names[i])) >= 299u)) {
            snprintf(why, sizeof why, "path too long: %s/%s", abs, k.names[i]);
            e = ARC_EUNSUP;
            break;
        }
        abs[n0] = '/';
        strcpy(((abs + n0) + 1), k.names[i]);
        e = cs_add(c, abs, prefix, NULL, k.dirs[i],
                   (k.dirs[i] ? 0 : k.sizes[i]), k.mtimes[i], k.attrs[i]);
        abs[n0] = 0;
    }
    const unsigned last = c->n;
    arc_free(c->env, k.names);
    arc_free(c->env, k.dirs);
    arc_free(c->env, k.sizes);
    arc_free(c->env, k.mtimes);
    arc_free(c->env, k.attrs);
    for (unsigned j = first; ((!e) && (j < last)); (j++)) {
        if ((!c->it[j].dir))
            continue;
        // 並びの名前の置き場は足すたびに広げ直されるので、番地ではなく位置から写す
        strcpy(abs, (c->pool + c->it[j].abs_off));
        e = walk_dir(c, abs, prefix, (depth + 1u));
        abs[n0] = 0;
    }
    return e;
}
static int cs_next(void *u, arc_entry_t *e, arc_in_t *d) {
    cs_t *c = (cs_t *)u;
    if (c->cur) {
        ra_close(c->env, c->cur);
        c->cur = NULL;
    }
    if ((c->i >= c->n))
        return 0;
    const item_t *x = (&c->it[(c->i++)]);
    const char *abs = ((c->pool + x->abs_off)),
               *name = ((c->pool + x->name_off));
    snprintf(e->name, sizeof e->name, "%s", name);
    e->is_dir = x->dir;
    e->size = ((x->dir ? 0 : x->size));
    e->mtime = x->mtime;
    e->attr = (uint8_t)(x->attr & 0x07u);
    c->t->name = name;
    if ((!x->dir)) {
        arc_ra_t ra;
        const int r = ra_open(c->env, abs, (&c->cur), (&ra));
        if (r)
            return r;
        if ((ra.size != x->size)) {
            snprintf(why, sizeof why, "%s changed while it was being read",
                     abs);
            return ARC_EDATA;
        }
        c->sq.ra = ra;
        c->sq.pos = 0;
        d->read = seq_read;
        d->u = (&c->sq);
    }
    return 1;
}
bool arcfw_kind_of(const char *name, int *kind, arc_fmt_t *method) {
    bool tar = false;
    const int k = arc_detect_name(name, (&tar));
    if ((k == ARC_KIND_ZIP)) {
        *kind = k;
        *method = ARC_DEFLATE;
        return true;
    }
    if ((k == ARC_KIND_7Z)) {
        *kind = k;
        *method = ARC_LZMA;
        return true;
    }
    if ((k == ARC_KIND_TAR)) {
        *kind = k;
        *method = ARC_STORE;
        return true;
    }
    if (tar) {
        *kind = ARC_KIND_TAR;
        *method = (arc_fmt_t)k;
        return true;
    }
    return false;
}
static int arcfw_create_impl(const char *abs, int kind, arc_fmt_t method,
                             int level, const char *const *paths, unsigned n,
                             arcfw_tick_fn tick, void *tu,
                             unsigned *items_out) {
    why[0] = 0;
    if (items_out)
        *items_out = 0;
    tick_t t = {tick, tu, NULL};
    arc_env_t env;
    env_init((&env), (&t));
    cs_t *c = (cs_t *)arc_alloc((&env), sizeof *c);
    if ((!c))
        return ARC_ENOMEM;
    memset(c, 0, sizeof *c);
    c->env = (&env);
    c->t = (&t);
    c->skip = abs;
    char *tmp = (char *)arc_alloc((&env), 300);
    int e = ((tmp ? ARC_OK : ARC_ENOMEM));
    for (unsigned i = 0; ((!e) && (i < n));
         (i++)) { // 項目を集める（フォルダは中身ごと、親が先）
        rbfs_st_t st;
        const rbfs_err_t se = rbfs_stat_ex(paths[i], (&st));
        if (se) {
            e = fail_io("cannot read", paths[i], se);
            break;
        }
        snprintf(tmp, 300, "%s", paths[i]);
        size_t l = strlen(tmp);
        while (((l > 3) && (tmp[(l - 1)] == '/')))
            tmp[(--l)] = 0;
        const char *b = strrchr(tmp, '/');
        const size_t prefix = ((b ? ((size_t)(b - tmp) + 1u) : 0u));
        if ((prefix >= l)) {
            snprintf(why, sizeof why,
                     "cannot put a whole drive (%s) in an archive", paths[i]);
            e = ARC_EINVAL;
            break;
        }
        e = cs_add(c, tmp, prefix, NULL, st.is_dir, (st.is_dir ? 0 : st.size),
                   st.mtime, st.attr);
        if (((!e) && st.is_dir))
            e = walk_dir(c, tmp, prefix, 0);
    }
    arc_free((&env), tmp);
    arc_memo_t memo;
    memset((&memo), 0, sizeof memo);
    if ((!e)) {
        const size_t need =
            arc_mem_compress(((kind == ARC_KIND_7Z) ? ARC_LZMA : method), level,
                             ((env.max_block && (env.max_block < env.mem_limit))
                                  ? env.max_block
                                  : env.mem_limit));
        msink_t m = {NULL, 0, 0, false};
        size_t cap = buf_cap(need);
        if (((!cap) && ((abs[0] == 'S') || (abs[0] == 's')) &&
             (pmem_free_largest() > (1024u * 1024u))))
            cap = (256u * 1024u);
        if ((cap > ((8u * 1024u) * 1024u)))
            cap = (((8u * 1024u) * 1024u));
        if (cap)
            m.buf = (uint8_t *)arc_alloc((&env), cap);
        m.cap = ((m.buf ? cap : 0));
        env.mem_limit = arcfw_mem_limit();
        env.max_block = env_max_block();
        memo.pass =
            0; // 1 回目: 貯めながら頭を書き直す。2 回目のための記録も取る（arc_create）
        c->i = 0;
        e = arc_create((&env), kind, method, level, (arc_out_t){ms_write, (&m)},
                       ms_patch, cs_next, c, (&memo));
        if (c->cur) {
            ra_close((&env), c->cur);
            c->cur = NULL;
        }
        if (((!e) && (!m.over)))
            e = write_mem(abs, m.buf, m.n);
        arc_free((&env), m.buf);
        m.buf = NULL;
        if (((!e) && m.over)) {
            fsink_t
                s; // 上限は 1 回目のまま（変えると LZMA の段が変わり、出力の大きさが違ってしまう）
            if ((!(e = fs_open((&env), (&s), abs, m.n)))) {
                memo.pass = 2;
                c->i = 0;
                e = arc_create((&env), kind, method, level,
                               (arc_out_t){fs_write, (&s)}, NULL, cs_next, c,
                               (&memo));
                if (c->cur) {
                    ra_close((&env), c->cur);
                    c->cur = NULL;
                }
                const int cl = fs_close((&s));
                if ((!e))
                    e = cl;
            }
        }
        if ((e && (e != ARC_ENOENT)))
            (void)rbfs_delete(abs);
    }
    if (items_out)
        *items_out = c->n;
    arc_memo_free((&memo));
    arc_free((&env), c->it);
    arc_free((&env), c->pool);
    arc_free((&env), c);
    return e;
}

// ---- 専用のタスク（2026-11-17）----
// 圧縮の部品はスタックを深く使う（bzip2 のハフマンの表・ブロックの並べ替え、deflate の表の組み立てでそれぞれ 5KB 前後）。呼び手（Ruby の
// 32KB の PSRAM のスタックの上の VM とシェル、SGX のタスクなど）の上で走らせると溢れた（実機: Ruby の system("gzip ...") で STKOF）。
// そこで仕事は PSRAM の 64KB のスタックのタスクで回し、呼び手は待つだけにする。進み具合の知らせ（tick）と一覧の受け手（fn）は、
// 呼び手のタスクで呼ぶ（Ruby・SGX の口はそのタスクでしか呼べない）: 仕事のタスクは数を書いておき、止める頼みを見るだけ。
#ifndef SGNANO_HOST_TEST
#define WSTACK (64u * 1024u)
enum { W_MEM, W_FILE, W_LIST, W_EXTRACT, W_CREATE };
typedef struct {
    int op;
    // 引数
    bool compress;
    int fmt, level, kind;
    arc_fmt_t method;
    unsigned flags, n;
    const void *src;
    uint32_t sn;
    void *dst;
    uint32_t cap;
    uint32_t *out_n;
    const char *a, *b, *only;
    const char *const *paths;
    unsigned *count;
    // 一覧（仕事のタスクが集め、呼び手が fn に渡す）
    arcfw_entry_t *ents;
    unsigned ne, cape;
    bool list_full;
    // 進み
    volatile uint64_t in, out;
    volatile bool cancel, done;
    volatile unsigned name_seq;
    char name[128];
    int rc;
} work_t;
static volatile int w_busy;
static mb_task_t
    w_tcb; // タスクの欄は SRAM に（カーネルは関所の閉じている間も触る。仕事の欄は呼び手のスタックでよい）
static bool w_tick(void *u, uint64_t in, uint64_t out, const char *name) {
    work_t *w = (work_t *)u;
    w->in = in;
    w->out = out;
    if ((name && strncmp(name, w->name, (sizeof w->name - 1u)))) {
        snprintf(w->name, sizeof w->name, "%s", name);
        w->name_seq++;
    }
    return (!w->cancel);
}
static int w_collect(void *u, const arcfw_entry_t *e) {
    work_t *w = (work_t *)u;
    if ((w->ne == w->cape)) {
        const unsigned nc = ((w->cape ? (w->cape * 2u) : 64u));
        arcfw_entry_t *nv = (arcfw_entry_t *)a_alloc(NULL, (nc * sizeof *nv));
        if ((!nv)) {
            w->list_full = true;
            return ARC_ENOMEM;
        }
        if (w->ne)
            memcpy(nv, w->ents, (w->ne * sizeof *nv));
        a_free(NULL, w->ents);
        w->ents = nv;
        w->cape = nc;
    }
    w->ents[(w->ne++)] = (*e);
    return ((w->cancel ? ARC_ECANCEL : 0));
}
static void w_entry(void *arg) {
    work_t *w = (work_t *)arg;
    switch (w->op) {
    case W_MEM:
        w->rc = arcfw_mem_impl(w->compress, (arc_fmt_t)w->fmt, w->level, w->src,
                               w->sn, w->dst, w->cap, w->out_n);
        break;
    case W_FILE:
        w->rc = arcfw_file_impl(w->compress, w->fmt, w->level, w->a, w->b,
                                w_tick, w);
        break;
    case W_LIST:
        w->rc = arcfw_list_impl(w->a, w_collect, w);
        break;
    case W_EXTRACT:
        w->rc = arcfw_extract_impl(w->a, w->b, w->only, w->flags, w_tick, w,
                                   w->count);
        break;
    default:
        w->rc = arcfw_create_impl(w->a, w->kind, w->method, w->level, w->paths,
                                  w->n, w_tick, w, w->count);
        break;
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    w->done = true;
}
// 仕事を回して終わるまで待つ。tick は呼び手のタスクで 20ms ごとに呼ぶ
static int run(work_t *w, arcfw_tick_fn tick, void *tu) {
    while (__atomic_exchange_n(
        (&w_busy), 1,
        __ATOMIC_ACQUIRE)) { // 1 度に 1 つ（ほかのタスクが使っていれば空くまで待つ）
        if (app_is_app_task())
            app_yield();
        else
            (void)mb_sleep_us(10000);
    }
    w->name[0] = 0;
    uint8_t *stk_nc =
        (uint8_t *)pmem_alloc(WSTACK, 8, VMEM_PLANE, "archive stack");
    if ((!stk_nc)) {
        why[0] = 0;
        snprintf(why, sizeof why, "no PSRAM for the archive task stack");
        __atomic_store_n((&w_busy), 0, __ATOMIC_RELEASE);
        return ARC_ENOMEM;
    }
#ifdef SGNANO_SGCORE
    uint32_t *stk = (uint32_t *)(void *)stk_nc;
#else
    uint32_t *stk = (uint32_t *)(((uintptr_t)stk_nc - PSRAM_NOCACHE_BASE) +
                                 PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(c_off(stk), c_lines(WSTACK));
#endif
    mb_task_t *self = mb_self();
    const unsigned prio =
        ((self ? self->base_prio
               : 18u)); // 呼び手と同じ優先度（呼び手は待つだけ）
    if ((mb_task_create((&w_tcb), "archive", w_entry, w, stk, WSTACK, prio) !=
         MB_OK)) {
        pmem_free(stk_nc);
        snprintf(why, sizeof why, "could not start the archive task");
        __atomic_store_n((&w_busy), 0, __ATOMIC_RELEASE);
        return ARC_ENOMEM;
    }
#ifndef SGNANO_SGCORE
    mb_task_set_qmi((&w_tcb), true); // スタックが PSRAM
#endif
    const bool app = app_is_app_task();
    unsigned locks =
        usb_unlock_all(); // 仕事のタスクが USB とファイルを使えるように、持っている鍵を返して待つ
    unsigned seq = 0;
    while ((!w->done)) {
        if (app) {
            usb_relock(locks);
            app_yield();
            locks = usb_unlock_all();
        } else
            (void)mb_sleep_us(20000);
        if (tick) {
            const char *nm = NULL;
            if ((w->name_seq != seq)) {
                seq = w->name_seq;
                nm = w->name;
            }
            if ((!tick(tu, w->in, w->out,
                       (nm ? nm : (w->name[0] ? w->name : NULL)))))
                w->cancel = true;
        }
    }
    usb_relock(locks);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    while ((w_tcb.state != MB_T_DEAD))
        (void)mb_sleep_us(
            1000); // 関数から戻ったタスクが終わるのを待ってからスタックを返す
#ifndef SGNANO_SGCORE
    xip_cache_clean_range(c_off(stk), c_lines(WSTACK));
    xip_cache_invalidate_range(c_off(stk), c_lines(WSTACK));
#endif
    pmem_free(stk_nc);
    pool_release();
    __atomic_store_n((&w_busy), 0, __ATOMIC_RELEASE);
    return w->rc;
}
int arcfw_mem(bool compress, arc_fmt_t fmt, int level, const void *src,
              uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    work_t w;
    memset((&w), 0, sizeof w);
    w.op = W_MEM;
    w.compress = compress;
    w.fmt = (int)fmt;
    w.level = level;
    w.src = src;
    w.sn = n;
    w.dst = dst;
    w.cap = cap;
    w.out_n = out_n;
    return run((&w), NULL, NULL);
}
int arcfw_file(bool compress, int fmt, int level, const char *in_abs,
               const char *out_abs, arcfw_tick_fn tick, void *tu) {
    work_t w;
    memset((&w), 0, sizeof w);
    w.op = W_FILE;
    w.compress = compress;
    w.fmt = fmt;
    w.level = level;
    w.a = in_abs;
    w.b = out_abs;
    return run((&w), tick, tu);
}
int arcfw_list(const char *abs, arcfw_list_fn fn, void *u) {
    work_t w;
    memset((&w), 0, sizeof w);
    w.op = W_LIST;
    w.a = abs;
    int e = run((&w), NULL, NULL);
    for (unsigned i = 0; ((!e) && (i < w.ne)); (i++)) {
        const int r = fn(u, (&w.ents[i]));
        if ((r < 0))
            e = r;
    }
    a_free(NULL, w.ents);
    return e;
}
int arcfw_extract(const char *abs, const char *dest_dir, const char *only,
                  unsigned flags, arcfw_tick_fn tick, void *tu,
                  unsigned *files_out) {
    work_t w;
    memset((&w), 0, sizeof w);
    w.op = W_EXTRACT;
    w.a = abs;
    w.b = dest_dir;
    w.only = only;
    w.flags = flags;
    w.count = files_out;
    return run((&w), tick, tu);
}
int arcfw_create(const char *abs, int kind, arc_fmt_t method, int level,
                 const char *const *paths, unsigned n, arcfw_tick_fn tick,
                 void *tu, unsigned *items_out) {
    work_t w;
    memset((&w), 0, sizeof w);
    w.op = W_CREATE;
    w.a = abs;
    w.kind = kind;
    w.method = method;
    w.level = level;
    w.paths = paths;
    w.n = n;
    w.count = items_out;
    return run((&w), tick, tu);
}
#endif
