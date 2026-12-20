// sgnano SGX シェルユーティリティ共通ヘッダ（2026-12-14）
// SGX 実機と PC ホスト試験（-DSGX_HOST_TEST）の入出力・ファイル・メモリを抽象化する。
#ifndef SGNANO_SHUTIL_H
#define SGNANO_SHUTIL_H

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SGX_HOST_TEST
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#else
#include "sgx_api.h"
#include "../lib/stdin_all.h"
extern const sgx_api_t *sgx;
#endif

#define SU_MAX_BUF (4u * 1024u * 1024u)

typedef struct {
    bool is_dir;
    uint8_t attr;
    uint32_t size;
    uint32_t mtime;
} su_stat_t;

typedef struct {
    char *name;
    bool is_dir;
    uint8_t attr;
    uint32_t size;
    uint32_t mtime;
} su_ent_t;

typedef struct {
    su_ent_t *v;
    uint32_t n;
    uint32_t cap;
    bool fail; // 確保できず欠けた（su_list_dir は false を返す）
} su_list_t;

#ifdef SGX_HOST_TEST
static inline void *su_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static inline void su_free(void *p) { free(p); }
static inline void su_out(const char *s, uint32_t n) {
    if (n) fwrite(s, 1, n, stdout);
}
static inline void su_puts(const char *s) {
    if (s) fputs(s, stdout);
}
static inline void su_err(const char *s) {
    if (s) fputs(s, stderr);
}
static inline bool su_stop(void) { return false; }
static inline bool su_stdout_tty(void) { return isatty(1) != 0; }
static inline uint64_t su_utc_us(void) { return (uint64_t)time(NULL) * 1000000ULL; }
static inline uint32_t su_ms(void) { return (uint32_t)(clock() * 1000 / CLOCKS_PER_SEC); }
static inline void su_sleep_us(uint32_t us) { usleep(us); }
static inline void su_log(const char *s, uint32_t n) {
    if (n) fwrite(s, 1, n, stderr);
}
static inline bool su_stat(const char *path, su_stat_t *st) {
    struct stat sb;
    if (stat(path, &sb) != 0) return false;
    st->is_dir = S_ISDIR(sb.st_mode);
    st->attr = st->is_dir ? 0x10u : 0u;
    st->size = (uint32_t)sb.st_size;
    st->mtime = (uint32_t)sb.st_mtime;
    return true;
}
static inline bool su_write_file(const char *path, const void *data, uint32_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (len == 0u) || (fwrite(data, 1, len, fp) == len);
    fclose(fp);
    return ok;
}
// 好きな位置の読み書き（大きいファイルの写し）。su_ra_create は大きさを決めて作る
typedef FILE su_ra_t;
static inline su_ra_t *su_ra_open(const char *path) { return fopen(path, "r+b"); }
static inline void su_ra_close(su_ra_t *f) { fclose(f); }
static inline bool su_ra_read(su_ra_t *f, uint32_t off, void *d, uint32_t n) {
    return (fseek(f, (long)off, SEEK_SET) == 0) && (fread(d, 1, n, f) == n);
}
static inline bool su_ra_write(su_ra_t *f, uint32_t off, const void *s, uint32_t n) {
    return (fseek(f, (long)off, SEEK_SET) == 0) && (fwrite(s, 1, n, f) == n);
}
static inline bool su_ra_create(const char *path, uint32_t size) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    const bool ok = (ftruncate(fileno(fp), (off_t)size) == 0);
    fclose(fp);
    return ok;
}
static inline bool su_remove(const char *path) {
    if (unlink(path) == 0) return true;
    return rmdir(path) == 0;
}
static inline bool su_mkdir(const char *path) { return mkdir(path, 0755) == 0; }
static inline bool su_rename(const char *a, const char *b) { return rename(a, b) == 0; }
static inline char *su_read_file(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > SU_MAX_BUF) { fclose(fp); return NULL; }
    rewind(fp);
    char *b = (char *)su_alloc((uint32_t)sz + 1u);
    if (!b) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(b, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    b[got] = '\0';
    *out_len = (uint32_t)got;
    return b;
}
static inline int su_stdin_some(void *b, uint32_t n) {
    return (int)fread(b, 1, n, stdin);
}
static inline char *su_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)su_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= SU_MAX_BUF) break;
        if (cap - n < 4096u && cap < SU_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > SU_MAX_BUF) nc = SU_MAX_BUF;
            char *nb = (char *)realloc(b, nc + 1u);
            if (!nb) break;
            b = nb;
            cap = nc;
        }
        size_t got = fread(b + n, 1, cap - n, stdin);
        if (got == 0) break;
        n += (uint32_t)got;
    }
    b[n] = '\0';
    *out_len = n;
    return b;
}
#else
// 確保は SDK の malloc（2026-12-19）。psram_alloc は 1 本のプログラムで 48 個までなので、名前を 1 つずつ
// 取ると一覧が 46 件で黙って切れ、cp -r・rm -r・ls・du が残りを見落とした
static inline void *su_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static inline void su_free(void *p) { free(p); }
static inline void su_out(const char *s, uint32_t n) {
    if (n) sgx->term_write(s, n);
}
static inline void su_puts(const char *s) {
    if (s && s[0]) sgx->term_write(s, (uint32_t)strlen(s));
}
static inline void su_err(const char *s) {
    if (!s || !s[0]) return;
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static inline bool su_stop(void) { return sgx->stop_requested(); }
static inline bool su_stdout_tty(void) {
    return sgx->stdout_is_tty ? sgx->stdout_is_tty() : true;
}
static inline uint64_t su_utc_us(void) { return sgx->utc_us(); }
static inline uint32_t su_ms(void) { return sgx->ms(); }
static inline void su_sleep_us(uint32_t us) { sgx->sleep_us(us); }
static inline void su_log(const char *s, uint32_t n) {
    if (n && sgx->log) sgx->log(s, n);
}
static inline bool su_stat(const char *path, su_stat_t *st) {
    sgx_stat_t s;
    if (sgx->stat(path, &s) != 0) return false;
    st->is_dir = s.is_dir;
    st->attr = s.attr;
    st->size = s.size;
    st->mtime = s.mtime;
    return true;
}
static inline bool su_write_file(const char *path, const void *data, uint32_t len) {
    return sgx->write_file(path, data, len) == 0;
}
// 好きな位置の読み書き（大きいファイルの写し）。su_ra_create は大きさを決めて作る（S: には作れない）
typedef sgx_file_t su_ra_t;
static inline su_ra_t *su_ra_open(const char *path) {
    int e = 0;
    return sgx->ra_open(path, &e);
}
static inline void su_ra_close(su_ra_t *f) { sgx->ra_close(f); }
static inline bool su_ra_read(su_ra_t *f, uint32_t off, void *d, uint32_t n) {
    return sgx->ra_read(f, off, d, n) == 0;
}
static inline bool su_ra_write(su_ra_t *f, uint32_t off, const void *s, uint32_t n) {
    return sgx->ra_write(f, off, s, n) == 0;
}
static inline bool su_ra_create(const char *path, uint32_t size) {
    return sgx->create_file(path, size) == 0;
}
static inline bool su_remove(const char *path) { return sgx->remove(path) == 0; }
static inline bool su_mkdir(const char *path) { return sgx->mkdir(path) == 0; }
static inline bool su_rename(const char *a, const char *b) { return sgx->rename(a, b) == 0; }
// av[0] = 命令の名前。ファームは argv[0] にプログラムの道を自分で足すので、名前は渡さない
// （2026-12-19: 渡していたので、`xargs rm` が「rm」というファイルも消そうとした）
static inline int su_spawn(const char *path, int ac, const char *const *av) {
    return sgx->spawn(path, ((ac > 0) ? (ac - 1) : 0), (av + 1));
}
static inline char *su_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir || st.size > SU_MAX_BUF) return NULL;
    char *b = (char *)su_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u && sgx->read_file(path, b, st.size, &got) != 0) {
        su_free(b);
        return NULL;
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
// 標準入力を少しずつ読む。終わりは 0、つながっていなければ負（2026-12-19、ためずに流す cat 用）
static inline int su_stdin_some(void *b, uint32_t n) {
    return (sgx->stdin_read ? sgx->stdin_read(b, n) : -1);
}
static inline char *su_read_stdin(uint32_t *out_len) {
    return stdin_all(sgx, SU_MAX_BUF, out_len);
}
#endif

static inline void su_list_push(su_list_t *l, const char *name, uint32_t nlen,
                                bool is_dir, uint8_t attr, uint32_t size, uint32_t mtime) {
    if (nlen == 0u || (nlen == 1u && name[0] == '.') ||
        (nlen == 2u && name[0] == '.' && name[1] == '.'))
        return;
    if (l->n >= l->cap) {
        uint32_t nc = l->cap ? l->cap * 2u : 32u;
        su_ent_t *nv = (su_ent_t *)su_alloc(nc * (uint32_t)sizeof(su_ent_t));
        if (!nv) { l->fail = true; return; }
        if (l->n) memcpy(nv, l->v, l->n * sizeof(su_ent_t));
        su_free(l->v);
        l->v = nv;
        l->cap = nc;
    }
    char *nm = (char *)su_alloc(nlen + 1u);
    if (!nm) { l->fail = true; return; }
    memcpy(nm, name, nlen);
    nm[nlen] = '\0';
    l->v[l->n].name = nm;
    l->v[l->n].is_dir = is_dir;
    l->v[l->n].attr = attr;
    l->v[l->n].size = size;
    l->v[l->n].mtime = mtime;
    l->n++;
}

static inline void su_list_free(su_list_t *l) {
    for (uint32_t i = 0; i < l->n; i++) su_free(l->v[i].name);
    su_free(l->v);
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

// dir/name を作る。入りきらなければ false（切れた名前で別のものを触らない）
static inline bool su_join(char *out, size_t cap, const char *dir, const char *name) {
    const size_t dl = strlen(dir);
    const char *sep = ((dl > 0u) && (dir[dl - 1u] == '/')) ? "" : "/";
    const int n = snprintf(out, cap, "%s%s%s", dir, sep, name);
    return (n > 0) && ((size_t)n < cap);
}

#ifdef SGX_HOST_TEST
static inline bool su_list_dir(const char *dir, su_list_t *out) {
    DIR *dp = opendir(dir);
    if (!dp) return false;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[512];
        size_t dl = strlen(dir);
        if (dl > 0 && dir[dl - 1] == '/') snprintf(full, sizeof full, "%s%s", dir, de->d_name);
        else snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        su_stat_t st = {0};
        su_stat(full, &st);
        su_list_push(out, de->d_name, (uint32_t)strlen(de->d_name),
                     st.is_dir, st.attr, st.size, st.mtime);
    }
    closedir(dp);
    if (out->fail) { su_list_free(out); return false; }
    return true;
}
#else
static void su_sgx_list_cb(const sgx_dirent_t *e, void *user) {
    su_list_push((su_list_t *)user, e->name, e->name_len, e->is_dir, e->attr, e->size, e->mtime);
}
static inline bool su_list_dir(const char *dir, su_list_t *out) {
    if (sgx->list(dir, su_sgx_list_cb, out) == 0 && !out->fail) return true;
    su_list_free(out);
    return false;
}
#endif

static inline char *su_read_arg(const char *path, uint32_t *out_len) {
    if (!path || strcmp(path, "-") == 0) return su_read_stdin(out_len);
    return su_read_file(path, out_len);
}

static inline void su_norm_path(const char *in, char *out, uint32_t cap) {
    char drive[4] = "";
    const char *p = in;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') {
        drive[0] = (p[0] >= 'a') ? (char)(p[0] - 32) : p[0];
        drive[1] = ':';
        drive[2] = '\0';
        p += 2;
    }
    bool abs = (*p == '/' || *p == '\\');
    const char *segs[64];
    uint32_t lens[64];
    uint32_t ns = 0;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/' && *p != '\\') p++;
        uint32_t l = (uint32_t)(p - s);
        if (l == 1u && s[0] == '.') continue;
        if (l == 2u && s[0] == '.' && s[1] == '.') {
            if (ns > 0 && !(lens[ns - 1] == 2u && segs[ns - 1][0] == '.' && segs[ns - 1][1] == '.'))
                ns--;
            else if (!abs && ns < 64) { segs[ns] = s; lens[ns++] = l; }
        } else if (ns < 64) {
            segs[ns] = s;
            lens[ns++] = l;
        }
    }
    uint32_t pos = 0;
    if (drive[0] && pos + 2u < cap) { out[pos++] = drive[0]; out[pos++] = ':'; }
    if (abs && pos + 1u < cap) out[pos++] = '/';
    for (uint32_t i = 0; i < ns; i++) {
        if (i > 0 && pos + 1u < cap) out[pos++] = '/';
        uint32_t cp = (pos + lens[i] < cap) ? lens[i] : (cap > pos + 1u ? cap - pos - 1u : 0u);
        if (cp) memcpy(out + pos, segs[i], cp);
        pos += cp;
    }
    if (pos == 0u && cap >= 2u) out[pos++] = '.';
    out[pos] = '\0';
}

#ifdef SGX_HOST_TEST
#define SU_MAIN(fn) int main(int argc, char **argv) { return fn(argc, argv); }
#else
#define SU_MAIN(fn) int sgx_main(const sgx_api_t *api, int argc, char **argv) { (void)api; return fn(argc, argv); }
#endif

#endif
