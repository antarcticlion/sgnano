// 圧縮の層（src/archive/）のホストの試しの道具（2026-11-17、scripts/test_archive.py が使う）
//   arctool c FMT LEVEL IN OUT [MEMLIM]   圧縮（FMT = store deflate zlib gzip bzip2 lzma xz）
//   arctool d FMT IN OUT [MEMLIM]         伸張
//   作業場の最大を "peak N" で出す
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "archive/arc.h"
#include "host_arc.h"

static size_t used, peak;
static void *h_alloc(void *u, size_t n) { (void)u; if (getenv("ARC_TRACE")) fprintf(stderr, "alloc %zu\n", n); size_t *p = malloc(n + 16); if (!p) return NULL; p[0] = n; used += n; if (used > peak) peak = used; return (char *)p + 16; }
static void  h_free(void *u, void *p) { (void)u; if (!p) return; size_t *b = (size_t *)((char *)p - 16); used -= b[0]; free(b); }
arc_env_t host_env(size_t lim) { arc_env_t e = { h_alloc, h_free, NULL, NULL, NULL, lim }; return e; }
size_t host_peak(void) { return peak; }

static long f_read(void *u, void *d, size_t n) { const size_t r = fread(d, 1, n, (FILE *)u); return ferror((FILE *)u) ? -1 : (long)r; }
static int  f_write(void *u, const void *s, size_t n) { return fwrite(s, 1, n, (FILE *)u) == n ? 0 : -1; }
static int  f_pread(void *u, uint64_t off, void *d, size_t n) { FILE *f = u; if (fseeko(f, (off_t)off, SEEK_SET)) return -1; return fread(d, 1, n, f) == n ? 0 : -1; }
arc_in_t  host_in(FILE *f) { arc_in_t i = { f_read, f }; return i; }
arc_out_t host_out(FILE *f) { arc_out_t o = { f_write, f }; return o; }
arc_ra_t  host_ra(FILE *f) { fseeko(f, 0, SEEK_END); arc_ra_t r = { f_pread, (uint64_t)ftello(f), f }; return r; }
int host_patch(void *u, uint64_t off, const void *s, size_t n) { FILE *f = u; const off_t cur = ftello(f); if (fseeko(f, (off_t)off, SEEK_SET) || fwrite(s, 1, n, f) != n) return -1; return fseeko(f, cur, SEEK_SET) ? -1 : 0; }

static int fmt_of(const char *s) {
    static const char *n[] = { "store", "deflate", "zlib", "gzip", "bzip2", "lzma", "xz" };
    for (int i = 0; i < 7; i++) if (!strcmp(s, n[i])) return i;
    return -1;
}
int host_archive_main(int argc, char **argv);
int main(int argc, char **argv) {
    if (argc >= 6 && !strcmp(argv[1], "c")) {
        FILE *i = fopen(argv[4], "rb"), *o = fopen(argv[5], "wb");
        if (!i || !o) return 2;
        arc_env_t e = host_env(argc > 6 ? strtoul(argv[6], 0, 0) : 0);
        const int r = arc_compress((arc_fmt_t)fmt_of(argv[2]), atoi(argv[3]), &e, host_in(i), host_out(o));
        fclose(i); fclose(o);
        printf("result %d %s peak %zu\n", r, arc_strerror(r), peak);
        return r ? 1 : 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "d")) {
        FILE *i = fopen(argv[3], "rb"), *o = fopen(argv[4], "wb");
        if (!i || !o) return 2;
        arc_env_t e = host_env(argc > 5 ? strtoul(argv[5], 0, 0) : 0);
        const int r = arc_decompress((arc_fmt_t)fmt_of(argv[2]), &e, host_in(i), host_out(o));
        fclose(i); fclose(o);
        printf("result %d %s peak %zu\n", r, arc_strerror(r), peak);
        return r ? 1 : 0;
    }
    return host_archive_main(argc, argv);
}
