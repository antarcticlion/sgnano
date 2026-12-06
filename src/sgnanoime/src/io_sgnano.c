// sgnano の S:（rbfs）を使う sgime_io_t。SGIME_WITH_SGNANO=1 のときだけ組む。
#include "sgime_internal.h"

#ifdef SGIME_WITH_SGNANO

#include "rbfs.h"
#include <stdint.h>

static int sgnano_read(void *ctx, const char *path, void *buf, size_t cap,
                       size_t *size) {
    (void)ctx;
    bool is_dir = false;
    uint32_t sz = 0;
    rbfs_err_t e = rbfs_stat(path, (&is_dir), (&sz));
    if (((e == RBFS_ENOENT) || (e == RBFS_ENODEV)))
        return -1;
    if (((e != RBFS_OK) || is_dir))
        return -2;
    if (size)
        *size = sz;
    if (((!buf) || (cap == 0)))
        return 0;
    if ((sz > cap))
        return 0;
    uint32_t got = 0;
    e = rbfs_read(path, (uint8_t *)buf, sz, (&got));
    return ((((e == RBFS_OK) && (got == sz)) ? 0 : -2));
}

static int sgnano_write(void *ctx, const char *path, const void *buf,
                        size_t size) {
    (void)ctx;
#if SIZE_MAX > 0xFFFFFFFFu
    if ((size > 0xFFFFFFFFu))
        return -2;
#endif
    rbfs_err_t e = rbfs_write(path, (const uint8_t *)buf, (uint32_t)size);
    return (((e == RBFS_OK) ? 0 : -2));
}

static int sgnano_mkdir(void *ctx, const char *path) {
    (void)ctx;
    rbfs_err_t e = rbfs_mkdir(path);
    return ((((e == RBFS_OK) || (e == RBFS_EEXIST)) ? 0 : -2));
}

sgime_io_t *sgime_io_sgnano(void) {
    static sgime_io_t io = {
        .read = sgnano_read,
        .write = sgnano_write,
        .mkdir = sgnano_mkdir,
        .ctx = NULL,
    };
    return (&io);
}

// ---- rbfs のランダム読み出しを sgime_storage_t に写す ----
typedef struct {
    rbfs_ra_t ra;
    uint32_t size;
    sgime_alloc_t alloc;
} sgnano_storage_t;

static int sgnano_storage_read_at(void *ctx, uint64_t off, void *buf,
                                  size_t len) {
    sgnano_storage_t *s = (sgnano_storage_t *)ctx;
    if ((!s))
        return -2;
    if (((off > s->size) || (len > (s->size - off))))
        return -1;
#if SIZE_MAX > 0xFFFFFFFFu
    if (((off > 0xFFFFFFFFu) || (len > 0xFFFFFFFFu)))
        return -1;
#endif
    if ((len == 0))
        return 0;
    return (((rbfs_ra_read((&s->ra), (uint32_t)off, (uint8_t *)buf,
                           (uint32_t)len) == RBFS_OK)
                 ? 0
                 : -2));
}

static int sgnano_storage_size(void *ctx, uint64_t *out) {
    const sgnano_storage_t *s = (const sgnano_storage_t *)ctx;
    if (((!s) || (!out)))
        return -2;
    *out = s->size;
    return 0;
}

sgime_storage_t *sgime_storage_sgnano_open(const char *path,
                                           const sgime_alloc_t *alloc) {
    if (((((!path) || (!alloc)) || (!alloc->alloc)) || (!alloc->free)))
        return NULL;
    sgnano_storage_t *s =
        (sgnano_storage_t *)alloc->alloc(alloc->ctx, sizeof *s);
    if ((!s))
        return NULL;
    memset(s, 0, sizeof *s);
    s->alloc = (*alloc);
    if ((rbfs_ra_open_psram(path, (&s->ra)) != RBFS_OK)) {
        alloc->free(alloc->ctx, s);
        return NULL;
    }
    s->size = s->ra.size;
    sgime_storage_t *st =
        (sgime_storage_t *)alloc->alloc(alloc->ctx, sizeof *st);
    if ((!st)) {
        rbfs_ra_close((&s->ra));
        alloc->free(alloc->ctx, s);
        return NULL;
    }
    st->read_at = sgnano_storage_read_at;
    st->size = sgnano_storage_size;
    st->ctx = s;
    return st;
}

void sgime_storage_sgnano_close(sgime_storage_t *storage) {
    if ((!storage))
        return;
    sgnano_storage_t *s = (sgnano_storage_t *)storage->ctx;
    if ((!s))
        return;
    sgime_alloc_t a = s->alloc;
    rbfs_ra_close((&s->ra));
    a.free(a.ctx, s);
    a.free(a.ctx, storage);
}

#else

sgime_io_t *sgime_io_sgnano(void) {
    return NULL;
}

sgime_storage_t *sgime_storage_sgnano_open(const char *path,
                                           const sgime_alloc_t *alloc) {
    (void)path;
    (void)alloc;
    return NULL;
}

void sgime_storage_sgnano_close(sgime_storage_t *storage) {
    (void)storage;
}

#endif
