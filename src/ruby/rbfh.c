// Ruby のファイル操作の共通の層（2026-10-16）。rbfh.h を参照。VM に依らない（mruby・ホスト試験で共通）
#include "rbfh.h"
#include "rbpath.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    bool used, rd, wr, app, dirty;
    char path[RBFH_PATH]; // 絶対パス
    uint8_t *buf;         // 中身（本体では PSRAM）
    uint32_t len, cap, pos;
} fh_t;

typedef struct {
    fh_t fh[RBFH_MAX];
    char cwd[RBFH_PATH];
} state_t;

#define RBFH_SLOTS 5u

__attribute__((weak)) int rb_vm_slot(void) {
    return 0;
}

static state_t *S_slots[RBFH_SLOTS];

static unsigned rbfh_slot(void) {
    const int s = rb_vm_slot();
    // cppcheck-suppress [knownConditionTrueFalse,duplicateValueTernary] ; rb_vm_slot は弱いシンボル（0 を返す版）で、本物は別のファイル。cppcheck は弱い版だけを見ている（2026-11-28）
    return ((((s >= 0) && ((unsigned)s < RBFH_SLOTS)) ? (unsigned)s : 0u));
}
#define S (S_slots[rbfh_slot()])

bool rbfh_init(const char *cwd) {
    if ((!S))
        S = rb_big_alloc(sizeof *S);
    if ((!S))
        return false;
    memset(S, 0, sizeof *S);
    snprintf(S->cwd, sizeof S->cwd, "%s", ((cwd && cwd[0]) ? cwd : "A:/"));
    return true;
}

static void release(fh_t *f) {
    if (f->buf)
        rb_big_free(f->buf);
    memset(f, 0, sizeof *f);
}

static rbfs_err_t flush1(fh_t *f) {
    if ((!f->dirty))
        return RBFS_OK;
    const rbfs_err_t e =
        rbfs_write(f->path, (f->buf ? f->buf : (const uint8_t *)""), f->len);
    if ((!e))
        f->dirty = false;
    return e;
}

static void rbfh_finish_slot_ex(int slot_id, bool do_flush) {
    const unsigned sl = ((((slot_id >= 0) && ((unsigned)slot_id < RBFH_SLOTS))
                              ? (unsigned)slot_id
                              : 0u));
    state_t *st = S_slots[sl];
    if ((!st))
        return;
    for (unsigned i = 0; (i < RBFH_MAX); (i++)) {
        fh_t *f = (&st->fh[i]);
        if ((!f->used))
            continue;
        if (do_flush) {
            const rbfs_err_t e = flush1(f);
            if (e)
                printf("[ruby] could not write %s: %s\n", f->path,
                       rbfs_strerror(e));
        }
        release(f);
    }
    S_slots[sl] = NULL;
    rb_big_free(st);
    bool any = false;
    for (unsigned i = 0; (i < RBFH_SLOTS); (i++))
        if (S_slots[i]) {
            any = true;
            break;
        }
    if (((!any) && do_flush))
        rbfs_finish();
}

void rbfh_finish_slot(int slot_id) {
    rbfh_finish_slot_ex(slot_id, true);
}

void rbfh_abandon_slot(int slot_id) {
    rbfh_finish_slot_ex(slot_id, false);
}

void rbfh_finish(void) {
    rbfh_finish_slot(rb_vm_slot());
}

const char *rbfh_cwd(void) {
    return ((S ? S->cwd : "A:/"));
}
bool rbfh_resolve(const char *in, char *abs) {
    return rb_path_resolve(rbfh_cwd(), in, abs, RBFH_PATH);
}

static fh_t *get(int h) {
    return (((((S && (h >= 0)) && (h < (int)RBFH_MAX)) && S->fh[h].used)
                 ? (&S->fh[h])
                 : NULL));
}
bool rbfh_valid(int h) {
    return ((get(h) != NULL));
}
bool rbfh_readable(int h) {
    const fh_t *f = get(h);
    return ((f && f->rd));
}
bool rbfh_writable(int h) {
    const fh_t *f = get(h);
    return ((f && f->wr));
}
uint32_t rbfh_tell(int h) {
    fh_t *f = get(h);
    return ((f ? f->pos : 0));
}
uint32_t rbfh_size(int h) {
    fh_t *f = get(h);
    return ((f ? f->len : 0));
}
const char *rbfh_path(int h) {
    fh_t *f = get(h);
    return ((f ? f->path : ""));
}
const uint8_t *rbfh_data(int h) {
    fh_t *f = get(h);
    return ((f ? f->buf : NULL));
}

static bool grow(fh_t *f, uint32_t need) {
    if ((need <= f->cap))
        return true;
    if ((need > RBFH_FILE_MAX))
        return false;
    uint32_t cap = ((f->cap ? f->cap : 4096u));
    while ((cap < need))
        cap *= 2u;
    if ((cap > RBFH_FILE_MAX))
        cap = RBFH_FILE_MAX;
    uint8_t *nb = rb_big_alloc(cap);
    if ((!nb))
        return false;
    if (f->buf) {
        memcpy(nb, f->buf, f->len);
        rb_big_free(f->buf);
    }
    f->buf = nb;
    f->cap = cap;
    return true;
}

int rbfh_open(const char *path, int flags, rbfs_err_t *err) {
    rbfs_err_t e = RBFS_OK;
    char abs[RBFH_PATH];
    if ((!S)) {
        e = RBFS_ENOMEM;
        goto fail;
    }
    if ((!rbfh_resolve(path, abs))) {
        e = RBFS_EINVAL;
        goto fail;
    }
    int h = -1;
    for (unsigned i = 0; (i < RBFH_MAX); (i++))
        if ((!S->fh[i].used)) {
            h = (int)i;
            break;
        }
    if ((h < 0)) {
        e = RBFS_ENOMEM;
        goto fail;
    }
    rbfs_st_t st;
    e = rbfs_stat_ex(abs, (&st));
    const bool dir = st.is_dir;
    const uint32_t size = st.size;
    if (((e == RBFS_OK) && dir)) {
        e = RBFS_EISDIR;
        goto fail;
    }
    if ((((e == RBFS_OK) && (flags & RBFH_WR)) && (st.attr & 0x01u))) {
        e = RBFS_EACCES;
        goto fail;
    } // 読み出し専用（CRuby と同じく開くときに断る）
    if (((e != RBFS_OK) && (e != RBFS_ENOENT)))
        goto fail;
    const bool exists = ((e == RBFS_OK));
    if (((!exists) && (!(flags & RBFH_CREAT)))) {
        e = RBFS_ENOENT;
        goto fail;
    }
    if (((exists && (flags & RBFH_CREAT)) && (flags & RBFH_EXCL))) {
        e = RBFS_EEXIST;
        goto fail;
    }
    if (((flags & RBFH_WR) && (!rbfs_writable(abs)))) {
        e = RBFS_EROFS;
        goto fail;
    }
    if ((exists && (size > RBFH_FILE_MAX))) {
        e = RBFS_ENOMEM;
        goto fail;
    }
    fh_t *f = (&S->fh[h]);
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", abs);
    f->rd = (((flags & RBFH_RD) != 0));
    f->wr = (((flags & RBFH_WR) != 0));
    f->app = (((flags & RBFH_APPEND) != 0));
    if ((exists &&
         (!(flags & RBFH_TRUNC)))) { // 中身を読む（切り詰めるなら空から）
        if ((!grow(f, (size ? size : 1u)))) {
            release(f);
            e = RBFS_ENOMEM;
            goto fail;
        }
        uint32_t got = 0;
        e = rbfs_read(abs, f->buf, size, (&got));
        if (e) {
            release(f);
            goto fail;
        }
        f->len = got;
    }
    if (((!exists) || (flags & RBFH_TRUNC)))
        f->dirty =
            (((flags & RBFH_WR) != 0)); // 作る・空にする: 閉じるときに書く
    if (f->app)
        f->pos = f->len;
    f->used = true;
    if (err)
        *err = RBFS_OK;
    return h;
fail:
    if (err)
        *err = e;
    return -1;
}

rbfs_err_t rbfh_close(int h) {
    fh_t *f = get(h);
    if ((!f))
        return RBFS_EINVAL;
    const rbfs_err_t e = flush1(f);
    release(f);
    return e;
}

rbfs_err_t rbfh_flush(int h) {
    fh_t *f = get(h);
    return ((f ? flush1(f) : RBFS_EINVAL));
}

int32_t rbfh_read(int h, void *dst, uint32_t n) {
    fh_t *f = get(h);
    if ((!f))
        return (-(int32_t)RBFS_EINVAL);
    if ((!f->rd))
        return (-(int32_t)RBFS_EACCES);
    if ((f->pos >= f->len))
        return 0;
    if ((n > (f->len - f->pos)))
        n = ((f->len - f->pos));
    memcpy(dst, (f->buf + f->pos), n);
    f->pos += n;
    return (int32_t)n;
}

int32_t rbfh_write(int h, const void *src, uint32_t n) {
    fh_t *f = get(h);
    if ((!f))
        return (-(int32_t)RBFS_EINVAL);
    if ((!f->wr))
        return (-(int32_t)RBFS_EACCES);
    if (f->app)
        f->pos = f->len;
    if ((!grow(f, (f->pos + n))))
        return (-(int32_t)RBFS_ENOMEM);
    if ((f->pos > f->len))
        memset((f->buf + f->len), 0,
               (f->pos - f->len)); // 終わりより先へ seek していたら 0 で埋める
    memcpy((f->buf + f->pos), src, n);
    f->pos += n;
    if ((f->pos > f->len))
        f->len = f->pos;
    f->dirty = true;
    return (int32_t)n;
}

int64_t rbfh_seek(int h, int64_t off, int whence) {
    fh_t *f = get(h);
    if ((!f))
        return (-(int64_t)RBFS_EINVAL);
    const int64_t base =
        (((whence == 1) ? (int64_t)f->pos
                        : ((whence == 2) ? (int64_t)f->len : 0)));
    const int64_t p = ((base + off));
    if (((p < 0) || (p > (int64_t)RBFH_FILE_MAX)))
        return (-(int64_t)RBFS_EINVAL);
    f->pos = (uint32_t)p;
    return p;
}

// ---- パスの操作 ----
rbfs_err_t rbfh_stat(const char *path, bool *is_dir, uint32_t *size) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    return rbfs_stat(abs, is_dir, size);
}

rbfs_err_t rbfh_stat_ex(const char *path, rbfs_st_t *st) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    return rbfs_stat_ex(abs, st);
}

rbfs_err_t rbfh_set_attr(const char *path, uint8_t attr) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    for (
        unsigned i = 0; (S && (i < RBFH_MAX));
        (i++)) // 開いているファイルの中身は閉じるときに書き戻すので、先に書き出しておく
        if (((S->fh[i].used && S->fh[i].dirty) &&
             (!strcmp(S->fh[i].path, abs)))) {
            const rbfs_err_t e = rbfh_flush((int)i);
            if (e)
                return e;
        }
    return rbfs_set_attr(abs, attr);
}

rbfs_err_t rbfh_delete(const char *path, bool want_dir) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (e)
        return e;
    if ((want_dir && (!dir)))
        return RBFS_ENOTDIR;
    if (((!want_dir) && dir))
        return RBFS_EISDIR;
    return rbfs_delete(abs);
}

rbfs_err_t rbfh_mkdir(const char *path) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    return rbfs_mkdir(abs);
}

rbfs_err_t rbfh_rename(const char *from, const char *to) {
    char a[RBFH_PATH], b[RBFH_PATH];
    if (((!rbfh_resolve(from, a)) || (!rbfh_resolve(to, b))))
        return RBFS_EINVAL;
    if ((rb_path_drive(a) != rb_path_drive(b)))
        return RBFS_ENOTSUP; // ドライブをまたぐのは読み書きで
    return rbfs_rename(a, b);
}

rbfs_err_t rbfh_list(const char *path, rbfs_entry_fn fn, void *user) {
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        return RBFS_EINVAL;
    bool dir = true;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && (!dir)))
        e = RBFS_ENOTDIR;
    if (e)
        return e;
    return rbfs_list(abs, fn, user);
}

rbfs_err_t rbfh_chdir(const char *path) {
    char abs[RBFH_PATH];
    if (((!S) || (!rbfh_resolve(path, abs))))
        return RBFS_EINVAL;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && (!dir)))
        e = RBFS_ENOTDIR;
    if (e)
        return e;
    snprintf(S->cwd, sizeof S->cwd, "%s", abs);
    return RBFS_OK;
}
