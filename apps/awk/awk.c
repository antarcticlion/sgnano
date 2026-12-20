// awk.sgx（2026-12-14）:
// sgnano シェル（sgsh）向け AWK インタプリタ。S:/bin/awk.sgx から PATH で呼ぶ。
//   awk [-F fs] [-v var=val]... [-f progfile] ['program'] [FILE...]
// 対応: BEGIN / END / pattern { action } / 範囲パターン、$0..$NF（代入再構築含む）、
//       NR / NF / FNR / FS / OFS / ORS / FILENAME、算術・文字列連結・比較・~ !~・論理・?:、
//       連想配列（a[k], a[i,j], k in a, delete a[k], for (k in a)）、
//       if/else, while, do-while, for, break, continue, next, exit、
//       print, printf, sprintf, length, substr, index, split, sub, gsub, tolower, toupper,
//       int, sqrt, sin, cos, log, exp, rand, srand。
// SGX_HOST_TEST を定義してコンパイルすると PC ホスト単体試験として実行できる。
#ifndef SGX_HOST_TEST
#include "sgx_api.h"
#endif
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SGX_HOST_TEST
static void *awk_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void awk_free(void *p) { free(p); }
static void awk_out(const char *s, uint32_t n) {
    if (n) (void)fwrite(s, 1, n, stdout);
}
static void awk_err(const char *s) { (void)fputs(s, stderr); }
static bool awk_stop(void) { return false; }
static char *awk_read_file(const char *path, uint32_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *b = (char *)malloc((size_t)sz + 1u);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)sz, f);
    fclose(f);
    b[got] = '\0';
    *out_len = (uint32_t)got;
    return b;
}
static char *awk_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)malloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if ((cap - n) < 4096u) {
            uint32_t nc = cap * 2u;
            char *nb = (char *)realloc(b, nc + 1u);
            if (!nb) break;
            b = nb;
            cap = nc;
        }
        size_t got = fread(b + n, 1, 4096u, stdin);
        if (got == 0) break;
        n += (uint32_t)got;
    }
    b[n] = '\0';
    *out_len = n;
    return b;
}
#else
#include "../lib/stdin_all.h"
extern const sgx_api_t *sgx;
#define AWK_MAX_BUF (4u * 1024u * 1024u)
// 確保は SDK の malloc（大きな塊を psram_alloc で取って中で配る）。psram_alloc を 1 つずつ呼ぶと、
// ファームが 1 本のプログラムに持たせる確保の数（48）を超え、途中で NULL になった（2026-12-18）
static void *awk_alloc(uint32_t n) {
    return malloc((n ? n : 1u));
}
static void awk_free(void *p) {
    free(p);
}
static void awk_out(const char *s, uint32_t n) {
    if (n) sgx->term_write(s, n);
}
static void awk_err(const char *s) {
    if (sgx->term_write_err)
        sgx->term_write_err(s, (uint32_t)strlen(s));
    else
        sgx->term_write(s, (uint32_t)strlen(s));
}
static bool awk_stop(void) { return sgx->stop_requested(); }
static char *awk_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir) return NULL;
    if (st.size > AWK_MAX_BUF) return NULL;
    char *b = (char *)awk_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u) {
        if (sgx->read_file(path, b, st.size, &got) != 0) {
            awk_free(b);
            return NULL;
        }
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
static char *awk_read_stdin(uint32_t *out_len) {
    return stdin_all(sgx, AWK_MAX_BUF, out_len);
}
#endif

static char *awk_strdup(const char *s, uint32_t n) {
    char *r = (char *)awk_alloc(n + 1u);
    if (!r) return NULL;
    if (n) memcpy(r, s, n);
    r[n] = '\0';
    return r;
}
static char *awk_strdupc(const char *s) {
    return awk_strdup(s ? s : "", s ? (uint32_t)strlen(s) : 0u);
}

// ---- 動的文字列バッファ ----
typedef struct {
    char *d;
    uint32_t len, cap;
} sbuf_t;

static bool sb_res(sbuf_t *b, uint32_t need) {
    if (need + 1u <= b->cap) return true;
    uint32_t nc = b->cap ? b->cap : 128u;
    while (nc < need + 1u) {
        if (nc >= (2u * 1024u * 1024u)) return false;
        nc *= 2u;
    }
    char *nd = (char *)awk_alloc(nc);
    if (!nd) return false;
    if (b->d && b->len) memcpy(nd, b->d, b->len);
    nd[b->len] = '\0';
    awk_free(b->d);
    b->d = nd;
    b->cap = nc;
    return true;
}
static void sb_add(sbuf_t *b, const char *s, uint32_t n) {
    if (!sb_res(b, b->len + n)) return;
    if (n) memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = '\0';
}
static void sb_ch(sbuf_t *b, char c) { sb_add(b, &c, 1u); }
static void sb_free(sbuf_t *b) {
    awk_free(b->d);
    b->d = NULL;
    b->len = 0;
    b->cap = 0;
}

// ---- 軽量正規表現エンジン（ERE: ^ $ . * + ? [...] [^...] \d \s \w |）----
#define RE_MAX_TOK 128u
#define RE_MAX_STEPS 200000u

enum { RT_LIT = 1, RT_ANY, RT_BOL, RT_EOL, RT_CLASS, RT_DIGIT, RT_SPACE, RT_WORD, RT_GROUP };

typedef struct {
    uint8_t type;
    uint8_t quant;
    uint8_t neg;
    uint8_t ch;
    uint8_t cset[32];
    const char *grp_s;
    const char *grp_e;
} re_tok_t;

typedef struct {
    re_tok_t tok[RE_MAX_TOK];
    uint16_t ntok;
} re_branch_t;

typedef struct {
    re_branch_t br[8];
    uint8_t nbr;
} awk_re_t;

static void re_cset(uint8_t cset[32], uint8_t c) {
    cset[c >> 3] |= (uint8_t)(1u << (c & 7u));
}

static void re_compile_branch(re_branch_t *b, const char *s, const char *end) {
    memset(b, 0, sizeof *b);
    const char *p = s;
    while (p < end && b->ntok < RE_MAX_TOK) {
        re_tok_t t;
        memset(&t, 0, sizeof t);
        if (*p == '^') { t.type = RT_BOL; p++; }
        else if (*p == '$') { t.type = RT_EOL; p++; }
        else if (*p == '.') { t.type = RT_ANY; p++; }
        else if (*p == '(') {
            t.type = RT_GROUP;
            p++;
            t.grp_s = p;
            int depth = 1;
            bool in_cls = false;
            while (p < end && depth > 0) {
                if (*p == '\\' && p + 1 < end) { p += 2; continue; }
                if (*p == '[') in_cls = true;
                else if (*p == ']') in_cls = false;
                else if (!in_cls) {
                    if (*p == '(') depth++;
                    else if (*p == ')') depth--;
                }
                if (depth > 0) p++;
            }
            t.grp_e = p;
            if (p < end && *p == ')') p++;
        } else if (*p == '[') {
            t.type = RT_CLASS;
            p++;
            if (p < end && *p == '^') { t.neg = 1; p++; }
            bool first = true;
            while (p < end && (first || *p != ']')) {
                first = false;
                uint8_t c1 = (uint8_t)*p++;
                if (c1 == '\\' && p < end) c1 = (uint8_t)*p++;
                if (p + 1 < end && *p == '-' && p[1] != ']') {
                    p++;
                    uint8_t c2 = (uint8_t)*p++;
                    if (c2 == '\\' && p < end) c2 = (uint8_t)*p++;
                    for (unsigned c = c1; c <= c2; c++) re_cset(t.cset, (uint8_t)c);
                } else {
                    re_cset(t.cset, c1);
                }
            }
            if (p < end && *p == ']') p++;
        } else if (*p == '\\' && p + 1 < end) {
            p++;
            if (*p == 'd') { t.type = RT_DIGIT; p++; }
            else if (*p == 's') { t.type = RT_SPACE; p++; }
            else if (*p == 'w') { t.type = RT_WORD; p++; }
            else if (*p == 't') { t.type = RT_LIT; t.ch = '\t'; p++; }
            else if (*p == 'n') { t.type = RT_LIT; t.ch = '\n'; p++; }
            else { t.type = RT_LIT; t.ch = (uint8_t)*p++; }
        } else {
            t.type = RT_LIT;
            t.ch = (uint8_t)*p++;
        }
        if (t.type != RT_BOL && t.type != RT_EOL && p < end &&
            (*p == '*' || *p == '+' || *p == '?')) {
            t.quant = (uint8_t)*p++;
        }
        b->tok[b->ntok++] = t;
    }
}

static void re_compile_range(awk_re_t *re, const char *s, const char *end) {
    memset(re, 0, sizeof *re);
    const char *p = s;
    const char *start = p;
    bool in_cls = false;
    int depth = 0;
    while (p < end && re->nbr < 8) {
        if (*p == '\\' && p + 1 < end) { p += 2; continue; }
        if (*p == '[') in_cls = true;
        else if (*p == ']') in_cls = false;
        else if (!in_cls) {
            if (*p == '(') depth++;
            else if (*p == ')' && depth > 0) depth--;
            else if (depth == 0 && *p == '|') {
                re_compile_branch(&re->br[re->nbr++], start, p);
                start = p + 1;
            }
        }
        p++;
    }
    if (re->nbr < 8) re_compile_branch(&re->br[re->nbr++], start, p);
}

static void re_compile(awk_re_t *re, const char *pat) {
    re_compile_range(re, pat, pat + strlen(pat));
}

static bool re_tok_ok(const re_tok_t *t, uint8_t c) {
    switch (t->type) {
    case RT_LIT: return c == t->ch;
    case RT_ANY: return c != '\n';
    case RT_DIGIT: return c >= '0' && c <= '9';
    case RT_SPACE: return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    case RT_WORD: return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '_';
    case RT_CLASS: {
        bool in = ((t->cset[c >> 3] & (1u << (c & 7u))) != 0);
        return t->neg ? !in : in;
    }
    default: return false;
    }
}

typedef struct {
    const re_branch_t *b;
    const char *s;
    uint32_t slen, steps, end_pos;
    uint8_t depth;
} re_ex_t;

static bool re_run_br(re_ex_t *ex, uint16_t ti, uint32_t pos);

static bool re_match_group_once(re_ex_t *ex, const re_tok_t *t, uint32_t pos, uint32_t *out_end) {
    if (ex->depth >= 8) return false;
    awk_re_t *sub = (awk_re_t *)awk_alloc(sizeof(awk_re_t));
    if (!sub) return false;
    re_compile_range(sub, t->grp_s, t->grp_e);
    bool hit = false;
    for (uint8_t bi = 0; bi < sub->nbr; bi++) {
        re_ex_t sub_ex = {&sub->br[bi], ex->s, ex->slen, ex->steps, pos, (uint8_t)(ex->depth + 1u)};
        if (re_run_br(&sub_ex, 0, pos)) {
            ex->steps = sub_ex.steps;
            *out_end = sub_ex.end_pos;
            hit = true;
            break;
        }
        ex->steps = sub_ex.steps;
    }
    awk_free(sub);
    return hit;
}

static bool re_run_br(re_ex_t *ex, uint16_t ti, uint32_t pos) {
    if (++ex->steps > RE_MAX_STEPS) return false;
    if (ti >= ex->b->ntok) { ex->end_pos = pos; return true; }
    const re_tok_t *t = &ex->b->tok[ti];
    if (t->type == RT_BOL) return pos == 0 && re_run_br(ex, (uint16_t)(ti + 1u), pos);
    if (t->type == RT_EOL) return pos == ex->slen && re_run_br(ex, (uint16_t)(ti + 1u), pos);
    if (t->type == RT_GROUP) {
        if (t->quant == 0) {
            if (ex->depth >= 8) return false;
            awk_re_t *sub = (awk_re_t *)awk_alloc(sizeof(awk_re_t));
            if (!sub) return false;
            re_compile_range(sub, t->grp_s, t->grp_e);
            bool hit = false;
            for (uint8_t bi = 0; bi < sub->nbr; bi++) {
                re_ex_t sub_ex = {&sub->br[bi], ex->s, ex->slen, ex->steps, pos, (uint8_t)(ex->depth + 1u)};
                if (re_run_br(&sub_ex, 0, pos)) {
                    ex->steps = sub_ex.steps;
                    if (re_run_br(ex, (uint16_t)(ti + 1u), sub_ex.end_pos)) {
                        hit = true;
                        break;
                    }
                } else {
                    ex->steps = sub_ex.steps;
                }
            }
            awk_free(sub);
            return hit;
        }
        if (t->quant == '?') {
            uint32_t ep = pos;
            if (re_match_group_once(ex, t, pos, &ep) && re_run_br(ex, (uint16_t)(ti + 1u), ep))
                return true;
            return re_run_br(ex, (uint16_t)(ti + 1u), pos);
        }
        // '*' or '+'
        uint32_t ends[64];
        uint32_t cnt = 0;
        uint32_t cur = pos;
        ends[cnt++] = cur;
        while (cnt < 64) {
            uint32_t ep = cur;
            if (!re_match_group_once(ex, t, cur, &ep) || ep <= cur) break;
            cur = ep;
            ends[cnt++] = cur;
        }
        uint32_t min_c = (t->quant == '+') ? 1u : 0u;
        if (cnt - 1u < min_c) return false;
        for (uint32_t k = cnt; k-- > min_c; ) {
            if (re_run_br(ex, (uint16_t)(ti + 1u), ends[k])) return true;
        }
        return false;
    }
    if (t->quant == 0) {
        return pos < ex->slen && re_tok_ok(t, (uint8_t)ex->s[pos]) &&
               re_run_br(ex, (uint16_t)(ti + 1u), pos + 1u);
    }
    if (t->quant == '?') {
        if (pos < ex->slen && re_tok_ok(t, (uint8_t)ex->s[pos]) &&
            re_run_br(ex, (uint16_t)(ti + 1u), pos + 1u)) return true;
        return re_run_br(ex, (uint16_t)(ti + 1u), pos);
    }
    uint32_t min_c = (t->quant == '+') ? 1u : 0u;
    uint32_t mp = pos;
    while (mp < ex->slen && re_tok_ok(t, (uint8_t)ex->s[mp])) mp++;
    if ((mp - pos) < min_c) return false;
    for (uint32_t p = mp;; p--) {
        if (re_run_br(ex, (uint16_t)(ti + 1u), p)) return true;
        if (p == pos + min_c) break;
    }
    return false;
}

static bool re_find(const char *pat, const char *str, uint32_t slen,
                    uint32_t start, uint32_t *ms, uint32_t *me) {
    awk_re_t *re = (awk_re_t *)awk_alloc(sizeof(awk_re_t));
    if (!re) return false;
    re_compile(re, pat);
    bool hit = false;
    for (uint32_t p = start; p <= slen && !hit; p++) {
        for (uint8_t bi = 0; bi < re->nbr; bi++) {
            if (p > 0 && re->br[bi].ntok > 0 && re->br[bi].tok[0].type == RT_BOL)
                continue;
            re_ex_t ex = {&re->br[bi], str, slen, 0, p, 0};
            if (re_run_br(&ex, 0, p)) {
                if (ms) *ms = p;
                if (me) *me = ex.end_pos;
                hit = true;
                break;
            }
        }
    }
    awk_free(re);
    return hit;
}

// ---- 値型 ----
typedef struct {
    double num;
    char *str;
    uint8_t is_num;
    uint8_t is_str;
} val_t;

static val_t v_num(double d) {
    val_t v = {d, NULL, 1, 0};
    return v;
}
static val_t v_str(const char *s, uint32_t n) {
    val_t v = {0.0, awk_strdup(s, n), 0, 1};
    return v;
}
static val_t v_strc(const char *s) {
    return v_str(s ? s : "", s ? (uint32_t)strlen(s) : 0u);
}
static val_t v_clone(const val_t *a) {
    val_t r = *a;
    if (a->str) r.str = awk_strdupc(a->str);
    return r;
}
static void v_free(val_t *v) {
    if (v->str) { awk_free(v->str); v->str = NULL; }
}
static double v_as_num(const val_t *v) {
    if (v->is_num) return v->num;
    if (!v->str || !v->str[0]) return 0.0;
    return strtod(v->str, NULL);
}
static void fmt_num(double d, char *out, uint32_t cap) {
    if (d == (double)(int64_t)d && fabs(d) < 1e15) {
        snprintf(out, cap, "%lld", (long long)(int64_t)d);
    } else {
        snprintf(out, cap, "%.6g", d);
    }
}
static const char *v_as_str(val_t *v) {
    if (v->is_str && v->str) return v->str;
    char b[64];
    fmt_num(v->num, b, sizeof b);
    v->str = awk_strdupc(b);
    v->is_str = 1;
    return v->str ? v->str : "";
}
static bool v_truthy(const val_t *v) {
    if (v->is_str && !v->is_num) return (v->str && v->str[0] != '\0');
    return v->num != 0.0;
}
static bool str_is_num(const char *s, double *out) {
    if (!s) return false;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return false;
    char *e = NULL;
    double d = strtod(s, &e);
    if (e == s) return false;
    while (*e == ' ' || *e == '\t') e++;
    if (*e != '\0') return false;
    *out = d;
    return true;
}
static int v_cmp(val_t *a, val_t *b) {
    double da = 0, db = 0;
    bool na = a->is_num || (a->is_str && str_is_num(a->str, &da));
    bool nb = b->is_num || (b->is_str && str_is_num(b->str, &db));
    if (na && nb) {
        if (a->is_num) da = a->num;
        if (b->is_num) db = b->num;
        return (da < db) ? -1 : ((da > db) ? 1 : 0);
    }
    return strcmp(v_as_str(a), v_as_str(b));
}

// ---- 変数・連想配列 ----
typedef struct arr_ent_s {
    char *key;
    val_t val;
    struct arr_ent_s *next;
} arr_ent_t;

typedef struct var_s {
    char *name;
    val_t val;
    arr_ent_t *arr;
    struct var_s *next;
} var_t;

#define AWK_MAX_FIELDS 256u
typedef struct {
    var_t *vars;
    char *line0;
    char *fields[AWK_MAX_FIELDS];
    uint32_t nf;
    uint32_t nr;
    uint32_t fnr;
    uint32_t rng_state;
    bool exit_flag;
    int exit_code;
    bool next_flag;
    bool break_flag;
    bool cont_flag;
    bool err_flag;
} awk_vm_t;

static awk_vm_t *G;

static var_t *var_get(const char *name) {
    for (var_t *v = G->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) return v;
    }
    var_t *v = (var_t *)awk_alloc(sizeof(var_t));
    if (!v) return NULL;
    memset(v, 0, sizeof *v);
    v->name = awk_strdupc(name);
    v->val = v_strc("");
    v->val.is_num = 1;
    v->val.num = 0.0;
    v->next = G->vars;
    G->vars = v;
    return v;
}

static void var_set_num(const char *name, double d) {
    var_t *v = var_get(name);
    if (!v) return;
    v_free(&v->val);
    v->val = v_num(d);
}
static void var_set_str(const char *name, const char *s) {
    var_t *v = var_get(name);
    if (!v) return;
    v_free(&v->val);
    v->val = v_strc(s);
}
static const char *var_get_str(const char *name) {
    var_t *v = var_get(name);
    return v ? v_as_str(&v->val) : "";
}

static arr_ent_t *arr_find(var_t *v, const char *key, bool create) {
    for (arr_ent_t *e = v->arr; e; e = e->next) {
        if (strcmp(e->key, key) == 0) return e;
    }
    if (!create) return NULL;
    arr_ent_t *e = (arr_ent_t *)awk_alloc(sizeof(arr_ent_t));
    if (!e) return NULL;
    memset(e, 0, sizeof *e);
    e->key = awk_strdupc(key);
    e->val = v_strc("");
    e->val.is_num = 1;
    e->next = v->arr;
    v->arr = e;
    return e;
}

static void arr_del(var_t *v, const char *key) {
    arr_ent_t **pp = &v->arr;
    while (*pp) {
        if (strcmp((*pp)->key, key) == 0) {
            arr_ent_t *d = *pp;
            *pp = d->next;
            awk_free(d->key);
            v_free(&d->val);
            awk_free(d);
            return;
        }
        pp = &(*pp)->next;
    }
}

static void arr_clear(var_t *v) {
    arr_ent_t *e = v->arr;
    while (e) {
        arr_ent_t *nx = e->next;
        awk_free(e->key);
        v_free(&e->val);
        awk_free(e);
        e = nx;
    }
    v->arr = NULL;
}

// ---- フィールド分割・再構築 ----
static void fields_clear(void) {
    for (uint32_t i = 0; i < G->nf; i++) {
        awk_free(G->fields[i]);
        G->fields[i] = NULL;
    }
    G->nf = 0;
}

static uint32_t split_str(const char *s, const char *fs,
                          char **out, uint32_t max_out) {
    uint32_t n = 0;
    uint32_t slen = (uint32_t)strlen(s);
    if (slen == 0) return 0;
    if (strcmp(fs, " ") == 0) {
        // 既定 FS=" ": 空白・タブの連続で区切る（前後の空白は無視）
        uint32_t p = 0;
        while (p < slen && n < max_out) {
            while (p < slen && (s[p] == ' ' || s[p] == '\t')) p++;
            if (p >= slen) break;
            uint32_t st = p;
            while (p < slen && s[p] != ' ' && s[p] != '\t') p++;
            out[n++] = awk_strdup(s + st, p - st);
        }
        return n;
    }
    if (strlen(fs) == 1u) {
        char sep = fs[0];
        uint32_t p = 0;
        while (n < max_out) {
            uint32_t st = p;
            while (p < slen && s[p] != sep) p++;
            out[n++] = awk_strdup(s + st, p - st);
            if (p >= slen) break;
            p++;
        }
        return n;
    }
    // 正規表現 FS
    uint32_t p = 0;
    while (n < max_out) {
        uint32_t ms = 0, me = 0;
        if (!re_find(fs, s, slen, p, &ms, &me)) {
            out[n++] = awk_strdup(s + p, slen - p);
            break;
        }
        out[n++] = awk_strdup(s + p, ms - p);
        p = (me > ms) ? me : (me + 1u);
        if (p > slen) break;
    }
    return n;
}

static void set_record(const char *s, uint32_t len) {
    awk_free(G->line0);
    G->line0 = awk_strdup(s, len);
    fields_clear();
    const char *fs = var_get_str("FS");
    G->nf = split_str(G->line0 ? G->line0 : "", fs, G->fields, AWK_MAX_FIELDS);
    var_set_num("NF", (double)G->nf);
}

static void rebuild_line0(void) {
    const char *ofs = var_get_str("OFS");
    uint32_t ofsl = (uint32_t)strlen(ofs);
    sbuf_t b = {0};
    for (uint32_t i = 0; i < G->nf; i++) {
        if (i > 0 && ofsl) sb_add(&b, ofs, ofsl);
        if (G->fields[i]) sb_add(&b, G->fields[i], (uint32_t)strlen(G->fields[i]));
    }
    awk_free(G->line0);
    G->line0 = awk_strdup(b.d ? b.d : "", b.len);
    sb_free(&b);
}

static val_t get_field(int idx) {
    if (idx <= 0) return v_strc(G->line0 ? G->line0 : "");
    if ((uint32_t)idx > G->nf) return v_strc("");
    return v_strc(G->fields[idx - 1]);
}

static void set_field(int idx, val_t *v) {
    const char *s = v_as_str(v);
    if (idx <= 0) {
        set_record(s, (uint32_t)strlen(s));
        return;
    }
    uint32_t u = (uint32_t)idx;
    if (u > AWK_MAX_FIELDS) return;
    while (G->nf < u) G->fields[G->nf++] = awk_strdupc("");
    awk_free(G->fields[u - 1u]);
    G->fields[u - 1u] = awk_strdupc(s);
    var_set_num("NF", (double)G->nf);
    rebuild_line0();
}

// ---- 字句解析器 ----
enum {
    TK_EOF = 0, TK_NL, TK_NUM, TK_STR, TK_RE, TK_ID,
    TK_BEGIN, TK_END, TK_IF, TK_ELSE, TK_WHILE, TK_DO, TK_FOR, TK_IN,
    TK_BREAK, TK_CONT, TK_NEXT, TK_EXIT, TK_PRINT, TK_PRINTF, TK_DELETE,
    TK_EQ, TK_NE, TK_LE, TK_GE, TK_AND, TK_OR, TK_NMATCH,
    TK_INC, TK_DEC, TK_ADDEQ, TK_SUBEQ, TK_MULEQ, TK_DIVEQ, TK_MODEQ,
    TK_APPEND
};

typedef struct {
    const char *src;
    uint32_t pos;
    int tok;
    double num;
    char text[512];
    bool allow_regex;
    bool err;
} lex_t;

static void lex_next(lex_t *L) {
    const char *s = L->src;
    for (;;) {
        while (s[L->pos] == ' ' || s[L->pos] == '\t' || s[L->pos] == '\r')
            L->pos++;
        if (s[L->pos] == '\\' && s[L->pos + 1] == '\n') {
            L->pos += 2;
            continue;
        }
        if (s[L->pos] == '#') {
            while (s[L->pos] && s[L->pos] != '\n') L->pos++;
            continue;
        }
        break;
    }
    char c = s[L->pos];
    if (!c) { L->tok = TK_EOF; return; }
    if (c == '\n') { L->pos++; L->tok = TK_NL; L->allow_regex = true; return; }

    // 正規表現リテラル
    if (c == '/' && L->allow_regex) {
        L->pos++;
        uint32_t k = 0;
        while (s[L->pos] && s[L->pos] != '/' && s[L->pos] != '\n') {
            if (s[L->pos] == '\\' && s[L->pos + 1]) {
                if (s[L->pos + 1] == '/') {
                    if (k + 1 < sizeof L->text) L->text[k++] = '/';
                } else {
                    if (k + 2 < sizeof L->text) {
                        L->text[k++] = s[L->pos];
                        L->text[k++] = s[L->pos + 1];
                    }
                }
                L->pos += 2;
            } else {
                if (k + 1 < sizeof L->text) L->text[k++] = s[L->pos];
                L->pos++;
            }
        }
        L->text[k] = '\0';
        if (s[L->pos] == '/') L->pos++;
        L->tok = TK_RE;
        L->allow_regex = false;
        return;
    }
    // 文字列リテラル
    if (c == '"') {
        L->pos++;
        uint32_t k = 0;
        while (s[L->pos] && s[L->pos] != '"') {
            if (s[L->pos] == '\\' && s[L->pos + 1]) {
                char e = s[L->pos + 1];
                char out = e;
                if (e == 'n') out = '\n';
                else if (e == 't') out = '\t';
                else if (e == 'r') out = '\r';
                if (k + 1 < sizeof L->text) L->text[k++] = out;
                L->pos += 2;
            } else {
                if (k + 1 < sizeof L->text) L->text[k++] = s[L->pos];
                L->pos++;
            }
        }
        L->text[k] = '\0';
        if (s[L->pos] == '"') L->pos++;
        L->tok = TK_STR;
        L->allow_regex = false;
        return;
    }
    // 数値
    if ((c >= '0' && c <= '9') || (c == '.' && s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9')) {
        char *end = NULL;
        L->num = strtod(s + L->pos, &end);
        L->pos = (uint32_t)(end - s);
        L->tok = TK_NUM;
        L->allow_regex = false;
        return;
    }
    // 識別子・予約語
    if (isalpha((unsigned char)c) || c == '_') {
        uint32_t k = 0;
        while (isalnum((unsigned char)s[L->pos]) || s[L->pos] == '_') {
            if (k + 1 < sizeof L->text) L->text[k++] = s[L->pos];
            L->pos++;
        }
        L->text[k] = '\0';
        L->allow_regex = false;
        if (strcmp(L->text, "BEGIN") == 0) L->tok = TK_BEGIN;
        else if (strcmp(L->text, "END") == 0) L->tok = TK_END;
        else if (strcmp(L->text, "if") == 0) L->tok = TK_IF;
        else if (strcmp(L->text, "else") == 0) L->tok = TK_ELSE;
        else if (strcmp(L->text, "while") == 0) L->tok = TK_WHILE;
        else if (strcmp(L->text, "do") == 0) L->tok = TK_DO;
        else if (strcmp(L->text, "for") == 0) L->tok = TK_FOR;
        else if (strcmp(L->text, "in") == 0) { L->tok = TK_IN; L->allow_regex = true; }
        else if (strcmp(L->text, "break") == 0) L->tok = TK_BREAK;
        else if (strcmp(L->text, "continue") == 0) L->tok = TK_CONT;
        else if (strcmp(L->text, "next") == 0) L->tok = TK_NEXT;
        else if (strcmp(L->text, "exit") == 0) L->tok = TK_EXIT;
        else if (strcmp(L->text, "print") == 0) { L->tok = TK_PRINT; L->allow_regex = true; }
        else if (strcmp(L->text, "printf") == 0) { L->tok = TK_PRINTF; L->allow_regex = true; }
        else if (strcmp(L->text, "delete") == 0) L->tok = TK_DELETE;
        else L->tok = TK_ID;
        return;
    }
    // 2 文字演算子
    char c2 = s[L->pos + 1];
    L->allow_regex = true;
    if (c == '=' && c2 == '=') { L->pos += 2; L->tok = TK_EQ; return; }
    if (c == '!' && c2 == '=') { L->pos += 2; L->tok = TK_NE; return; }
    if (c == '!' && c2 == '~') { L->pos += 2; L->tok = TK_NMATCH; return; }
    if (c == '<' && c2 == '=') { L->pos += 2; L->tok = TK_LE; return; }
    if (c == '>' && c2 == '=') { L->pos += 2; L->tok = TK_GE; return; }
    if (c == '>' && c2 == '>') { L->pos += 2; L->tok = TK_APPEND; return; }
    if (c == '&' && c2 == '&') { L->pos += 2; L->tok = TK_AND; return; }
    if (c == '|' && c2 == '|') { L->pos += 2; L->tok = TK_OR; return; }
    if (c == '+' && c2 == '+') { L->pos += 2; L->tok = TK_INC; L->allow_regex = false; return; }
    if (c == '-' && c2 == '-') { L->pos += 2; L->tok = TK_DEC; L->allow_regex = false; return; }
    if (c == '+' && c2 == '=') { L->pos += 2; L->tok = TK_ADDEQ; return; }
    if (c == '-' && c2 == '=') { L->pos += 2; L->tok = TK_SUBEQ; return; }
    if (c == '*' && c2 == '=') { L->pos += 2; L->tok = TK_MULEQ; return; }
    if (c == '/' && c2 == '=') { L->pos += 2; L->tok = TK_DIVEQ; return; }
    if (c == '%' && c2 == '=') { L->pos += 2; L->tok = TK_MODEQ; return; }

    L->pos++;
    L->tok = (unsigned char)c;
    if (c == ')' || c == ']') L->allow_regex = false;
}

// ---- AST ----
enum {
    N_NUM = 1, N_STR, N_RE, N_VAR, N_FIELD, N_INDEX,
    N_UNARY, N_BIN, N_CONCAT, N_TERN, N_ASSIGN, N_INCDEC, N_IN, N_CALL,
    N_BLOCK, N_EXPR_STMT, N_IF, N_WHILE, N_DO, N_FOR, N_FORIN,
    N_PRINT, N_PRINTF, N_DELETE, N_BREAK, N_CONT, N_NEXT, N_EXIT
};

typedef struct node_s node_t;
struct node_s {
    uint8_t type;
    int op;
    double num;
    char *str;
    node_t *a, *b, *c, *d;
    node_t *next;
    node_t *pool_next; // 一括解放用
};

static node_t *g_pool;

static node_t *node_new(uint8_t type) {
    node_t *n = (node_t *)awk_alloc(sizeof(node_t));
    if (!n) return NULL;
    memset(n, 0, sizeof *n);
    n->type = type;
    n->pool_next = g_pool;
    g_pool = n;
    return n;
}
static void pool_free_all(void) {
    node_t *n = g_pool;
    while (n) {
        node_t *nx = n->pool_next;
        awk_free(n->str);
        awk_free(n);
        n = nx;
    }
    g_pool = NULL;
}

// ---- パーサ ----
static node_t *parse_expr(lex_t *L);
static node_t *parse_stmt(lex_t *L);

static void skip_nl(lex_t *L) {
    while (L->tok == TK_NL) lex_next(L);
}
static void skip_sep(lex_t *L) {
    while (L->tok == TK_NL || L->tok == ';') lex_next(L);
}

static node_t *parse_arg_list(lex_t *L, int end_tok) {
    node_t *head = NULL, **tail = &head;
    if (L->tok != end_tok && L->tok != TK_EOF) {
        for (;;) {
            node_t *e = parse_expr(L);
            if (!e) break;
            *tail = e;
            tail = &e->next;
            if (L->tok == ',') { lex_next(L); skip_nl(L); continue; }
            break;
        }
    }
    return head;
}

static node_t *parse_primary(lex_t *L) {
    if (L->tok == TK_NUM) {
        node_t *n = node_new(N_NUM);
        n->num = L->num;
        lex_next(L);
        return n;
    }
    if (L->tok == TK_STR) {
        node_t *n = node_new(N_STR);
        n->str = awk_strdupc(L->text);
        lex_next(L);
        return n;
    }
    if (L->tok == TK_RE) {
        node_t *n = node_new(N_RE);
        n->str = awk_strdupc(L->text);
        lex_next(L);
        return n;
    }
    if (L->tok == '$') {
        lex_next(L);
        node_t *n = node_new(N_FIELD);
        n->a = parse_primary(L);
        return n;
    }
    if (L->tok == '(') {
        lex_next(L);
        skip_nl(L);
        node_t *e = parse_expr(L);
        skip_nl(L);
        if (L->tok == ')') lex_next(L);
        else L->err = true;
        return e;
    }
    if (L->tok == '!' || L->tok == '-' || L->tok == '+') {
        int op = L->tok;
        lex_next(L);
        node_t *n = node_new(N_UNARY);
        n->op = op;
        n->a = parse_primary(L);
        return n;
    }
    if (L->tok == TK_INC || L->tok == TK_DEC) {
        int op = L->tok;
        lex_next(L);
        node_t *n = node_new(N_INCDEC);
        n->op = op;
        n->num = 0; // prefix
        n->a = parse_primary(L);
        return n;
    }
    if (L->tok == TK_ID) {
        char name[128];
        snprintf(name, sizeof name, "%.127s", L->text);
        lex_next(L);
        if (L->tok == '(') {
            lex_next(L);
            node_t *n = node_new(N_CALL);
            n->str = awk_strdupc(name);
            n->a = parse_arg_list(L, ')');
            if (L->tok == ')') lex_next(L);
            else L->err = true;
            return n;
        }
        if (L->tok == '[') {
            lex_next(L);
            node_t *n = node_new(N_INDEX);
            n->str = awk_strdupc(name);
            n->a = parse_arg_list(L, ']');
            if (L->tok == ']') lex_next(L);
            else L->err = true;
            return n;
        }
        node_t *n = node_new(N_VAR);
        n->str = awk_strdupc(name);
        return n;
    }
    return NULL;
}

static node_t *parse_postfix(lex_t *L) {
    node_t *e = parse_primary(L);
    if (e && (L->tok == TK_INC || L->tok == TK_DEC)) {
        node_t *n = node_new(N_INCDEC);
        n->op = L->tok;
        n->num = 1; // postfix
        n->a = e;
        lex_next(L);
        return n;
    }
    return e;
}

static node_t *parse_pow(lex_t *L) {
    node_t *e = parse_postfix(L);
    if (L->tok == '^') {
        lex_next(L);
        node_t *n = node_new(N_BIN);
        n->op = '^';
        n->a = e;
        n->b = parse_pow(L);
        return n;
    }
    return e;
}

static node_t *parse_mul(lex_t *L) {
    node_t *e = parse_pow(L);
    while (L->tok == '*' || L->tok == '/' || L->tok == '%') {
        int op = L->tok;
        lex_next(L);
        node_t *n = node_new(N_BIN);
        n->op = op;
        n->a = e;
        n->b = parse_pow(L);
        e = n;
    }
    return e;
}

static node_t *parse_add(lex_t *L) {
    node_t *e = parse_mul(L);
    while (L->tok == '+' || L->tok == '-') {
        int op = L->tok;
        lex_next(L);
        node_t *n = node_new(N_BIN);
        n->op = op;
        n->a = e;
        n->b = parse_mul(L);
        e = n;
    }
    return e;
}

static bool can_start_concat(int tok) {
    return tok == TK_NUM || tok == TK_STR || tok == TK_ID ||
           tok == '$' || tok == '(' || tok == '!';
}

static node_t *parse_concat(lex_t *L) {
    node_t *e = parse_add(L);
    while (e && can_start_concat(L->tok)) {
        node_t *n = node_new(N_CONCAT);
        if (!n) break;
        n->a = e;
        n->b = parse_add(L);
        e = n;
    }
    return e;
}

static node_t *parse_rel(lex_t *L) {
    node_t *e = parse_concat(L);
    while (L->tok == '<' || L->tok == '>' || L->tok == TK_LE ||
           L->tok == TK_GE || L->tok == TK_EQ || L->tok == TK_NE ||
           L->tok == '~' || L->tok == TK_NMATCH) {
        int op = L->tok;
        lex_next(L);
        node_t *n = node_new(N_BIN);
        n->op = op;
        n->a = e;
        n->b = parse_concat(L);
        e = n;
    }
    if (L->tok == TK_IN) {
        lex_next(L);
        node_t *n = node_new(N_IN);
        n->a = e;
        if (L->tok == TK_ID) {
            n->str = awk_strdupc(L->text);
            lex_next(L);
        }
        return n;
    }
    return e;
}

static node_t *parse_and(lex_t *L) {
    node_t *e = parse_rel(L);
    while (L->tok == TK_AND) {
        lex_next(L);
        skip_nl(L);
        node_t *n = node_new(N_BIN);
        n->op = TK_AND;
        n->a = e;
        n->b = parse_rel(L);
        e = n;
    }
    return e;
}

static node_t *parse_or(lex_t *L) {
    node_t *e = parse_and(L);
    while (L->tok == TK_OR) {
        lex_next(L);
        skip_nl(L);
        node_t *n = node_new(N_BIN);
        n->op = TK_OR;
        n->a = e;
        n->b = parse_and(L);
        e = n;
    }
    return e;
}

static node_t *parse_tern(lex_t *L) {
    node_t *e = parse_or(L);
    if (L->tok == '?') {
        lex_next(L);
        skip_nl(L);
        node_t *t = parse_expr(L);
        if (L->tok == ':') lex_next(L);
        skip_nl(L);
        node_t *f = parse_tern(L);
        node_t *n = node_new(N_TERN);
        n->a = e;
        n->b = t;
        n->c = f;
        return n;
    }
    return e;
}

static node_t *parse_expr(lex_t *L) {
    node_t *e = parse_tern(L);
    if (L->tok == '=' || L->tok == TK_ADDEQ || L->tok == TK_SUBEQ ||
        L->tok == TK_MULEQ || L->tok == TK_DIVEQ || L->tok == TK_MODEQ) {
        int op = L->tok;
        lex_next(L);
        skip_nl(L);
        node_t *n = node_new(N_ASSIGN);
        n->op = op;
        n->a = e;
        n->b = parse_expr(L);
        return n;
    }
    return e;
}

static node_t *parse_block(lex_t *L) {
    node_t *blk = node_new(N_BLOCK);
    node_t **tail = &blk->a;
    if (L->tok == '{') lex_next(L);
    skip_sep(L);
    while (L->tok != '}' && L->tok != TK_EOF) {
        node_t *st = parse_stmt(L);
        if (!st) break;
        *tail = st;
        tail = &st->next;
        skip_sep(L);
    }
    if (L->tok == '}') lex_next(L);
    else L->err = true;
    return blk;
}

static node_t *parse_stmt(lex_t *L) {
    skip_sep(L);
    if (L->tok == '{') return parse_block(L);
    if (L->tok == TK_IF) {
        lex_next(L);
        if (L->tok == '(') lex_next(L);
        node_t *cond = parse_expr(L);
        if (L->tok == ')') lex_next(L);
        skip_nl(L);
        node_t *then_s = parse_stmt(L);
        skip_sep(L);
        node_t *else_s = NULL;
        if (L->tok == TK_ELSE) {
            lex_next(L);
            skip_nl(L);
            else_s = parse_stmt(L);
        }
        node_t *n = node_new(N_IF);
        n->a = cond;
        n->b = then_s;
        n->c = else_s;
        return n;
    }
    if (L->tok == TK_WHILE) {
        lex_next(L);
        if (L->tok == '(') lex_next(L);
        node_t *cond = parse_expr(L);
        if (L->tok == ')') lex_next(L);
        skip_nl(L);
        node_t *n = node_new(N_WHILE);
        n->a = cond;
        n->b = parse_stmt(L);
        return n;
    }
    if (L->tok == TK_DO) {
        lex_next(L);
        skip_nl(L);
        node_t *body = parse_stmt(L);
        skip_sep(L);
        if (L->tok == TK_WHILE) lex_next(L);
        if (L->tok == '(') lex_next(L);
        node_t *cond = parse_expr(L);
        if (L->tok == ')') lex_next(L);
        node_t *n = node_new(N_DO);
        n->a = body;
        n->b = cond;
        return n;
    }
    if (L->tok == TK_FOR) {
        lex_next(L);
        if (L->tok == '(') lex_next(L);
        // for (k in arr) の先読み判定
        lex_t saved = *L;
        if (L->tok == TK_ID) {
            char vname[128];
            snprintf(vname, sizeof vname, "%.127s", L->text);
            lex_next(L);
            if (L->tok == TK_IN) {
                lex_next(L);
                char aname[128];
                snprintf(aname, sizeof aname, "%.127s", L->text);
                lex_next(L);
                if (L->tok == ')') lex_next(L);
                skip_nl(L);
                node_t *n = node_new(N_FORIN);
                n->str = awk_strdupc(vname);
                n->a = node_new(N_VAR);
                n->a->str = awk_strdupc(aname);
                n->b = parse_stmt(L);
                return n;
            }
        }
        *L = saved;
        node_t *init = (L->tok == ';') ? NULL : parse_expr(L);
        if (L->tok == ';') lex_next(L);
        node_t *cond = (L->tok == ';') ? NULL : parse_expr(L);
        if (L->tok == ';') lex_next(L);
        node_t *step = (L->tok == ')') ? NULL : parse_expr(L);
        if (L->tok == ')') lex_next(L);
        skip_nl(L);
        node_t *n = node_new(N_FOR);
        n->a = init;
        n->b = cond;
        n->c = step;
        n->d = parse_stmt(L);
        return n;
    }
    if (L->tok == TK_PRINT || L->tok == TK_PRINTF) {
        uint8_t ty = (L->tok == TK_PRINT) ? N_PRINT : N_PRINTF;
        lex_next(L);
        node_t *n = node_new(ty);
        // print(...) / printf(...)（POSIX の括弧つきの形、2026-12-18）: 括弧の中の並びのあとが文の終わりなら
        // それを引数にする。そうでなければ（print (a)(b) の連結など）'(' の直後へ戻して読み直す
        if (L->tok == '(') {
            const uint32_t pos = L->pos;
            const bool ar = L->allow_regex;
            lex_next(L);
            skip_nl(L);
            node_t *args = parse_arg_list(L, ')');
            if (!L->err && L->tok == ')') {
                lex_next(L);
                if (L->tok == TK_NL || L->tok == ';' || L->tok == '}' || L->tok == TK_EOF) {
                    n->a = args;
                    return n;
                }
            }
            L->pos = pos;
            L->tok = '(';
            L->err = false;
            L->allow_regex = ar;
        }
        if (L->tok != TK_NL && L->tok != ';' && L->tok != '}' && L->tok != TK_EOF) {
            n->a = parse_arg_list(L, ';');
        }
        return n;
    }
    if (L->tok == TK_DELETE) {
        lex_next(L);
        node_t *n = node_new(N_DELETE);
        n->a = parse_primary(L);
        return n;
    }
    if (L->tok == TK_BREAK) { lex_next(L); return node_new(N_BREAK); }
    if (L->tok == TK_CONT) { lex_next(L); return node_new(N_CONT); }
    if (L->tok == TK_NEXT) { lex_next(L); return node_new(N_NEXT); }
    if (L->tok == TK_EXIT) {
        lex_next(L);
        node_t *n = node_new(N_EXIT);
        if (L->tok != TK_NL && L->tok != ';' && L->tok != '}' && L->tok != TK_EOF)
            n->a = parse_expr(L);
        return n;
    }
    node_t *e = parse_expr(L);
    if (!e) return NULL;
    node_t *n = node_new(N_EXPR_STMT);
    n->a = e;
    return n;
}

// ---- ルール ----
#define AWK_MAX_RULES 64u
enum { RK_NORMAL = 0, RK_BEGIN, RK_END };

typedef struct {
    uint8_t kind;
    node_t *pat1;
    node_t *pat2;
    bool in_range;
    node_t *action;
} rule_t;

static rule_t *g_rules;
static unsigned g_nrules;

static bool parse_program(const char *prog) {
    lex_t L;
    memset(&L, 0, sizeof L);
    L.src = prog;
    L.allow_regex = true;
    lex_next(&L);
    skip_sep(&L);
    while (L.tok != TK_EOF) {
        if (g_nrules >= AWK_MAX_RULES) {
            awk_err("awk: too many rules\n");
            return false;
        }
        rule_t *r = &g_rules[g_nrules];
        memset(r, 0, sizeof *r);
        if (L.tok == TK_BEGIN) {
            r->kind = RK_BEGIN;
            lex_next(&L);
            skip_nl(&L);
            r->action = parse_block(&L);
        } else if (L.tok == TK_END) {
            r->kind = RK_END;
            lex_next(&L);
            skip_nl(&L);
            r->action = parse_block(&L);
        } else if (L.tok == '{') {
            r->action = parse_block(&L);
        } else {
            r->pat1 = parse_expr(&L);
            if (!r->pat1) {
                awk_err("awk: syntax error\n");
                return false;
            }
            if (L.tok == ',') {
                lex_next(&L);
                skip_nl(&L);
                r->pat2 = parse_expr(&L);
            }
            skip_nl(&L);
            if (L.tok == '{') {
                r->action = parse_block(&L);
            } else {
                // 既定アクション: { print $0 }
                r->action = node_new(N_PRINT);
            }
        }
        if (L.err) {
            awk_err("awk: syntax error\n");
            return false;
        }
        g_nrules++;
        skip_sep(&L);
    }
    return !L.err;
}

// ---- 評価器 ----
static val_t eval_expr(node_t *n);
static void exec_stmt(node_t *n);

static char *eval_subscript(node_t *args) {
    sbuf_t b = {0};
    bool first = true;
    for (node_t *a = args; a; a = a->next) {
        if (!first) sb_ch(&b, '\034'); // SUBSEP
        first = false;
        val_t v = eval_expr(a);
        const char *s = v_as_str(&v);
        sb_add(&b, s, (uint32_t)strlen(s));
        v_free(&v);
    }
    char *r = awk_strdup(b.d ? b.d : "", b.len);
    sb_free(&b);
    return r;
}

static void assign_lval(node_t *lv, val_t *val) {
    if (!lv) return;
    if (lv->type == N_VAR) {
        var_t *v = var_get(lv->str);
        if (v) {
            v_free(&v->val);
            v->val = v_clone(val);
        }
    } else if (lv->type == N_FIELD) {
        val_t iv = eval_expr(lv->a);
        set_field((int)v_as_num(&iv), val);
        v_free(&iv);
    } else if (lv->type == N_INDEX) {
        var_t *v = var_get(lv->str);
        char *key = eval_subscript(lv->a);
        if (v && key) {
            arr_ent_t *e = arr_find(v, key, true);
            if (e) {
                v_free(&e->val);
                e->val = v_clone(val);
            }
        }
        awk_free(key);
    }
}

static void do_printf_buf(sbuf_t *out, const char *fmt, node_t *args) {
    node_t *cur = args;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { sb_ch(out, *p); continue; }
        p++;
        if (*p == '%') { sb_ch(out, '%'); continue; }
        char spec[32];
        unsigned si = 0;
        spec[si++] = '%';
        while (*p && strchr("-+ 0#", *p) && si < 24) spec[si++] = *p++;
        while (*p && isdigit((unsigned char)*p) && si < 24) spec[si++] = *p++;
        if (*p == '.' && si < 24) {
            spec[si++] = *p++;
            while (*p && isdigit((unsigned char)*p) && si < 24) spec[si++] = *p++;
        }
        if (!*p) break;
        char conv = *p;
        val_t v = cur ? eval_expr(cur) : v_strc("");
        if (cur) cur = cur->next;
        char tmp[256];
        if (conv == 's') {
            spec[si++] = 's';
            spec[si] = '\0';
            const char *sv = v_as_str(&v);
            if (si == 2) {
                sb_add(out, sv, (uint32_t)strlen(sv));
            } else {
                int len = snprintf(tmp, sizeof tmp, spec, sv);
                if (len > 0) sb_add(out, tmp, (uint32_t)(len < (int)sizeof tmp ? len : (int)sizeof tmp - 1));
            }
        } else if (conv == 'c') {
            char ch = v.is_num ? (char)(int)v.num : (v.str && v.str[0] ? v.str[0] : '\0');
            sb_ch(out, ch);
        } else if (conv == 'd' || conv == 'i') {
            spec[si++] = 'l'; spec[si++] = 'l'; spec[si++] = 'd'; spec[si] = '\0';
            int len = snprintf(tmp, sizeof tmp, spec, (long long)(int64_t)v_as_num(&v));
            if (len > 0) sb_add(out, tmp, (uint32_t)(len < (int)sizeof tmp ? len : (int)sizeof tmp - 1));
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
            spec[si++] = 'l'; spec[si++] = 'l'; spec[si++] = conv; spec[si] = '\0';
            int len = snprintf(tmp, sizeof tmp, spec, (unsigned long long)(uint64_t)v_as_num(&v));
            if (len > 0) sb_add(out, tmp, (uint32_t)(len < (int)sizeof tmp ? len : (int)sizeof tmp - 1));
        } else if (conv == 'f' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
            spec[si++] = conv; spec[si] = '\0';
            int len = snprintf(tmp, sizeof tmp, spec, v_as_num(&v));
            if (len > 0) sb_add(out, tmp, (uint32_t)(len < (int)sizeof tmp ? len : (int)sizeof tmp - 1));
        }
        v_free(&v);
    }
}

static val_t eval_sub_gsub(bool global, node_t *args) {
    if (!args || !args->next) return v_num(0);
    val_t rv = (args->type == N_RE) ? v_strc(args->str) : eval_expr(args);
    val_t repv = eval_expr(args->next);
    node_t *target_node = args->next->next;
    val_t tv = target_node ? eval_expr(target_node) : get_field(0);
    const char *pat = v_as_str(&rv);
    const char *rep = v_as_str(&repv);
    const char *src = v_as_str(&tv);
    uint32_t slen = (uint32_t)strlen(src);
    sbuf_t out = {0};
    uint32_t pos = 0, cnt = 0;
    while (pos <= slen) {
        uint32_t ms = 0, me = 0;
        if (!re_find(pat, src, slen, pos, &ms, &me)) break;
        sb_add(&out, src + pos, ms - pos);
        for (const char *r = rep; *r; r++) {
            if (*r == '&') sb_add(&out, src + ms, me - ms);
            else if (*r == '\\' && r[1] == '&') { sb_ch(&out, '&'); r++; }
            else sb_ch(&out, *r);
        }
        cnt++;
        if (!global) { pos = me; break; }
        if (me == ms) {
            if (me < slen) { sb_ch(&out, src[me]); pos = me + 1u; }
            else { pos = slen + 1u; break; }
        } else {
            pos = me;
        }
    }
    if (cnt > 0) {
        if (pos < slen) sb_add(&out, src + pos, slen - pos);
        val_t nv = v_str(out.d ? out.d : "", out.len);
        if (target_node) assign_lval(target_node, &nv);
        else set_field(0, &nv);
        v_free(&nv);
    }
    sb_free(&out);
    v_free(&rv);
    v_free(&repv);
    v_free(&tv);
    return v_num((double)cnt);
}

static val_t eval_call(const char *fn, node_t *args) {
    if (strcmp(fn, "length") == 0) {
        if (!args) return v_num((double)(G->line0 ? strlen(G->line0) : 0u));
        val_t v = eval_expr(args);
        double len = (double)strlen(v_as_str(&v));
        v_free(&v);
        return v_num(len);
    }
    if (strcmp(fn, "substr") == 0 && args && args->next) {
        val_t sv = eval_expr(args);
        val_t pv = eval_expr(args->next);
        const char *s = v_as_str(&sv);
        uint32_t sl = (uint32_t)strlen(s);
        int st = (int)v_as_num(&pv) - 1;
        if (st < 0) st = 0;
        uint32_t take = (uint32_t)st < sl ? (sl - (uint32_t)st) : 0u;
        if (args->next->next) {
            val_t lv = eval_expr(args->next->next);
            int l = (int)v_as_num(&lv);
            if (l < 0) l = 0;
            if ((uint32_t)l < take) take = (uint32_t)l;
            v_free(&lv);
        }
        val_t r = v_str((uint32_t)st < sl ? s + st : "", take);
        v_free(&sv);
        v_free(&pv);
        return r;
    }
    if (strcmp(fn, "index") == 0 && args && args->next) {
        val_t sv = eval_expr(args);
        val_t tv = eval_expr(args->next);
        const char *s = v_as_str(&sv);
        const char *t = v_as_str(&tv);
        const char *f = strstr(s, t);
        double res = f ? (double)((f - s) + 1) : 0.0;
        v_free(&sv);
        v_free(&tv);
        return v_num(res);
    }
    if (strcmp(fn, "tolower") == 0 && args) {
        val_t v = eval_expr(args);
        char *s = awk_strdupc(v_as_str(&v));
        for (char *p = s; p && *p; p++) *p = (char)tolower((unsigned char)*p);
        v_free(&v);
        val_t r = {0.0, s, 0, 1};
        return r;
    }
    if (strcmp(fn, "toupper") == 0 && args) {
        val_t v = eval_expr(args);
        char *s = awk_strdupc(v_as_str(&v));
        for (char *p = s; p && *p; p++) *p = (char)toupper((unsigned char)*p);
        v_free(&v);
        val_t r = {0.0, s, 0, 1};
        return r;
    }
    if (strcmp(fn, "sprintf") == 0 && args) {
        val_t fv = eval_expr(args);
        sbuf_t b = {0};
        do_printf_buf(&b, v_as_str(&fv), args->next);
        v_free(&fv);
        val_t r = v_str(b.d ? b.d : "", b.len);
        sb_free(&b);
        return r;
    }
    if (strcmp(fn, "split") == 0 && args && args->next && args->next->type == N_VAR) {
        val_t sv = eval_expr(args);
        var_t *av = var_get(args->next->str);
        val_t fsv = args->next->next
            ? ((args->next->next->type == N_RE) ? v_strc(args->next->next->str) : eval_expr(args->next->next))
            : v_strc(var_get_str("FS"));
        char **parts = (char **)awk_alloc(AWK_MAX_FIELDS * sizeof(char *));
        uint32_t cnt = 0;
        if (av && parts) {
            arr_clear(av);
            cnt = split_str(v_as_str(&sv), v_as_str(&fsv), parts, AWK_MAX_FIELDS);
            for (uint32_t i = 0; i < cnt; i++) {
                char kbuf[16];
                snprintf(kbuf, sizeof kbuf, "%lu", (unsigned long)(i + 1u));
                arr_ent_t *e = arr_find(av, kbuf, true);
                if (e) {
                    v_free(&e->val);
                    e->val = v_strc(parts[i]);
                }
                awk_free(parts[i]);
            }
        }
        awk_free(parts);
        v_free(&sv);
        v_free(&fsv);
        return v_num((double)cnt);
    }
    if (strcmp(fn, "sub") == 0) return eval_sub_gsub(false, args);
    if (strcmp(fn, "gsub") == 0) return eval_sub_gsub(true, args);
    if (strcmp(fn, "int") == 0 && args) {
        val_t v = eval_expr(args);
        double d = trunc(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "sqrt") == 0 && args) {
        val_t v = eval_expr(args);
        double d = sqrt(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "sin") == 0 && args) {
        val_t v = eval_expr(args);
        double d = sin(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "cos") == 0 && args) {
        val_t v = eval_expr(args);
        double d = cos(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "log") == 0 && args) {
        val_t v = eval_expr(args);
        double d = log(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "exp") == 0 && args) {
        val_t v = eval_expr(args);
        double d = exp(v_as_num(&v));
        v_free(&v);
        return v_num(d);
    }
    if (strcmp(fn, "rand") == 0) {
        G->rng_state = G->rng_state * 1664525u + 1013904223u;
        return v_num((double)(G->rng_state >> 8) / 16777216.0);
    }
    if (strcmp(fn, "srand") == 0) {
        uint32_t old = G->rng_state;
        if (args) {
            val_t v = eval_expr(args);
            G->rng_state = (uint32_t)v_as_num(&v);
            v_free(&v);
        } else {
            G->rng_state = 1u;
        }
        return v_num((double)old);
    }
    return v_num(0);
}

static val_t eval_expr(node_t *n) {
    if (!n) return v_num(0);
    switch (n->type) {
    case N_NUM: return v_num(n->num);
    case N_STR: return v_strc(n->str);
    case N_RE: {
        // 単独 /re/ は $0 ~ /re/
        const char *s = G->line0 ? G->line0 : "";
        return v_num(re_find(n->str, s, (uint32_t)strlen(s), 0, NULL, NULL) ? 1.0 : 0.0);
    }
    case N_VAR: {
        var_t *v = var_get(n->str);
        return v ? v_clone(&v->val) : v_num(0);
    }
    case N_FIELD: {
        val_t iv = eval_expr(n->a);
        val_t r = get_field((int)v_as_num(&iv));
        v_free(&iv);
        return r;
    }
    case N_INDEX: {
        var_t *v = var_get(n->str);
        char *k = eval_subscript(n->a);
        val_t r = v_strc("");
        r.is_num = 1;
        if (v && k) {
            arr_ent_t *e = arr_find(v, k, false);
            if (e) { v_free(&r); r = v_clone(&e->val); }
        }
        awk_free(k);
        return r;
    }
    case N_UNARY: {
        val_t a = eval_expr(n->a);
        val_t r;
        if (n->op == '!') r = v_num(v_truthy(&a) ? 0.0 : 1.0);
        else if (n->op == '-') r = v_num(-v_as_num(&a));
        else r = v_num(v_as_num(&a));
        v_free(&a);
        return r;
    }
    case N_INCDEC: {
        val_t cur = eval_expr(n->a);
        double old = v_as_num(&cur);
        v_free(&cur);
        double nw = (n->op == TK_INC) ? (old + 1.0) : (old - 1.0);
        val_t nv = v_num(nw);
        assign_lval(n->a, &nv);
        v_free(&nv);
        return v_num(n->num ? old : nw);
    }
    case N_CONCAT: {
        val_t a = eval_expr(n->a);
        val_t b = eval_expr(n->b);
        const char *sa = v_as_str(&a);
        const char *sb = v_as_str(&b);
        uint32_t la = (uint32_t)strlen(sa), lb = (uint32_t)strlen(sb);
        char *res = (char *)awk_alloc(la + lb + 1u);
        if (res) {
            if (la) memcpy(res, sa, la);
            if (lb) memcpy(res + la, sb, lb);
            res[la + lb] = '\0';
        }
        v_free(&a);
        v_free(&b);
        val_t r = {0.0, res, 0, 1};
        return r;
    }
    case N_IN: {
        var_t *v = var_get(n->str);
        char *k = eval_subscript(n->a);
        bool hit = (v && k && arr_find(v, k, false) != NULL);
        awk_free(k);
        return v_num(hit ? 1.0 : 0.0);
    }
    case N_TERN: {
        val_t c = eval_expr(n->a);
        bool t = v_truthy(&c);
        v_free(&c);
        return eval_expr(t ? n->b : n->c);
    }
    case N_ASSIGN: {
        val_t rhs = eval_expr(n->b);
        if (n->op == '=') {
            assign_lval(n->a, &rhs);
            return rhs;
        }
        val_t lhs = eval_expr(n->a);
        double a = v_as_num(&lhs), b = v_as_num(&rhs), res = a;
        v_free(&lhs);
        v_free(&rhs);
        if (n->op == TK_ADDEQ) res = a + b;
        else if (n->op == TK_SUBEQ) res = a - b;
        else if (n->op == TK_MULEQ) res = a * b;
        else if (n->op == TK_DIVEQ) res = (b != 0.0) ? (a / b) : 0.0;
        else if (n->op == TK_MODEQ) res = (b != 0.0) ? fmod(a, b) : 0.0;
        val_t nv = v_num(res);
        assign_lval(n->a, &nv);
        return nv;
    }
    case N_BIN: {
        if (n->op == TK_AND) {
            val_t a = eval_expr(n->a);
            if (!v_truthy(&a)) { v_free(&a); return v_num(0); }
            v_free(&a);
            val_t b = eval_expr(n->b);
            double r = v_truthy(&b) ? 1.0 : 0.0;
            v_free(&b);
            return v_num(r);
        }
        if (n->op == TK_OR) {
            val_t a = eval_expr(n->a);
            if (v_truthy(&a)) { v_free(&a); return v_num(1); }
            v_free(&a);
            val_t b = eval_expr(n->b);
            double r = v_truthy(&b) ? 1.0 : 0.0;
            v_free(&b);
            return v_num(r);
        }
        if (n->op == '~' || n->op == TK_NMATCH) {
            val_t a = eval_expr(n->a);
            const char *s = v_as_str(&a);
            const char *pat = NULL;
            val_t bv = {0};
            if (n->b && n->b->type == N_RE) pat = n->b->str;
            else { bv = eval_expr(n->b); pat = v_as_str(&bv); }
            bool m = re_find(pat, s, (uint32_t)strlen(s), 0, NULL, NULL);
            v_free(&a);
            v_free(&bv);
            return v_num((n->op == '~' ? m : !m) ? 1.0 : 0.0);
        }
        val_t a = eval_expr(n->a);
        val_t b = eval_expr(n->b);
        double res = 0.0;
        if (n->op == '+') res = v_as_num(&a) + v_as_num(&b);
        else if (n->op == '-') res = v_as_num(&a) - v_as_num(&b);
        else if (n->op == '*') res = v_as_num(&a) * v_as_num(&b);
        else if (n->op == '/') { double db = v_as_num(&b); res = db != 0.0 ? v_as_num(&a) / db : 0.0; }
        else if (n->op == '%') { double db = v_as_num(&b); res = db != 0.0 ? fmod(v_as_num(&a), db) : 0.0; }
        else if (n->op == '^') res = pow(v_as_num(&a), v_as_num(&b));
        else {
            int c = v_cmp(&a, &b);
            if (n->op == TK_EQ) res = (c == 0);
            else if (n->op == TK_NE) res = (c != 0);
            else if (n->op == '<') res = (c < 0);
            else if (n->op == TK_LE) res = (c <= 0);
            else if (n->op == '>') res = (c > 0);
            else if (n->op == TK_GE) res = (c >= 0);
        }
        v_free(&a);
        v_free(&b);
        return v_num(res);
    }
    case N_CALL: return eval_call(n->str, n->a);
    default: return v_num(0);
    }
}

static void exec_stmt(node_t *n) {
    if (!n || G->exit_flag || G->next_flag || G->break_flag || G->cont_flag || awk_stop())
        return;
    switch (n->type) {
    case N_BLOCK:
        for (node_t *s = n->a; s; s = s->next) {
            exec_stmt(s);
            if (G->exit_flag || G->next_flag || G->break_flag || G->cont_flag || awk_stop())
                break;
        }
        break;
    case N_EXPR_STMT: {
        val_t v = eval_expr(n->a);
        v_free(&v);
        break;
    }
    case N_IF: {
        val_t c = eval_expr(n->a);
        bool t = v_truthy(&c);
        v_free(&c);
        exec_stmt(t ? n->b : n->c);
        break;
    }
    case N_WHILE:
        while (!G->exit_flag && !G->next_flag && !awk_stop()) {
            val_t c = eval_expr(n->a);
            bool t = v_truthy(&c);
            v_free(&c);
            if (!t) break;
            exec_stmt(n->b);
            if (G->break_flag) { G->break_flag = false; break; }
            if (G->cont_flag) G->cont_flag = false;
        }
        break;
    case N_DO:
        do {
            exec_stmt(n->a);
            if (G->break_flag) { G->break_flag = false; break; }
            if (G->cont_flag) G->cont_flag = false;
            if (G->exit_flag || G->next_flag || awk_stop()) break;
            val_t c = eval_expr(n->b);
            bool t = v_truthy(&c);
            v_free(&c);
            if (!t) break;
        } while (true);
        break;
    case N_FOR:
        if (n->a) { val_t v = eval_expr(n->a); v_free(&v); }
        while (!G->exit_flag && !G->next_flag && !awk_stop()) {
            if (n->b) {
                val_t c = eval_expr(n->b);
                bool t = v_truthy(&c);
                v_free(&c);
                if (!t) break;
            }
            exec_stmt(n->d);
            if (G->break_flag) { G->break_flag = false; break; }
            if (G->cont_flag) G->cont_flag = false;
            if (G->exit_flag || G->next_flag) break;
            if (n->c) { val_t v = eval_expr(n->c); v_free(&v); }
        }
        break;
    case N_FORIN: {
        var_t *av = var_get(n->a->str);
        if (!av) break;
        for (arr_ent_t *e = av->arr; e && !G->exit_flag && !G->next_flag && !awk_stop(); e = e->next) {
            var_set_str(n->str, e->key);
            exec_stmt(n->b);
            if (G->break_flag) { G->break_flag = false; break; }
            if (G->cont_flag) G->cont_flag = false;
        }
        break;
    }
    case N_PRINT: {
        const char *ofs = var_get_str("OFS");
        const char *ors = var_get_str("ORS");
        sbuf_t b = {0};
        if (!n->a) {
            if (G->line0) sb_add(&b, G->line0, (uint32_t)strlen(G->line0));
        } else {
            bool first = true;
            for (node_t *a = n->a; a; a = a->next) {
                if (!first) sb_add(&b, ofs, (uint32_t)strlen(ofs));
                first = false;
                val_t v = eval_expr(a);
                const char *s = v_as_str(&v);
                sb_add(&b, s, (uint32_t)strlen(s));
                v_free(&v);
            }
        }
        sb_add(&b, ors, (uint32_t)strlen(ors));
        if (b.d && b.len) awk_out(b.d, b.len);
        sb_free(&b);
        break;
    }
    case N_PRINTF: {
        if (!n->a) break;
        val_t fv = eval_expr(n->a);
        sbuf_t b = {0};
        do_printf_buf(&b, v_as_str(&fv), n->a->next);
        if (b.d && b.len) awk_out(b.d, b.len);
        sb_free(&b);
        v_free(&fv);
        break;
    }
    case N_DELETE:
        if (n->a && n->a->type == N_INDEX) {
            var_t *v = var_get(n->a->str);
            char *k = eval_subscript(n->a->a);
            if (v && k) arr_del(v, k);
            awk_free(k);
        } else if (n->a && n->a->type == N_VAR) {
            var_t *v = var_get(n->a->str);
            if (v) arr_clear(v);
        }
        break;
    case N_BREAK: G->break_flag = true; break;
    case N_CONT: G->cont_flag = true; break;
    case N_NEXT: G->next_flag = true; break;
    case N_EXIT:
        if (n->a) {
            val_t v = eval_expr(n->a);
            G->exit_code = (int)v_as_num(&v);
            v_free(&v);
        }
        G->exit_flag = true;
        break;
    default: break;
    }
}

static void process_buffer(const char *fname, const char *buf, uint32_t len) {
    var_set_str("FILENAME", fname);
    G->fnr = 0;
    uint32_t pos = 0;
    while (pos < len && !G->exit_flag && !awk_stop()) {
        uint32_t st = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        uint32_t end = pos;
        if (end > st && buf[end - 1u] == '\r') end--;
        if (pos < len && buf[pos] == '\n') pos++;
        G->nr++;
        G->fnr++;
        var_set_num("NR", (double)G->nr);
        var_set_num("FNR", (double)G->fnr);
        set_record(buf + st, end - st);
        G->next_flag = false;
        for (unsigned i = 0; i < g_nrules && !G->exit_flag && !G->next_flag; i++) {
            rule_t *r = &g_rules[i];
            if (r->kind != RK_NORMAL) continue;
            bool run = false;
            if (!r->pat1) {
                run = true;
            } else if (!r->pat2) {
                val_t v = eval_expr(r->pat1);
                run = v_truthy(&v);
                v_free(&v);
            } else {
                if (!r->in_range) {
                    val_t v = eval_expr(r->pat1);
                    if (v_truthy(&v)) { run = true; r->in_range = true; }
                    v_free(&v);
                } else {
                    run = true;
                }
                if (r->in_range) {
                    val_t v2 = eval_expr(r->pat2);
                    if (v_truthy(&v2)) r->in_range = false;
                    v_free(&v2);
                }
            }
            if (run) exec_stmt(r->action);
        }
    }
}

static int run_awk(int argc, char **argv) {
    G = (awk_vm_t *)awk_alloc(sizeof(awk_vm_t));
    g_rules = (rule_t *)awk_alloc(AWK_MAX_RULES * sizeof(rule_t));
    if (!G || !g_rules) {
        awk_err("awk: out of memory\n");
        awk_free(G);
        awk_free(g_rules);
        return 1;
    }
    memset(G, 0, sizeof *G);
    G->rng_state = 1u;
    g_pool = NULL;
    g_nrules = 0;

    var_set_str("FS", " ");
    var_set_str("OFS", " ");
    var_set_str("ORS", "\n");
    var_set_str("RS", "\n");
    var_set_num("NR", 0);
    var_set_num("NF", 0);
    var_set_num("FNR", 0);

    const char *prog = NULL;
    bool prog_owned = false;
    const char *files[32];
    unsigned nfiles = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-F") == 0 && i + 1 < argc) {
            var_set_str("FS", argv[++i]);
        } else if (a[0] == '-' && a[1] == 'F' && a[2] != '\0') {
            var_set_str("FS", a + 2);
        } else if (strcmp(a, "-v") == 0 && i + 1 < argc) {
            const char *kv = argv[++i];
            const char *eq = strchr(kv, '=');
            if (eq) {
                char k[128];
                size_t kl = (size_t)(eq - kv);
                if (kl >= sizeof k) kl = sizeof k - 1;
                memcpy(k, kv, kl);
                k[kl] = '\0';
                double d = 0;
                if (str_is_num(eq + 1, &d)) var_set_num(k, d);
                else var_set_str(k, eq + 1);
            }
        } else if (strcmp(a, "-f") == 0 && i + 1 < argc) {
            uint32_t flen = 0;
            char *fb = awk_read_file(argv[++i], &flen);
            if (!fb) {
                awk_err("awk: cannot read program file\n");
                return 1;
            }
            if (prog_owned) awk_free((void *)prog);
            prog = fb;
            prog_owned = true;
        } else if (!prog) {
            prog = a;
        } else if (nfiles < 32) {
            files[nfiles++] = a;
        }
    }

    if (!prog) {
        awk_err("usage: awk [-F fs] [-v var=val] [-f progfile] 'program' [FILE...]\n");
        goto done;
    }
    if (!parse_program(prog)) {
        G->exit_code = 1;
        goto done;
    }

    // BEGIN ルール
    for (unsigned i = 0; i < g_nrules && !G->exit_flag; i++) {
        if (g_rules[i].kind == RK_BEGIN) exec_stmt(g_rules[i].action);
    }

    // 通常ルールがあるときだけ入力を読む
    bool has_main = false;
    for (unsigned i = 0; i < g_nrules; i++) {
        if (g_rules[i].kind == RK_NORMAL) has_main = true;
    }
    if (has_main && !G->exit_flag) {
        if (nfiles == 0) {
            uint32_t slen = 0;
            char *sb = awk_read_stdin(&slen);
            if (sb) {
                process_buffer("", sb, slen);
                awk_free(sb);
            } else
                G->exit_code = 2;
        } else {
            for (unsigned i = 0; i < nfiles && !G->exit_flag; i++) {
                uint32_t flen = 0;
                char *fb = awk_read_file(files[i], &flen);
                if (!fb) {
                    awk_err("awk: cannot open ");
                    awk_err(files[i]);
                    awk_err("\n");
                    G->exit_code = 1;
                    continue;
                }
                process_buffer(files[i], fb, flen);
                awk_free(fb);
            }
        }
    }

    // END ルール
    bool saved_exit = G->exit_flag;
    G->exit_flag = false;
    for (unsigned i = 0; i < g_nrules && !G->exit_flag; i++) {
        if (g_rules[i].kind == RK_END) exec_stmt(g_rules[i].action);
    }
    if (saved_exit && !G->exit_flag) G->exit_flag = true;

done: ;
    int rc = G->exit_code;
    if (prog_owned) awk_free((void *)prog);
    fields_clear();
    awk_free(G->line0);
    var_t *v = G->vars;
    while (v) {
        var_t *nx = v->next;
        awk_free(v->name);
        v_free(&v->val);
        arr_clear(v);
        awk_free(v);
        v = nx;
    }
    pool_free_all();
    awk_free(g_rules);
    awk_free(G);
    G = NULL;
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_awk(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_awk(argc, argv);
}
#endif
