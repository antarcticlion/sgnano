// find: ディレクトリを再帰走査して条件に合うファイル・フォルダを表示する
// 2026-12-14（sgnano SGX シェルコマンド）
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SGX_HOST_TEST
#include <dirent.h>
#include <sys/stat.h>
#else
#include "sgx_api.h"
#endif

#define FIND_MAX_DEPTH 32u
#define FIND_MAX_EXPR 64u

#ifdef SGX_HOST_TEST
static void *f_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void f_free(void *p) { free(p); }
static void f_out(const char *s) { fputs(s, stdout); }
static void f_err(const char *s) { fputs(s, stderr); }
static bool f_stop(void) { return false; }
#else
extern const sgx_api_t *sgx;
// 確保は SDK の malloc（大きな塊を psram_alloc で取って中で配る）。psram_alloc を 1 つずつ呼ぶと、
// ファームが 1 本のプログラムに持たせる確保の数（48）を超え、途中で NULL になった（2026-12-18）
static void *f_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void f_free(void *p) { free(p); }
static void f_out(const char *s) { sgx->term_write(s, (uint32_t)strlen(s)); }
static void f_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static bool f_stop(void) { return sgx->stop_requested(); }
#endif

static char *f_strdup(const char *s) {
    uint32_t n = (uint32_t)strlen(s);
    char *p = (char *)f_alloc(n + 1u);
    if (p) memcpy(p, s, n + 1u);
    return p;
}

typedef struct {
    char *name;
    bool is_dir;
    uint32_t size;
} f_ent_t;

typedef struct {
    f_ent_t *v;
    uint32_t n;
    uint32_t cap;
} f_list_t;

static void fl_push(f_list_t *l, const char *name, uint32_t nlen,
                    bool is_dir, uint32_t size) {
    if (nlen == 0u) return;
    if ((nlen == 1u && name[0] == '.') ||
        (nlen == 2u && name[0] == '.' && name[1] == '.'))
        return;
    if (l->n >= l->cap) {
        uint32_t nc = l->cap ? l->cap * 2u : 32u;
        f_ent_t *nv = (f_ent_t *)f_alloc(nc * (uint32_t)sizeof(f_ent_t));
        if (!nv) return;
        if (l->n) memcpy(nv, l->v, l->n * sizeof(f_ent_t));
        f_free(l->v);
        l->v = nv;
        l->cap = nc;
    }
    char *nm = (char *)f_alloc(nlen + 1u);
    if (!nm) return;
    memcpy(nm, name, nlen);
    nm[nlen] = '\0';
    l->v[l->n].name = nm;
    l->v[l->n].is_dir = is_dir;
    l->v[l->n].size = size;
    l->n++;
}

static void fl_free(f_list_t *l) {
    for (uint32_t i = 0; i < l->n; i++) f_free(l->v[i].name);
    f_free(l->v);
    l->v = NULL;
    l->n = 0;
    l->cap = 0;
}

#ifdef SGX_HOST_TEST
static bool f_stat_one(const char *path, bool *is_dir, uint32_t *size) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    *is_dir = S_ISDIR(st.st_mode);
    *size = (uint32_t)st.st_size;
    return true;
}
static bool f_list_dir(const char *dir, f_list_t *out) {
    DIR *dp = opendir(dir);
    if (!dp) return false;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        const char *nm = de->d_name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        char full[512];
        size_t dl = strlen(dir);
        if (dl > 0 && dir[dl - 1] == '/')
            snprintf(full, sizeof full, "%s%s", dir, nm);
        else
            snprintf(full, sizeof full, "%s/%s", dir, nm);
        struct stat st;
        bool isd = false;
        uint32_t sz = 0;
        if (stat(full, &st) == 0) {
            isd = S_ISDIR(st.st_mode);
            sz = (uint32_t)st.st_size;
        }
        fl_push(out, nm, (uint32_t)strlen(nm), isd, sz);
    }
    closedir(dp);
    return true;
}
#else
static void sgx_list_cb(const sgx_dirent_t *e, void *user) {
    fl_push((f_list_t *)user, e->name, e->name_len, e->is_dir, e->size);
}
static bool f_stat_one(const char *path, bool *is_dir, uint32_t *size) {
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0) return false;
    *is_dir = st.is_dir;
    *size = st.size;
    return true;
}
static bool f_list_dir(const char *dir, f_list_t *out) {
    return sgx->list(dir, sgx_list_cb, out) == 0;
}
#endif

// ワイルドカード一致 (* ? [...])
static char foldc(char c, bool icase) {
    return (icase && c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static bool glob_match(const char *pat, const char *str, bool icase) {
    const char *p = pat, *s = str;
    const char *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p == '?') {
            p++;
            s++;
        } else if (*p == '[') {
            const char *q = p + 1;
            bool neg = false;
            if (*q == '!' || *q == '^') { neg = true; q++; }
            bool ok = false;
            char sc = foldc(*s, icase);
            bool first = true;
            while (*q && (first || *q != ']')) {
                first = false;
                char c1 = foldc(*q++, icase);
                if (*q == '-' && q[1] && q[1] != ']') {
                    q++;
                    char c2 = foldc(*q++, icase);
                    if (sc >= c1 && sc <= c2) ok = true;
                } else if (sc == c1) {
                    ok = true;
                }
            }
            if (*q == ']' && (ok != neg)) {
                p = q + 1;
                s++;
            } else if (star_p) {
                p = star_p + 1;
                s = ++star_s;
            } else {
                return false;
            }
        } else if (foldc(*p, icase) == foldc(*s, icase)) {
            p++;
            s++;
        } else if (star_p) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return false;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

enum {
    EK_NAME = 1, EK_INAME, EK_PATH, EK_IPATH,
    EK_TYPE, EK_SIZE, EK_EMPTY, EK_OR
};

typedef struct {
    uint8_t kind;
    bool neg;
    const char *pat;
    char type_ch;
    int8_t sz_cmp; // -1: <, 0: ==, +1: >
    uint64_t sz_val;
    uint64_t sz_unit;
} expr_t;

typedef struct {
    expr_t ex[FIND_MAX_EXPR];
    uint32_t nex;
    int maxdepth;
    int mindepth;
    int rc;
} find_ctx_t;

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? (s + 1) : path;
}

static bool eval_atom(const expr_t *e, const char *path, bool is_dir,
                      uint32_t size, bool dir_empty) {
    bool hit = true;
    switch (e->kind) {
    case EK_NAME:  hit = glob_match(e->pat, base_name(path), false); break;
    case EK_INAME: hit = glob_match(e->pat, base_name(path), true); break;
    case EK_PATH:  hit = glob_match(e->pat, path, false); break;
    case EK_IPATH: hit = glob_match(e->pat, path, true); break;
    case EK_TYPE:
        if (e->type_ch == 'd') hit = is_dir;
        else if (e->type_ch == 'f') hit = !is_dir;
        else hit = false;
        break;
    case EK_SIZE: {
        uint64_t blocks = (e->sz_unit > 1u)
            ? (((uint64_t)size + e->sz_unit - 1u) / e->sz_unit)
            : (uint64_t)size;
        if (e->sz_cmp > 0) hit = blocks > e->sz_val;
        else if (e->sz_cmp < 0) hit = blocks < e->sz_val;
        else hit = blocks == e->sz_val;
        break;
    }
    case EK_EMPTY:
        hit = is_dir ? dir_empty : (size == 0u);
        break;
    default:
        break;
    }
    return e->neg ? !hit : hit;
}

// OR で区切られた AND 項の並びを評価
static bool eval_exprs(const find_ctx_t *ctx, const char *path, bool is_dir,
                       uint32_t size, bool dir_empty) {
    if (ctx->nex == 0u) return true;
    bool term = true;
    for (uint32_t i = 0; i < ctx->nex; i++) {
        if (ctx->ex[i].kind == EK_OR) {
            if (term) return true;
            term = true;
        } else if (term) {
            if (!eval_atom(&ctx->ex[i], path, is_dir, size, dir_empty))
                term = false;
        }
    }
    return term;
}

static void walk(find_ctx_t *ctx, const char *path, bool is_dir,
                 uint32_t size, uint32_t depth) {
    if (f_stop()) return;
    f_list_t list = {0};
    bool listed = false;
    bool need_list = is_dir && (ctx->maxdepth < 0 || (int)depth < ctx->maxdepth);
    bool need_empty_check = false;
    for (uint32_t i = 0; i < ctx->nex; i++) {
        if (ctx->ex[i].kind == EK_EMPTY) need_empty_check = true;
    }
    if (is_dir && (need_list || need_empty_check) && depth < FIND_MAX_DEPTH) {
        if (f_list_dir(path, &list)) {
            listed = true;
        }
    }

    if ((int)depth >= ctx->mindepth) {
        bool dir_empty = is_dir && listed && (list.n == 0u);
        if (eval_exprs(ctx, path, is_dir, size, dir_empty)) {
            f_out(path);
            f_out("\n");
        }
    }

    if (need_list && listed && depth < FIND_MAX_DEPTH) {
        size_t pl = strlen(path);
        bool slash = (pl > 0 && path[pl - 1] == '/');
        for (uint32_t i = 0; i < list.n && !f_stop(); i++) {
            uint32_t nl = (uint32_t)strlen(list.v[i].name);
            char *child = (char *)f_alloc((uint32_t)pl + nl + 2u);
            if (!child) continue;
            memcpy(child, path, pl);
            uint32_t pos = (uint32_t)pl;
            if (!slash) child[pos++] = '/';
            memcpy(child + pos, list.v[i].name, nl + 1u);
            walk(ctx, child, list.v[i].is_dir, list.v[i].size, depth + 1u);
            f_free(child);
        }
    }
    fl_free(&list);
}

static bool parse_size(const char *s, expr_t *e) {
    e->sz_cmp = 0;
    if (*s == '+') { e->sz_cmp = 1; s++; }
    else if (*s == '-') { e->sz_cmp = -1; s++; }
    if (!isdigit((unsigned char)*s)) return false;
    char *end = NULL;
    e->sz_val = strtoull(s, &end, 10);
    e->sz_unit = 512u;
    if (end && *end) {
        if (*end == 'c') e->sz_unit = 1u;
        else if (*end == 'k') e->sz_unit = 1024u;
        else if (*end == 'M') e->sz_unit = 1024u * 1024u;
        else if (*end == 'b') e->sz_unit = 512u;
        else return false;
    }
    return true;
}

static int run_find(int argc, char **argv) {
    find_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.maxdepth = -1;
    ctx.mindepth = 0;

    // 探し始めるフォルダは引数の頭に並んでいる（以前は 32 個で黙って打ち切っていた）
    static const char *const here[1] = {"."};
    const char *const *roots = (const char *const *)(argv + 1);
    unsigned nroots = 0;
    int i = 1;
    while (i < argc && argv[i][0] != '-' && strcmp(argv[i], "!") != 0) {
        nroots++;
        i++;
    }
    if (nroots == 0) { roots = here; nroots = 1; }

    bool neg_next = false;
    while (i < argc) {
        const char *a = argv[i++];
        if (strcmp(a, "-not") == 0 || strcmp(a, "!") == 0) {
            neg_next = !neg_next;
            continue;
        }
        if (strcmp(a, "-a") == 0 || strcmp(a, "-and") == 0 ||
            strcmp(a, "-print") == 0) {
            continue;
        }
        if (strcmp(a, "-o") == 0 || strcmp(a, "-or") == 0) {
            if (ctx.nex < FIND_MAX_EXPR) {
                ctx.ex[ctx.nex++].kind = EK_OR;
            }
            neg_next = false;
            continue;
        }
        if (strcmp(a, "-maxdepth") == 0 && i < argc) {
            ctx.maxdepth = atoi(argv[i++]);
            continue;
        }
        if (strcmp(a, "-mindepth") == 0 && i < argc) {
            ctx.mindepth = atoi(argv[i++]);
            continue;
        }
        if (strcmp(a, "-empty") == 0) {
            if (ctx.nex < FIND_MAX_EXPR) {
                expr_t *e = &ctx.ex[ctx.nex++];
                e->kind = EK_EMPTY;
                e->neg = neg_next;
            }
            neg_next = false;
            continue;
        }
        if ((strcmp(a, "-name") == 0 || strcmp(a, "-iname") == 0 ||
             strcmp(a, "-path") == 0 || strcmp(a, "-ipath") == 0) && i < argc) {
            if (ctx.nex < FIND_MAX_EXPR) {
                expr_t *e = &ctx.ex[ctx.nex++];
                if (strcmp(a, "-name") == 0) e->kind = EK_NAME;
                else if (strcmp(a, "-iname") == 0) e->kind = EK_INAME;
                else if (strcmp(a, "-path") == 0) e->kind = EK_PATH;
                else e->kind = EK_IPATH;
                e->pat = argv[i];
                e->neg = neg_next;
            }
            i++;
            neg_next = false;
            continue;
        }
        if (strcmp(a, "-type") == 0 && i < argc) {
            if (ctx.nex < FIND_MAX_EXPR) {
                expr_t *e = &ctx.ex[ctx.nex++];
                e->kind = EK_TYPE;
                e->type_ch = argv[i][0];
                e->neg = neg_next;
            }
            i++;
            neg_next = false;
            continue;
        }
        if (strcmp(a, "-size") == 0 && i < argc) {
            if (ctx.nex < FIND_MAX_EXPR) {
                expr_t *e = &ctx.ex[ctx.nex++];
                e->kind = EK_SIZE;
                e->neg = neg_next;
                if (!parse_size(argv[i], e)) {
                    f_err("find: invalid -size argument\n");
                    return 1;
                }
            }
            i++;
            neg_next = false;
            continue;
        }
        f_err("find: unknown predicate ");
        f_err(a);
        f_err("\n");
        return 1;
    }

    for (unsigned r = 0; r < nroots && !f_stop(); r++) {
        bool isd = false;
        uint32_t sz = 0;
        const char *rp = roots[r];
        // ドライブ直下 ("A:/" 等) は stat できない場合もあるので list で判定
        bool ok = f_stat_one(rp, &isd, &sz);
        if (!ok) {
            size_t rl = strlen(rp);
            if ((rl == 2 && rp[1] == ':') || (rl == 3 && rp[1] == ':' && rp[2] == '/')) {
                isd = true;
                sz = 0;
                ok = true;
            }
        }
        if (!ok) {
            f_err("find: cannot access ");
            f_err(rp);
            f_err("\n");
            ctx.rc = 1;
            continue;
        }
        char *dup = f_strdup(rp);
        if (dup) {
            walk(&ctx, dup, isd, sz, 0u);
            f_free(dup);
        }
    }
    return ctx.rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_find(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_find(argc, argv);
}
#endif
