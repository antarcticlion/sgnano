// ホスト試験用の sgime_io_t。"S:/..." を root の下に写す。
// 実機では使わない（stdio と POSIX の mkdir を使う）。
#include "sgime_internal.h"

#if SGIME_HOST

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#if defined(_WIN32)
#include <direct.h>
#define host_mkdir_one(p) _mkdir(p)
#else
#define host_mkdir_one(p) mkdir((p), 0777)
#endif

typedef struct {
    char root[512];
} host_ctx_t;

static void host_map(const host_ctx_t *h, const char *path, char *out,
                     size_t cap) {
    const char *p = path;
    if (((((p[0] == 'S') || (p[0] == 's')) && (p[1] == ':')) &&
         ((p[2] == '/') || (p[2] == '\\'))))
        p += 3;
    while ((((*p) == '/') || ((*p) == '\\')))
        p++;
    snprintf(out, cap, "%s/%s", h->root, p);
}

static int host_mkdir_p(const char *path) {
    char tmp[1024];
    size_t n = strlen(path);
    if ((n >= sizeof tmp))
        return -2;
    memcpy(tmp, path, (n + 1));
    for (size_t i = 1; (i < n); (i++)) {
        if ((tmp[i] == '/')) {
            tmp[i] = '\0';
            if (((host_mkdir_one(tmp) != 0) && (errno != EEXIST)))
                return -2;
            tmp[i] = '/';
        }
    }
    if (((host_mkdir_one(tmp) != 0) && (errno != EEXIST)))
        return -2;
    return 0;
}

static int host_mkdir_parent(const char *path) {
    char tmp[1024];
    size_t n = strlen(path);
    if ((n >= sizeof tmp))
        return -2;
    memcpy(tmp, path, (n + 1));
    char *slash = strrchr(tmp, '/');
    if (((!slash) || (slash == tmp)))
        return 0;
    *slash = '\0';
    return host_mkdir_p(tmp);
}

static int host_read(void *ctx, const char *path, void *buf, size_t cap,
                     size_t *size) {
    host_ctx_t *h = (host_ctx_t *)ctx;
    char full[1024];
    host_map(h, path, full, sizeof full);
    FILE *f = fopen(full, "rb");
    if ((!f))
        return -1;
    if ((fseek(f, 0, SEEK_END) != 0)) {
        fclose(f);
        return -2;
    }
    long n = ftell(f);
    if ((n < 0)) {
        fclose(f);
        return -2;
    }
    if (size)
        *size = (size_t)n;
    if (((!buf) || (cap == 0))) {
        fclose(f);
        return 0;
    }
    if (((size_t)n > cap)) {
        fclose(f);
        return 0;
    }
    rewind(f);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    return (((got == (size_t)n) ? 0 : -2));
}

static int host_write(void *ctx, const char *path, const void *buf,
                      size_t size) {
    host_ctx_t *h = (host_ctx_t *)ctx;
    char full[1024];
    host_map(h, path, full, sizeof full);
    if ((host_mkdir_parent(full) != 0))
        return -2;
    FILE *f = fopen(full, "wb");
    if ((!f))
        return -2;
    size_t put = fwrite(buf, 1, size, f);
    if (((fclose(f) != 0) || (put != size)))
        return -2;
    return 0;
}

static int host_mkdir(void *ctx, const char *path) {
    host_ctx_t *h = (host_ctx_t *)ctx;
    char full[1024];
    host_map(h, path, full, sizeof full);
    return host_mkdir_p(full);
}

static int host_at(const host_ctx_t *h, const char *path, const char *mode,
                   uint32_t off, void *rd, const void *wr, uint32_t len) {
    char full[1024];
    host_map(h, path, full, sizeof full);
    FILE *f = fopen(full, mode);
    if ((!f))
        return -2;
    bool ok = ((fseek(f, (long)off, SEEK_SET) == 0));
    if (ok)
        ok = ((((rd) ? fread(rd, 1, len, f) : fwrite(wr, 1, len, f)) == len));
    return ((((fclose(f) == 0) && ok) ? 0 : -2));
}

static int host_read_at(void *ctx, const char *path, uint32_t off, void *buf,
                        uint32_t len) {
    return host_at((const host_ctx_t *)ctx, path, "rb", off, buf, NULL, len);
}

static int host_write_at(void *ctx, const char *path, uint32_t off,
                         const void *buf, uint32_t len) {
    return host_at((const host_ctx_t *)ctx, path, "r+b", off, NULL, buf, len);
}

sgime_io_t *sgime_io_host_open(const char *root) {
    if ((!root))
        root = "host_sd";
    host_ctx_t *h = (host_ctx_t *)calloc(1, sizeof *h);
    sgime_io_t *io = (sgime_io_t *)calloc(1, sizeof *io);
    if (((!h) || (!io))) {
        free(h);
        free(io);
        return NULL;
    }
    snprintf(h->root, sizeof h->root, "%s", root);
    io->read = host_read;
    io->write = host_write;
    io->mkdir = host_mkdir;
    io->read_at = host_read_at;
    io->write_at = host_write_at;
    io->ctx = h;
    return io;
}

void sgime_io_host_dispose(sgime_io_t *io) {
    if ((!io))
        return;
    free(io->ctx);
    free(io);
}

// ---- ホストのファイルを read_at で読む storage ----
typedef struct {
    FILE *f;
    uint64_t size;
    sgime_alloc_t alloc;
} host_storage_t;

static int host_storage_read_at(void *ctx, uint64_t off, void *buf,
                                size_t len) {
    host_storage_t *h = (host_storage_t *)ctx;
    if (((!h) || (!h->f)))
        return -2;
    if (((off > h->size) || (len > (h->size - off))))
        return -1;
    if ((off > 0x7FFFFFFFu))
        return -1;
    if ((fseek(h->f, (long)off, SEEK_SET) != 0))
        return -2;
    if ((len == 0))
        return 0;
    return (((fread(buf, 1, len, h->f) == len) ? 0 : -2));
}

static int host_storage_size(void *ctx, uint64_t *out) {
    host_storage_t *h = (host_storage_t *)ctx;
    if (((!h) || (!out)))
        return -2;
    *out = h->size;
    return 0;
}

sgime_storage_t *sgime_storage_host_open(const char *path,
                                         const sgime_alloc_t *alloc) {
    if ((!path))
        return NULL;
    sgime_alloc_t a;
    if (alloc)
        a = (*alloc);
    else if ((!sgime_default_allocator((&a))))
        return NULL;
    FILE *f = fopen(path, "rb");
    if ((!f))
        return NULL;
    if ((fseek(f, 0, SEEK_END) != 0)) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if ((n < 0)) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    host_storage_t *h = (host_storage_t *)a.alloc(a.ctx, sizeof *h);
    sgime_storage_t *s = (sgime_storage_t *)a.alloc(a.ctx, sizeof *s);
    if (((!h) || (!s))) {
        if (h)
            a.free(a.ctx, h);
        if (s)
            a.free(a.ctx, s);
        fclose(f);
        return NULL;
    }
    memset(h, 0, sizeof *h);
    h->f = f;
    h->size = (uint64_t)n;
    h->alloc = a;
    s->read_at = host_storage_read_at;
    s->size = host_storage_size;
    s->ctx = h;
    return s;
}

void sgime_storage_host_close(sgime_storage_t *storage) {
    if ((!storage))
        return;
    host_storage_t *h = (host_storage_t *)storage->ctx;
    if ((!h))
        return;
    sgime_alloc_t a = h->alloc;
    if (h->f)
        fclose(h->f);
    a.free(a.ctx, h);
    a.free(a.ctx, storage);
}

#else

sgime_io_t *sgime_io_host_open(const char *root) {
    (void)root;
    return NULL;
}

void sgime_io_host_dispose(sgime_io_t *io) {
    (void)io;
}

sgime_storage_t *sgime_storage_host_open(const char *path,
                                         const sgime_alloc_t *alloc) {
    (void)path;
    (void)alloc;
    return NULL;
}

void sgime_storage_host_close(sgime_storage_t *storage) {
    (void)storage;
}

#endif
