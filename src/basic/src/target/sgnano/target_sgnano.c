/*
 * target_sgnano.c - sgnano SGX target
 *
 * Only the public SGX API table is used; this file does not link against
 * any firmware symbol.  Screen modes 0, 1 and 2 map directly to sgnano's
 * OFF, TEXT and TEXT_FB modes.
 */
#include "sgbasic/target.h"
#include "sgx_api.h"
#include "sgx_heap.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stddef.h>
#include <time.h>

extern const sgx_api_t *sgx;

typedef struct {
    const sgx_api_t *api;
    char cwd[512];
    char out[1024];
    size_t outlen;
    int screen;
    bool
        lr_small; /* Machine.LowresSmall 1（2026-11-13）: 次の Mode でローレゾ面を 16KB でもよい */
    int lr_planes; /* Machine.LowresPlanes n（2026-11-29、α3）: 次の Mode でローレゾ面の BG を n 面（1〜4）で開く。0 = 既定の 2 面 */
    uint32_t text_attr;
    /* Machine members shared with Ruby / Python (machine_ext, 2026-11-01) */
    uint32_t pad_cur[SGX_PAD_MAX],
        pad_prev[SGX_PAD_MAX]; /* the pad snapshot (VSync / PadUpdate) */
    void *blocks[16];          /* GetBlock / PutBlock */
    int block_n[16];
    /* primitive drawing (2026-11-13): the point buffer for Polyline / Polygon / PolyBezier / PolyPolygon (PtClear / PtAdd / PtBreak) */
    int32_t *pts;
    uint32_t npts, ptcap;
    uint32_t rings[256];
    unsigned nrings;
    /* archives (2026-11-17): the last Machine.ArcList */
    sgx_arc_entry_t *arc;
    unsigned arc_n;
    /* POSIX IPC (2026-12-12, ABI 5.42): the last Machine.IpcList, the last result of a call
       that waits (IpcStatus), and the priority / length of the last MqReceive */
    sgx_ipc_info_t *ipc;
    unsigned ipc_n;
    int ipc_status;
    unsigned mq_prio, mq_len;
    /* tasks (2026-11-24): the last Machine.TaskCount / TaskInfo */
    sgx_task_info_t tasks[32];
    unsigned tasks_n;
    bool tasks_valid;
} SgnanoCtx;

typedef struct {
    char *path;
    unsigned char *data;
    uint32_t size;
    uint32_t cap;
    uint32_t pos;
    bool writable;
    bool dirty;
} SgnanoFile;

typedef struct {
    char **names;
    int n;
    int at;
} SgnanoDir;

static void path_resolve(const SgnanoCtx *c, const char *path, char *out,
                         size_t cap) {
    if ((!path))
        path = "";
    if ((path[0] && (path[1] == ':'))) {
        snprintf(out, cap, "%s", path);
        return;
    }
    if ((path[0] == '/')) {
        snprintf(out, cap, "%s", path);
        return;
    }
    if (c->cwd[0])
        snprintf(out, cap, "%s/%s", c->cwd, path);
    else
        snprintf(out, cap, "%s", path);
}

static void out_flush(SgnanoCtx *c) {
    if (c->outlen) {
        c->api->term_write(c->out, (unsigned)c->outlen);
        c->outlen = 0;
    }
}

static void out_putc(SgnanoCtx *c, int ch) {
    if ((c->outlen >= (sizeof(c->out) - 1)))
        out_flush(c);
    c->out[(c->outlen++)] = (char)ch;
    if ((ch == '\n'))
        out_flush(c);
}

static void sgn_write(void *ctx, const char *s, size_t len) {
    SgnanoCtx *c = ctx;
    for (size_t i = 0; (i < len); (i++))
        out_putc(c, (unsigned char)s[i]);
}

/* error messages go to stderr (ABI 3.5, 2026-11-06). Flush the buffered stdout first so that the order is kept */
static void sgn_write_err(void *ctx, const char *s, size_t len) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    if (((c->api->size >= (offsetof(sgx_api_t, term_write_err) +
                           sizeof(c->api->term_write_err))) &&
         c->api->term_write_err))
        c->api->term_write_err(s, (unsigned)len);
    else
        c->api->term_write(s, (unsigned)len);
}

static void sgn_putc(void *ctx, int ch) {
    out_putc(ctx, ch);
}

static void sgn_flush(void *ctx) {
    out_flush(ctx);
}

static int sgn_getline(void *ctx, char **line, size_t *cap) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    char tmp[512];
    unsigned n = c->api->term_getline(tmp, sizeof(tmp));
    if ((n == 0))
        return -1;
    if ((n >= sizeof(tmp)))
        n = ((sizeof(tmp) - 1));
    while (((n > 0) && ((tmp[(n - 1)] == '\n') || (tmp[(n - 1)] == '\r'))))
        n--;
    if (((*cap) < ((size_t)n + 1))) {
        char *p = realloc((*line), ((size_t)n + 1));
        if ((!p))
            return -1;
        *line = p;
        *cap = (((size_t)n + 1));
    }
    memcpy((*line), tmp, n);
    (*line)[n] = 0;
    return (int)n;
}

/* A key from the UART comes with SGX_KEY_UART; BASIC sees the key alone,
 * as Ruby's and Python's Machine.key do (sgnano, 2026-11-01: "q" sent from
 * the console read as 0x10071) */
static int sgn_pollkey(void *ctx) {
    SgnanoCtx *c = ctx;
    int k = c->api->key(false);
    return (((k >= 0) ? (k & (~SGX_KEY_UART)) : k));
}

static int sgn_getkey(void *ctx) {
    SgnanoCtx *c = ctx;
    int k = c->api->key(true);
    return (((k >= 0) ? (k & (~SGX_KEY_UART)) : k));
}

static void sgn_yield(void *ctx) {
    SgnanoCtx *c = ctx;
    c->api->yield();
}

static bool sgn_is_tty(void *ctx) {
    (void)ctx;
    return true;
}

/* --------------------------------------------------------------- files */

static bool file_load_existing(SgnanoCtx *c, const char *path,
                               unsigned char **data, uint32_t *size) {
    sgx_stat_t st;
    if (((c->api->stat(path, (&st)) != SGX_OK) || st.is_dir))
        return false;
    *size = st.size;
    *data = malloc((st.size ? st.size : 1));
    if ((!(*data)))
        return false;
    uint32_t got = 0;
    if ((st.size &&
         (c->api->read_file(path, (*data), st.size, (&got)) != SGX_OK))) {
        free((*data));
        *data = NULL;
        return false;
    }
    *size = got;
    return true;
}

static SgFile *sgn_file_open(void *ctx, const char *path, const char *mode) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));

    bool plus = ((strchr(mode, '+') != NULL));
    bool wr = ((strchr(mode, 'w') != NULL));
    bool ap = ((strchr(mode, 'a') != NULL));
    bool writable = (((wr || ap) || plus));

    SgnanoFile *f = calloc(1, sizeof(*f));
    if ((!f))
        return NULL;
    f->path = strdup(resolved);
    if ((!f->path)) {
        free(f);
        return NULL;
    }
    f->writable = writable;

    if (wr) {
        /* "w" / "w+" / "wb" truncate just like stdio. */
        f->dirty = true;
    } else {
        unsigned char *data = NULL;
        uint32_t size = 0;
        bool exists = file_load_existing(c, resolved, (&data), (&size));
        if ((!exists)) {
            free(f->path);
            free(f);
            return NULL;
        }
        f->data = data;
        f->size = size;
        f->cap = size;
        if (ap)
            f->pos = size;
    }
    /* f->path goes with f to the caller */
    // cppcheck-suppress memleak
    return (SgFile *)f;
}

static int sgn_file_close(void *ctx, SgFile *file) {
    SgnanoCtx *c = ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    int rc = 0;
    if ((!f))
        return -1;
    if ((f->writable && (f->dirty || (f->size == 0)))) {
        if ((c->api->write_file(f->path, (f->data ? f->data : (const void *)""),
                                f->size) != SGX_OK))
            rc = -1;
    }
    free(f->data);
    free(f->path);
    free(f);
    return rc;
}

static int sgn_file_getc(void *ctx, SgFile *file) {
    (void)ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if (((!f) || (f->pos >= f->size)))
        return -1;
    return f->data[(f->pos++)];
}

static bool file_gap(SgnanoFile *f, uint32_t pos) {
    if ((pos <= f->size))
        return true;
    if ((pos > f->cap)) {
        uint32_t cap = ((f->cap ? f->cap : 256));
        while ((cap < pos))
            cap *= 2;
        unsigned char *p = realloc(f->data, cap);
        if ((!p))
            return false;
        f->data = p;
        f->cap = cap;
    }
    memset((f->data + f->size), 0, (pos - f->size));
    f->size = pos;
    return true;
}

static int sgn_file_putc(void *ctx, SgFile *file, int ch) {
    (void)ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if (((!f) || (!f->writable)))
        return -1;
    if ((!file_gap(f, f->pos)))
        return -1;
    if (((f->size + 1) > f->cap)) {
        uint32_t cap = ((f->cap ? (f->cap * 2) : 256));
        while ((cap < (f->size + 1)))
            cap *= 2;
        unsigned char *p = realloc(f->data, cap);
        if ((!p))
            return -1;
        f->data = p;
        f->cap = cap;
    }
    f->data[(f->pos++)] = (unsigned char)ch;
    if ((f->pos > f->size))
        f->size = f->pos;
    f->dirty = true;
    return (unsigned char)ch;
}

static size_t sgn_file_read(void *ctx, SgFile *file, void *buf, size_t n) {
    (void)ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if (((!f) || (f->pos >= f->size)))
        return 0;
    size_t avail = ((f->size - f->pos));
    if ((n > avail))
        n = avail;
    memcpy(buf, (f->data + f->pos), n);
    f->pos += (uint32_t)n;
    return n;
}

static size_t sgn_file_write(void *ctx, SgFile *file, const void *buf,
                             size_t n) {
    (void)ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if (((!f) || (!f->writable)))
        return 0;
    if ((!file_gap(f, f->pos)))
        return 0;
    if (((f->pos + n) > f->cap)) {
        uint32_t cap = ((f->cap ? f->cap : 256));
        while ((cap < (f->pos + n)))
            cap *= 2;
        unsigned char *p = realloc(f->data, cap);
        if ((!p))
            return 0;
        f->data = p;
        f->cap = cap;
    }
    memcpy((f->data + f->pos), buf, n);
    f->pos += (uint32_t)n;
    if ((f->pos > f->size))
        f->size = f->pos;
    f->dirty = true;
    return n;
}

static int sgn_file_seek(void *ctx, SgFile *file, long off, int whence) {
    (void)ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if ((!f))
        return -1;
    long pos = (long)f->pos;
    if ((whence == SEEK_SET))
        pos = off;
    else if ((whence == SEEK_CUR))
        pos += off;
    else if ((whence == SEEK_END))
        pos = (((long)f->size + off));
    else
        return -1;
    if ((pos < 0))
        return -1;
    f->pos = (uint32_t)pos;
    return 0;
}

static long sgn_file_tell(void *ctx, SgFile *file) {
    (void)ctx;
    const SgnanoFile *f = (SgnanoFile *)file;
    return ((f ? (long)f->pos : -1));
}

static long sgn_file_size(void *ctx, SgFile *file) {
    (void)ctx;
    const SgnanoFile *f = (SgnanoFile *)file;
    return ((f ? (long)f->size : -1));
}

static int sgn_file_flush(void *ctx, SgFile *file) {
    SgnanoCtx *c = ctx;
    SgnanoFile *f = (SgnanoFile *)file;
    if ((((!f) || (!f->writable)) || (!f->dirty)))
        return 0;
    if ((c->api->write_file(f->path, (f->data ? f->data : (const void *)""),
                            f->size) != SGX_OK))
        return -1;
    f->dirty = false;
    return 0;
}

static int sgn_file_eof(void *ctx, SgFile *file) {
    (void)ctx;
    const SgnanoFile *f = (SgnanoFile *)file;
    return (((!f) || (f->pos >= f->size)));
}

/* ---------------------------------------------------------- directory */

static void dir_cb(const sgx_dirent_t *e, void *user) {
    SgnanoDir *d = user;
    if ((((!e) || (!e->name)) || (e->name_len == 0)))
        return;
    char **p = realloc(d->names, ((size_t)(d->n + 1) * sizeof(char *)));
    if ((!p))
        return;
    d->names = p;
    d->names[d->n] = malloc((e->name_len + 1));
    if ((!d->names[d->n]))
        return;
    memcpy(d->names[d->n], e->name, e->name_len);
    d->names[d->n][e->name_len] = 0;
    d->n++;
}

static void *sgn_dir_open(void *ctx, const char *path) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));
    SgnanoDir *d = calloc(1, sizeof(*d));
    if ((!d))
        return NULL;
    if ((c->api->list(resolved, dir_cb, d) != SGX_OK)) {
        free(d);
        return NULL;
    }
    return d;
}

static const char *sgn_dir_next(void *ctx, void *dir) {
    (void)ctx;
    SgnanoDir *d = dir;
    if (((!d) || (d->at >= d->n)))
        return NULL;
    return d->names[(d->at++)];
}

static void sgn_dir_close(void *ctx, void *dir) {
    (void)ctx;
    SgnanoDir *d = dir;
    if ((!d))
        return;
    for (int i = 0; (i < d->n); (i++))
        free(d->names[i]);
    free(d->names);
    free(d);
}

/* ---------------------------------------------------------- platform ops */

static int sgn_remove_file(void *ctx, const char *path) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));
    return (((c->api->remove(resolved) == SGX_OK) ? 0 : -1));
}

static int sgn_rename_file(void *ctx, const char *from, const char *to) {
    SgnanoCtx *c = ctx;
    char a[512], b[512];
    path_resolve(c, from, a, sizeof(a));
    path_resolve(c, to, b, sizeof(b));
    return (((c->api->rename(a, b) == SGX_OK) ? 0 : -1));
}

static int sgn_make_dir(void *ctx, const char *path) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));
    return (((c->api->mkdir(resolved) == SGX_OK) ? 0 : -1));
}

static int sgn_remove_dir(void *ctx, const char *path) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));
    return (((c->api->remove(resolved) == SGX_OK) ? 0 : -1));
}

static int sgn_change_dir(void *ctx, const char *path) {
    SgnanoCtx *c = ctx;
    char resolved[512];
    path_resolve(c, path, resolved, sizeof(resolved));
    sgx_stat_t st;
    if (((c->api->stat(resolved, (&st)) != SGX_OK) || (!st.is_dir)))
        return -1;
    snprintf(c->cwd, sizeof(c->cwd), "%s", resolved);
    return 0;
}

static int sgn_run_shell(void *ctx, const char *cmd) {
    (void)ctx;
    (void)cmd;
    return -1;
}

static void sgn_exit(void *ctx, int status) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    c->api->exit(status);
}

static const char *sgn_getenv(void *ctx, const char *name) {
    (void)ctx;
    (void)name;
    return NULL;
}

static int sgn_setenv(void *ctx, const char *name, const char *value) {
    (void)ctx;
    (void)name;
    (void)value;
    return -1;
}

static int sgn_unsetenv(void *ctx, const char *name) {
    (void)ctx;
    (void)name;
    return -1;
}

static void sgn_local_time(void *ctx, int *year, int *month, int *day,
                           int *hour, int *minute, int *second) {
    SgnanoCtx *c = ctx;
    uint64_t us = c->api->utc_us();
    time_t t = (time_t)(us / 1000000ull);
    struct tm tm;
    gmtime_r((&t), (&tm));
    if (year)
        *year = ((tm.tm_year + 1900));
    if (month)
        *month = ((tm.tm_mon + 1));
    if (day)
        *day = tm.tm_mday;
    if (hour)
        *hour = tm.tm_hour;
    if (minute)
        *minute = tm.tm_min;
    if (second)
        *second = tm.tm_sec;
}

static double sgn_monotonic(void *ctx) {
    SgnanoCtx *c = ctx;
    return (((double)c->api->us() / 1000000.0));
}

static double sgn_wall_time(void *ctx) {
    SgnanoCtx *c = ctx;
    return (((double)c->api->utc_us() / 1000000.0));
}

static int sgn_mode_base(const SgnanoCtx *c) {
    return ((c->screen & 0xFF));
}

static bool sgn_has_fb(const SgnanoCtx *c) {
    int m = sgn_mode_base(c);
    return ((((((m == 2) || (m == 3)) || (m == 4)) || (m == 5)) || (m == 6)));
}

static int sgn_set_screen_mode(void *ctx, int mode) {
    SgnanoCtx *c = ctx;
    int base = ((mode & 0xFF));
    int m;
    switch (base) {
    case 0:
        m = SGX_MODE_OFF;
        break;
    case 1:
        m = SGX_MODE_TEXT;
        break;
    case 2:
        m = SGX_MODE_TEXT_FB;
        break;
    case 3:
        m = SGX_MODE_TEXT_LR_C8;
        break;
    case 4:
        m = SGX_MODE_TEXT_LR_C4;
        break;
    case 5:
        m = SGX_MODE_TEXT_LR;
        break;
    case 6:
        m = SGX_MODE_LR;
        break;
    case 7:
        m = SGX_MODE_TEXT_BM8;
        break;
    case 8:
        m = SGX_MODE_TEXT_LR_M7;
        break;
    case 9:
        m = SGX_MODE_LR_M7;
        break;
    default:
        return -1;
    }
    if ((mode & SGX_MODE_NO_TEXT))
        m |= SGX_MODE_NO_TEXT;
    if ((c->lr_small || (mode & SGX_MODE_LR_SMALL)))
        m |= SGX_MODE_LR_SMALL;
    if ((c->lr_planes == 1))
        m |=
            SGX_MODE_LR_ONE_BG; /* 2026-11-29: BG の面の数（ABI 5.15 / 5.21） */
    else if ((c->lr_planes == 3))
        m |= SGX_MODE_LR_BG3;
    else if ((c->lr_planes == 4))
        m |= SGX_MODE_LR_BG4;
    const char *err = c->api->set_mode(m);
    if (err)
        return -1;
    c->screen = mode;
    c->api->term_set_attr(c->text_attr);
    return 0;
}

static int sgn_screen_mode(void *ctx) {
    const SgnanoCtx *c = ctx;
    return ((c->screen & 0xFF));
}

static int sgn_screen_width(void *ctx) {
    const SgnanoCtx *c = ctx;
    switch (sgn_mode_base(c)) {
    case 7:
        return SGX_BM_W;
    case 5:
    case 6:
    case 8:
    case 9:
        return SGX_LR_W;
    default:
        return SGX_FB_W;
    }
}

static int sgn_screen_height(void *ctx) {
    const SgnanoCtx *c = ctx;
    switch (sgn_mode_base(c)) {
    case 7:
        return SGX_BM_H;
    case 5:
    case 6:
    case 8:
    case 9:
        return SGX_LR_H;
    default:
        return SGX_FB_H;
    }
}

static int sgn_screen_bits(void *ctx) {
    const SgnanoCtx *c = ctx;
    switch (sgn_mode_base(c)) {
    case 7:
        return 8;
    case 3:
        return 8;
    case 4:
        return 4;
    default:
        return 16;
    }
}

static int sgn_fb_pages(void *ctx) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7))
        return 1;
    if (sgn_has_fb(c))
        return c->api->fb_pages();
    return 0;
}

static int sgn_display_page(void *ctx) {
    SgnanoCtx *c = ctx;
    return ((sgn_has_fb(c) ? c->api->disp_page() : 0));
}

static void sgn_set_display_page(void *ctx, int page) {
    SgnanoCtx *c = ctx;
    if (sgn_has_fb(c))
        c->api->set_disp_page(page);
}

static int sgn_write_page(void *ctx) {
    SgnanoCtx *c = ctx;
    return ((sgn_has_fb(c) ? c->api->write_page() : 0));
}

static void sgn_set_write_page(void *ctx, int page) {
    SgnanoCtx *c = ctx;
    if (sgn_has_fb(c))
        c->api->set_write_page(page);
}

static bool sgn_fb_visible(void *ctx) {
    SgnanoCtx *c = ctx;
    return ((sgn_has_fb(c) ? c->api->fb_visible() : false));
}

static void sgn_set_fb_visible(void *ctx, bool on) {
    SgnanoCtx *c = ctx;
    if (sgn_has_fb(c))
        c->api->set_fb_visible(on);
}

static bool sgn_text_visible(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->text_visible();
}

static void sgn_set_text_visible(void *ctx, bool on) {
    SgnanoCtx *c = ctx;
    c->api->set_text_visible(on);
}

static void pad_snap(SgnanoCtx *c);

static void sgn_wait_frames(void *ctx, unsigned n) {
    SgnanoCtx *c = ctx;
    c->api->wait_frames(n);
    pad_snap(c); /* like Ruby's vsync: the pad snapshot for PadPressed etc. */
}

static unsigned sgn_frame_count(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->frame_count();
}

static unsigned sgn_milliseconds(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->ms();
}

static uint8_t *sgn_bitmap(SgnanoCtx *c) {
    return c->api->bm_vram();
}

static void bm_hline(SgnanoCtx *c, int x0, int x1, int y, int color) {
    if (((y < 0) || (y >= SGX_BM_H)))
        return;
    if ((x0 > x1)) {
        int t = x0;
        x0 = x1;
        x1 = t;
    }
    if ((x0 < 0))
        x0 = 0;
    if ((x1 >= SGX_BM_W))
        x1 = ((SGX_BM_W - 1));
    if ((x0 > x1))
        return;
    uint8_t *p = sgn_bitmap(c);
    if ((!p))
        return;
    memset(((p + ((size_t)y * SGX_BM_W)) + x0), (color & 0xFF),
           (size_t)((x1 - x0) + 1));
}

static void bm_line(SgnanoCtx *c, int x0, int y0, int x1, int y1, int color) {
    int dx = (((x1 > x0) ? (x1 - x0) : (x0 - x1)));
    int sx = (((x0 < x1) ? 1 : -1));
    int dy = (((y1 > y0) ? (y0 - y1) : (y1 - y0)));
    int sy = (((y0 < y1) ? 1 : -1));
    int err = ((dx + dy));
    uint8_t *p = sgn_bitmap(c);
    if ((!p))
        return;
    for (;;) {
        if (((((x0 >= 0) && (x0 < SGX_BM_W)) && (y0 >= 0)) && (y0 < SGX_BM_H)))
            p[(((size_t)y0 * SGX_BM_W) + x0)] = (uint8_t)color;
        if (((x0 == x1) && (y0 == y1)))
            break;
        int e2 = ((2 * err));
        if ((e2 >= dy)) {
            err += dy;
            x0 += sx;
        }
        if ((e2 <= dx)) {
            err += dx;
            y0 += sy;
        }
    }
}

static void bm_rect(SgnanoCtx *c, int x, int y, int w, int h, int color) {
    if (((w <= 0) || (h <= 0)))
        return;
    bm_hline(c, x, ((x + w) - 1), y, color);
    bm_hline(c, x, ((x + w) - 1), ((y + h) - 1), color);
    bm_line(c, x, y, x, ((y + h) - 1), color);
    bm_line(c, ((x + w) - 1), y, ((x + w) - 1), ((y + h) - 1), color);
}

static void bm_fill_rect(SgnanoCtx *c, int x, int y, int w, int h, int color) {
    if (((w <= 0) || (h <= 0)))
        return;
    for (int j = 0; (j < h); (j++))
        bm_hline(c, x, ((x + w) - 1), (y + j), color);
}

static int bm_interp(int x0, int y0, int x1, int y1, int y) {
    if ((y1 == y0))
        return x0;
    return ((x0 + (((x1 - x0) * (y - y0)) / (y1 - y0))));
}

static void bm_fill_triangle(SgnanoCtx *c, int x0, int y0, int x1, int y1,
                             int x2, int y2, int color) {
    if ((y0 > y1)) {
        int t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
    }
    if ((y1 > y2)) {
        int t = x1;
        x1 = x2;
        x2 = t;
        t = y1;
        y1 = y2;
        y2 = t;
    }
    if ((y0 > y1)) {
        int t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
    }
    if ((y0 == y2)) {
        int a = (((x0 < x1) ? x0 : x1));
        int b = (((x0 > x1) ? x0 : x1));
        if ((x2 < a))
            a = x2;
        if ((x2 > b))
            b = x2;
        bm_hline(c, a, b, y0, color);
        return;
    }
    for (int y = y0; (y <= y2); (y++)) {
        int xa = bm_interp(x0, y0, x2, y2, y);
        int xb;
        if ((y < y1))
            xb = bm_interp(x0, y0, x1, y1, y);
        else
            xb = bm_interp(x1, y1, x2, y2, y);
        if ((xa > xb)) {
            int t = xa;
            xa = xb;
            xb = t;
        }
        bm_hline(c, xa, xb, y, color);
    }
}

static int sgn_pset(void *ctx, int x, int y, int color) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7)) {
        uint8_t *p = sgn_bitmap(c);
        if ((((((!p) || (x < 0)) || (x >= SGX_BM_W)) || (y < 0)) ||
             (y >= SGX_BM_H)))
            return -1;
        p[(((size_t)y * SGX_BM_W) + x)] = (uint8_t)color;
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_pset(x, y, (uint32_t)color);
    return 0;
}

static int sgn_pget(void *ctx, int x, int y) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7)) {
        uint8_t *p = sgn_bitmap(c);
        if ((((((!p) || (x < 0)) || (x >= SGX_BM_W)) || (y < 0)) ||
             (y >= SGX_BM_H)))
            return -1;
        return p[(((size_t)y * SGX_BM_W) + x)];
    }
    if ((!sgn_has_fb(c)))
        return -1;
    return c->api->fb_pget(x, y);
}

static void sgn_clear_color(void *ctx, int color) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7)) {
        uint8_t *p = sgn_bitmap(c);
        if (p)
            memset(p, (color & 0xFF), ((size_t)SGX_BM_W * SGX_BM_H));
    } else if (sgn_has_fb(c)) {
        c->api->fb_clear((uint32_t)color);
    }
}

static void sgn_clear_screen(void *ctx) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    c->api->term_clear(c->text_attr);
    sgn_clear_color(ctx, 0);
}

static int sgn_draw_line(void *ctx, int x0, int y0, int x1, int y1, int color) {
    SgnanoCtx *c = ctx;
    if ((sgn_mode_base(c) == 7)) {
        bm_line(c, x0, y0, x1, y1, color);
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_line(x0, y0, x1, y1, (uint32_t)color);
    return 0;
}

static int sgn_draw_rect(void *ctx, int x, int y, int w, int h, int color) {
    SgnanoCtx *c = ctx;
    if ((sgn_mode_base(c) == 7)) {
        bm_rect(c, x, y, w, h, color);
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_rect(x, y, w, h, (uint32_t)color);
    return 0;
}

static int sgn_draw_fill_rect(void *ctx, int x, int y, int w, int h,
                              int color) {
    SgnanoCtx *c = ctx;
    if ((sgn_mode_base(c) == 7)) {
        bm_fill_rect(c, x, y, w, h, color);
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_fill_rect(x, y, w, h, (uint32_t)color);
    return 0;
}

static int sgn_draw_triangle(void *ctx, int x0, int y0, int x1, int y1, int x2,
                             int y2, int color) {
    SgnanoCtx *c = ctx;
    if ((sgn_mode_base(c) == 7)) {
        bm_line(c, x0, y0, x1, y1, color);
        bm_line(c, x1, y1, x2, y2, color);
        bm_line(c, x2, y2, x0, y0, color);
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_triangle(x0, y0, x1, y1, x2, y2, (uint32_t)color);
    return 0;
}

static int sgn_draw_fill_triangle(void *ctx, int x0, int y0, int x1, int y1,
                                  int x2, int y2, int color) {
    SgnanoCtx *c = ctx;
    if ((sgn_mode_base(c) == 7)) {
        bm_fill_triangle(c, x0, y0, x1, y1, x2, y2, color);
        return 0;
    }
    if ((!sgn_has_fb(c)))
        return -1;
    c->api->fb_fill_triangle(x0, y0, x1, y1, x2, y2, (uint32_t)color);
    return 0;
}

static int sgn_palette_get(void *ctx, int index) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7))
        return c->api->bm_palette_get(index);
    if ((((m == 2) || (m == 3)) || (m == 4)))
        return c->api->fb_palette_get(index);
    return -1;
}

static void sgn_palette_set(void *ctx, int index, unsigned color) {
    SgnanoCtx *c = ctx;
    int m = sgn_mode_base(c);
    if ((m == 7))
        c->api->bm_palette(index, (uint16_t)color);
    else if ((((m == 2) || (m == 3)) || (m == 4)))
        c->api->fb_palette(index, (uint16_t)color);
}

static bool sgn_lowres_ready(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->lr_ready();
}

static int sgn_lowres_planes(void *ctx) {
    SgnanoCtx *c = ctx;
    return ((c->api->lr_ready() ? c->api->lr_planes() : 0));
}

static int sgn_lowres_palettes(void *ctx) {
    SgnanoCtx *c = ctx;
    return ((c->api->lr_ready() ? c->api->lr_palettes() : 0));
}

static int sgn_lowres_tiles(void *ctx) {
    SgnanoCtx *c = ctx;
    uint32_t bytes = 0;
    if ((!c->api->lr_ready()))
        return 0;
    if ((!c->api->lr_pattern((&bytes))))
        return 0;
    return (int)(bytes / 64u);
}

static uint8_t *sgn_lr_pattern(SgnanoCtx *c, uint32_t *bytes) {
    if ((!c->api->lr_ready()))
        return NULL;
    return c->api->lr_pattern(bytes);
}

static int sgn_lowres_pattern_get(void *ctx, int tile, int x, int y) {
    SgnanoCtx *c = ctx;
    uint32_t bytes = 0;
    const uint8_t *p = sgn_lr_pattern(c, (&bytes));
    if (((((((!p) || (tile < 0)) || (x < 0)) || (x > 7)) || (y < 0)) ||
         (y > 7)))
        return -1;
    size_t off = (((((size_t)tile * 64) + ((size_t)y * 8)) + (size_t)x));
    if ((off >= bytes))
        return -1;
    return p[off];
}

static void sgn_lowres_pattern_set(void *ctx, int tile, int x, int y,
                                   int color) {
    SgnanoCtx *c = ctx;
    uint32_t bytes = 0;
    uint8_t *p = sgn_lr_pattern(c, (&bytes));
    if (((((((!p) || (tile < 0)) || (x < 0)) || (x > 7)) || (y < 0)) ||
         (y > 7)))
        return;
    size_t off = (((((size_t)tile * 64) + ((size_t)y * 8)) + (size_t)x));
    if ((off < bytes))
        p[off] = (uint8_t)color;
}

static uint16_t *sgn_lr_map(SgnanoCtx *c, int plane) {
    if ((!c->api->lr_ready()))
        return NULL;
    int planes = c->api->lr_planes();
    if (((plane < 0) || (plane >= planes)))
        return NULL;
    return c->api->lr_map(plane);
}

static unsigned sgn_lowres_map_get(void *ctx, int plane, int x, int y) {
    SgnanoCtx *c = ctx;
    const uint16_t *m = sgn_lr_map(c, plane);
    if ((((((!m) || (x < 0)) || (x >= 64)) || (y < 0)) || (y >= 64)))
        return 0;
    return m[(((size_t)y * 64) + x)];
}

static void sgn_lowres_map_set(void *ctx, int plane, int x, int y,
                               unsigned cell) {
    SgnanoCtx *c = ctx;
    uint16_t *m = sgn_lr_map(c, plane);
    if ((((((!m) || (x < 0)) || (x >= 64)) || (y < 0)) || (y >= 64)))
        return;
    m[(((size_t)y * 64) + x)] = (uint16_t)cell;
}

static uint16_t *sgn_lr_palette(SgnanoCtx *c, int pal) {
    if ((!c->api->lr_ready()))
        return NULL;
    int pals = c->api->lr_palettes();
    if (((pal < 0) || (pal >= pals)))
        return NULL;
    return c->api->lr_palette(pal);
}

static int sgn_lowres_palette_get(void *ctx, int pal, int index) {
    SgnanoCtx *c = ctx;
    const uint16_t *p = sgn_lr_palette(c, pal);
    if ((((!p) || (index < 0)) || (index >= SGX_LR_COLORS)))
        return -1;
    return p[index];
}

static void sgn_lowres_palette_set(void *ctx, int pal, int index,
                                   unsigned color) {
    SgnanoCtx *c = ctx;
    uint16_t *p = sgn_lr_palette(c, pal);
    if ((((!p) || (index < 0)) || (index >= SGX_LR_COLORS)))
        return;
    p[index] = (uint16_t)color;
}

static sgx_lr_ctrl_t *sgn_lr_ctrl(SgnanoCtx *c) {
    if ((!c->api->lr_ready()))
        return NULL;
    return c->api->lr_ctrl();
}

/* BG 0〜3（2026-11-29、α3）: 面ごとの表示とスクロールは lr_bg_get / lr_bg_set（ABI 5.21）で */
static void sgn_lowres_scroll(void *ctx, int plane, int sx, int sy) {
    SgnanoCtx *c = ctx;
    bool on = true;
    if (((!sgn_lr_ctrl(c)) || (!c->api->lr_bg_get(plane, (&on), NULL, NULL))))
        return;
    (void)c->api->lr_bg_set(plane, on, (uint16_t)sx, (uint16_t)sy);
    c->api->lr_commit();
}

static void sgn_lowres_show(void *ctx, int plane, bool on) {
    SgnanoCtx *c = ctx;
    uint16_t sx = 0, sy = 0;
    if (((!sgn_lr_ctrl(c)) || (!c->api->lr_bg_get(plane, NULL, (&sx), (&sy)))))
        return;
    (void)c->api->lr_bg_set(plane, on, sx, sy);
    c->api->lr_commit();
}

static void sgn_lowres_obj_show(void *ctx, bool on) {
    SgnanoCtx *c = ctx;
    sgx_lr_ctrl_t *ctrl = sgn_lr_ctrl(c);
    if ((!ctrl))
        return;
    ctrl->obj = on;
    c->api->lr_commit();
}

static void sgn_lowres_commit(void *ctx) {
    SgnanoCtx *c = ctx;
    if (c->api->lr_ready())
        c->api->lr_commit();
}

/* M7（画面モード 8・9、2026-11-29。ABI 5.22）。24.8 固定小数点（1.0 = 256） */
static bool sgn_lowres_m7_active(void *ctx) {
    SgnanoCtx *c = ctx;
    if ((!c->api->lr_ready()))
        return false;
    const int m = c->api->mode();
    return (((m == SGX_MODE_TEXT_LR_M7) || (m == SGX_MODE_LR_M7)));
}
static void sgn_lowres_m7_set_affine(void *ctx, int a, int b, int c, int d,
                                     int tx, int ty) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_set_affine))
        x->api->lr_m7_set_affine(a, b, c, d, tx, ty);
}
static void sgn_lowres_m7_set_matrix(void *ctx, int a, int b, int c, int d,
                                     int cx, int cy, int shx, int svy) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_set_matrix))
        x->api->lr_m7_set_matrix(a, b, c, d, cx, cy, shx, svy);
}
static void sgn_lowres_m7_set_line(void *ctx, int L, int u0, int v0, int du,
                                   int dv) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_set_line))
        x->api->lr_m7_set_line(L, u0, v0, du, dv);
}
static void sgn_lowres_m7_clear(void *ctx) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_clear_lines))
        x->api->lr_m7_clear_lines();
}
static void sgn_lowres_m7_begin(void *ctx) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_begin))
        x->api->lr_m7_begin();
}
static void sgn_lowres_m7_commit(void *ctx) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_commit))
        x->api->lr_m7_commit();
}
static void sgn_lowres_m7_set_over(void *ctx, int mode) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_set_over))
        x->api->lr_m7_set_over(mode);
}
static int sgn_lowres_m7_get_over(void *ctx) {
    SgnanoCtx *x = ctx;
    return (((x->api->lr_ready() && x->api->lr_m7_get_over)
                 ? x->api->lr_m7_get_over()
                 : 0));
}
static void sgn_lowres_m7_set_plane(void *ctx, int plane) {
    SgnanoCtx *x = ctx;
    if ((x->api->lr_ready() && x->api->lr_m7_set_plane))
        x->api->lr_m7_set_plane(plane);
}
static int sgn_lowres_m7_get_plane(void *ctx) {
    SgnanoCtx *x = ctx;
    return (((x->api->lr_ready() && x->api->lr_m7_get_plane)
                 ? x->api->lr_m7_get_plane()
                 : 0));
}

static int sgn_text_rows(void *ctx) {
    SgnanoCtx *c = ctx;
    return (int)c->api->text_rows();
}

static void sgn_text_clear(void *ctx, unsigned attr) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    c->api->text_clear(attr);
}

static unsigned sgn_text_put(void *ctx, unsigned col, unsigned row,
                             const char *utf8, unsigned attr) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    return c->api->text_puts(col, row, (utf8 ? utf8 : ""), attr);
}

static bool sgn_text_get(void *ctx, unsigned col, unsigned row,
                         unsigned *codepoint, unsigned *attr) {
    SgnanoCtx *c = ctx;
    uint32_t cp = 0, at = 0;
    bool ok = c->api->text_get(col, row, (&cp), (&at));
    if (codepoint)
        *codepoint = cp;
    if (attr)
        *attr = at;
    return ok;
}

static void sgn_text_locate(void *ctx, unsigned x, unsigned y) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    c->api->term_locate(x, y);
}

static void sgn_text_cursor(void *ctx, unsigned *x, unsigned *y) {
    SgnanoCtx *c = ctx;
    out_flush(c);
    c->api->term_cursor(x, y);
}

static bool sgn_keyboard_connected(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->keyboard();
}

static bool sgn_key_down(void *ctx, int key) {
    SgnanoCtx *c = ctx;
    return c->api->key_down(key);
}

static bool sgn_pad_info(void *ctx, int index, SgPadInfo *out) {
    SgnanoCtx *c = ctx;
    sgx_pad_t p;
    memset((&p), 0, sizeof(p));
    if ((((!out) || (!c->api->pad(index, (&p)))) || (!p.connected)))
        return false;
    out->connected = true;
    out->vid = p.vid;
    out->pid = p.pid;
    out->hat = p.hat;
    out->buttons_n = p.buttons_n;
    out->buttons = p.buttons;
    out->axes_mask = p.axes_mask;
    for (int i = 0; (i < SGX_PAD_AXES); (i++))
        out->axis[i] = p.axis[i];
    return true;
}

static void sgn_mouse_info(void *ctx, SgMouseInfo *out) {
    SgnanoCtx *c = ctx;
    sgx_mouse_t m;
    memset((&m), 0, sizeof(m));
    c->api->mouse((&m));
    if ((!out))
        return;
    out->connected = m.connected;
    out->buttons = m.buttons;
    out->x = m.x;
    out->y = m.y;
    out->wheel = m.wheel;
}

static void sgn_tablet_info(void *ctx, SgTabletInfo *out) {
    SgnanoCtx *c = ctx;
    sgx_tablet_t t;
    memset((&t), 0, sizeof(t));
    c->api->tablet((&t));
    if ((!out))
        return;
    out->connected = t.connected;
    out->ready = t.ready;
    out->proximity = t.proximity;
    out->tip = t.tip;
    out->button1 = t.button1;
    out->button2 = t.button2;
    out->tool = t.tool;
    out->pad = t.pad;
    out->x = t.x;
    out->y = t.y;
    out->pressure = t.pressure;
    out->x_max = t.x_max;
    out->y_max = t.y_max;
    out->pressure_max = t.pressure_max;
    out->wheel = t.wheel;
    out->name = t.name;
}

static int sgn_snd_ports(void *ctx) {
    SgnanoCtx *c = ctx;
    return (int)c->api->snd_ports();
}

static bool sgn_snd_open(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->snd_open();
}

static bool sgn_snd_note_on(void *ctx, int ch, int note, int velocity) {
    SgnanoCtx *c = ctx;
    return c->api->snd_note_on((unsigned)ch, (unsigned)note,
                               (unsigned)velocity);
}

static bool sgn_snd_note_off(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return c->api->snd_note_off((unsigned)ch);
}

static bool sgn_snd_volume(void *ctx, int ch, int value) {
    SgnanoCtx *c = ctx;
    return c->api->snd_volume((unsigned)ch, (unsigned)value);
}

static bool sgn_snd_expression(void *ctx, int ch, int value) {
    SgnanoCtx *c = ctx;
    return c->api->snd_expression((unsigned)ch, (unsigned)value);
}

static bool sgn_snd_adsr(void *ctx, int ch, int a, int d, int s, int r) {
    SgnanoCtx *c = ctx;
    return c->api->snd_adsr((unsigned)ch, (unsigned)a, (unsigned)d, (unsigned)s,
                            (unsigned)r);
}

static bool sgn_snd_wave(void *ctx, int ch, int wave) {
    SgnanoCtx *c = ctx;
    return c->api->snd_wave((unsigned)ch, (unsigned)wave);
}

static bool sgn_snd_bend(void *ctx, int ch, int bend, int range) {
    SgnanoCtx *c = ctx;
    return c->api->snd_bend((unsigned)ch, bend, (unsigned)range);
}

static bool sgn_snd_freq(void *ctx, int ch, double hz) {
    SgnanoCtx *c = ctx;
    if ((!(hz > 0.0)))
        hz = 0.0;
    if ((hz > 4294967.0))
        hz = 4294967.0;
    uint32_t mhz = (uint32_t)((hz * 1000.0) + 0.5);
    return c->api->snd_freq_mhz((unsigned)ch, mhz);
}

static bool sgn_snd_all_off(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->snd_all_off();
}

static bool sgn_snd_master(void *ctx, int value) {
    SgnanoCtx *c = ctx;
    return c->api->snd_master((unsigned)value);
}

static int sgn_snd_mode(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return (int)c->api->snd_mode((unsigned)ch);
}

static bool sgn_snd_set_mode(void *ctx, int ch, int mode) {
    SgnanoCtx *c = ctx;
    return c->api->snd_set_mode((unsigned)ch, (unsigned)mode);
}

static int sgn_snd_level(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return (int)c->api->snd_level((unsigned)ch);
}

static int sgn_snd_phase(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return (int)c->api->snd_phase((unsigned)ch);
}

static bool sgn_seq_play(void *ctx, const void *data, uint32_t len, bool loop,
                         const char **why) {
    SgnanoCtx *c = ctx;
    return c->api->seq_play(data, len, loop, why);
}

static void sgn_seq_stop(void *ctx) {
    SgnanoCtx *c = ctx;
    c->api->seq_stop();
}

static bool sgn_seq_pause(void *ctx, bool pause) {
    SgnanoCtx *c = ctx;
    return c->api->seq_pause(pause);
}

static bool sgn_seq_playing(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->seq_playing();
}

static bool sgn_seq_paused(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->seq_paused();
}

static uint32_t sgn_seq_position(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->seq_position_ms();
}

static uint32_t sgn_seq_length(void *ctx) {
    SgnanoCtx *c = ctx;
    return c->api->seq_length_ms();
}

static void sgn_seq_tempo(void *ctx, unsigned percent) {
    SgnanoCtx *c = ctx;
    c->api->seq_tempo(percent);
}

static bool sgn_seq_sfx(void *ctx, const void *data, uint32_t len, int ch,
                        const char **why) {
    SgnanoCtx *c = ctx;
    return c->api->seq_sfx(data, len, (unsigned)ch, why);
}

static void sgn_seq_sfx_stop(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    c->api->seq_sfx_stop((unsigned)ch);
}

static bool sgn_seq_sfx_playing(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return c->api->seq_sfx_playing((unsigned)ch);
}

static void sgn_seq_reserve(void *ctx, int ch, bool on) {
    SgnanoCtx *c = ctx;
    c->api->seq_reserve((unsigned)ch, on);
}

static bool sgn_pcm_open(void *ctx, unsigned rate, unsigned channels) {
    SgnanoCtx *c = ctx;
    return c->api->pcm_open(rate, channels);
}

static void sgn_pcm_close(void *ctx) {
    SgnanoCtx *c = ctx;
    c->api->pcm_close();
}

static bool sgn_pcm_play(void *ctx, int ch, const void *samples, uint32_t count,
                         int format, unsigned rate, int vol_l, int vol_r) {
    SgnanoCtx *c = ctx;
    return c->api->pcm_play((unsigned)ch, samples, count, (unsigned)format,
                            rate, (unsigned)vol_l, (unsigned)vol_r);
}

static void sgn_pcm_set_volume(void *ctx, int ch, int vol_l, int vol_r) {
    SgnanoCtx *c = ctx;
    c->api->pcm_set_volume((unsigned)ch, (unsigned)vol_l, (unsigned)vol_r);
}

static void sgn_pcm_stop(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    c->api->pcm_stop((unsigned)ch);
}

static bool sgn_pcm_playing(void *ctx, int ch) {
    SgnanoCtx *c = ctx;
    return c->api->pcm_playing((unsigned)ch);
}

static void *sgn_sock_open(void *ctx, const char *host, uint16_t port,
                           uint32_t timeout_ms) {
    SgnanoCtx *c = ctx;
    return c->api->sock_open(host, port, timeout_ms);
}

static void *sgn_sock_open_tls(void *ctx, const char *host, uint16_t port,
                               bool verify, const char *ca_pem,
                               uint32_t timeout_ms) {
    SgnanoCtx *c = ctx;
    return c->api->sock_open_tls(host, port, verify, ca_pem, timeout_ms);
}

static int sgn_sock_start_tls(void *ctx, void *sock, const char *host,
                              bool verify, const char *ca_pem,
                              uint32_t timeout_ms) {
    SgnanoCtx *c = ctx;
    return c->api->sock_start_tls((sgx_socket_t *)sock, host, verify, ca_pem,
                                  timeout_ms);
}

static int sgn_sock_write(void *ctx, void *sock, const void *buf, uint32_t len,
                          uint32_t timeout_ms) {
    SgnanoCtx *c = ctx;
    return c->api->sock_write((sgx_socket_t *)sock, buf, len, timeout_ms);
}

static int sgn_sock_read(void *ctx, void *sock, void *buf, uint32_t len,
                         uint32_t timeout_ms) {
    SgnanoCtx *c = ctx;
    return c->api->sock_read((sgx_socket_t *)sock, buf, len, timeout_ms);
}

static void sgn_sock_close(void *ctx, void *sock) {
    SgnanoCtx *c = ctx;
    c->api->sock_close((sgx_socket_t *)sock);
}

static bool sgn_sock_closed(void *ctx, void *sock) {
    SgnanoCtx *c = ctx;
    return c->api->sock_closed((sgx_socket_t *)sock);
}

static const char *sgn_sock_error(void *ctx, void *sock) {
    SgnanoCtx *c = ctx;
    return c->api->sock_error((sgx_socket_t *)sock);
}

static unsigned sgn_sock_available(void *ctx, void *sock) {
    SgnanoCtx *c = ctx;
    return c->api->sock_available((sgx_socket_t *)sock);
}

static bool sgn_sock_peer(void *ctx, void *sock, char *ip, uint32_t n,
                          uint16_t *port) {
    SgnanoCtx *c = ctx;
    return c->api->sock_peer((sgx_socket_t *)sock, ip, n, port);
}

static unsigned sgn_rgb(void *ctx, unsigned r, unsigned g, unsigned b) {
    SgnanoCtx *c = ctx;
    return c->api->rgb(r, g, b);
}

static int sgn_set_color(void *ctx, int fg, int bg) {
    SgnanoCtx *c = ctx;
    uint32_t a = ((c->text_attr & (~0x1FFu)));
    a |= SGX_T_FG((fg & 15));
    if ((bg >= 0)) {
        a |= SGX_T_BG(
            (bg &
             15)); /* an explicit background is opaque (like Ruby's terminal) */
        a &= (~SGX_T_BG_TRANS);
    } else
        a |= ((c->text_attr & SGX_T_BG(15)));
    c->text_attr = a;
    c->api->term_set_attr(a);
    return 0;
}

static int sgn_set_text_attr(void *ctx, unsigned attr) {
    SgnanoCtx *c = ctx;
    c->text_attr = attr;
    c->api->term_set_attr(attr);
    return 0;
}

static unsigned sgn_text_attr(void *ctx) {
    const SgnanoCtx *c = ctx;
    return c->text_attr;
}

static int sgn_text_width(void *ctx) {
    SgnanoCtx *c = ctx;
    return (int)c->api->text_cols();
}

/* ===================================================================
 * Machine members that mruby / MicroPython have too (sgnano, 2026-11-01).
 * docs/machine_api.md of the sgnano tree lists the three spellings.
 * =================================================================== */

#define PAD_UP_N                                                               \
    29 /* the pad snapshot: buttons 1..28 = bit0..27, directions 29..32 (as Ruby) */
#define STICK_DIR 64

static uint32_t pad_bits(SgnanoCtx *c, int i) {
    sgx_pad_t v;
    memset((&v), 0, sizeof(v));
    if (((!c->api->pad(i, (&v))) || (!v.connected)))
        return 0;
    uint32_t b = ((v.buttons & 0x0FFFFFFFu));
    static const uint8_t hat_dir[8] = {1, ((1 | 8)), 8, ((2 | 8)),
                                       2, ((2 | 4)), 4, ((1 | 4))};
    unsigned d = (((v.hat < 8u) ? hat_dir[v.hat] : 0u));
    if ((v.axes_mask & 1u)) {
        if ((v.axis[0] <= -STICK_DIR))
            d |= 4u;
        else if ((v.axis[0] >= STICK_DIR))
            d |= 8u;
    }
    if ((v.axes_mask & 2u)) {
        if ((v.axis[1] <= -STICK_DIR))
            d |= 1u;
        else if ((v.axis[1] >= STICK_DIR))
            d |= 2u;
    }
    return ((b | ((uint32_t)d << 28)));
}

static void pad_snap(SgnanoCtx *c) {
    for (int i = 0; (i < SGX_PAD_MAX); (i++)) {
        c->pad_prev[i] = c->pad_cur[i];
        c->pad_cur[i] = pad_bits(c, i);
    }
}

static double axis_f(SgnanoCtx *c, int i, int a, double dead) {
    sgx_pad_t v;
    memset((&v), 0, sizeof(v));
    if ((((((a < 0) || (a >= SGX_PAD_AXES)) || (!c->api->pad(i, (&v)))) ||
          (!v.connected)) ||
         (!(v.axes_mask & (1u << a)))))
        return 0.0;
    double x = ((v.axis[a] / 127.0));
    if ((x > 1.0))
        x = 1.0;
    if ((x < -1.0))
        x = -1.0;
    double m = (((x < 0) ? (-x) : x));
    if ((m <= dead))
        return 0.0;
    double rr = (((m - dead) / (1.0 - dead)));
    return (((x < 0) ? (-rr) : rr));
}

static void out_num(SgExtOut *o, double v) {
    o->is_str = false;
    o->num = v;
}
static void out_bool(SgExtOut *o, bool v) {
    o->is_str = false;
    o->num = ((v ? -1.0 : 0.0));
}
static void out_str(SgExtOut *o, const char *s) {
    o->is_str = true;
    snprintf(o->str, sizeof(o->str), "%s", (s ? s : ""));
    o->len = (int)strlen(o->str);
}

static bool key_is(const SgExtArgs *a, int i, const char *k) {
    return ((((i < a->argc) && a->str[i]) && (!strcasecmp(a->str[i], k))));
}
// 数の引数を int に。範囲の外の double を int へ直すのは C では未定義なので、
// 端に寄せる
// （IPC の位置・大きさに 4e9 などを渡す意地悪な試し、2026-12-12）。NaN は 0
static int ai(const SgExtArgs *a, int i, int def) {
    if (((i >= a->argc) || a->str[i]))
        return def;
    const double v = a->num[i];
    if ((v != v))
        return 0;
    if ((v >= 2147483647.0))
        return 2147483647;
    if ((v <= -2147483648.0))
        return ((-2147483647 - 1));
    return (int)v;
}
static double ad(const SgExtArgs *a, int i, double def) {
    return ((((i < a->argc) && (!a->str[i])) ? a->num[i] : def));
}

static const struct {
    const char *n;
    int v;
} machine_consts[] = {
    {"TEXT_BLACK", 0},
    {"TEXT_BLUE", 1},
    {"TEXT_RED", 2},
    {"TEXT_MAGENTA", 3},
    {"TEXT_GREEN", 4},
    {"TEXT_CYAN", 5},
    {"TEXT_YELLOW", 6},
    {"TEXT_WHITE", 7},
    {"TEXT_GRAY", 8},
    {"TEXT_BRIGHT_BLUE", 9},
    {"TEXT_BRIGHT_RED", 10},
    {"TEXT_BRIGHT_MAGENTA", 11},
    {"TEXT_BRIGHT_GREEN", 12},
    {"TEXT_BRIGHT_CYAN", 13},
    {"TEXT_BRIGHT_YELLOW", 14},
    {"TEXT_BRIGHT_WHITE", 15},
    {"TEXT_FG_TRANSPARENT", (int)SGX_T_FG_TRANS},
    {"TEXT_BG_TRANSPARENT", (int)SGX_T_BG_TRANS},
    {"TEXT_REVERSE", (int)SGX_T_REVERSE},
    {"TEXT_BLINK", (int)SGX_T_BLINK},
    {"TEXT_UNDERLINE", (int)SGX_T_UNDER},
    {"TEXT_UNDER", (int)SGX_T_UNDER},
    {"TEXT_STRIKE", (int)SGX_T_STRIKE},
    {"TEXT_OVERLINE", (int)SGX_T_OVER},
    {"TEXT_LEFT_LINE", (int)SGX_T_LEFT_LINE},
    {"TEXT_RIGHT_LINE", (int)SGX_T_RIGHT_LINE},
    {"TEXT_BOLD", (int)SGX_T_BOLD},
    {"TEXT_ROT90", (int)SGX_T_ROT90},
    {"TEXT_ROT180", (int)SGX_T_ROT180},
    {"TEXT_ROT270", (int)SGX_T_ROT270},
    {"TEXT_DOUBLE_HEIGHT", (int)SGX_T_DH},
    {"TEXT_DH", (int)SGX_T_DH},
    {"TEXT_DOUBLE_WIDTH", (int)SGX_T_DW},
    {"TEXT_DW", (int)SGX_T_DW},
    {"TEXT_DEFAULT", 0x0F},
    {"TEXT_CLEAR", (int)SGX_T_BG_TRANS},
    {"PAD_X", 1},
    {"PAD_A", 2},
    {"PAD_B", 3},
    {"PAD_Y", 4},
    {"PAD_LB", 5},
    {"PAD_RB", 6},
    {"PAD_LT", 7},
    {"PAD_RT", 8},
    {"PAD_BACK", 9},
    {"PAD_START", 10},
    {"PAD_LS", 11},
    {"PAD_RS", 12},
    {"PAD_UP", 29},
    {"PAD_DOWN", 30},
    {"PAD_LEFT", 31},
    {"PAD_RIGHT", 32},
    {"KEY_ENTER", 0x0D},
    {"KEY_BS", 0x08},
    {"KEY_TAB", 0x09},
    {"KEY_DEL", 0x7F},
    {"KEY_SPACE", 0x20},
    {"KEY_UP", 0x90},
    {"KEY_DOWN", 0x91},
    {"KEY_LEFT", 0x92},
    {"KEY_RIGHT", 0x93},
    {"KEY_PGUP", 0x94},
    {"KEY_PGDN", 0x95},
    {"KEY_HOME", 0x96},
    {"KEY_END", 0x97},
    {"KEY_INS", 0x98},
    {"KEY_F1", 0x81},
    {"KEY_F2", 0x82},
    {"KEY_F3", 0x83},
    {"KEY_F4", 0x84},
    {"KEY_F5", 0x85},
    {"KEY_F6", 0x86},
    {"KEY_F7", 0x87},
    {"KEY_F8", 0x88},
    {"KEY_F9", 0x89},
    {"KEY_F10", 0x8A},
    {"KEY_F11", 0x8B},
    {"KEY_F12", 0x8C},
    {"KEY_SHIFT", 0x100},
    {"KEY_CTRL", 0x101},
    {"KEY_ALT", 0x102},
    {"KEY_ESC", 0x1B},
    /* Music group (2026-11-11): Machine.MusicPlay / MusicStop / ... */
    {"MUSIC_LOOP", (int)SGX_MUSIC_LOOP},
    {"MUSIC_MP3", (int)SGX_MUSIC_FMT_MP3},
    {"MIDI_DIN", 1},
    {"MIDI_USB", 2},
    {"MUSIC_OGG", (int)SGX_MUSIC_FMT_OGG},
    {"MUSIC_WAV", (int)SGX_MUSIC_FMT_WAV},
    {"MUSIC_VGM", (int)SGX_MUSIC_FMT_VGM},
    /* archives (2026-11-17) */
    {"ARC_STORE", SGX_ARC_STORE},
    {"ARC_DEFLATE", SGX_ARC_DEFLATE},
    {"ARC_ZLIB", SGX_ARC_ZLIB},
    {"ARC_GZIP", SGX_ARC_GZIP},
    {"ARC_BZIP2", SGX_ARC_BZIP2},
    {"ARC_LZMA", SGX_ARC_LZMA},
    {"ARC_XZ", SGX_ARC_XZ},
    /* POSIX IPC（2026-12-12、ABI 5.42） */
    {"IPC_SHM", SGX_IPC_SHM},
    {"IPC_MQ", SGX_IPC_MQ},
    {"IPC_SEM", SGX_IPC_SEM},
    {"IPC_MUTEX", SGX_IPC_MUTEX},
    {"IPC_CREAT", (int)SGX_IPC_CREAT},
    {"IPC_EXCL", (int)SGX_IPC_EXCL},
    {"IPC_TIMEDOUT", -SGX_ETIMEDOUT},
    {"IPC_NOENT", -SGX_ENOENT},
    {"IPC_EXIST", -SGX_EEXIST},
    /* GPIO / PIO2（2026-11-11、ABI 5.0） */
    {"GPIO_IN", (int)SGX_GPIO_IN},
    {"GPIO_OUT", (int)SGX_GPIO_OUT},
    {"GPIO_PULL_NONE", (int)SGX_GPIO_PULL_NONE},
    {"GPIO_PULL_UP", (int)SGX_GPIO_PULL_UP},
    {"GPIO_PULL_DOWN", (int)SGX_GPIO_PULL_DOWN},
    {"GPIO_FUNC_SIO", (int)SGX_GPIO_FUNC_SIO},
    {"GPIO_FUNC_PIO2", (int)SGX_GPIO_FUNC_PIO2},
    {"GPIO_FUNC_NULL", (int)SGX_GPIO_FUNC_NULL},
    {"PIO2_SM_MAX", (int)SGX_PIO2_SM_MAX},
    {"PIO2_PIN_MIN", (int)SGX_PIO2_PIN_MIN},
    {"PIO2_PIN_MAX", (int)SGX_PIO2_PIN_MAX},
    {"PIO_FIFO_JOIN_NONE", (int)SGX_PIO_FIFO_JOIN_NONE},
    {"PIO_FIFO_JOIN_TX", (int)SGX_PIO_FIFO_JOIN_TX},
    {"PIO_FIFO_JOIN_RX", (int)SGX_PIO_FIFO_JOIN_RX},
    {"PIO_SHIFT_RIGHT", (int)SGX_PIO_SHIFT_RIGHT},
    {"PIO_SHIFT_LEFT", (int)SGX_PIO_SHIFT_LEFT},
    {"ADC_MAX_PINS", (int)SGX_ADC_MAX_PINS},
    /* primitive drawing (2026-11-13) */
    {"FMT_RGB555", 0},
    {"FMT_CLUT8", 1},
    {"FMT_CLUT4", 2},
    {"LOAD_NO_ORIENT", 0x100},
    {"SAVE_PNG", 0},
    {"SAVE_JPEG", 1},
    {"SAVE_GIF", 2},
    {"SAVE_TIFF", 3},
    {"SAVE_WEBP", 4},
    {"SAVE_BMP", 5},
    {"PS_SOLID", 0},
    {"PS_DASH", 1},
    {"PS_DOT", 2},
    {"PS_DASHDOT", 3},
    {"PS_DASHDOTDOT", 4},
    {"PS_NULL", 5},
    {"CAP_ROUND", 0},
    {"CAP_SQUARE", 1},
    {"CAP_FLAT", 2},
    {"JOIN_ROUND", 0},
    {"JOIN_BEVEL", 1},
    {"JOIN_MITER", 2},
    {"BS_SOLID", 0},
    {"BS_NULL", 1},
    {"BS_HORIZONTAL", 2},
    {"BS_VERTICAL", 3},
    {"BS_FDIAGONAL", 4},
    {"BS_BDIAGONAL", 5},
    {"BS_CROSS", 6},
    {"BS_DIAGCROSS", 7},
    {"BK_TRANSPARENT", 0},
    {"BK_OPAQUE", 1},
    {"R2_COPYPEN", 0},
    {"R2_XORPEN", 1},
    {"R2_MERGEPEN", 2},
    {"R2_MASKPEN", 3},
    {"R2_NOT", 4},
    {"R2_NOTCOPYPEN", 5},
    {"FILL_NONZERO", 0},
    {"FILL_EVENODD", 1},
    {"SRCCOPY", 0},
    {"SRCPAINT", 1},
    {"SRCAND", 2},
    {"SRCINVERT", 3},
    {"NOTSRCCOPY", 4},
    {"DSTINVERT", 5},
    {"BLACKNESS", 6},
    {"WHITENESS", 7},
    {"DIB_RGB888", 0},
    {"DIB_RGBA8888", 1},
    {"DIB_RGB565", 2},
    {"DIB_RGB555", 3},
    {"DIB_GRAY8", 4},
    {"DIB_INDEX8", 5},
    {"DIB_INDEX4", 6},
    {"DIB_INDEX1", 7},
    {"DIB_NATIVE", 8},
    {"FONT_ROM", 0},
    {"FONT_8X8", 1},
    {"FW_NORMAL", 400},
    {"FW_BOLD", 700},
    {"FF_ITALIC", 1},
    {"FF_UNDERLINE", 2},
    {"FF_STRIKEOUT", 4},
    {"TA_LEFT", 0},
    {"TA_CENTER", 1},
    {"TA_RIGHT", 2},
    {"TA_TOP", 0},
    {"TA_BASELINE", 4},
    {"TA_BOTTOM", 8},
    {"ETO_OPAQUE", 2},
    {"ETO_CLIPPED", 4},
    {"DT_LEFT", 0},
    {"DT_CENTER", 1},
    {"DT_RIGHT", 2},
    {"DT_TOP", 0},
    {"DT_VCENTER", 4},
    {"DT_BOTTOM", 8},
    {"DT_WORDBREAK", 0x10},
    {"DT_SINGLELINE", 0x20},
    {"DT_NOCLIP", 0x100},
    {"DT_CALCRECT", 0x400},
};

static void key_name(int k, char *b, size_t n) {
    static const char *const sp[] = {"Up",   "Down", "Left", "Right", "PgUp",
                                     "PgDn", "Home", "End",  "Ins",   "IME"};
    if ((k == 0x0D))
        snprintf(b, n, "Enter");
    else if ((k == 0x08))
        snprintf(b, n, "BS");
    else if ((k == 0x09))
        snprintf(b, n, "Tab");
    else if ((k == 0x1B))
        snprintf(b, n, "ESC");
    else if ((k == 0x7F))
        snprintf(b, n, "Del");
    else if ((k == 0x20))
        snprintf(b, n, "Space");
    else if (((k >= 0x01) && (k <= 0x1A)))
        snprintf(b, n, "Ctrl-%c", (char)(('A' + k) - 1));
    else if (((k > 0x20) && (k < 0x7F)))
        snprintf(b, n, "%c", (char)k);
    else if (((k >= 0x81) && (k <= 0x8C)))
        snprintf(b, n, "F%d", (k - 0x80));
    else if (((k >= 0xA1) && (k <= 0xAC)))
        snprintf(b, n, "Shift+F%d", (k - 0xA0));
    else if (((k >= 0x90) && (k <= 0x99)))
        snprintf(b, n, "%s", sp[(k - 0x90)]);
    else if ((k == 0x100))
        snprintf(b, n, "Shift");
    else if ((k == 0x101))
        snprintf(b, n, "Ctrl");
    else if ((k == 0x102))
        snprintf(b, n, "Alt");
    else
        snprintf(b, n, "0x%02x", (unsigned)k);
}

static bool fb_ok(const SgnanoCtx *c) {
    int m = sgn_mode_base(c);
    return (((m >= 2) && (m <= 4)));
}

static bool ext_lowres(const SgnanoCtx *c, const char *lr, const SgExtArgs *a,
                       SgExtOut *o) {
    const sgx_api_t *api = c->api;
    if ((!strcmp(lr, "WIDTH"))) {
        out_num(o, 320);
        return true;
    }
    if ((!strcmp(lr, "HEIGHT"))) {
        out_num(o, 240);
        return true;
    }
    if ((!api->lr_ready())) {
        if ((!strcmp(lr, "OBJVISIBLE"))) {
            out_bool(o, false);
            return true;
        }
        return false;
    }
    if ((!strcmp(
            lr,
            "OBJ"))) { /* LrObj i,x,y,tile,w,h[,pal[,pri[,hflip[,vflip[,rot[,scale]]]]]] */
        int i = ai(a, 0, 0), w = ai(a, 4, 8), h = ai(a, 5, 8),
            pri = ai(a, 7, 0);
        int wc =
            (((w == 8)
                  ? 0
                  : ((w == 16) ? 1 : ((w == 32) ? 2 : ((w == 64) ? 3 : -1)))));
        if ((((((((i < 0) || (i > 127)) || (wc < 0)) || (h < 1)) ||
               (h > 256)) ||
              (pri < 0)) ||
             (pri > 4))) /* 3・4 は 2026-11-29（α3） */
            return false;
        sgx_lr_obj_t *ob = (&api->lr_oam()[i]);
        ob->x = (int16_t)ai(a, 1, 0);
        ob->y = (int16_t)ai(a, 2, 0);
        ob->pattern = (uint16_t)ai(a, 3, 0);
        ob->attr =
            (uint16_t)(((((((h - 1) & 0xFF) | (wc << 8)) |
                          ((pri < 3)
                               ? (pri << 10)
                               : (SGX_LR_OBJ_PRI_EXT | ((pri - 3) << 10)))) |
                         (ai(a, 8, 0) ? 0x1000 : 0)) |
                        (ai(a, 9, 0) ? 0x2000 : 0)) |
                       SGX_LR_OBJ_SHOW);
        ob->attr2 = (((uint32_t)ai(a, 6, 0) & 63u));
        if (api->lr_obj_set_transform)
            api->lr_obj_set_transform(i, (unsigned)ai(a, 10, 0),
                                      ai(a, 11, 0));
        api->lr_commit();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "OBJMOVE"))) {
        int i = ai(a, 0, -1);
        if (((i < 0) || (i > 127)))
            return false;
        sgx_lr_obj_t *ob = (&api->lr_oam()[i]);
        ob->x = (int16_t)ai(a, 1, 0);
        ob->y = (int16_t)ai(a, 2, 0);
        api->lr_commit();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "OBJHIDE"))) {
        int i = ai(a, 0, -1);
        if (((i < 0) || (i > 127)))
            return false;
        api->lr_oam()[i].attr &= (uint16_t)(~SGX_LR_OBJ_SHOW);
        api->lr_commit();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr,
                 "OBJGET"))) { /* LrObjGet(i, "x" / "y" / "tile" / "shown" / "rot" / "scale") */
        int i = ai(a, 0, -1);
        if (((i < 0) || (i > 127)))
            return false;
        const sgx_lr_obj_t *ob = (&api->lr_oam()[i]);
        if (key_is(a, 1, "x"))
            out_num(o, ob->x);
        else if (key_is(a, 1, "y"))
            out_num(o, ob->y);
        else if (key_is(a, 1, "tile"))
            out_num(o, ob->pattern);
        else if (key_is(a, 1, "shown"))
            out_bool(o, ((ob->attr & SGX_LR_OBJ_SHOW) != 0));
        else if (((key_is(a, 1, "rot") || key_is(a, 1, "scale")) &&
                 api->lr_obj_get_transform)) {
            unsigned rot = 0;
            int sc = 0;
            api->lr_obj_get_transform(i, (&rot), (&sc));
            out_num(o, (key_is(a, 1, "rot") ? (int)rot : sc));
        } else
            return false;
        return true;
    }
    if ((!strcmp(lr, "OBJVISIBLE"))) {
        out_bool(o, api->lr_ctrl()->obj);
        return true;
    }
    if ((!strcmp(lr, "FILLMAP"))) { /* LrFillMap plane,tile[,pal] */
        int p = ai(a, 0, 0);
        uint16_t *m =
            ((((p >= 0) && (p < api->lr_planes())) ? api->lr_map(p) : NULL));
        if ((!m))
            return false;
        uint16_t e = (uint16_t)((ai(a, 1, 0) & 0x3FF) |
                                ((ai(a, 2, 0) & 15) << SGX_LR_ME_PAL_SHIFT));
        for (int k = 0; (k < (64 * 64)); (k++))
            m[k] = e;
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(
            lr,
            "CLEAR"))) { /* maps to tile 0, objects hidden, scroll 0, raster cleared */
        for (int p = 0; (p < api->lr_planes()); (p++)) {
            uint16_t *m = api->lr_map(p);
            if (m)
                memset(m, 0, ((64 * 64) * 2));
        }
        memset(api->lr_oam(), 0, (sizeof(sgx_lr_obj_t) * 128));
        for (int p = 0; (p < api->lr_planes()); (p++)) {
            bool on = true;
            if (api->lr_bg_get(p, (&on), NULL, NULL))
                (void)api->lr_bg_set(p, on, 0, 0);
        } /* BG 0〜3 */
        api->raster_clear();
        api->lr_commit();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "RASTERCLEAR"))) {
        api->raster_clear();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "BACKDROP"))) { /* LrBackdrop y,r,g,b */
        api->raster_backdrop(ai(a, 0, 0),
                             api->rgb(((unsigned)ai(a, 1, 0) & 255u),
                                      ((unsigned)ai(a, 2, 0) & 255u),
                                      ((unsigned)ai(a, 3, 0) & 255u)));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "RASTER"))) { /* LrRaster plane,y,clut,sx,sy */
        api->raster_lowres(ai(a, 1, 0), ai(a, 0, 0), ai(a, 2, 0), ai(a, 3, 0),
                           ai(a, 4, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(lr, "RASTERWAVE"))) { /* LrRasterWave plane,table$,phase */
        if ((((a->argc < 3) || (!a->str[1])) || (a->len[1] <= 0)))
            return false;
        api->raster_wave(ai(a, 0, 0), (const uint8_t *)a->str[1], a->len[1],
                         ai(a, 2, 0));
        out_num(o, 0);
        return true;
    }
    return false;
}

static bool ext_bitmap(SgnanoCtx *c, const char *bm, const SgExtArgs *a,
                       SgExtOut *o) {
    const sgx_api_t *api = c->api;
    uint8_t *v = sgn_bitmap(c);
    if ((!strcmp(bm, "READY"))) {
        out_bool(o, (v != NULL));
        return true;
    }
    if ((!strcmp(bm, "WIDTH"))) {
        out_num(o, SGX_BM_W);
        return true;
    }
    if ((!strcmp(bm, "HEIGHT"))) {
        out_num(o, SGX_BM_H);
        return true;
    }
    if ((!v))
        return false;
    if ((!strcmp(bm, "CLEAR"))) {
        memset(v, (ai(a, 0, 0) & 0xFF), (SGX_BM_W * SGX_BM_H));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(bm, "PSET"))) {
        int x = ai(a, 0, 0), y = ai(a, 1, 0);
        if ((((unsigned)x < SGX_BM_W) && ((unsigned)y < SGX_BM_H)))
            v[((y * SGX_BM_W) + x)] = (uint8_t)ai(a, 2, 0);
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(bm, "PGET"))) {
        int x = ai(a, 0, 0), y = ai(a, 1, 0);
        out_num(o, ((((unsigned)x < SGX_BM_W) && ((unsigned)y < SGX_BM_H))
                        ? v[((y * SGX_BM_W) + x)]
                        : -1));
        return true;
    }
    if ((!strcmp(bm, "LINE"))) {
        bm_line(c, ai(a, 0, 0), ai(a, 1, 0), ai(a, 2, 0), ai(a, 3, 0),
                ai(a, 4, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(bm, "RECT"))) {
        bm_rect(c, ai(a, 0, 0), ai(a, 1, 0), ai(a, 2, 0), ai(a, 3, 0),
                ai(a, 4, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(bm, "FILLRECT"))) {
        bm_fill_rect(c, ai(a, 0, 0), ai(a, 1, 0), ai(a, 2, 0), ai(a, 3, 0),
                     ai(a, 4, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(bm,
                 "PALETTE"))) { /* BmPalette(i) -> RGB555, BmPalette i,r,g,b */
        int i = ai(a, 0, 0);
        if (((i < 0) || (i > 255)))
            return false;
        if ((a->argc >= 4))
            api->bm_palette(i, api->rgb(((unsigned)ai(a, 1, 0) & 255u),
                                        ((unsigned)ai(a, 2, 0) & 255u),
                                        ((unsigned)ai(a, 3, 0) & 255u)));
        out_num(o, api->bm_palette_get(i));
        return true;
    }
    /* as Ruby's read / write: what runs past the end of the bitmap is cut off
     * (2026-11-01, mode7.bas: BmWrite 63999 with 2 bytes writes 1) */
    if ((!strcmp(bm, "READ"))) { /* BmRead(offset, n) -> bytes (n <= 255) */
        int off = ai(a, 0, 0), n = ai(a, 1, 0);
        if (((((off < 0) || (n < 0)) || (n > 255)) ||
             (off > (SGX_BM_W * SGX_BM_H))))
            return false;
        if ((n > ((SGX_BM_W * SGX_BM_H) - off)))
            n = (((SGX_BM_W * SGX_BM_H) - off));
        o->is_str = true;
        memcpy(o->str, (v + off), (size_t)n);
        o->len = n;
        return true;
    }
    if ((!strcmp(bm, "WRITE"))) { /* BmWrite offset, data$ */
        int off = ai(a, 0, 0);
        if (((((off < 0) || (a->argc < 2)) || (!a->str[1])) ||
             (off > (SGX_BM_W * SGX_BM_H))))
            return false;
        int n = a->len[1];
        if ((n > ((SGX_BM_W * SGX_BM_H) - off)))
            n = (((SGX_BM_W * SGX_BM_H) - off));
        memcpy((v + off), a->str[1], (size_t)n);
        out_num(o, n);
        return true;
    }
    return false;
}

/* ---- primitive drawing (2026-11-13, SPEC_gfx.md) ----
 * The same names as Ruby without "_": on the FrameBuffer they sit on Machine (Machine.Rectangle), on the
 * bitmap with "Bm" (Machine.BmEllipse), on an image with "Img" and the handle first (Machine.ImgPen h, c).
 * TextColor and Rgb already belong to the text plane, so the FrameBuffer ones are FbTextColor / FbRgb.
 * Points: x, y pairs as arguments (up to 8), or none to use the point buffer (PtClear / PtAdd x,y,... / PtBreak). */
static bool pt_add(SgnanoCtx *c, int32_t x, int32_t y) {
    if ((c->npts >= c->ptcap)) {
        uint32_t cap = ((c->ptcap ? (c->ptcap * 2u) : 256u));
        if ((cap > 16384u))
            return false;
        int32_t *n = realloc(c->pts, ((size_t)cap * 8u));
        if ((!n))
            return false;
        c->pts = n;
        c->ptcap = cap;
    }
    c->pts[(c->npts * 2u)] = x;
    c->pts[((c->npts * 2u) + 1u)] = y;
    c->npts++;
    return true;
}
/* points from the arguments a[off..] (pairs), or the buffer when there are none */
static const int32_t *gfx_points(const SgnanoCtx *c, const SgExtArgs *a,
                                 int off, int32_t *tmp, unsigned *n) {
    if (((a->argc - off) >= 2)) {
        unsigned k = 0;
        for (int i = off; (((i + 1) < a->argc) && (k < 8u)); (i += 2), (k++)) {
            tmp[(k * 2u)] = ai(a, i, 0);
            tmp[((k * 2u) + 1u)] = ai(a, (i + 1), 0);
        }
        *n = k;
        return tmp;
    }
    *n = c->npts;
    return c->pts;
}
static int32_t fx8(double v) {
    return (int32_t)((v * 256.0) + ((v >= 0) ? 0.5 : -0.5));
}
/* 2026-12-05: プログラムのフォルダからの相対を絶対パスに */
static void img_abs(const SgnanoCtx *c, const char *p, char *abs, size_t n) {
    if (((p[0] == '/') || strchr(p, ':')))
        snprintf(abs, n, "%s", p);
    else
        snprintf(abs, n, "%s/%s", c->cwd, p);
}
static bool ext_gfx(SgnanoCtx *c, int t, const char *nm, const SgExtArgs *a,
                    int o0, SgExtOut *o) {
    const sgx_api_t *api = c->api;
    if ((api->size <
         (offsetof(sgx_api_t, gfx_text_extent) + sizeof(api->gfx_text_extent))))
        return false; /* ABI 5.3 */
    const bool fb = ((t == SGX_GFX_FB));
#define A(i, d) ai(a, o0 + (i), (d))
#define D(i) ad(a, o0 + (i), 0.0)
#define IS(x) (!strcmp(nm, x))
    if (IS("PTCLEAR")) {
        c->npts = 0;
        c->nrings = 0;
        out_num(o, 0);
        return true;
    }
    if (IS("PTADD")) {
        for (int i = o0; ((i + 1) < a->argc); (i += 2))
            (void)pt_add(c, ai(a, i, 0), ai(a, (i + 1), 0));
        out_num(o, c->npts);
        return true;
    }
    if (IS("PTBREAK")) { /* ends a contour for PolyPolygon */
        uint32_t done = 0;
        for (unsigned i = 0; (i < c->nrings); (i++))
            done += c->rings[i];
        if (((c->nrings < 256u) && (c->npts > done)))
            c->rings[(c->nrings++)] = ((c->npts - done));
        out_num(o, c->nrings);
        return true;
    }
    if (IS("PTCOUNT")) {
        out_num(o, c->npts);
        return true;
    }
    out_num(o, 0);
    if (IS("RESETDRAWING")) {
        api->gfx_reset(t);
        return true;
    }
    if (IS((fb ? "FBRGB" : "RGB"))) {
        out_num(o, api->gfx_rgb(t, (unsigned)A(0, 0), (unsigned)A(1, 0),
                                (unsigned)A(2, 0)));
        return true;
    }
    if (IS("PEN")) {
        api->gfx_pen(t, (uint32_t)A(0, 0), (unsigned)A(1, 1),
                     (unsigned)A(2, 0));
        return true;
    }
    if (IS("PENEXT")) {
        api->gfx_pen_ext(t, (unsigned)A(0, 0), (unsigned)A(1, 0));
        return true;
    }
    if (IS("BRUSH")) {
        api->gfx_brush(t, (uint32_t)A(0, 0), (unsigned)A(1, 0));
        return true;
    }
    if (IS("BK")) {
        api->gfx_bk(t, (unsigned)A(0, 0), (uint32_t)A(1, 0));
        return true;
    }
    if (IS("ROP2")) {
        api->gfx_rop2(t, (unsigned)A(0, 0));
        return true;
    }
    if (IS("FILLRULE")) {
        api->gfx_fill_rule(t, (unsigned)A(0, 0));
        return true;
    }
    if (IS("TEXTROTATE")) { /* TextRotate angle8: 0..239、240..255 は 0 */
        api->gfx_text_rotate(t, (unsigned)A(0, 0));
        return true;
    }
    if (IS("TEXTTEXTURE")) { /* TextTexture image[, scale[, angle]]: 本体を画像で */
        api->gfx_text_texture(t, ai(a, 0, -1), ai(a, 1, 100), ai(a, 2, 0));
        return true;
    }
    if (IS("TEXTSHADOW")) { /* TextShadow color, dx, dy[, strength]: 影 */
        api->gfx_text_shadow(t, (uint32_t)A(0, 0), ai(a, 1, 0), ai(a, 2, 0),
                             (unsigned)A(3, 255));
        return true;
    }
    if (IS("TEXTOUTLINE")) { /* TextOutline color[, width]: 縁取り */
        api->gfx_text_outline(t, (uint32_t)A(0, 0), (unsigned)A(1, 1));
        return true;
    }
    if (IS("TEXTALPHA")) { /* TextAlpha body[, aa]: 0..255（RGB555 だけ） */
        api->gfx_text_alpha(t, (unsigned)A(0, 255), (unsigned)A(1, 255));
        return true;
    }
    if (IS("AA")) {
        api->gfx_aa(t, (A(0, 0) != 0));
        return true;
    }
    if (IS("CLIP")) {
        api->gfx_clip(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0));
        return true;
    }
    if ((IS("MATRIX") || IS("CONCAT"))) {
        int32_t m[6] = {(int32_t)(D(0) * 65536.0),
                        (int32_t)(D(1) * 65536.0),
                        (int32_t)(D(2) * 65536.0),
                        (int32_t)(D(3) * 65536.0),
                        fx8(D(4)),
                        fx8(D(5))};
        if (IS("MATRIX"))
            api->gfx_matrix(t, m);
        else
            api->gfx_concat(t, m);
        return true;
    }
    if (IS("RESETMATRIX")) {
        const int32_t m[6] = {65536, 0, 0, 65536, 0, 0};
        api->gfx_matrix(t, m);
        return true;
    }
    if (IS("GETMATRIX")) {
        int32_t m[6];
        api->gfx_get_matrix(t, m);
        const int i = ((A(0, 0) & 7));
        out_num(o,
                ((i < 4) ? (m[i] / 65536.0) : ((i < 6) ? (m[i] / 256.0) : 0)));
        return true;
    }
    if (IS("MOVETO")) {
        api->gfx_move_to(t, A(0, 0), A(1, 0));
        return true;
    }
    if (IS("LINETO")) {
        api->gfx_line_to(t, A(0, 0), A(1, 0));
        return true;
    }
    if (((((IS("POLYLINE") || IS("POLYLINETO")) || IS("POLYBEZIER")) ||
          IS("POLYBEZIERTO")) ||
         IS("POLYGON"))) {
        int32_t tmp[16];
        unsigned n = 0;
        const int32_t *xy = gfx_points(c, a, o0, tmp, (&n));
        if (((!xy) || (!n)))
            return true;
        if (IS("POLYLINE"))
            api->gfx_polyline(t, xy, n);
        else if (IS("POLYLINETO"))
            api->gfx_polyline_to(t, xy, n);
        else if (IS("POLYBEZIER"))
            api->gfx_poly_bezier(t, xy, n);
        else if (IS("POLYBEZIERTO"))
            api->gfx_poly_bezier_to(t, xy, n);
        else
            api->gfx_polygon(t, xy, n);
        return true;
    }
    if (IS("POLYPOLYGON")) { /* the point buffer, split by PtBreak (the rest after the last break is one more contour) */
        uint32_t counts[257], done = 0;
        unsigned nc = 0;
        for (unsigned i = 0; (i < c->nrings); (i++)) {
            counts[(nc++)] = c->rings[i];
            done += c->rings[i];
        }
        if ((c->npts > done))
            counts[(nc++)] = ((c->npts - done));
        if ((nc && c->pts))
            api->gfx_poly_polygon(t, c->pts, counts, nc);
        return true;
    }
    if ((((IS("ARC") || IS("ARCTO")) || IS("PIE")) || IS("CHORD"))) {
        int32_t v[8];
        for (int i = 0; (i < 8); (i++))
            v[i] = A(i, 0);
        if (IS("ARC"))
            api->gfx_arc(t, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else if (IS("ARCTO"))
            api->gfx_arc_to(t, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else if (IS("PIE"))
            api->gfx_pie(t, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else
            api->gfx_chord(t, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        return true;
    }
    if (IS("ANGLEARC")) {
        api->gfx_angle_arc(t, A(0, 0), A(1, 0), (uint32_t)A(2, 0),
                           (int32_t)(D(3) * 16.0), (int32_t)(D(4) * 16.0));
        return true;
    }
    if (IS("RECTANGLE")) {
        api->gfx_rectangle(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0));
        return true;
    }
    if (IS("ROUNDRECT")) {
        api->gfx_round_rect(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0), A(4, 0),
                            A(5, 0));
        return true;
    }
    if (IS("ELLIPSE")) {
        api->gfx_ellipse(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0));
        return true;
    }
    if (IS("BEGINPATH")) {
        api->gfx_path_begin(t);
        return true;
    }
    if (IS("ENDPATH")) {
        api->gfx_path_end(t);
        return true;
    }
    if (IS("PATHMOVETO")) {
        api->gfx_path_move_to(t, fx8(D(0)), fx8(D(1)));
        return true;
    }
    if (IS("PATHLINETO")) {
        api->gfx_path_line_to(t, fx8(D(0)), fx8(D(1)));
        return true;
    }
    if (IS("PATHQUADTO")) {
        api->gfx_path_quad_to(t, fx8(D(0)), fx8(D(1)), fx8(D(2)), fx8(D(3)));
        return true;
    }
    if (IS("PATHCUBICTO")) {
        api->gfx_path_cubic_to(t, fx8(D(0)), fx8(D(1)), fx8(D(2)), fx8(D(3)),
                               fx8(D(4)), fx8(D(5)));
        return true;
    }
    if (IS("PATHARC")) {
        api->gfx_path_arc(t, fx8(D(0)), fx8(D(1)), fx8(D(2)),
                          (int32_t)(D(3) * 16.0), (int32_t)(D(4) * 16.0));
        return true;
    }
    if (IS("CLOSEPATH")) {
        api->gfx_path_close(t);
        return true;
    }
    if (IS("FILLPATH")) {
        api->gfx_path_fill(t);
        return true;
    }
    if (IS("STROKEPATH")) {
        api->gfx_path_stroke(t);
        return true;
    }
    if (IS("FILLSTROKEPATH")) {
        api->gfx_path_fill_stroke(t);
        return true;
    }
    if (IS("BITBLT")) { /* dx, dy, w, h, src[, sx, sy, rop, key]: src 0 = FrameBuffer, 1 = bitmap, or an image handle */
        api->gfx_bitblt(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0), A(4, 0), A(5, 0),
                        A(6, 0), (unsigned)A(7, 0),
                        ((a->argc > (o0 + 8)) ? A(8, -1) : -1));
        return true;
    }
    if (IS("STRETCHBLT")) { /* dx, dy, dw, dh, src, sx, sy, sw, sh[, rop, key] */
        api->gfx_stretch_blt(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0), A(4, 0),
                             A(5, 0), A(6, 0), A(7, 0), A(8, 0),
                             (unsigned)A(9, 0),
                             ((a->argc > (o0 + 10)) ? A(10, -1) : -1));
        return true;
    }
    if (IS("DRAWDIB")) { /* dx, dy, dw, dh, bits$, fmt, w, h */
        const int bi = ((o0 + 4));
        if (((bi >= a->argc) || (!a->str[bi])))
            return false;
        const unsigned fmt = (unsigned)A(5, 0);
        const int32_t w = A(6, 0), h = A(7, 0);
        const int32_t st = ((
            (fmt == SGX_DIB_RGB888)
                ? (w * 3)
                : ((fmt == SGX_DIB_RGBA8888)
                       ? (w * 4)
                       : (((fmt == SGX_DIB_RGB565) || (fmt == SGX_DIB_RGB555))
                              ? (w * 2)
                              : ((fmt == SGX_DIB_INDEX4)
                                     ? ((w + 1) / 2)
                                     : ((fmt == SGX_DIB_INDEX1) ? ((w + 7) / 8)
                                                                : w))))));
        if ((((w > 0) && (h > 0)) && (((int64_t)st * h) <= a->len[bi])))
            api->gfx_draw_dib(t, A(0, 0), A(1, 0), A(2, 0), A(3, 0), a->str[bi],
                              fmt, w, h, st, NULL, 0, 0, 0, w, h, SGX_SRCCOPY);
        return true;
    }
    if (IS("FONT")) {
        api->gfx_font(t, (unsigned)A(0, 0), A(1, 16), (unsigned)A(2, 400),
                      (unsigned)A(3, 0), (unsigned)A(4, 0));
        return true;
    }
    if (IS("SAVE")) { /* path$[, quality, kind]（2026-12-05、ABI 5.36）。戻り値 0 か負 */
        if (((offsetof(sgx_api_t, gfx_image_save) + sizeof(api->gfx_image_save)) > api->size))
            return false;
        if (((o0 >= a->argc) || (!a->str[o0])))
            return false;
        char abs[512];
        img_abs(c, a->str[o0], abs, sizeof abs);
        out_num(o, api->gfx_image_save(t, abs, A(2, -1), A(1, 0)));
        return true;
    }
    if (IS("FONTFILE")) { /* path$, height, weight, flags, escapement */
        if (((offsetof(sgx_api_t, gfx_font_file) +
              sizeof(api->gfx_font_file)) > api->size))
            return false; /* ABI 5.24 */
        if (((o0 >= a->argc) || (!a->str[o0])))
            return false;
        out_num(o, api->gfx_font_file(t, a->str[o0], A(1, 16),
                                      (unsigned)A(2, 400), (unsigned)A(3, 0),
                                      (unsigned)A(4, 0)));
        return true;
    }
    if (IS((fb ? "FBTEXTCOLOR" : "TEXTCOLOR"))) {
        api->gfx_text_color(t, (uint32_t)A(0, 0), (unsigned)A(1, 0), A(2, 0));
        return true;
    }
    if (IS("TEXTOUT")) {
        const int si = ((o0 + 2));
        if (((si < a->argc) && a->str[si]))
            api->gfx_text_out(t, A(0, 0), A(1, 0), a->str[si],
                              (uint32_t)a->len[si]);
        return true;
    }
    if (IS("EXTTEXTOUT")) { /* x, y, opt, l, t, r, b, s$ */
        const int si = ((o0 + 7));
        const int32_t rc[4] = {A(3, 0), A(4, 0), A(5, 0), A(6, 0)};
        if (((si < a->argc) && a->str[si]))
            api->gfx_ext_text_out(t, A(0, 0), A(1, 0), (unsigned)A(2, 0), rc,
                                  a->str[si], (uint32_t)a->len[si], NULL);
        return true;
    }
    if (IS("DRAWTEXT")) { /* (s$, l, t, r, b[, flags]) -> the height written (or measured with DT_CALCRECT) */
        if (((o0 >= a->argc) || (!a->str[o0])))
            return false;
        int32_t rc[4] = {A(1, 0), A(2, 0), A(3, 0), A(4, 0)};
        out_num(o, api->gfx_draw_text(t, a->str[o0], (uint32_t)a->len[o0], rc,
                                      (unsigned)A(5, 0)));
        return true;
    }
    if ((IS("TEXTEXTENTW") || IS("TEXTEXTENTH"))) {
        if (((o0 >= a->argc) || (!a->str[o0])))
            return false;
        int32_t w = 0, h = 0;
        api->gfx_text_extent(t, a->str[o0], (uint32_t)a->len[o0], (&w), (&h));
        out_num(o, (IS("TEXTEXTENTW") ? w : h));
        return true;
    }
#undef A
#undef D
#undef IS
    return false;
}
/* Img*: the handle first (ImgNew / ImgLoad return it) */
static bool ext_image(SgnanoCtx *c, const char *nm, const SgExtArgs *a,
                      SgExtOut *o) {
    const sgx_api_t *api = c->api;
    if ((api->size <
         (offsetof(sgx_api_t, gfx_text_extent) + sizeof(api->gfx_text_extent))))
        return false;
    if ((!strcmp(nm, "NEW"))) {
        out_num(o, api->gfx_image_new(ai(a, 0, 0), ai(a, 1, 0),
                                      (unsigned)ai(a, 2, 0)));
        return true;
    }
    if ((!strcmp(nm, "LOAD"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        char abs[512];
        if (((a->str[0][0] == '/') || strchr(a->str[0], ':')))
            snprintf(abs, sizeof(abs), "%s", a->str[0]);
        else
            snprintf(abs, sizeof(abs), "%s/%s", c->cwd, a->str[0]);
        out_num(o, api->gfx_image_load(abs, (unsigned)ai(a, 1, 0), NULL));
        return true;
    }
    if ((!strcmp(nm, "EXIF"))) { /* ImgExif(path$, key$): 文字の欄は文字、ほかは数（無ければ 0 か ""） */
        if (((offsetof(sgx_api_t, gfx_image_exif) + sizeof(api->gfx_image_exif)) > api->size))
            return false;
        if ((((a->argc < 2) || (!a->str[0])) || (!a->str[1])))
            return false;
        char abs[512];
        img_abs(c, a->str[0], abs, sizeof abs);
        sgx_exif_t e;
        if ((api->gfx_image_exif(abs, (&e)) < 0))
            memset((&e), 0, sizeof e);
        const char *k = a->str[1];
        char key[24];
        size_t i = 0;
        for (; ((k[i]) && ((i + 1) < sizeof key)); (i++))
            key[i] = (char)(((k[i] >= 'a') && (k[i] <= 'z')) ? (k[i] - 32) : k[i]);
        key[i] = 0;
#define KS(x, v)                                                                                   \
    if ((!strcmp(key, x))) {                                                                       \
        out_str(o, v);                                                                             \
        return true;                                                                               \
    }
#define KN(x, v)                                                                                   \
    if ((!strcmp(key, x))) {                                                                       \
        out_num(o, (double)(v));                                                                   \
        return true;                                                                               \
    }
        KS("MAKE", e.make)
        KS("MODEL", e.model)
        KS("SOFTWARE", e.software)
        KS("DATETIME", e.datetime)
        KS("DATETIME_ORIGINAL", e.datetime_original)
        KN("PRESENT", e.present)
        KN("ORIENTATION", e.orientation)
        KN("EXPOSURE", (e.exposure_den
                            ? ((double)e.exposure_num / e.exposure_den)
                            : 0.0))
        KN("FNUMBER", (e.fnumber_den ? ((double)e.fnumber_num / e.fnumber_den)
                                     : 0.0))
        KN("FOCAL", (e.focal_den ? ((double)e.focal_num / e.focal_den) : 0.0))
        KN("ISO", e.iso)
        KN("FLASH", e.flash)
        KN("WIDTH", e.width)
        KN("HEIGHT", e.height)
        KN("GPS", e.has_gps)
        KN("LATITUDE", (e.latitude_e7 / 1e7))
        KN("LONGITUDE", (e.longitude_e7 / 1e7))
        KN("ALTITUDE", (e.altitude_cm / 100.0))
#undef KS
#undef KN
        return false;
    }
    const int h = ai(a, 0, -1);
    {   /* 変形（ABI 5.36）: 新しい画像のハンドルか負 */
        static const struct {
            const char *n;
            unsigned op;
        } xf[] = {{"FLIPH", SGX_XF_FLIP_H}, {"FLIPV", SGX_XF_FLIP_V}, {"CROP", SGX_XF_CROP},
                  {"RESIZE", SGX_XF_RESIZE}, {"ORIENT", SGX_XF_ORIENT}, {"ROTATE", 99u}};
        for (size_t k = 0; (k < (sizeof xf / sizeof xf[0])); (k++)) {
            if ((strcmp(nm, xf[k].n)))
                continue;
            if (((offsetof(sgx_api_t, gfx_image_xform) + sizeof(api->gfx_image_xform)) > api->size))
                return false;
            unsigned op = xf[k].op;
            if ((op == 99u)) { /* ImgRotate(h, 90|180|270) */
                const int d = ((((ai(a, 1, 0) % 360) + 360) % 360));
                if ((((d != 90) && (d != 180)) && (d != 270))) {
                    out_num(o, -SGX_EINVAL);
                    return true;
                }
                op = (((d == 90) ? SGX_XF_ROT90
                                 : ((d == 180) ? SGX_XF_ROT180 : SGX_XF_ROT270)));
                out_num(o, api->gfx_image_xform(h, op, 0, 0, 0, 0));
                return true;
            }
            out_num(o, api->gfx_image_xform(h, op, ai(a, 1, 0), ai(a, 2, 0), ai(a, 3, 0), ai(a, 4, 0)));
            return true;
        }
    }
    if ((!strcmp(nm, "FREE"))) {
        api->gfx_image_free(h);
        out_num(o, 0);
        return true;
    }
    if ((((!strcmp(nm, "WIDTH")) || (!strcmp(nm, "HEIGHT"))) ||
         (!strcmp(nm, "FORMAT")))) {
        int32_t w = 0, hh = 0;
        unsigned f = 0;
        const int rc = api->gfx_image_info(h, (&w), (&hh), (&f));
        out_num(o, (rc ? -1
                       : ((!strcmp(nm, "WIDTH"))
                              ? w
                              : ((!strcmp(nm, "HEIGHT")) ? hh : (double)f))));
        return true;
    }
    if ((!strcmp(nm, "PSET"))) {
        api->gfx_pset(h, ai(a, 1, 0), ai(a, 2, 0), (uint32_t)ai(a, 3, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(nm, "PGET"))) {
        out_num(o, api->gfx_pget(h, ai(a, 1, 0), ai(a, 2, 0)));
        return true;
    }
    if ((!strcmp(nm, "CLEAR"))) {
        int32_t w = 0, hh = 0;
        unsigned f = 0;
        if ((!api->gfx_image_info(h, (&w), (&hh), (&f))))
            api->gfx_fill_rect(h, 0, 0, w, hh, (uint32_t)ai(a, 1, 0));
        out_num(o, 0);
        return true;
    }
    return ext_gfx(c, h, nm, a, 1, o);
}
/* POSIX IPC（2026-12-12、ABI 5.42。Ruby の Machine::SharedMemory などと同じ層）。
 * 口（ハンドル）は正の数、誤りは負の数。待つ呼び方は 0 = 取れた、IPC_TIMEDOUT = 時間切れ。
 * timeout は秒（省くか負ならいつまでも、0 なら待たない）。文字列は 255 バイトまで。 */
static uint32_t ipc_tmo(const SgExtArgs *a, int i) {
    const double s = ad(a, i, -1.0);
    if ((s != s)) // NaN は待たない（NaN を整数に直すのは未定義）
        return 0;
    if ((s < 0.0))
        return SGX_WAIT_FOREVER;
    if ((s >= 4000.0))
        return ((SGX_WAIT_FOREVER - 1u));
    return (uint32_t)((s * 1000000.0));
}
static const char *ipc_name(const SgExtArgs *a, int i) {
    return (((((i < a->argc) && a->str[i]) && a->str[i][0]) ? a->str[i]
                                                             : NULL));
}
static bool ext_ipc(SgnanoCtx *c, const char *name, const SgExtArgs *a,
                    SgExtOut *o) {
    const sgx_api_t *api = c->api;
    if ((api->abi_minor < 42u)) {
        out_num(o, -SGX_ENOTSUP);
        return true;
    }
    const int h = ai(a, 0, 0);
    if ((!strcmp(name, "SHMOPEN"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        const int size = ai(a, 1, 0);
        out_num(o, api->ipc_shm_open(
                       a->str[0],
                       (uint32_t)ai(a, 2, ((size > 0) ? (int)SGX_IPC_CREAT : 0)),
                       (uint32_t)((size > 0) ? size : 0)));
        return true;
    }
    if ((!strncmp(name, "SHM", 3))) { // SHMOPEN は上で済んでいる
        uint32_t n = 0;
        uint8_t *m = api->ipc_shm_addr(h, (&n));
        const int off = ai(a, 1, 0);
        if ((!strcmp(name, "SHMSIZE"))) {
            out_num(o, (double)n);
        } else if ((!strcmp(name, "SHMADDRESS"))) {
            out_num(o, (double)(uintptr_t)m);
        } else if ((!strcmp(name, "SHMREAD"))) {
            int len = ai(a, 2, 255);
            if ((((!m) || (off < 0)) || ((uint32_t)off > n)))
                len = 0;
            if ((len > 255))
                len = 255;
            if (((uint32_t)len > (n - (uint32_t)off)))
                len = (int)(n - (uint32_t)off);
            o->is_str = true;
            if ((len > 0))
                memcpy(o->str, (m + off), (size_t)len);
            o->len = (((len > 0) ? len : 0));
            o->str[o->len] = 0;
        } else if ((!strcmp(name, "SHMWRITE"))) {
            if (((a->argc < 3) || (!a->str[2])))
                return false;
            const int len = a->len[2];
            // off + len を int で足すとあふれうる（off が 2^31 近く）。
            // 引き算で比べる
            if (((((!m) || (off < 0)) || ((uint32_t)off > n)) ||
                 ((uint32_t)len > (n - (uint32_t)off))))
                out_num(o, -SGX_EINVAL);
            else {
                memcpy((m + off), a->str[2], (size_t)len);
                out_num(o, len);
            }
        } else if ((!strcmp(name, "SHMPEEK"))) {
            out_num(o, (((m && (off >= 0)) && ((uint32_t)off < n)) ? m[off]
                                                                  : -1));
        } else if ((!strcmp(name, "SHMPOKE"))) {
            const bool okp = (((m && (off >= 0)) && ((uint32_t)off < n)));
            if (okp)
                m[off] = (uint8_t)ai(a, 2, 0);
            out_num(o, (okp ? 0 : (-SGX_EINVAL)));
        } else {
            return false;
        }
        return true;
    }
    if ((!strcmp(name, "MQOPEN"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        out_num(o, api->ipc_mq_open(a->str[0],
                                    (uint32_t)ai(a, 3, (int)SGX_IPC_CREAT),
                                    (uint32_t)ai(a, 1, 0),
                                    (uint32_t)ai(a, 2, 0)));
        return true;
    }
    if ((!strcmp(name, "MQSEND"))) {
        if (((a->argc < 2) || (!a->str[1])))
            return false;
        c->ipc_status = api->ipc_mq_send(h, a->str[1], (uint32_t)a->len[1],
                                         (unsigned)ai(a, 2, 0), ipc_tmo(a, 3));
        out_num(o, c->ipc_status);
        return true;
    }
    if ((!strcmp(name, "MQRECEIVE"))) {
        sgx_mq_attr_t at;
        int rc = api->ipc_mq_getattr(h, (&at));
        char *buf = NULL;
        if ((rc == 0)) {
            buf = malloc(((at.msgsize > 0u) ? at.msgsize : 1u));
            rc = ((buf ? 0 : (-SGX_ENOMEM)));
        }
        unsigned prio = 0;
        if ((rc == 0))
            rc = api->ipc_mq_receive(h, buf, at.msgsize, (&prio),
                                     ipc_tmo(a, 1));
        c->ipc_status = (((rc < 0) ? rc : 0));
        c->mq_len = (((rc < 0) ? 0u : (unsigned)rc));
        c->mq_prio = prio;
        const int n = (((rc < 0) ? 0 : ((rc > 255) ? 255 : rc)));
        o->is_str = true;
        if ((n > 0))
            memcpy(o->str, buf, (size_t)n);
        o->len = n;
        o->str[n] = 0;
        free(buf);
        return true;
    }
    if (((((!strcmp(name, "MQCOUNT")) || (!strcmp(name, "MQMAXMSG"))) ||
          (!strcmp(name, "MQMSGSIZE"))))) {
        sgx_mq_attr_t at;
        const int rc = api->ipc_mq_getattr(h, (&at));
        out_num(o, ((rc < 0) ? rc
                             : (double)((name[2] == 'C')
                                            ? at.curmsgs
                                            : ((name[3] == 'A') ? at.maxmsg
                                                                : at.msgsize))));
        return true;
    }
    if ((!strcmp(name, "MQPRIO"))) {
        out_num(o, c->mq_prio);
        return true;
    }
    if ((!strcmp(name, "MQLENGTH"))) {
        out_num(o, c->mq_len);
        return true;
    }
    if ((!strcmp(name, "SEMOPEN"))) {
        out_num(o, api->ipc_sem_open(ipc_name(a, 0),
                                     (uint32_t)ai(a, 2, (int)SGX_IPC_CREAT),
                                     (uint32_t)ai(a, 1, 0)));
        return true;
    }
    if ((!strcmp(name, "SEMWAIT"))) {
        c->ipc_status = api->ipc_sem_wait(h, ipc_tmo(a, 1));
        out_num(o, c->ipc_status);
        return true;
    }
    if ((!strcmp(name, "SEMPOST"))) {
        out_num(o, api->ipc_sem_post(h));
        return true;
    }
    if ((!strcmp(name, "SEMVALUE"))) {
        out_num(o, api->ipc_sem_getvalue(h));
        return true;
    }
    if ((!strcmp(name, "MUTEXOPEN"))) {
        out_num(o, api->ipc_mutex_open(ipc_name(a, 0),
                                       (uint32_t)ai(a, 1, (int)SGX_IPC_CREAT)));
        return true;
    }
    if ((!strcmp(name, "MUTEXLOCK"))) {
        c->ipc_status = api->ipc_mutex_lock(h, ipc_tmo(a, 1));
        out_num(o, c->ipc_status);
        return true;
    }
    if ((!strcmp(name, "MUTEXUNLOCK"))) {
        out_num(o, api->ipc_mutex_unlock(h));
        return true;
    }
    if ((!strcmp(name, "IPCCLOSE"))) {
        out_num(o, api->ipc_close(h));
        return true;
    }
    if ((!strcmp(name, "IPCUNLINK"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        out_num(o, api->ipc_unlink(ai(a, 1, 0), a->str[0]));
        return true;
    }
    if ((!strcmp(name, "IPCSTATUS"))) {
        out_num(o, c->ipc_status);
        return true;
    }
    if ((!strcmp(name, "IPCLIST"))) {
        if ((!c->ipc))
            c->ipc = calloc(32, sizeof(*c->ipc));
        const int n = ((c->ipc ? api->ipc_list(c->ipc, 32) : (-SGX_ENOMEM)));
        c->ipc_n = (((n < 0) ? 0u : ((n > 32) ? 32u : (unsigned)n)));
        out_num(o, n);
        return true;
    }
    const int i = ai(a, 0, -1);
    const sgx_ipc_info_t *e =
        ((((c->ipc && (i >= 0)) && ((unsigned)i < c->ipc_n)) ? (&c->ipc[i])
                                                              : NULL));
    if ((!strcmp(name, "IPCNAME")))
        out_str(o, (e ? e->name : ""));
    else if ((!strcmp(name, "IPCKIND")))
        out_num(o, (e ? e->kind : 0));
    else if ((!strcmp(name, "IPCREFS")))
        out_num(o, (e ? e->refs : 0));
    else if ((!strcmp(name, "IPCSIZE")))
        out_num(o, (e ? (double)e->size : 0));
    else if ((!strcmp(name, "IPCCOUNT")))
        out_num(o, (e ? (double)e->curmsgs : 0));
    else if ((!strcmp(name, "IPCVALUE")))
        out_num(o, (e ? e->value : 0));
    else if ((!strcmp(name, "IPCUNLINKED")))
        out_bool(o, (e && e->unlinked));
    else
        return false;
    return true;
}

static bool sgn_machine_ext(void *ctx, const char *name, const SgExtArgs *a,
                            SgExtOut *o) {
    SgnanoCtx *c = ctx;
    const sgx_api_t *api = c->api;
    for (size_t k = 0;
         (k < (sizeof(machine_consts) / sizeof(machine_consts[0]))); (k++))
        if ((!strcmp(name, machine_consts[k].n))) {
            out_num(o, machine_consts[k].v);
            return true;
        }
    if ((!strncmp(name, "LR", 2)))
        return ext_lowres(c, (name + 2), a, o);
    if (((!strncmp(name, "BM", 2)) && strcmp(name, "BMP")))
        return ((ext_bitmap(c, (name + 2), a, o) ||
                 ext_gfx(c, SGX_GFX_BITMAP, (name + 2), a, 0, o)));
    if ((!strncmp(name, "IMG", 3)))
        return ext_image(c, (name + 3), a, o);
    if (((((!strncmp(name, "SHM", 3)) || (!strncmp(name, "MQ", 2))) ||
          ((!strncmp(name, "SEM", 3)) || (!strncmp(name, "MUTEX", 5)))) ||
         (!strncmp(name, "IPC", 3))))
        return ext_ipc(c, name, a, o);

    if ((!strcmp(name, "CLOCKSET"))) {
        out_bool(o, api->clock_set());
        return true;
    }
    if ((!strcmp(
            name,
            "LOWRESPLANES"))) { /* Machine.LowresPlanes n（1〜4）、引数なしで読む（2026-11-29、Ruby の lowres_planes=） */
        if ((a->argc >= 1)) {
            const int n = ai(a, 0, 2);
            if (((n < 1) || (n > 4)))
                return false;
            c->lr_planes = n;
        }
        out_num(o, (c->lr_planes ? c->lr_planes : 2));
        return true;
    }
    if ((!strcmp(
            name,
            "LOWRESSMALL"))) { /* Machine.LowresSmall 1 / 0、引数なしで読む（2026-11-13、Ruby の lowres_small=） */
        if ((a->argc >= 1))
            c->lr_small = ((ai(a, 0, 0) != 0));
        out_bool(o, c->lr_small);
        return true;
    }
    if ((!strcmp(name, "CLEARKEYS"))) {
        api->key_clear();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "KEYNAME"))) {
        char b[16];
        key_name(ai(a, 0, 0), b, sizeof(b));
        out_str(o, b);
        return true;
    }
    if ((!strcmp(name, "VIDEOINFO"))) {
        sgx_video_info_t v;
        memset((&v), 0, sizeof(v));
        api->video_info((&v));
        if (key_is(a, 0, "timing"))
            out_str(o, v.timing);
        else if (key_is(a, 0, "mode_name"))
            out_str(o, v.mode_name);
        else if (key_is(a, 0, "fb"))
            out_str(o, v.fb_name);
        else if (key_is(a, 0, "line_hz"))
            out_num(o, v.line_hz);
        else if (key_is(a, 0, "frame_hz"))
            out_num(o, (v.frame_hz_x100 / 100.0));
        else if (key_is(a, 0, "frames"))
            out_num(o, v.frames);
        else if (key_is(a, 0, "underrun"))
            out_num(o, v.underrun);
        else if (key_is(a, 0, "fifo_stall"))
            out_num(o, v.fifo_stall);
        else if (key_is(a, 0, "recover"))
            out_num(o, v.recover);
        else if (key_is(a, 0, "late_start"))
            out_num(o, v.late_start);
        else if (key_is(a, 0, "late_render"))
            out_num(o, v.late_render);
        else if (key_is(a, 0, "pair_max0"))
            out_num(o, v.pair_us[0]);
        else if (key_is(a, 0, "pair_max1"))
            out_num(o, v.pair_us[1]);
        else
            return false;
        return true;
    }
    if (((!strcmp(name, "HEAP")) || (!strcmp(name, "HEAPRESERVE")))) {
        /* スクリプトから最小ヒープを指定する（2026-11-03）。例: PRINT MACHINE("HEAP", 524288) */
        if ((a->argc < 1))
            return false;
        const int want = ai(a, 0, 0);
        if ((want <= 0))
            return false;
        out_num(o, (double)sgx_heap_reserve((uint32_t)want));
        return true;
    }
    if ((!strcmp(name, "HEAPINFO"))) {
        if (key_is(a, 0, "total"))
            out_num(o, (double)sgx_heap_total_bytes());
        else if (key_is(a, 0, "free"))
            out_num(o, (double)sgx_heap_free_bytes());
        else if (key_is(a, 0, "min"))
            out_num(o, (double)sgx_heap_min_bytes());
        else if (key_is(a, 0, "peak"))
            out_num(o, (double)sgx_heap_peak_bytes());
        else
            return false;
        return true;
    }
    if ((!strcmp(name, "SYSINFO"))) {
        sgx_sys_info_t v;
        memset((&v), 0, sizeof(v));
        api->sys_info((&v));
        if (key_is(a, 0, "uptime"))
            out_num(o, v.uptime_s);
        else if (key_is(a, 0, "mem_free"))
            out_num(o, v.mem_free);
        else if (key_is(a, 0, "mem_largest"))
            out_num(o, v.mem_largest);
        else if (key_is(a, 0, "usb_devices"))
            out_num(o, v.usb_devices);
        else if (key_is(a, 0, "hubs"))
            out_num(o, v.hubs);
        else if (key_is(a, 0, "pads"))
            out_num(o, v.pads);
        else if (key_is(a, 0, "usb_reinit"))
            out_num(o, v.usb_reinit);
        else if (key_is(a, 0, "usb_wedged"))
            out_num(o, v.usb_wedged);
        else if (key_is(a, 0, "keyboard"))
            out_bool(o, v.kbd);
        else if (key_is(a, 0, "kbd_vid"))
            out_num(o, v.kbd_vid);
        else if (key_is(a, 0, "kbd_pid"))
            out_num(o, v.kbd_pid);
        else if (key_is(a, 0, "kbd_leds"))
            out_num(o, v.kbd_leds);
        else if (key_is(a, 0, "mouse"))
            out_bool(o, v.mouse);
        else
            return false;
        return true;
    }
    if ((!strcmp(name, "COREID"))) {
        const unsigned cid = ((((api->size >= (offsetof(sgx_api_t, core_id) +
                                               sizeof api->core_id)) &&
                                api->core_id)
                                   ? api->core_id()
                                   : 1u));
        out_num(o, (double)cid);
        return true;
    }
    if (((!strcmp(name, "CORESTAT")) && (a->argc >= 1))) {
        sgx_core_stat_t s;
        memset((&s), 0, sizeof(s));
        uint32_t sub_pct_x10 = 0, sub_us = 0;
        if (((api->size >=
              (offsetof(sgx_api_t, core_stat) + sizeof api->core_stat)) &&
             api->core_stat))
            api->core_stat((&s));
        if (((api->size >= (offsetof(sgx_api_t, core_stat_sub) +
                            sizeof api->core_stat_sub)) &&
             api->core_stat_sub))
            api->core_stat_sub((&sub_pct_x10), (&sub_us));
        uint32_t wait_pct_x10 = 0, wait_us = 0; // 2026-12-04、ABI 5.34
        if (((api->size >= (offsetof(sgx_api_t, core_stat_wait) +
                            sizeof api->core_stat_wait)) &&
             api->core_stat_wait))
            api->core_stat_wait((&wait_pct_x10), (&wait_us));
        if (key_is(a, 0, "idle_pct"))
            out_num(o, (s.idle_pct_x10 / 10.0));
        else if (key_is(a, 0, "busy_pct"))
            out_num(o, (s.busy_pct_x10 / 10.0));
        else if (key_is(a, 0, "sub_pct"))
            out_num(o, (sub_pct_x10 / 10.0));
        else if (key_is(a, 0, "idle_us"))
            out_num(o, s.idle_us);
        else if (key_is(a, 0, "busy_us"))
            out_num(o, s.busy_us);
        else if (key_is(a, 0, "sub_us"))
            out_num(o, sub_us);
        else if (key_is(a, 0, "wait_pct"))
            out_num(o, (wait_pct_x10 / 10.0));
        else if (key_is(a, 0, "wait_us"))
            out_num(o, wait_us);
        else if (key_is(a, 0, "pair_max0"))
            out_num(o, s.pair_max_us[0]);
        else if (key_is(a, 0, "pair_max1"))
            out_num(o, s.pair_max_us[1]);
        else if (key_is(a, 0, "pairs0"))
            out_num(o, s.pairs[0]);
        else if (key_is(a, 0, "pairs1"))
            out_num(o, s.pairs[1]);
        else if (key_is(a, 0, "min_ready"))
            out_num(o, s.min_ready);
        else
            return false;
        return true;
    }
    if ((!strcmp(name, "TASKCOUNT"))) {
        const unsigned n =
            ((api->task_info ? api->task_info(c->tasks, 32u) : 0u));
        c->tasks_n = (((n < 32u) ? n : 32u));
        c->tasks_valid = true;
        out_num(o, (double)c->tasks_n);
        return true;
    }
    if (((!strcmp(name, "TASKINFO")) && (a->argc >= 2))) {
        if ((!c->tasks_valid)) {
            const unsigned n =
                ((api->task_info ? api->task_info(c->tasks, 32u) : 0u));
            c->tasks_n = (((n < 32u) ? n : 32u));
            c->tasks_valid = true;
        }
        const int idx = ai(a, 0, -1);
        if (((idx < 0) || ((unsigned)idx >= c->tasks_n)))
            return false;
        const sgx_task_info_t *t = (&c->tasks[idx]);
        static const char *const st_names[] = {"?", "ready", "blocked", "sleep",
                                               "dead"};
        if (key_is(a, 1, "name"))
            out_str(o, t->name);
        else if (key_is(a, 1, "state"))
            out_str(o, ((t->state <= 4u) ? st_names[t->state] : "?"));
        else if (key_is(a, 1, "core"))
            out_num(o, t->core);
        else if (key_is(a, 1, "prio"))
            out_num(o, t->prio);
        else if (key_is(a, 1, "base_prio"))
            out_num(o, t->base_prio);
        else if (key_is(a, 1, "current"))
            out_bool(o, (t->current != 0));
        else if (key_is(a, 1, "suspended"))
            out_bool(o, (t->suspended != 0));
        else if (key_is(a, 1, "qmi"))
            out_num(o, t->qmi);
        else if (key_is(a, 1, "stack_size"))
            out_num(o, t->stack_size);
        else if (key_is(a, 1, "stack_unused"))
            out_num(o, t->stack_unused);
        else if (key_is(a, 1, "run_us"))
            out_num(o, t->run_us);
        else if (key_is(a, 1, "switches"))
            out_num(o, t->switches);
        else
            return false;
        return true;
    }
    if (((!strcmp(name, "MOUSE")) && (a->argc >= 1))) {
        sgx_mouse_t m;
        memset((&m), 0, sizeof(m));
        api->mouse((&m));
        if (key_is(a, 0, "connected"))
            out_bool(o, m.connected);
        else if (key_is(a, 0, "buttons"))
            out_num(o, m.buttons);
        else if (key_is(a, 0, "x"))
            out_num(o, m.x);
        else if (key_is(a, 0, "y"))
            out_num(o, m.y);
        else if (key_is(a, 0, "wheel"))
            out_num(o, m.wheel);
        else
            return false;
        return true;
    }
    if (((!strcmp(name, "TABLET")) && (a->argc >= 1))) {
        sgx_tablet_t t;
        memset((&t), 0, sizeof(t));
        api->tablet((&t));
        static const char *const tools[] = {"", "pen", "eraser", "mouse"};
        if (key_is(a, 0, "connected"))
            out_bool(o, t.connected);
        else if (key_is(a, 0, "ready"))
            out_bool(o, t.ready);
        else if (key_is(a, 0, "name"))
            out_str(o, t.name);
        else if (key_is(a, 0, "proximity"))
            out_bool(o, t.proximity);
        else if (key_is(a, 0, "tool"))
            out_str(o, ((t.tool <= 3) ? tools[t.tool] : ""));
        else if (key_is(a, 0, "x"))
            out_num(o, t.x);
        else if (key_is(a, 0, "y"))
            out_num(o, t.y);
        else if (key_is(a, 0, "pressure"))
            out_num(o, t.pressure);
        else if (key_is(a, 0, "x_max"))
            out_num(o, t.x_max);
        else if (key_is(a, 0, "y_max"))
            out_num(o, t.y_max);
        else if (key_is(a, 0, "pressure_max"))
            out_num(o, t.pressure_max);
        else if (key_is(a, 0, "tip"))
            out_bool(o, t.tip);
        else if (key_is(a, 0, "button1"))
            out_bool(o, t.button1);
        else if (key_is(a, 0, "button2"))
            out_bool(o, t.button2);
        else if (key_is(a, 0, "pad"))
            out_num(o, t.pad);
        else if (key_is(a, 0, "wheel"))
            out_num(o, t.wheel);
        else
            return false;
        return true;
    }
    if (((!strcmp(name, "PAD")) &&
         (a->argc >=
          2))) { /* Pad(i, key): "connected" vid pid hat buttons buttons_n axis0..axis5 */
        sgx_pad_t p;
        memset((&p), 0, sizeof(p));
        bool on = ((api->pad(ai(a, 0, 0), (&p)) && p.connected));
        if (key_is(a, 1, "connected")) {
            out_bool(o, on);
            return true;
        }
        if (key_is(a, 1, "vid"))
            out_num(o, (on ? p.vid : 0));
        else if (key_is(a, 1, "pid"))
            out_num(o, (on ? p.pid : 0));
        else if (key_is(a, 1, "hat"))
            out_num(o, ((on && (p.hat < 8)) ? p.hat : 8));
        else if (key_is(a, 1, "buttons"))
            out_num(o, (on ? p.buttons : 0));
        else if (key_is(a, 1, "buttons_n"))
            out_num(o, (on ? p.buttons_n : 0));
        else if (((((a->str[1] && (!strncasecmp(a->str[1], "axis", 4))) &&
                    (a->str[1][4] >= '0')) &&
                   (a->str[1][4] <= '5')) &&
                  (!a->str[1][5]))) {
            int ax = ((a->str[1][4] - '0'));
            out_num(o, ((on && (p.axes_mask & (1u << ax))) ? p.axis[ax] : 0));
        } else
            return false;
        return true;
    }
    if (((!strcmp(name, "STORAGE")) &&
         (a->argc >= 2))) { /* Storage(i, key): "connected" vendor product mb */
        sgx_storage_t s;
        memset((&s), 0, sizeof(s));
        bool on = api->storage(ai(a, 0, 0), (&s));
        if (key_is(a, 1, "connected"))
            out_bool(o, on);
        else if (key_is(a, 1, "vendor"))
            out_str(o, (on ? s.vendor : ""));
        else if (key_is(a, 1, "product"))
            out_str(o, (on ? s.product : ""));
        else if (key_is(a, 1, "mb"))
            out_num(o, (on ? s.mb : 0));
        else
            return false;
        return true;
    }
    if ((!strcmp(name, "PADUPDATE"))) {
        pad_snap(c);
        out_num(o, 0);
        return true;
    }
    if ((((!strcmp(name, "PADBUTTON")) || (!strcmp(name, "PADPRESSED"))) ||
         (!strcmp(name, "PADRELEASED")))) {
        int i = ai(a, 0, 0), n = ai(a, 1, 0);
        if (((((i < 0) || (i >= SGX_PAD_MAX)) || (n < 1)) || (n > 32)))
            return false;
        uint32_t m = ((1u << (n - 1)));
        bool cur = (((c->pad_cur[i] & m) != 0)),
             prev = (((c->pad_prev[i] & m) != 0));
        out_bool(o, ((name[3] == 'B') ? cur
                                      : ((name[3] == 'P') ? (cur && (!prev))
                                                          : ((!cur) && prev))));
        return true;
    }
    if (((!strcmp(name, "PADDIRX")) || (!strcmp(name, "PADDIRY")))) {
        int i = ai(a, 0, 0);
        if (((i < 0) || (i >= SGX_PAD_MAX)))
            return false;
        uint32_t d = ((c->pad_cur[i] >> 28));
        out_num(o, ((name[6] == 'X') ? ((d & 8u) ? 1 : ((d & 4u) ? -1 : 0))
                                     : ((d & 2u) ? 1 : ((d & 1u) ? -1 : 0))));
        return true;
    }
    if (((!strcmp(name, "PADSTICKX")) ||
         (!strcmp(
             name,
             "PADSTICKY")))) { /* PadStickX(i[, "left" / "right"[, dead]]) */
        int i = ai(a, 0, 0);
        int ax = 0, ay = 1;
        if ((key_is(a, 1, "right") ||
             (((a->argc > 1) && (!a->str[1])) && (a->num[1] != 0)))) {
            sgx_pad_t p;
            memset((&p), 0, sizeof(p));
            bool zrz = (((api->pad(i, (&p)) && (p.axes_mask & 4u)) &&
                         (p.axes_mask & 32u)));
            ax = ((zrz ? 2 : 3));
            ay = ((zrz ? 5 : 4));
        }
        out_num(o, axis_f(c, i, ((name[8] == 'X') ? ax : ay), ad(a, 2, 0.15)));
        return true;
    }
    if ((!strcmp(name, "TATTR"))) { /* TAttr(fg[, bg[, flags]]) */
        int fg = ai(a, 0, 7), bg = ai(a, 1, 0), fl = ai(a, 2, 0);
        out_num(o, (double)(((uint32_t)(fg & 15) | ((uint32_t)(bg & 15) << 4)) |
                            (uint32_t)fl));
        return true;
    }
    if ((!strcmp(
            name,
            "TEXTCOLOR"))) { /* TextColor fg[, bg]: only the colors (and drops the transparency) */
        uint32_t at = (((c->text_attr & (~(uint32_t)(0xFu | SGX_T_FG_TRANS))) |
                        (uint32_t)(ai(a, 0, 7) & 15)));
        if ((a->argc > 1))
            at = (((at & (~(uint32_t)(0xF0u | SGX_T_BG_TRANS))) |
                   ((uint32_t)(ai(a, 1, 0) & 15) << 4)));
        c->text_attr = at;
        api->term_set_attr(at);
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(
            name,
            "FBPALETTE"))) { /* FbPalette(i) -> RGB555, FbPalette i,r,g,b */
        int i = ai(a, 0, 0);
        if (((i < 0) || (i > 255)))
            return false;
        if ((a->argc >= 4))
            api->fb_palette(i, api->rgb(((unsigned)ai(a, 1, 0) & 255u),
                                        ((unsigned)ai(a, 2, 0) & 255u),
                                        ((unsigned)ai(a, 3, 0) & 255u)));
        out_num(o, api->fb_palette_get(i));
        return true;
    }
    if ((!strcmp(name, "BITSPERPIXEL"))) {
        out_num(o, (fb_ok(c) ? api->fb_bits() : 0));
        return true;
    }
    if ((!strcmp(name, "BYTESPERPIXEL"))) {
        out_num(o, (fb_ok(c) ? ((api->fb_bits() == 16) ? 2 : 1) : 0));
        return true;
    }
    if ((!strcmp(name, "FBCLEAR"))) {
        if (fb_ok(c))
            api->fb_clear((uint32_t)ai(a, 0, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(
            name,
            "BLIT"))) { /* Blit sx,sy,w,h,dx,dy[,page[,key]] (Ruby's order; page < 0 = the write page) */
        if (fb_ok(c))
            api->fb_blit(ai(a, 6, -1), ai(a, 0, 0), ai(a, 1, 0), ai(a, 2, 0),
                         ai(a, 3, 0), ai(a, 4, 0), ai(a, 5, 0), ai(a, 7, -1));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(
            name,
            "GETBLOCK"))) { /* GetBlock(x,y,w,h) -> a block number (1..16) for PutBlock */
        int w = ai(a, 2, 0), h = ai(a, 3, 0);
        if (((((!fb_ok(c)) || (w <= 0)) || (h <= 0)) ||
             ((w * h) > (640 * 480))))
            return false;
        int bytes = (((w * h) * ((api->fb_bits() == 16) ? 2 : 1))), k;
        for ((k = 0); ((k < 16) && c->blocks[k]); (k++)) {
        }
        if ((k == 16))
            return false;
        c->blocks[k] = malloc((size_t)bytes);
        if ((!c->blocks[k]))
            return false;
        c->block_n[k] = bytes;
        api->fb_get_block(ai(a, 0, 0), ai(a, 1, 0), w, h, c->blocks[k]);
        out_num(o, (k + 1));
        return true;
    }
    if ((!strcmp(name, "PUTBLOCK"))) { /* PutBlock x,y,w,h,block[,key] */
        int k = ((ai(a, 4, 0) - 1)), w = ai(a, 2, 0), h = ai(a, 3, 0);
        if ((((((!fb_ok(c)) || (k < 0)) || (k >= 16)) || (!c->blocks[k])) ||
             (((w * h) * ((api->fb_bits() == 16) ? 2 : 1)) > c->block_n[k])))
            return false;
        api->fb_put_block(ai(a, 0, 0), ai(a, 1, 0), w, h, c->blocks[k],
                          ai(a, 5, -1));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(
            name,
            "FREEBLOCK"))) { /* FreeBlock block (BASIC only: the block numbers are few) */
        int k = ((ai(a, 0, 0) - 1));
        if ((((k >= 0) && (k < 16)) && c->blocks[k])) {
            free(c->blocks[k]);
            c->blocks[k] = NULL;
        }
        out_num(o, 0);
        return true;
    }
    /* ---- MIDI (2026-11-11, ABI 4.13) ----
     * BASIC: Machine.MidiAvailable / MidiRead / MidiWrite / MidiBytes /
     * MidiUSB / MidiSetRoute / MidiInputRoute / MidiOutputRoute. */
    if ((!strcmp(name, "MIDIAVAILABLE"))) {
        out_bool(o, api->midi_available());
        return true;
    }
    if ((!strcmp(name, "MIDIUSB"))) {
        out_bool(o, api->midi_usb_available());
        return true;
    }
    if ((!strcmp(name, "MIDIBYTES"))) {
        out_num(o, api->midi_available_bytes());
        return true;
    }
    if ((!strcmp(name, "MIDIREAD"))) {
        int n = ai(a, 0, 64);
        if ((n < 0))
            n = 0;
        if ((n > 255))
            n = 255;
        uint8_t buf[256];
        const unsigned got = api->midi_read(buf, (unsigned)n);
        o->is_str = true;
        o->len = (int)got;
        if (got)
            memcpy(o->str, buf, got);
        o->str[got] = 0;
        return true;
    }
    if ((!strcmp(name, "MIDIWRITE"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        out_num(o, api->midi_write((const uint8_t *)a->str[0],
                                   (unsigned)a->len[0]));
        return true;
    }
    if ((!strcmp(name, "MIDISETROUTE"))) {
        api->midi_set_route((unsigned)ai(a, 0, 1), (unsigned)ai(a, 1, 1));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "MIDIINPUTROUTE"))) {
        out_num(o, api->midi_input_route());
        return true;
    }
    if ((!strcmp(name, "MIDIOUTPUTROUTE"))) {
        out_num(o, api->midi_output_route());
        return true;
    }

    /* ---- GPIO / PIO2 (2026-11-11, ABI 5.0) ----
     * BASIC: Machine.GpioInit / GpioSetDir / GpioSetPull / GpioSetFunction /
     * GpioPut / GpioGet, Machine.Pio2Available / Pio2Insn / Pio2Load /
     * Pio2GpioInit / Pio2SmClaim ... Pio2IrqClear. */
    if ((!strcmp(name, "GPIOINIT"))) {
        out_num(o, api->gpio_init((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "GPIOSETDIR"))) {
        out_num(o,
                api->gpio_set_dir((unsigned)ai(a, 0, 0), (ai(a, 1, 0) != 0)));
        return true;
    }
    if ((!strcmp(name, "GPIOSETPULL"))) {
        out_num(o, api->gpio_set_pull((unsigned)ai(a, 0, 0), ai(a, 1, 0)));
        return true;
    }
    if ((!strcmp(name, "GPIOSETFUNCTION"))) {
        out_num(o, api->gpio_set_function((unsigned)ai(a, 0, 0),
                                          (unsigned)ai(a, 1, 0)));
        return true;
    }
    if ((!strcmp(name, "GPIOPUT"))) {
        api->gpio_put((unsigned)ai(a, 0, 0), (ai(a, 1, 0) != 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "GPIOGET"))) {
        out_bool(o, api->gpio_get((unsigned)ai(a, 0, 0)));
        return true;
    }

    if ((!strcmp(name, "PIO2AVAILABLE"))) {
        out_bool(o, (api->pio2_available() != 0));
        return true;
    }
    if ((!strcmp(name, "PIO2MASK"))) {
        out_num(o, (api->pio_available_mask ? (double)api->pio_available_mask()
                                            : 4.0));
        return true;
    }
    if ((!strcmp(name, "PIO2SELECT"))) {
        out_num(o, (api->pio_select ? (double)api->pio_select(ai(a, 0, -1))
                                    : 2.0));
        return true;
    }
    if ((!strcmp(name, "PIO2GPIOBASE"))) {
        out_num(o,
                (api->pio_set_gpio_base
                     ? (double)api->pio_set_gpio_base((unsigned)ai(a, 0, 2),
                                                      (unsigned)ai(a, 1, 16))
                     : -1.0));
        return true;
    }
    if ((!strcmp(name, "MLOPEN"))) {
        if (!api->mculink_open) {
            out_num(o, -SGX_ENOTSUP);
            return true;
        }
        sgx_mculink_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.transport = (uint8_t)ai(a, 0, SGX_ML_TRANSPORT_LOOPBACK);
        if (cfg.transport == SGX_ML_TRANSPORT_LOOPBACK) {
            cfg.peer_handle = (int8_t)ai(a, 1, -1);
            cfg.max_payload = (uint16_t)ai(a, 2, 512);
            cfg.tx_data_pin = -1;
            cfg.tx_sck_pin = -1;
            cfg.tx_cs_pin = -1;
            cfg.rx_data_pin = -1;
            cfg.rx_sck_pin = -1;
            cfg.rx_cs_pin = -1;
            cfg.rx_ready_pin = -1;
            cfg.tx_ready_pin = -1;
        } else {
            cfg.tx_unit = (uint8_t)ai(a, 1, 0);
            cfg.rx_unit = (uint8_t)ai(a, 2, 1);
            cfg.iface = (uint16_t)ai(a, 3, SGX_ML_IF_SPI_X1);
            cfg.clock_hz = (uint32_t)ai(a, 4, 1000000);
            cfg.tx_data_pin = (int8_t)ai(a, 5, -1);
            cfg.tx_sck_pin = (int8_t)ai(a, 6, -1);
            cfg.rx_data_pin = (int8_t)ai(a, 7, -1);
            cfg.rx_sck_pin = (int8_t)ai(a, 8, -1);
            cfg.max_payload = (uint16_t)ai(a, 9, 512);
            cfg.flags = (uint16_t)ai(a, 10, 0);
            cfg.tx_cs_pin = (int8_t)ai(a, 11, -1);
            cfg.rx_cs_pin = (int8_t)ai(a, 12, -1);
            cfg.rx_ready_pin = -1;
            cfg.tx_ready_pin = -1;
            cfg.peer_handle = -1;
        }
        out_num(o, (double)api->mculink_open(&cfg));
        return true;
    }
    if ((!strcmp(name, "MLCLOSE"))) {
        out_num(o, api->mculink_close ? (double)api->mculink_close(ai(a, 0, -1))
                                      : -SGX_ENOTSUP);
        return true;
    }
    if ((!strcmp(name, "MLPOLL"))) {
        out_num(o, api->mculink_poll ? (double)api->mculink_poll(ai(a, 0, -1))
                                     : -SGX_ENOTSUP);
        return true;
    }
    if ((!strcmp(name, "MLSEND"))) {
        if (!api->mculink_send) {
            out_num(o, -SGX_ENOTSUP);
            return true;
        }
        const char *s = ((1 < a->argc) && a->str[1]) ? a->str[1] : "";
        out_num(o, (double)api->mculink_send(ai(a, 0, -1), s, (uint32_t)strlen(s)));
        return true;
    }
    if ((!strcmp(name, "MLRECV")) || (!strcmp(name, "MLRECV$"))) {
        if (!api->mculink_recv) {
            out_str(o, "");
            return true;
        }
        char buf[1025];
        const int r = api->mculink_recv(ai(a, 0, -1), buf, 1024u);
        if (r > 0) {
            buf[r] = '\0';
            out_str(o, buf);
        } else {
            out_str(o, "");
        }
        return true;
    }
    if ((!strcmp(name, "MLSTATE"))) {
        out_num(o, api->mculink_state ? (double)api->mculink_state(ai(a, 0, -1))
                                      : -SGX_ENOTSUP);
        return true;
    }
    if ((!strcmp(name, "MLMTU"))) {
        out_num(o, api->mculink_mtu ? (double)api->mculink_mtu(ai(a, 0, -1))
                                    : -SGX_ENOTSUP);
        return true;
    }
    if ((!strcmp(name, "MLSPACE"))) {
        out_num(o, api->mculink_tx_space
                       ? (double)api->mculink_tx_space(ai(a, 0, -1))
                       : -SGX_ENOTSUP);
        return true;
    }
    if ((!strcmp(name, "MLSTATS"))) {
        sgx_mculink_stats_t st;
        if (!api->mculink_stats || api->mculink_stats(ai(a, 0, -1), &st) != 0) {
            out_num(o, -1.0);
            return true;
        }
        const int idx = ai(a, 1, 0);
        const uint32_t vals[12] = {
            st.tx_bytes, st.rx_bytes, st.tx_frames, st.rx_frames,
            st.tx_data_frames, st.rx_data_frames, st.rx_crc_errors,
            st.rx_format_errors, st.rx_overflow_errors, st.rx_data_dropped,
            st.flow_stalls, st.peer_timeouts};
        out_num(o, (idx >= 0 && idx < 12) ? (double)vals[idx] : -1.0);
        return true;
    }
    if ((!strcmp(name, "PIO2INSN"))) {
        out_num(o,
                api->pio2_insn((unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2LOAD"))) {
        out_num(o, api->pio2_load_staged((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2GPIOINIT"))) {
        out_num(o, api->pio2_gpio_init((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMCLAIM"))) {
        out_num(o, api->pio2_sm_claim((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMUNCLAIM"))) {
        out_num(o, api->pio2_sm_unclaim((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMCONFIG"))) {
        out_num(o, api->pio2_sm_config(
                       (unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 0),
                       (unsigned)ai(a, 2, 1), (unsigned)ai(a, 3, 0),
                       (unsigned)ai(a, 4, 31), (unsigned)ai(a, 5, 0),
                       (unsigned)ai(a, 6, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMPINS"))) {
        out_num(o,
                api->pio2_sm_pins((unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 16),
                                  (unsigned)ai(a, 2, 0), (unsigned)ai(a, 3, 16),
                                  (unsigned)ai(a, 4, 0), (unsigned)ai(a, 5, 16),
                                  (unsigned)ai(a, 6, 16), (unsigned)ai(a, 7, 0),
                                  (unsigned)ai(a, 8, 0), (unsigned)ai(a, 9, 0),
                                  (unsigned)ai(a, 10, 16)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMSHIFT"))) {
        out_num(
            o, api->pio2_sm_shift((unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 0),
                                  (unsigned)ai(a, 2, 0), (unsigned)ai(a, 3, 32),
                                  (unsigned)ai(a, 4, 0), (unsigned)ai(a, 5, 0),
                                  (unsigned)ai(a, 6, 32)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMCLKDIV"))) {
        out_num(o, api->pio2_sm_clkdiv((unsigned)ai(a, 0, 0),
                                       (unsigned)ai(a, 1, 1),
                                       (unsigned)ai(a, 2, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMENABLE"))) {
        out_num(o,
                api->pio2_sm_enable((unsigned)ai(a, 0, 0), (ai(a, 1, 0) != 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMRESTART"))) {
        api->pio2_sm_restart((unsigned)ai(a, 0, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "PIO2SMCLEARFIFOS"))) {
        api->pio2_sm_clear_fifos((unsigned)ai(a, 0, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "PIO2SMEXEC"))) {
        api->pio2_sm_exec((unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "PIO2SMPUT"))) {
        out_bool(o, (api->pio2_sm_put((unsigned)ai(a, 0, 0),
                                      (uint32_t)ai(a, 1, 0)) > 0));
        return true;
    }
    if ((!strcmp(name, "PIO2SMGET"))) {
        uint32_t v = 0;
        out_num(o, ((api->pio2_sm_get((unsigned)ai(a, 0, 0), (&v)) == 1)
                        ? (double)v
                        : -1.0));
        return true;
    }
    if ((!strcmp(name, "PIO2SMTXLEVEL"))) {
        out_num(o, api->pio2_sm_tx_level((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMRXLEVEL"))) {
        out_num(o, api->pio2_sm_rx_level((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMTXFULL"))) {
        out_bool(o, api->pio2_sm_tx_full((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMRXEMPTY"))) {
        out_bool(o, api->pio2_sm_rx_empty((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMSETPINS"))) {
        out_num(o, api->pio2_sm_set_pins(
                       (unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 16),
                       (uint32_t)ai(a, 2, 0), (unsigned)ai(a, 3, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMSETPINDIRS"))) {
        out_num(o, api->pio2_sm_set_pindirs(
                       (unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 16),
                       (uint32_t)ai(a, 2, 0), (unsigned)ai(a, 3, 0)));
        return true;
    }
    if ((!strcmp(name, "PIO2SMDRAIN"))) {
        api->pio2_sm_drain_tx((unsigned)ai(a, 0, 0));
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "PIO2IRQFLAGS"))) {
        out_num(o, (double)api->pio2_irq_flags());
        return true;
    }
    if ((!strcmp(name, "PIO2IRQCLEAR"))) {
        api->pio2_irq_clear((uint32_t)ai(a, 0, 0));
        out_num(o, 0);
        return true;
    }

    /* ---- ADC (2026-11-11, ABI 5.1) ----
     * BASIC: Machine.AdcPins / AdcPin(i) / AdcCanRead(pin) / AdcRead(pin) /
     * AdcStart [l, r] / AdcStop / AdcActive / AdcStats("peak0").
     * C ボードは GP40/41（A6/A7）と GP46/47（専用 L/R）、F ボードは GP40〜43 の単発のみ。 */
    if ((!strcmp(name, "ADCPINS"))) {
        uint8_t pins[SGX_ADC_MAX_PINS];
        out_num(o, api->adc_pins(pins, SGX_ADC_MAX_PINS));
        return true;
    }
    if ((!strcmp(name, "ADCPIN"))) {
        uint8_t pins[SGX_ADC_MAX_PINS];
        const unsigned n = api->adc_pins(pins, SGX_ADC_MAX_PINS);
        const int i = ai(a, 0, 0);
        out_num(o, (((i >= 0) && ((unsigned)i < n)) ? pins[i] : -1));
        return true;
    }
    if ((!strcmp(name, "ADCCANREAD"))) {
        out_bool(o, api->adc_can_read((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "ADCREAD"))) {
        out_num(o, api->adc_read((unsigned)ai(a, 0, 0)));
        return true;
    }
    if ((!strcmp(name, "ADCSTART"))) {
        out_num(o,
                api->adc_start((unsigned)ai(a, 0, 0), (unsigned)ai(a, 1, 0)));
        return true;
    }
    if ((!strcmp(name, "ADCSTOP"))) {
        api->adc_stop();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "ADCACTIVE"))) {
        out_bool(o, api->adc_active());
        return true;
    }
    if (((!strcmp(name, "ADCTEMPERATURE")) || (!strcmp(name, "ADCTEMP")))) {
        int32_t mc = 0;
        out_num(o,
                ((api->adc_temperature_mc((&mc)) == 0) ? ((double)mc / 1000.0)
                                                       : -999.0));
        return true;
    }
    if ((!strcmp(name, "ADCSTATS"))) {
        sgx_adc_stats_t st;
        memset((&st), 0, sizeof st);
        api->adc_stats((&st));
        if (key_is(a, 0, "frames"))
            out_num(o, st.frames);
        else if (key_is(a, 0, "dropped"))
            out_num(o, st.dropped);
        else if (key_is(a, 0, "underruns"))
            out_num(o, st.underruns);
        else if (key_is(a, 0, "fifo_over"))
            out_num(o, st.fifo_over);
        else if (key_is(a, 0, "peak0"))
            out_num(o, st.peak[0]);
        else if (key_is(a, 0, "peak1"))
            out_num(o, st.peak[1]);
        else if (key_is(a, 0, "dc0"))
            out_num(o, st.dc[0]);
        else if (key_is(a, 0, "dc1"))
            out_num(o, st.dc[1]);
        else
            return false;
        return true;
    }

    /* ---- Archives (SGX ABI 5.12, 2026-11-17; Ruby Machine::Archive / Python machine.Archive) ----
     * BASIC strings cannot hold bytes, so only the file forms: ArcCompressFile in$, out$[, fmt[, level]],
     * ArcDecompressFile in$, out$, n = ArcList(path$) then ArcName(i) / ArcSize(i) / ArcCsize(i) / ArcMtime(i) /
     * ArcCrc(i) / ArcDir(i), ArcExtract path$[, dest$[, only$]], ArcCreate path$, "a;b;c"[, method[, level]], ArcWhy.
     * Negative = -SGX_E* (ArcWhy has the reason). */
    if ((!strncmp(name, "ARC", 3))) {
        if ((api->size <
             (offsetof(sgx_api_t, arc_why) + sizeof api->arc_why))) {
            out_num(o, -SGX_ENOTSUP);
            return true;
        }
        static const sgx_arc_cb_t cb = {NULL, NULL};
        char p1[512], p2[512];
        if (((!strcmp(name, "ARCCOMPRESSFILE")) ||
             (!strcmp(name, "ARCDECOMPRESSFILE")))) {
            if ((((a->argc < 2) || (!a->str[0])) || (!a->str[1])))
                return false;
            path_resolve(c, a->str[0], p1, sizeof(p1));
            path_resolve(c, a->str[1], p2, sizeof(p2));
            const bool comp = ((name[3] == 'C'));
            out_num(
                o, api->arc_file(
                       (comp ? SGX_ARC_COMPRESS : SGX_ARC_DECOMPRESS),
                       (comp ? (unsigned)ai(a, 2, SGX_ARC_GZIP) : SGX_ARC_AUTO),
                       ai(a, 3, 6), p1, p2, (&cb)));
            return true;
        }
        if ((!strcmp(name, "ARCLIST"))) {
            if (((a->argc < 1) || (!a->str[0])))
                return false;
            path_resolve(c, a->str[0], p1, sizeof(p1));
            free(c->arc);
            c->arc = NULL;
            c->arc_n = 0;
            unsigned total = 0;
            int e = api->arc_list(p1, NULL, 0, (&total));
            if (((!e) && total)) {
                c->arc = calloc(total, sizeof(*c->arc));
                if ((!c->arc))
                    e = -SGX_ENOMEM;
                else {
                    unsigned got = 0;
                    e = api->arc_list(p1, c->arc, total, (&got));
                    c->arc_n = (((got < total) ? got : total));
                }
            }
            out_num(o, (e ? e : (double)c->arc_n));
            return true;
        }
        if (((((((!strcmp(name, "ARCNAME")) || (!strcmp(name, "ARCSIZE"))) ||
                (!strcmp(name, "ARCCSIZE"))) ||
               (!strcmp(name, "ARCMTIME"))) ||
              (!strcmp(name, "ARCCRC"))) ||
             (!strcmp(name, "ARCDIR")))) {
            const int i = ai(a, 0, -1);
            const sgx_arc_entry_t *e = ((
                ((i >= 0) && ((unsigned)i < c->arc_n)) ? (&c->arc[i]) : NULL));
            if ((!strcmp(name, "ARCNAME")))
                out_str(o, (e ? e->name : ""));
            else if ((!strcmp(name, "ARCSIZE")))
                out_num(o, (e ? (double)e->size : 0));
            else if ((!strcmp(name, "ARCCSIZE")))
                out_num(o, (e ? (double)e->csize : 0));
            else if ((!strcmp(name, "ARCMTIME")))
                out_num(o, (e ? (double)e->mtime : 0));
            else if ((!strcmp(name, "ARCCRC")))
                out_num(o, (e ? (double)e->crc : 0));
            else
                out_bool(o, (e && e->is_dir));
            return true;
        }
        if ((!strcmp(name, "ARCEXTRACT"))) {
            if (((a->argc < 1) || (!a->str[0])))
                return false;
            path_resolve(c, a->str[0], p1, sizeof(p1));
            path_resolve(c, (((a->argc > 1) && a->str[1]) ? a->str[1] : "."),
                         p2, sizeof(p2));
            unsigned files = 0;
            const int e = api->arc_extract(
                p1, p2,
                ((((a->argc > 2) && a->str[2]) && a->str[2][0]) ? a->str[2]
                                                                : NULL),
                0, (&cb), (&files));
            out_num(o, (e ? e : (double)files));
            return true;
        }
        if ((!strcmp(name, "ARCCREATE"))) {
            if ((((a->argc < 2) || (!a->str[0])) || (!a->str[1])))
                return false;
            path_resolve(c, a->str[0], p1, sizeof(p1));
            /* the paths: one string with ';' between them */
            const char *list = a->str[1];
            unsigned n = 1;
            for (const char *q = list; (*q); (q++))
                if (((*q) == ';'))
                    n++;
            if ((n > 256)) {
                out_num(o, -SGX_EINVAL);
                return true;
            }
            char (*pp)[512] = calloc(n, sizeof(*pp));
            const char **pv = calloc(n, sizeof(*pv));
            if (((!pp) || (!pv))) {
                free(pp);
                free(pv);
                out_num(o, -SGX_ENOMEM);
                return true;
            }
            unsigned k = 0;
            for (const char *q = list; (k < n);) {
                const char *e = strchr(q, ';');
                const size_t l = ((e ? (size_t)(e - q) : strlen(q)));
                char one[512];
                snprintf(one, sizeof(one), "%.*s", (int)l, q);
                if (one[0]) {
                    path_resolve(c, one, pp[k], sizeof(pp[k]));
                    pv[k] = pp[k];
                    k++;
                } else
                    n--;
                if ((!e))
                    break;
                q = ((e + 1));
            }
            unsigned items = 0;
            const unsigned method =
                ((((a->argc > 2) && (!a->str[2])) ? (unsigned)ai(a, 2, 0)
                                                  : SGX_ARC_AUTO));
            const int e =
                ((k ? api->arc_create(p1, SGX_ARC_AUTO, method, ai(a, 3, 6), pv,
                                      k, (&cb), (&items))
                    : -SGX_EINVAL));
            free(pp);
            free(pv);
            out_num(o, (e ? e : (double)items));
            return true;
        }
        if ((!strcmp(name, "ARCWHY"))) {
            const char *w = api->arc_why();
            out_str(o, (w ? w : ""));
            return true;
        }
    }

    /* ---- Music (VGM / MP3 / OGG / WAV, 2026-11-11) ----
     * BASIC has no nested classes; these are the Music group under Machine:
     * Machine.MusicPlay "WTF4CH.vgz"[, loop], Machine.MusicStop, ... */
    if ((!strcmp(name, "MUSICPLAY"))) {
        if (((a->argc < 1) || (!a->str[0])))
            return false;
        char p[512];
        path_resolve(c, a->str[0], p, sizeof(p));
        const unsigned flags =
            ((((a->argc > 1) && (a->num[1] != 0)) ? SGX_MUSIC_LOOP : 0u));
        out_num(o, api->music_play(p, flags));
        return true;
    }
    if ((!strcmp(name, "MUSICSTOP"))) {
        api->music_stop();
        out_num(o, 0);
        return true;
    }
    if ((!strcmp(name, "MUSICPAUSE"))) {
        api->music_pause((ai(a, 0, 0) != 0));
        out_num(o, 0);
        return true;
    }
    if (((!strcmp(name, "MUSICPLAYING")) || (!strcmp(name, "MUSICPAUSED")))) {
        sgx_music_info_t mi;
        memset((&mi), 0, sizeof(mi));
        api->music_info((&mi));
        out_bool(o, ((!strcmp(name, "MUSICPAUSED"))
                         ? (mi.state == SGX_MUSIC_PAUSED)
                         : ((mi.state == SGX_MUSIC_PLAYING) ||
                            (mi.state == SGX_MUSIC_PAUSED))));
        return true;
    }
    if ((!strcmp(name, "MUSICVOLUME"))) {
        const int v = ai(a, 0, 127);
        api->music_volume((unsigned)((v < 0) ? 0 : ((v > 254) ? 254 : v)));
        out_num(o, 0);
        return true;
    } // 127 = 100%、254 = 200%（2026-11-14）
    if ((!strcmp(name, "MUSICSEEK"))) {
        const int ms = ai(a, 0, 0);
        out_num(o, ((ms < 0) ? -1 : api->music_seek((uint32_t)ms)));
        return true;
    }
    if ((((((!strcmp(name, "MUSICPOSITION")) ||
            (!strcmp(name, "MUSICLENGTH"))) ||
           (!strcmp(name, "MUSICFORMAT"))) ||
          (!strcmp(name, "MUSICUNDERRUNS"))) ||
         (!strcmp(name, "MUSICLOAD")))) {
        sgx_music_info_t mi;
        memset((&mi), 0, sizeof(mi));
        api->music_info((&mi));
        if ((!strcmp(name, "MUSICPOSITION")))
            out_num(o, mi.pos_ms);
        else if ((!strcmp(name, "MUSICLENGTH")))
            out_num(o, mi.len_ms);
        else if ((!strcmp(name, "MUSICFORMAT")))
            out_num(o, mi.format);
        else if ((!strcmp(name, "MUSICUNDERRUNS")))
            out_num(o, mi.underruns);
        else
            out_num(o, mi.load_pct);
        return true;
    }
    if ((!strcmp(name, "MUSICTITLE"))) {
        sgx_music_info_t mi;
        memset((&mi), 0, sizeof(mi));
        api->music_info((&mi));
        out_str(o, mi.title);
        return true;
    }
    return ext_gfx(c, SGX_GFX_FB, name, a, 0,
                   o); /* primitive drawing on the FrameBuffer (2026-11-13) */
}

SgTarget *sgx_target_sgnano(void) {
    /* Both live on the (PSRAM) heap, not in static storage: the sgnano firmware
     * build has little SRAM, and every run must start from a clean state. */
    SgnanoCtx *c = calloc(1, sizeof(*c));
    SgTarget *t = calloc(1, sizeof(*t));
    if (((!c) || (!t))) {
        free(c);
        free(t);
        return NULL;
    }
    c->api = sgx;
    c->screen = 1;
    /* Transparent background by default (like Ruby's terminal): with an opaque
     * black one, CLS covered the whole frame buffer in modes 2-4. */
    c->text_attr = ((SGX_T_FG(7) | SGX_T_BG_TRANS));
    const char *dir = sgx->program_dir();
    if ((dir && dir[0]))
        snprintf(c->cwd, sizeof(c->cwd), "%s", dir);
    else
        snprintf(c->cwd, sizeof(c->cwd), "S:");
    t->ctx = c;
    t->write = sgn_write;
    t->write_err = sgn_write_err; /* ?xx ERROR -> stderr (2026-11-06) */
    t->putc = sgn_putc;
    t->flush = sgn_flush;
    t->getline = sgn_getline;
    t->pollkey = sgn_pollkey;
    t->getkey = sgn_getkey;
    t->is_tty = sgn_is_tty;
    t->yield = sgn_yield;
    t->file_open = sgn_file_open;
    t->file_close = sgn_file_close;
    t->file_getc = sgn_file_getc;
    t->file_putc = sgn_file_putc;
    t->file_read = sgn_file_read;
    t->file_write = sgn_file_write;
    t->file_seek = sgn_file_seek;
    t->file_tell = sgn_file_tell;
    t->file_size = sgn_file_size;
    t->file_flush = sgn_file_flush;
    t->file_eof = sgn_file_eof;
    t->remove_file = sgn_remove_file;
    t->rename_file = sgn_rename_file;
    t->make_dir = sgn_make_dir;
    t->remove_dir = sgn_remove_dir;
    t->change_dir = sgn_change_dir;
    t->run_shell = sgn_run_shell;
    t->exit_process = sgn_exit;
    t->getenv = sgn_getenv;
    t->setenv = sgn_setenv;
    t->unsetenv = sgn_unsetenv;
    t->dir_open = sgn_dir_open;
    t->dir_next = sgn_dir_next;
    t->dir_close = sgn_dir_close;
    t->local_time = sgn_local_time;
    t->monotonic = sgn_monotonic;
    t->wall_time = sgn_wall_time;
    t->set_screen_mode = sgn_set_screen_mode;
    t->machine_ext = sgn_machine_ext;
    t->screen_mode = sgn_screen_mode;
    t->pset = sgn_pset;
    t->pget = sgn_pget;
    t->clear_screen = sgn_clear_screen;
    t->rgb = sgn_rgb;
    t->set_color = sgn_set_color;
    t->set_text_attr = sgn_set_text_attr;
    t->text_attr = sgn_text_attr;
    t->text_width = sgn_text_width;
    t->screen_width = sgn_screen_width;
    t->screen_height = sgn_screen_height;
    t->screen_bits = sgn_screen_bits;
    t->fb_pages = sgn_fb_pages;
    t->display_page = sgn_display_page;
    t->set_display_page = sgn_set_display_page;
    t->write_page = sgn_write_page;
    t->set_write_page = sgn_set_write_page;
    t->fb_visible = sgn_fb_visible;
    t->set_fb_visible = sgn_set_fb_visible;
    t->text_visible = sgn_text_visible;
    t->set_text_visible = sgn_set_text_visible;
    t->wait_frames = sgn_wait_frames;
    t->frame_count = sgn_frame_count;
    t->milliseconds = sgn_milliseconds;
    t->clear_color = sgn_clear_color;
    t->draw_line = sgn_draw_line;
    t->draw_rect = sgn_draw_rect;
    t->draw_fill_rect = sgn_draw_fill_rect;
    t->draw_triangle = sgn_draw_triangle;
    t->draw_fill_triangle = sgn_draw_fill_triangle;
    t->palette_get = sgn_palette_get;
    t->palette_set = sgn_palette_set;
    t->lowres_ready = sgn_lowres_ready;
    t->lowres_planes = sgn_lowres_planes;
    t->lowres_palettes = sgn_lowres_palettes;
    t->lowres_tiles = sgn_lowres_tiles;
    t->lowres_pattern_get = sgn_lowres_pattern_get;
    t->lowres_pattern_set = sgn_lowres_pattern_set;
    t->lowres_map_get = sgn_lowres_map_get;
    t->lowres_map_set = sgn_lowres_map_set;
    t->lowres_palette_get = sgn_lowres_palette_get;
    t->lowres_palette_set = sgn_lowres_palette_set;
    t->lowres_scroll = sgn_lowres_scroll;
    t->lowres_show = sgn_lowres_show;
    t->lowres_obj_show = sgn_lowres_obj_show;
    t->lowres_commit = sgn_lowres_commit;
    t->lowres_m7_active = sgn_lowres_m7_active;
    t->lowres_m7_set_affine = sgn_lowres_m7_set_affine;
    t->lowres_m7_set_matrix = sgn_lowres_m7_set_matrix;
    t->lowres_m7_set_line = sgn_lowres_m7_set_line;
    t->lowres_m7_clear = sgn_lowres_m7_clear;
    t->lowres_m7_begin = sgn_lowres_m7_begin;
    t->lowres_m7_commit = sgn_lowres_m7_commit;
    t->lowres_m7_set_over = sgn_lowres_m7_set_over;
    t->lowres_m7_get_over = sgn_lowres_m7_get_over;
    t->lowres_m7_set_plane = sgn_lowres_m7_set_plane;
    t->lowres_m7_get_plane = sgn_lowres_m7_get_plane;
    t->text_rows = sgn_text_rows;
    t->text_clear = sgn_text_clear;
    t->text_put = sgn_text_put;
    t->text_get = sgn_text_get;
    t->text_locate = sgn_text_locate;
    t->text_cursor = sgn_text_cursor;
    t->keyboard_connected = sgn_keyboard_connected;
    t->key_down = sgn_key_down;
    t->pad_info = sgn_pad_info;
    t->mouse_info = sgn_mouse_info;
    t->tablet_info = sgn_tablet_info;
    t->snd_ports = sgn_snd_ports;
    t->snd_open = sgn_snd_open;
    t->snd_note_on = sgn_snd_note_on;
    t->snd_note_off = sgn_snd_note_off;
    t->snd_volume = sgn_snd_volume;
    t->snd_expression = sgn_snd_expression;
    t->snd_adsr = sgn_snd_adsr;
    t->snd_wave = sgn_snd_wave;
    t->snd_bend = sgn_snd_bend;
    t->snd_freq = sgn_snd_freq;
    t->snd_all_off = sgn_snd_all_off;
    t->snd_master = sgn_snd_master;
    t->snd_mode = sgn_snd_mode;
    t->snd_set_mode = sgn_snd_set_mode;
    t->snd_level = sgn_snd_level;
    t->snd_phase = sgn_snd_phase;
    t->seq_play = sgn_seq_play;
    t->seq_stop = sgn_seq_stop;
    t->seq_pause = sgn_seq_pause;
    t->seq_playing = sgn_seq_playing;
    t->seq_paused = sgn_seq_paused;
    t->seq_position = sgn_seq_position;
    t->seq_length = sgn_seq_length;
    t->seq_tempo = sgn_seq_tempo;
    t->seq_sfx = sgn_seq_sfx;
    t->seq_sfx_stop = sgn_seq_sfx_stop;
    t->seq_sfx_playing = sgn_seq_sfx_playing;
    t->seq_reserve = sgn_seq_reserve;
    t->pcm_open = sgn_pcm_open;
    t->pcm_close = sgn_pcm_close;
    t->pcm_play = sgn_pcm_play;
    t->pcm_set_volume = sgn_pcm_set_volume;
    t->pcm_stop = sgn_pcm_stop;
    t->pcm_playing = sgn_pcm_playing;
    t->sock_open = sgn_sock_open;
    t->sock_open_tls = sgn_sock_open_tls;
    t->sock_start_tls = sgn_sock_start_tls;
    t->sock_write = sgn_sock_write;
    t->sock_read = sgn_sock_read;
    t->sock_close = sgn_sock_close;
    t->sock_closed = sgn_sock_closed;
    t->sock_error = sgn_sock_error;
    t->sock_available = sgn_sock_available;
    t->sock_peer = sgn_sock_peer;
    t->name = "sgnano";
    sgx->set_mode(SGX_MODE_TEXT);
    sgx->term_set_attr(c->text_attr);
    return t;
}
