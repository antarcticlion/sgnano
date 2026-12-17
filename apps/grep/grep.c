// grep: テキスト・ディレクトリから正規表現または固定文字列を検索する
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

#define GREP_MAX_BUF (4u * 1024u * 1024u)
#define GREP_MAX_PATS 64u
#define GREP_MAX_DEPTH 32u

#ifdef SGX_HOST_TEST
static void *g_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void g_free(void *p) { free(p); }
static void g_out(const char *s, uint32_t n) { if (n) fwrite(s, 1, n, stdout); }
static void g_err(const char *s) { fputs(s, stderr); }
static bool g_stop(void) { return false; }
static bool g_stat_dir(const char *path, bool *is_dir) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    *is_dir = S_ISDIR(st.st_mode);
    return true;
}
static char *g_read_file(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > GREP_MAX_BUF) { fclose(fp); return NULL; }
    rewind(fp);
    char *b = (char *)g_alloc((uint32_t)sz + 1u);
    if (!b) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(b, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    b[got] = '\0';
    *out_len = (uint32_t)got;
    return b;
}
static char *g_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)g_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= GREP_MAX_BUF) break;
        if (cap - n < 4096u && cap < GREP_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > GREP_MAX_BUF) nc = GREP_MAX_BUF;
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
extern const sgx_api_t *sgx;
static void *g_alloc(uint32_t n) { return sgx->psram_alloc(n ? n : 1u, 4u); }
static void g_free(void *p) { if (p) sgx->psram_free(p); }
static void g_out(const char *s, uint32_t n) { if (n) sgx->term_write(s, n); }
static void g_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static bool g_stop(void) { return sgx->stop_requested(); }
static bool g_stat_dir(const char *path, bool *is_dir) {
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0) {
        size_t rl = strlen(path);
        if ((rl == 2 && path[1] == ':') || (rl == 3 && path[1] == ':' && path[2] == '/')) {
            *is_dir = true;
            return true;
        }
        return false;
    }
    *is_dir = st.is_dir;
    return true;
}
static char *g_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir || st.size > GREP_MAX_BUF) return NULL;
    char *b = (char *)g_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u && sgx->read_file(path, b, st.size, &got) != 0) {
        g_free(b);
        return NULL;
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
static char *g_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)g_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= GREP_MAX_BUF || g_stop()) break;
        if (cap - n < 4096u && cap < GREP_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > GREP_MAX_BUF) nc = GREP_MAX_BUF;
            char *nb = (char *)g_alloc(nc + 1u);
            if (!nb) break;
            if (n) memcpy(nb, b, n);
            g_free(b);
            b = nb;
            cap = nc;
        }
        int r = sgx->stdin_read ? sgx->stdin_read(b + n, cap - n) : -1;
        if (r <= 0) break;
        n += (uint32_t)r;
    }
    b[n] = '\0';
    *out_len = n;
    return b;
}
#endif

static void g_puts(const char *s) { g_out(s, (uint32_t)strlen(s)); }

static bool is_word_ch(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static uint8_t fold_u8(uint8_t c, bool icase) {
    return (icase && c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32) : c;
}

// ---- 軽量 ERE 正規表現エンジン（グループ・選択 | 対応）----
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
} gre_t;

static void re_cset(uint8_t cset[32], uint8_t c, bool icase) {
    cset[c >> 3] |= (uint8_t)(1u << (c & 7u));
    if (icase) {
        if (c >= 'A' && c <= 'Z') {
            uint8_t lc = (uint8_t)(c + 32);
            cset[lc >> 3] |= (uint8_t)(1u << (lc & 7u));
        } else if (c >= 'a' && c <= 'z') {
            uint8_t uc = (uint8_t)(c - 32);
            cset[uc >> 3] |= (uint8_t)(1u << (uc & 7u));
        }
    }
}

static void re_compile_branch(re_branch_t *b, const char *s, const char *end, bool icase) {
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
                    for (unsigned c = c1; c <= c2; c++) re_cset(t.cset, (uint8_t)c, icase);
                } else {
                    re_cset(t.cset, c1, icase);
                }
            }
            if (p < end && *p == ']') p++;
        } else if (*p == '\\' && p + 1 < end) {
            p++;
            if (*p == 'd') { t.type = RT_DIGIT; p++; }
            else if (*p == 's') { t.type = RT_SPACE; p++; }
            else if (*p == 'w') { t.type = RT_WORD; p++; }
            else if (*p == 't') { t.type = RT_LIT; t.ch = '\t'; p++; }
            else { t.type = RT_LIT; t.ch = fold_u8((uint8_t)*p++, icase); }
        } else {
            t.type = RT_LIT;
            t.ch = fold_u8((uint8_t)*p++, icase);
        }
        if (t.type != RT_BOL && t.type != RT_EOL && p < end &&
            (*p == '*' || *p == '+' || *p == '?')) {
            t.quant = (uint8_t)*p++;
        }
        b->tok[b->ntok++] = t;
    }
}

static void re_compile_range(gre_t *re, const char *s, const char *end, bool icase) {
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
                re_compile_branch(&re->br[re->nbr++], start, p, icase);
                start = p + 1;
            }
        }
        p++;
    }
    if (re->nbr < 8) re_compile_branch(&re->br[re->nbr++], start, p, icase);
}

static bool re_tok_ok(const re_tok_t *t, uint8_t c, bool icase) {
    switch (t->type) {
    case RT_LIT: return fold_u8(c, icase) == t->ch;
    case RT_ANY: return c != '\n';
    case RT_DIGIT: return c >= '0' && c <= '9';
    case RT_SPACE: return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    case RT_WORD: return is_word_ch(c);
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
    bool icase;
    uint8_t depth;
} re_ex_t;

static bool re_run_br(re_ex_t *ex, uint16_t ti, uint32_t pos);

static bool re_grp_once(re_ex_t *ex, const re_tok_t *t, uint32_t pos, uint32_t *out_end) {
    if (ex->depth >= 8) return false;
    gre_t *sub = (gre_t *)g_alloc(sizeof(gre_t));
    if (!sub) return false;
    re_compile_range(sub, t->grp_s, t->grp_e, ex->icase);
    bool hit = false;
    for (uint8_t bi = 0; bi < sub->nbr; bi++) {
        re_ex_t sex = {&sub->br[bi], ex->s, ex->slen, ex->steps, pos, ex->icase, (uint8_t)(ex->depth + 1u)};
        if (re_run_br(&sex, 0, pos)) {
            ex->steps = sex.steps;
            *out_end = sex.end_pos;
            hit = true;
            break;
        }
        ex->steps = sex.steps;
    }
    g_free(sub);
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
            gre_t *sub = (gre_t *)g_alloc(sizeof(gre_t));
            if (!sub) return false;
            re_compile_range(sub, t->grp_s, t->grp_e, ex->icase);
            bool hit = false;
            for (uint8_t bi = 0; bi < sub->nbr; bi++) {
                re_ex_t sex = {&sub->br[bi], ex->s, ex->slen, ex->steps, pos, ex->icase, (uint8_t)(ex->depth + 1u)};
                if (re_run_br(&sex, 0, pos)) {
                    ex->steps = sex.steps;
                    if (re_run_br(ex, (uint16_t)(ti + 1u), sex.end_pos)) { hit = true; break; }
                } else {
                    ex->steps = sex.steps;
                }
            }
            g_free(sub);
            return hit;
        }
        if (t->quant == '?') {
            uint32_t ep = pos;
            if (re_grp_once(ex, t, pos, &ep) && re_run_br(ex, (uint16_t)(ti + 1u), ep)) return true;
            return re_run_br(ex, (uint16_t)(ti + 1u), pos);
        }
        uint32_t ends[64], cnt = 0, cur = pos;
        ends[cnt++] = cur;
        while (cnt < 64) {
            uint32_t ep = cur;
            if (!re_grp_once(ex, t, cur, &ep) || ep <= cur) break;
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
        return pos < ex->slen && re_tok_ok(t, (uint8_t)ex->s[pos], ex->icase) &&
               re_run_br(ex, (uint16_t)(ti + 1u), pos + 1u);
    }
    if (t->quant == '?') {
        if (pos < ex->slen && re_tok_ok(t, (uint8_t)ex->s[pos], ex->icase) &&
            re_run_br(ex, (uint16_t)(ti + 1u), pos + 1u)) return true;
        return re_run_br(ex, (uint16_t)(ti + 1u), pos);
    }
    uint32_t min_c = (t->quant == '+') ? 1u : 0u;
    uint32_t mp = pos;
    while (mp < ex->slen && re_tok_ok(t, (uint8_t)ex->s[mp], ex->icase)) mp++;
    if ((mp - pos) < min_c) return false;
    for (uint32_t p = mp;; p--) {
        if (re_run_br(ex, (uint16_t)(ti + 1u), p)) return true;
        if (p == pos + min_c) break;
    }
    return false;
}

typedef struct {
    const char *raw;
    gre_t *re;
} pat_t;

typedef struct {
    pat_t pats[GREP_MAX_PATS];
    uint32_t npats;
    char *owned[GREP_MAX_PATS];
    uint32_t nowned;
    bool fixed, icase, invert, line_num, count_only;
    bool files_with, files_without, no_fname, with_fname;
    bool word_only, only_match, quiet, recursive;
    int max_count;
    int ctx_before, ctx_after;
    bool many_files;
    uint64_t total_matches;
    int err_rc;
} grep_ctx_t;

static bool word_ok(const char *s, uint32_t slen, uint32_t ms, uint32_t me) {
    if (ms > 0 && is_word_ch((unsigned char)s[ms - 1u])) return false;
    if (me < slen && is_word_ch((unsigned char)s[me])) return false;
    return true;
}

static bool find_match(const grep_ctx_t *ctx, const char *s, uint32_t slen,
                       uint32_t start, uint32_t *out_s, uint32_t *out_e) {
    for (uint32_t pi = 0; pi < ctx->npats; pi++) {
        if (ctx->fixed) {
            const char *p = ctx->pats[pi].raw;
            uint32_t pl = (uint32_t)strlen(p);
            if (pl == 0u) {
                if (!ctx->word_only || word_ok(s, slen, start, start)) {
                    *out_s = start; *out_e = start; return true;
                }
                continue;
            }
            for (uint32_t pos = start; pos + pl <= slen; pos++) {
                uint32_t k = 0;
                while (k < pl && fold_u8((uint8_t)s[pos + k], ctx->icase) ==
                                 fold_u8((uint8_t)p[k], ctx->icase)) k++;
                if (k == pl && (!ctx->word_only || word_ok(s, slen, pos, pos + pl))) {
                    *out_s = pos; *out_e = pos + pl; return true;
                }
            }
        } else {
            const gre_t *re = ctx->pats[pi].re;
            if (!re) continue;
            for (uint32_t pos = start; pos <= slen; pos++) {
                for (uint8_t bi = 0; bi < re->nbr; bi++) {
                    if (pos > 0 && re->br[bi].ntok > 0 && re->br[bi].tok[0].type == RT_BOL)
                        continue;
                    re_ex_t ex = {&re->br[bi], s, slen, 0, pos, ctx->icase, 0};
                    if (re_run_br(&ex, 0, pos)) {
                        if (!ctx->word_only || word_ok(s, slen, pos, ex.end_pos)) {
                            *out_s = pos; *out_e = ex.end_pos; return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

static void print_prefix(const grep_ctx_t *ctx, const char *fname, uint32_t lno, char sep) {
    bool show_fn = ctx->with_fname || (ctx->many_files && !ctx->no_fname);
    if (show_fn && fname) {
        g_puts(fname);
        g_out(&sep, 1u);
    }
    if (ctx->line_num) {
        char nb[24];
        int nn = snprintf(nb, sizeof nb, "%lu%c", (unsigned long)lno, sep);
        if (nn > 0) g_out(nb, (uint32_t)nn);
    }
}

typedef struct {
    const char *s;
    uint32_t len;
} gl_t;

static void grep_buffer(grep_ctx_t *ctx, const char *fname, const char *buf, uint32_t len) {
    uint32_t nlines = 0;
    for (uint32_t i = 0; i < len; i++) if (buf[i] == '\n') nlines++;
    if (len > 0 && buf[len - 1] != '\n') nlines++;

    gl_t *lines = nlines ? (gl_t *)g_alloc(nlines * (uint32_t)sizeof(gl_t)) : NULL;
    uint8_t *matched = nlines ? (uint8_t *)g_alloc(nlines) : NULL;
    if (nlines && (!lines || !matched)) {
        g_free(lines);
        g_free(matched);
        return;
    }
    if (matched) memset(matched, 0, nlines);

    uint32_t p = 0, li = 0;
    while (p < len && li < nlines) {
        uint32_t s = p;
        while (p < len && buf[p] != '\n') p++;
        uint32_t e = p;
        if (e > s && buf[e - 1] == '\r') e--;
        lines[li].s = buf + s;
        lines[li].len = e - s;
        li++;
        if (p < len && buf[p] == '\n') p++;
    }

    uint32_t cnt = 0;
    for (uint32_t i = 0; i < li && !g_stop(); i++) {
        uint32_t ms = 0, me = 0;
        bool hit = find_match(ctx, lines[i].s, lines[i].len, 0, &ms, &me);
        if (ctx->invert) hit = !hit;
        if (hit) {
            matched[i] = 1;
            cnt++;
            ctx->total_matches++;
            if (ctx->quiet) { g_free(lines); g_free(matched); return; }
            if (ctx->max_count > 0 && (int)cnt >= ctx->max_count) break;
        }
    }

    if (ctx->files_with) {
        if (cnt > 0) { g_puts(fname ? fname : "(standard input)"); g_puts("\n"); }
        g_free(lines); g_free(matched);
        return;
    }
    if (ctx->files_without) {
        if (cnt == 0) { g_puts(fname ? fname : "(standard input)"); g_puts("\n"); }
        g_free(lines); g_free(matched);
        return;
    }
    if (ctx->count_only) {
        bool show_fn = ctx->with_fname || (ctx->many_files && !ctx->no_fname);
        if (show_fn && fname) { g_puts(fname); g_puts(":"); }
        char cb[32];
        snprintf(cb, sizeof cb, "%lu\n", (unsigned long)cnt);
        g_puts(cb);
        g_free(lines); g_free(matched);
        return;
    }

    if (ctx->only_match && !ctx->invert) {
        for (uint32_t i = 0; i < li && !g_stop(); i++) {
            if (!matched[i]) continue;
            uint32_t pos = 0;
            while (pos <= lines[i].len) {
                uint32_t ms = 0, me = 0;
                if (!find_match(ctx, lines[i].s, lines[i].len, pos, &ms, &me)) break;
                print_prefix(ctx, fname, i + 1u, ':');
                g_out(lines[i].s + ms, me - ms);
                g_out("\n", 1u);
                pos = (me > ms) ? me : (me + 1u);
            }
        }
        g_free(lines); g_free(matched);
        return;
    }

    // コンテキスト出力計算
    int last_printed = -1;
    bool has_ctx = (ctx->ctx_before > 0 || ctx->ctx_after > 0);
    for (uint32_t i = 0; i < li && !g_stop(); i++) {
        bool show = matched[i] != 0;
        if (!show && has_ctx) {
            uint32_t b0 = (i > (uint32_t)ctx->ctx_after) ? (i - (uint32_t)ctx->ctx_after) : 0u;
            for (uint32_t k = b0; k < i; k++) if (matched[k]) { show = true; break; }
            if (!show) {
                uint32_t e1 = i + (uint32_t)ctx->ctx_before;
                if (e1 >= li) e1 = li - 1u;
                for (uint32_t k = i + 1u; k <= e1; k++) if (matched[k]) { show = true; break; }
            }
        }
        if (!show) continue;
        if (has_ctx && last_printed >= 0 && (int)i > last_printed + 1) {
            g_puts("--\n");
        }
        print_prefix(ctx, fname, i + 1u, matched[i] ? ':' : '-');
        g_out(lines[i].s, lines[i].len);
        g_out("\n", 1u);
        last_printed = (int)i;
    }

    g_free(lines);
    g_free(matched);
}

// ディレクトリ再帰列挙
typedef struct {
    char **names;
    bool *is_dir;
    uint32_t n, cap;
} dlist_t;

static void dl_push(dlist_t *d, const char *nm, uint32_t nl, bool isd) {
    if (nl == 0 || (nl == 1 && nm[0] == '.') || (nl == 2 && nm[0] == '.' && nm[1] == '.')) return;
    if (d->n >= d->cap) {
        uint32_t nc = d->cap ? d->cap * 2u : 32u;
        char **nn = (char **)g_alloc(nc * (uint32_t)sizeof(char *));
        bool *nd = (bool *)g_alloc(nc * (uint32_t)sizeof(bool));
        if (!nn || !nd) { g_free(nn); g_free(nd); return; }
        if (d->n) {
            memcpy(nn, d->names, d->n * sizeof(char *));
            memcpy(nd, d->is_dir, d->n * sizeof(bool));
        }
        g_free(d->names); g_free(d->is_dir);
        d->names = nn; d->is_dir = nd; d->cap = nc;
    }
    char *s = (char *)g_alloc(nl + 1u);
    if (!s) return;
    memcpy(s, nm, nl);
    s[nl] = '\0';
    d->names[d->n] = s;
    d->is_dir[d->n] = isd;
    d->n++;
}

#ifdef SGX_HOST_TEST
static bool g_list_dir(const char *dir, dlist_t *out) {
    DIR *dp = opendir(dir);
    if (!dp) return false;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[512];
        size_t dl = strlen(dir);
        if (dl > 0 && dir[dl - 1] == '/') snprintf(full, sizeof full, "%s%s", dir, de->d_name);
        else snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        bool isd = false;
        g_stat_dir(full, &isd);
        dl_push(out, de->d_name, (uint32_t)strlen(de->d_name), isd);
    }
    closedir(dp);
    return true;
}
#else
static void grep_list_cb(const sgx_dirent_t *e, void *user) {
    dl_push((dlist_t *)user, e->name, e->name_len, e->is_dir);
}
static bool g_list_dir(const char *dir, dlist_t *out) {
    return sgx->list(dir, grep_list_cb, out) == 0;
}
#endif

static void grep_path(grep_ctx_t *ctx, const char *path, uint32_t depth) {
    if (g_stop() || (ctx->quiet && ctx->total_matches > 0)) return;
    if (strcmp(path, "-") == 0) {
        uint32_t len = 0;
        char *b = g_read_stdin(&len);
        if (b) { grep_buffer(ctx, "(standard input)", b, len); g_free(b); }
        return;
    }
    bool is_dir = false;
    if (!g_stat_dir(path, &is_dir)) {
        g_err("grep: cannot open ");
        g_err(path);
        g_err("\n");
        ctx->err_rc = 2;
        return;
    }
    if (is_dir) {
        if (!ctx->recursive || depth >= GREP_MAX_DEPTH) {
            if (!ctx->recursive) {
                g_err("grep: ");
                g_err(path);
                g_err(": is a directory\n");
                ctx->err_rc = 2;
            }
            return;
        }
        dlist_t dl = {0};
        if (g_list_dir(path, &dl)) {
            size_t pl = strlen(path);
            bool slash = (pl > 0 && path[pl - 1] == '/');
            for (uint32_t i = 0; i < dl.n && !g_stop(); i++) {
                uint32_t nl = (uint32_t)strlen(dl.names[i]);
                char *child = (char *)g_alloc((uint32_t)pl + nl + 2u);
                if (child) {
                    memcpy(child, path, pl);
                    uint32_t pos = (uint32_t)pl;
                    if (!slash) child[pos++] = '/';
                    memcpy(child + pos, dl.names[i], nl + 1u);
                    grep_path(ctx, child, depth + 1u);
                    g_free(child);
                }
            }
            for (uint32_t i = 0; i < dl.n; i++) g_free(dl.names[i]);
            g_free(dl.names);
            g_free(dl.is_dir);
        }
        return;
    }
    uint32_t len = 0;
    char *b = g_read_file(path, &len);
    if (!b) {
        g_err("grep: cannot read ");
        g_err(path);
        g_err("\n");
        ctx->err_rc = 2;
        return;
    }
    grep_buffer(ctx, path, b, len);
    g_free(b);
}

static void add_pat(grep_ctx_t *ctx, const char *p) {
    if (ctx->npats < GREP_MAX_PATS) {
        ctx->pats[ctx->npats++].raw = p;
    }
}

static int run_grep(int argc, char **argv) {
    grep_ctx_t *ctx = (grep_ctx_t *)g_alloc(sizeof(grep_ctx_t));
    if (!ctx) return 2;
    memset(ctx, 0, sizeof *ctx);

    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        const char *o = argv[i] + 1;
        bool consumed_next = false;
        while (*o) {
            char c = *o++;
            if (c == 'E') { /* ERE default */ }
            else if (c == 'F') ctx->fixed = true;
            else if (c == 'i') ctx->icase = true;
            else if (c == 'v') ctx->invert = true;
            else if (c == 'n') ctx->line_num = true;
            else if (c == 'c') ctx->count_only = true;
            else if (c == 'l') ctx->files_with = true;
            else if (c == 'L') ctx->files_without = true;
            else if (c == 'h') { ctx->no_fname = true; ctx->with_fname = false; }
            else if (c == 'H') { ctx->with_fname = true; ctx->no_fname = false; }
            else if (c == 'w') ctx->word_only = true;
            else if (c == 'o') ctx->only_match = true;
            else if (c == 'q') ctx->quiet = true;
            else if (c == 'r' || c == 'R') ctx->recursive = true;
            else if (c == 'e' || c == 'f' || c == 'm' || c == 'A' || c == 'B' || c == 'C') {
                const char *val = (*o) ? o : ((i + 1 < argc) ? argv[++i] : NULL);
                consumed_next = true;
                if (!val) { g_err("grep: missing argument\n"); g_free(ctx); return 2; }
                if (c == 'e') add_pat(ctx, val);
                else if (c == 'm') ctx->max_count = atoi(val);
                else if (c == 'A') ctx->ctx_after = atoi(val);
                else if (c == 'B') ctx->ctx_before = atoi(val);
                else if (c == 'C') { int v = atoi(val); ctx->ctx_before = v; ctx->ctx_after = v; }
                else if (c == 'f') {
                    uint32_t fl = 0;
                    char *fb = g_read_file(val, &fl);
                    if (!fb) { g_err("grep: cannot open pattern file\n"); g_free(ctx); return 2; }
                    if (ctx->nowned < GREP_MAX_PATS) ctx->owned[ctx->nowned++] = fb;
                    uint32_t p = 0;
                    while (p < fl) {
                        uint32_t s = p;
                        while (p < fl && fb[p] != '\n') p++;
                        uint32_t e = p;
                        if (e > s && fb[e - 1] == '\r') e--;
                        fb[e] = '\0';
                        if (e > s) add_pat(ctx, fb + s);
                        if (p < fl) p++;
                    }
                }
                break;
            } else {
                g_err("usage: grep [-E|-F] [-ivnclLhHwoqr] [-m N] [-A|-B|-C N] [-e PAT] [-f FILE] [PAT] [FILE...]\n");
                g_free(ctx);
                return 2;
            }
        }
        (void)consumed_next;
        i++;
    }

    if (ctx->npats == 0u) {
        if (i >= argc) {
            g_err("usage: grep [-E|-F] [-ivnclLhHwoqr] [PAT] [FILE...]\n");
            g_free(ctx);
            return 2;
        }
        add_pat(ctx, argv[i++]);
    }

    if (!ctx->fixed) {
        for (uint32_t pi = 0; pi < ctx->npats; pi++) {
            ctx->pats[pi].re = (gre_t *)g_alloc(sizeof(gre_t));
            if (ctx->pats[pi].re) {
                const char *raw = ctx->pats[pi].raw;
                re_compile_range(ctx->pats[pi].re, raw, raw + strlen(raw), ctx->icase);
            }
        }
    }

    int nfiles = argc - i;
    ctx->many_files = (nfiles > 1) || ctx->recursive;
    if (nfiles <= 0) {
        if (ctx->recursive) {
            grep_path(ctx, ".", 0u);
        } else {
            uint32_t len = 0;
            char *b = g_read_stdin(&len);
            if (b) { grep_buffer(ctx, NULL, b, len); g_free(b); }
        }
    } else {
        for (int f = i; f < argc && !g_stop(); f++) {
            grep_path(ctx, argv[f], 0u);
        }
    }

    int rc = ctx->err_rc ? 2 : (ctx->total_matches > 0 ? 0 : 1);
    for (uint32_t pi = 0; pi < ctx->npats; pi++) g_free(ctx->pats[pi].re);
    for (uint32_t oi = 0; oi < ctx->nowned; oi++) g_free(ctx->owned[oi]);
    g_free(ctx);
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_grep(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_grep(argc, argv);
}
#endif
