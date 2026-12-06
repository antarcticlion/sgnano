// 書庫の試し（2026-11-17）: ファームと同じ arc_walk / arc_create をホストのファイルで
//   arctool list ARCHIVE                     項目を "name<TAB>size<TAB>d|f<TAB>mtime<TAB>crc" で
//   arctool x ARCHIVE OUTDIR                 全部を展開する
//   arctool create KIND METHOD LEVEL PASS OUT PATH...
//        KIND = zip / 7z / tar、METHOD = store deflate bzip2 lzma（zip）・store gzip bzip2 xz lzma（tar）、PASS = 0（patch）か 2（2 回とおし）
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <utime.h>
#include "host_arc.h"

typedef struct { const char *out; FILE *f; int files, dirs; } xs_t;
static void mkparents(const char *p) {
    char b[4096]; snprintf(b, sizeof b, "%s", p);
    for (char *q = b + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(b, 0755); *q = '/'; }
}
static int x_entry(void *u, const arc_entry_t *e, arc_out_t *o) {
    xs_t *s = u;
    if (s->out == NULL) { printf("%s\t%llu\t%c\t%u\t%08x\n", e->name, (unsigned long long)e->size, e->is_dir ? 'd' : 'f', e->mtime, e->crc); return 0; }
    if (strstr(e->name, "..")) return 0;
    char p[4096]; snprintf(p, sizeof p, "%s/%s", s->out, e->name);
    mkparents(p);
    if (e->is_dir) { mkdir(p, 0755); s->dirs++; return 0; }
    s->f = fopen(p, "wb");
    if (!s->f) return ARC_EIO;
    *o = host_out(s->f);
    return 0;
}
static int x_end(void *u, const arc_entry_t *e) {
    xs_t *s = u;
    if (s->f) { fclose(s->f); s->f = NULL; s->files++; }
    if (s->out && e->mtime) { char p[4096]; snprintf(p, sizeof p, "%s/%s", s->out, e->name); struct utimbuf t = { e->mtime, e->mtime }; utime(p, &t); }
    return 0;
}

// 作るときの項目の並び（PATH ごとに、そのフォルダの名前から下を順に）
typedef struct { char path[4096], name[ARC_NAME_MAX]; bool dir; } item_t;
static item_t *items; static int n_items, cap_items;
static void add_item(const char *path, const char *name, bool dir) {
    if (n_items == cap_items) { cap_items = cap_items ? cap_items * 2 : 256; items = realloc(items, (size_t)cap_items * sizeof *items); }
    snprintf(items[n_items].path, sizeof items[n_items].path, "%s", path);
    snprintf(items[n_items].name, sizeof items[n_items].name, "%s", name);
    items[n_items++].dir = dir;
}
static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void walk(const char *path, const char *name) {
    struct stat st;
    if (stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) { add_item(path, name, false); return; }
    add_item(path, name, true);
    DIR *d = opendir(path);
    if (!d) return;
    char *names[4096]; int n = 0;
    for (struct dirent *de; (de = readdir(d)) && n < 4096;) if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) names[n++] = strdup(de->d_name);
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], cmp_names);
    for (int i = 0; i < n; i++) {
        char p[4096], m[ARC_NAME_MAX];
        snprintf(p, sizeof p, "%s/%s", path, names[i]); snprintf(m, sizeof m, "%s/%s", name, names[i]);
        walk(p, m); free(names[i]);
    }
}
typedef struct { int i; FILE *f; } nx_t;
static int c_next(void *u, arc_entry_t *e, arc_in_t *d) {
    nx_t *s = u;
    if (s->f) { fclose(s->f); s->f = NULL; }
    if (s->i >= n_items) return 0;
    const item_t *it = &items[s->i++];
    struct stat st; stat(it->path, &st);
    snprintf(e->name, sizeof e->name, "%s", it->name);
    e->is_dir = it->dir; e->size = it->dir ? 0 : (uint64_t)st.st_size; e->mtime = (uint32_t)st.st_mtime;
    e->attr = (st.st_mode & 0200) ? 0 : 1;
    if (!it->dir) { s->f = fopen(it->path, "rb"); if (!s->f) return ARC_EIO; *d = host_in(s->f); }
    return 1;
}
typedef struct { uint64_t n; } cnt_t;
static int cnt_write(void *u, const void *s, size_t n) { (void)s; ((cnt_t *)u)->n += n; return 0; }

int host_archive_main(int argc, char **argv) {
    if (argc >= 3 && (!strcmp(argv[1], "list") || !strcmp(argv[1], "x"))) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 2;
        arc_env_t env = host_env(getenv("ARC_MEMLIM") ? strtoul(getenv("ARC_MEMLIM"), 0, 0) : 0);
        env.tz_offset = 9 * 3600;
        xs_t s = { argc >= 4 && !strcmp(argv[1], "x") ? argv[3] : NULL, NULL, 0, 0 };
        const int r = arc_walk(&env, host_ra(f), argv[2], x_entry, x_end, &s);
        fclose(f);
        if (s.f) fclose(s.f);
        fprintf(stderr, "result %d %s files %d dirs %d peak %zu\n", r, arc_strerror(r), s.files, s.dirs, host_peak());
        return r ? 1 : 0;
    }
    if (argc >= 8 && !strcmp(argv[1], "create")) {
        const int kind = !strcmp(argv[2], "zip") ? ARC_KIND_ZIP : !strcmp(argv[2], "7z") ? ARC_KIND_7Z : ARC_KIND_TAR;
        static const char *mn[] = { "store", "deflate", "zlib", "gzip", "bzip2", "lzma", "xz" };
        int method = 0;
        for (int i = 0; i < 7; i++) if (!strcmp(argv[3], mn[i])) method = i;
        const int level = atoi(argv[4]), pass = atoi(argv[5]);
        for (int i = 7; i < argc; i++) {
            char nm[ARC_NAME_MAX]; const char *b = strrchr(argv[i], '/');
            snprintf(nm, sizeof nm, "%s", b && b[1] ? b + 1 : argv[i]);
            walk(argv[i], nm);
        }
        arc_env_t env = host_env(getenv("ARC_MEMLIM") ? strtoul(getenv("ARC_MEMLIM"), 0, 0) : 0);
        env.tz_offset = 9 * 3600;
        FILE *o = fopen(argv[6], "w+b");
        if (!o) return 2;
        arc_memo_t memo; memset(&memo, 0, sizeof memo);
        int r;
        if (pass == 2) {
            cnt_t c = { 0 }; nx_t s = { 0, NULL };
            memo.pass = 1;
            r = arc_create(&env, kind, (arc_fmt_t)method, level, (arc_out_t){ cnt_write, &c }, NULL, c_next, &s, &memo);
            if (s.f) fclose(s.f);
            fprintf(stderr, "pass1 %d size %llu\n", r, (unsigned long long)c.n);
            if (!r) { nx_t s2 = { 0, NULL }; memo.pass = 2; r = arc_create(&env, kind, (arc_fmt_t)method, level, host_out(o), NULL, c_next, &s2, &memo); if (s2.f) fclose(s2.f); }
            arc_memo_free(&memo);
        } else {
            nx_t s = { 0, NULL };
            r = arc_create(&env, kind, (arc_fmt_t)method, level, host_out(o), host_patch, c_next, &s, &memo);
            if (s.f) fclose(s.f);
        }
        fclose(o);
        fprintf(stderr, "result %d %s items %d peak %zu\n", r, arc_strerror(r), n_items, host_peak());
        return r ? 1 : 0;
    }
    fprintf(stderr, "usage: see scripts/host_arc/archive.c\n");
    return 2;
}
