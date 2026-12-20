// シェルへ渡す関数の表（2026-12-19）。ふつうのファームで SGX が渡す表のうち、
// シェルが使うものだけを埋める。画面のものは「テキストだけの画面がある」と答
// える
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include "app/rtc.h"
#include "input/ansikey.h"
#include "input/keycode.h"
#include "archive/arcfw.h"
#include "filer/filer.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "ruby/rbfh.h"
#include "ruby/rbfs.h"
#include "ruby/rbmach.h"
#include "ruby/rbrun.h"
#include "sgx/cpu_guess.h"
#include "sgx_api.h"

// ---- 時計・キー（rbm_*・rb_* は mruby の名前。シェルとファイル層が呼ぶ）----
uint32_t rbm_ms(void) {
    return (uint32_t)(mb_now_us() / 1000u);
}
uint64_t rbm_utc_us(void) {
    const uint64_t t = rtc_utc_us();
    return ((t ? t : rtc_build_utc_us()));
}
bool rbm_clock_set(void) {
    return rtc_valid();
}
static bool shift_now;
int rbm_key(bool wait) {
    for (;;) {
        int rich = 0;
        const int k = ansikey_read2((&rich));
        if ((k >= 0)) {
            shift_now = ((((rich & KEY_MOD_SHIFT) != 0) && (k >= 0x80)));
            return ((k | SGX_KEY_UART));
        }
        if ((!wait))
            return -1;
        (void)mb_sleep_us(5000);
    }
}
bool rbm_key_down(int k) {
    return (((k == SGX_KEY_SHIFT) && shift_now));
}
void rbm_key_clear(void) {
    con_key_clear();
}

static uint64_t a_us(void) {
    return mb_now_us();
}
static void a_sleep(uint32_t us) {
    (void)mb_sleep_us(us);
}
static void a_log(const char *s, unsigned n) {
    (void)s, (void)n; // シェルの画面の写しは、もう相手の端末にある
}
static int a_mode(void) {
    return SGX_MODE_TEXT;
}
static const char *a_set_mode(int m) {
    (void)m;
    return NULL;
}
static bool a_visible(void) {
    return true;
}
static void a_set_visible(bool v) {
    (void)v;
}
static const char *a_dir(void) {
    return "S:/";
}

// ---- メモリ・サブタスク（SMP 排他）: シェルが終わったら残りをまとめて返す ----
#define OWN_MAX 16u
#define API_TASKS_MAX 8u
typedef struct {
    bool used;
    mb_task_t tcb;
    void *stack;
    bool sram;
    void (*fn)(void *);
    void *arg;
} api_task_t;
static mb_mutex_t api_mx;
static bool api_mx_ready;
static void *own[OWN_MAX];
static api_task_t api_tasks[API_TASKS_MAX];

void api_init(void) {
    mb_mutex_init((&api_mx), "sh_api");
    api_mx_ready = true;
}
static void alock(void) {
    if (api_mx_ready)
        mb_mutex_lock_always((&api_mx));
}
static void aunlock(void) {
    if (api_mx_ready)
        (void)mb_mutex_unlock((&api_mx));
}

static void *a_alloc(uint32_t n, uint32_t al) {
    void *p = pmem_alloc(n, al, VMEM_PLANE, "shell");
    if ((!p))
        return NULL;
    alock();
    for (unsigned i = 0; (i < OWN_MAX); (i++))
        if ((!own[i])) {
            own[i] = p;
            aunlock();
            return p;
        }
    aunlock();
    (void)pmem_free(p);
    return NULL;
}
static void a_free(void *p) {
    if ((!p))
        return;
    alock();
    for (unsigned i = 0; (i < OWN_MAX); (i++))
        if ((own[i] == p)) {
            own[i] = NULL;
            aunlock();
            (void)pmem_free(p);
            return;
        }
    aunlock();
}
static void api_tasks_reap_locked(void) {
    for (unsigned i = 0; (i < API_TASKS_MAX); (i++)) {
        if ((api_tasks[i].used && (api_tasks[i].tcb.state == MB_T_DEAD))) {
            void *st = api_tasks[i].stack;
            const bool sr = api_tasks[i].sram;
            api_tasks[i].used = false;
            api_tasks[i].stack = NULL;
            if (st) {
                if (sr)
                    (void)vmem_free(st);
                else
                    (void)pmem_free(st);
            }
        }
    }
}
static void api_task_tramp(void *arg) {
    api_task_t *t = arg;
    t->fn(t->arg);
    mb_task_exit();
}
static sgx_task_t *a_task_create(void (*fn)(void *), void *arg,
                                 uint32_t stack_bytes, unsigned prio,
                                 bool sram_stack, const char *name) {
    if ((!fn))
        return NULL;
    if ((stack_bytes < 4096u))
        stack_bytes = 4096u;
    if ((stack_bytes > (256u * 1024u)))
        return NULL;
    alock();
    api_tasks_reap_locked();
    api_task_t *t = NULL;
    for (unsigned i = 0; (i < API_TASKS_MAX); (i++)) {
        if ((!api_tasks[i].used)) {
            t = (&api_tasks[i]);
            memset(t, 0, sizeof *t);
            t->used = true;
            break;
        }
    }
    aunlock();
    if ((!t))
        return NULL;
    void *st = (sram_stack ? vmem_alloc(stack_bytes, 8u, VMEM_PLANE, "sh task")
                           : pmem_alloc(stack_bytes, 8u, VMEM_HEAP_HIGH,
                                        "sh task"));
    if ((!st)) {
        alock();
        t->used = false;
        aunlock();
        return NULL;
    }
    t->stack = st;
    t->sram = sram_stack;
    t->fn = fn;
    t->arg = arg;
    const uint32_t p =
        ((prio == 0u) ? 20u : ((prio == 1u) ? 22u : ((prio == 2u) ? 24u : 26u)));
    if ((mb_task_create((&t->tcb), (name ? name : "sh_task"), api_task_tramp, t,
                        st, stack_bytes, p) != MB_OK)) {
        if (sram_stack)
            (void)vmem_free(st);
        else
            (void)pmem_free(st);
        alock();
        t->used = false;
        aunlock();
        return NULL;
    }
    return (sgx_task_t *)t;
}
static void a_task_exit(void) {
    mb_task_exit();
}
void api_free_all(void);
void api_free_all(void) {
    alock();
    api_tasks_reap_locked();
    aunlock();
    for (unsigned i = 0; (i < OWN_MAX); (i++))
        a_free(own[i]);
}
static uint32_t a_largest(void) {
    return (uint32_t)pmem_free_largest();
}

// ---- ファイル ----
static int a_stat(const char *path, sgx_stat_t *st) {
    rbfs_st_t r;
    const rbfs_err_t e = rbfs_stat_ex(path, (&r));
    if (e)
        return (int)e;
    *st = (sgx_stat_t){.is_dir = r.is_dir,
                       .attr = r.attr,
                       .size = r.size,
                       .mtime = r.mtime,
                       .ctime = r.ctime,
                       .atime = r.atime};
    return 0;
}
typedef struct {
    sgx_dirent_fn fn;
    void *user;
} list_t;
static void list_cb(const rbfs_entry_t *e, void *user) {
    const list_t *l = user;
    const sgx_dirent_t d = {.name = e->name,
                            .name_len = e->name_len,
                            .is_dir = e->is_dir,
                            .attr = e->attr,
                            .size = e->size,
                            .mtime = e->mtime};
    l->fn((&d), l->user);
}
static int a_list(const char *dir, sgx_dirent_fn fn, void *user) {
    list_t l = {fn, user};
    return (int)rbfs_list_ex(dir, list_cb, (&l), NULL);
}
static int a_read(const char *path, void *dst, uint32_t max, uint32_t *got) {
    rbfs_st_t st;
    uint32_t g = 0;
    rbfs_err_t e = rbfs_stat_ex(path, (&st));
    if ((e == RBFS_OK))
        e = ((st.is_dir ? RBFS_EISDIR
                       : rbfs_read(path, dst,
                                   ((st.size < max) ? st.size : max), (&g))));
    if (got)
        *got = g;
    return (int)e;
}
static int a_write(const char *path, const void *src, uint32_t n) {
    return (int)rbfs_write(path, src, n);
}
static int a_remove(const char *p) {
    return (int)rbfs_delete(p);
}
static int a_mkdir(const char *p) {
    return (int)rbfs_mkdir(p);
}
static int a_rename(const char *a, const char *b) {
    return (int)rbfs_rename(a, b);
}
static bool a_writable(const char *p) {
    return rbfs_writable(p);
}
static int a_create(const char *path, uint32_t size) {
    (void)path, (void)size;
    return SGX_EROFS; // S: には大きさを決めて作れない（ふつうのファームと同じ）
}
static sgx_file_t *a_ra_open(const char *path, int *err) {
    rbfs_ra_t *h = pmem_alloc(sizeof *h, 8, VMEM_PLANE, "open file");
    if ((!h)) {
        *err = SGX_ENOMEM;
        return NULL;
    }
    memset(h, 0, sizeof *h);
    *err = (int)rbfs_ra_open(path, h);
    if ((*err)) {
        (void)pmem_free(h);
        return NULL;
    }
    return (sgx_file_t *)h;
}
static int a_ra_read(sgx_file_t *f, uint32_t off, void *d, uint32_t n) {
    return (int)rbfs_ra_read((rbfs_ra_t *)f, off, d, n);
}
static int a_ra_write(sgx_file_t *f, uint32_t off, const void *s, uint32_t n) {
    return (int)rbfs_ra_write((rbfs_ra_t *)f, off, s, n);
}
static void a_ra_close(sgx_file_t *f) {
    rbfs_ra_close((rbfs_ra_t *)f);
    (void)pmem_free(f);
}
static const char *a_strerror(int e) {
    return rbfs_strerror((rbfs_err_t)e);
}
static unsigned a_drives(sgx_drive_t *out, unsigned max) {
    if ((!max))
        return 0;
    unsigned n = 0;
    for (char c = 'A'; (c <= 'Z') && (n < max); c++) {
        filer_drive_t d;
        if (!filer_drive_lookup(c, &d))
            continue;
        out[n++] = (sgx_drive_t){c, (uint8_t)d.type, d.ready};
    }
    return n;
}

static int sh_arc_err(int r) {
    switch (r) {
    case ARC_OK: return 0;
    case ARC_EINVAL: return -SGX_EINVAL;
    case ARC_ENOMEM: return -SGX_ENOMEM;
    case ARC_EDATA: return -SGX_EDATA;
    case ARC_ECANCEL: return -SGX_ECANCELED;
    case ARC_EUNSUP: return -SGX_ENOTSUP;
    case ARC_ENOENT: return -SGX_ENOENT;
    default: return -SGX_EIO;
    }
}
typedef struct { const sgx_arc_cb_t *cb; } sh_arc_tick_t;
static bool sh_arc_tick_cb(void *u, uint64_t in, uint64_t out, const char *name) {
    const sh_arc_tick_t *t = (const sh_arc_tick_t *)u;
    if (rb_stop_requested())
        return false;
    return ((!(t->cb && t->cb->tick)) || t->cb->tick(t->cb->user, in, out, name));
}
static int a_arc_mem(unsigned op, unsigned fmt, int level, const void *src,
                     uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    if ((((fmt >= ARC_FMT_COUNT) || ((!src) && n)) || ((!dst) && cap)))
        return -SGX_EINVAL;
    return sh_arc_err(arcfw_mem((op == SGX_ARC_COMPRESS), (arc_fmt_t)fmt, level,
                                src, n, dst, cap, out_n));
}
static int a_arc_file(unsigned op, unsigned fmt, int level, const char *in,
                      const char *out, const sgx_arc_cb_t *cb) {
    if (!in || !out)
        return -SGX_EINVAL;
    if ((op == SGX_ARC_COMPRESS) && (fmt >= ARC_FMT_COUNT))
        return -SGX_EINVAL;
    if (!rbfs_writable(out))
        return -SGX_EROFS;
    sh_arc_tick_t t = {cb};
    return sh_arc_err(arcfw_file((op == SGX_ARC_COMPRESS),
                                 ((fmt == SGX_ARC_AUTO) ? -1 : (int)fmt), level,
                                 in, out, sh_arc_tick_cb, &t));
}
typedef struct { sgx_arc_entry_t *v; unsigned max, n; } sh_arc_list_t;
static int sh_arc_list_cb(void *u, const arcfw_entry_t *e) {
    sh_arc_list_t *l = (sh_arc_list_t *)u;
    if (l->n < l->max) {
        sgx_arc_entry_t *x = &l->v[l->n];
        memcpy(x->name, e->name, sizeof x->name);
        x->size = e->size; x->csize = e->csize; x->mtime = e->mtime;
        x->crc = e->crc; x->method = e->method;
        x->attr = (uint8_t)(e->attr | (e->is_dir ? SGX_ATTR_DIR : 0u));
        x->is_dir = e->is_dir; x->truncated = e->truncated;
    }
    l->n++;
    return rb_stop_requested() ? ARC_ECANCEL : 0;
}
static int a_arc_list(const char *archive, sgx_arc_entry_t *ents, unsigned max,
                      unsigned *total) {
    if (!archive || (!ents && max))
        return -SGX_EINVAL;
    sh_arc_list_t l = {ents, max, 0};
    const int r = arcfw_list(archive, sh_arc_list_cb, &l);
    if (total)
        *total = l.n;
    return sh_arc_err(r);
}
static int a_arc_extract(const char *archive, const char *dest,
                         const char *only, unsigned flags,
                         const sgx_arc_cb_t *cb, unsigned *files) {
    if (!archive || !dest)
        return -SGX_EINVAL;
    if (!rbfs_writable(dest))
        return -SGX_EROFS;
    sh_arc_tick_t t = {cb};
    return sh_arc_err(arcfw_extract(archive, dest, (only && *only) ? only : NULL,
                                    (flags & SGX_ARC_X_FLAT) ? ARCFW_X_FLAT : 0u,
                                    sh_arc_tick_cb, &t, files));
}
static int a_arc_create(const char *archive, unsigned kind, unsigned method,
                        int level, const char *const *paths, unsigned n,
                        const sgx_arc_cb_t *cb, unsigned *items) {
    if (!archive || !paths || !n || n > 256u)
        return -SGX_EINVAL;
    int k = (int)kind;
    arc_fmt_t m = (arc_fmt_t)method;
    if (kind == SGX_ARC_AUTO) {
        if (!arcfw_kind_of(archive, &k, &m))
            return -SGX_EINVAL;
        if (method != SGX_ARC_AUTO && k == ARC_KIND_ZIP)
            m = (arc_fmt_t)method;
    } else if (kind == SGX_ARC_ZIP) {
        k = ARC_KIND_ZIP;
    } else if (kind == SGX_ARC_7Z) {
        k = ARC_KIND_7Z;
    } else if (kind == SGX_ARC_TAR) {
        k = ARC_KIND_TAR;
    } else {
        return -SGX_EINVAL;
    }
    if (k == ARC_KIND_7Z)
        m = ARC_LZMA;
    if (m >= ARC_FMT_COUNT)
        return -SGX_EINVAL;
    if (!rbfs_writable(archive))
        return -SGX_EROFS;
    sh_arc_tick_t t = {cb};
    return sh_arc_err(arcfw_create(archive, k, m, level, paths, n,
                                   sh_arc_tick_cb, &t, items));
}
static const char *a_arc_why(void) {
    return arcfw_last_why();
}

static int a_cpu_guess(const void *d, uint32_t n) {
    return cpu_guess_binary(d, n);
}

const sgx_api_t sgcore_api = {
    .abi_major = SGX_ABI_MAJOR,
    .abi_minor = SGX_ABI_MINOR,
    .size = sizeof(sgx_api_t),
    .ms = rbm_ms,
    .us = a_us,
    .utc_us = rbm_utc_us,
    .clock_set = rbm_clock_set,
    .sleep_us = a_sleep,
    .log = a_log,
    .stop_requested = rb_stop_requested,
    .program_dir = a_dir,
    .key = rbm_key,
    .key_down = rbm_key_down,
    .key_clear = rbm_key_clear,
    .mode = a_mode,
    .set_mode = a_set_mode,
    .text_visible = a_visible,
    .set_text_visible = a_set_visible,
    .psram_alloc = a_alloc,
    .psram_free = a_free,
    .psram_largest = a_largest,
    .stat = a_stat,
    .list = a_list,
    .read_file = a_read,
    .write_file = a_write,
    .remove = a_remove,
    .mkdir = a_mkdir,
    .rename = a_rename,
    .writable = a_writable,
    .create_file = a_create,
    .ra_open = a_ra_open,
    .ra_read = a_ra_read,
    .ra_write = a_ra_write,
    .ra_close = a_ra_close,
    .strerror = a_strerror,
    .drives = a_drives,
    .task_create = a_task_create,
    .task_exit = a_task_exit,
    .arc_mem = a_arc_mem,
    .arc_file = a_arc_file,
    .arc_list = a_arc_list,
    .arc_extract = a_arc_extract,
    .arc_create = a_arc_create,
    .arc_why = a_arc_why,
    .cpu_guess = a_cpu_guess,
};
