// sed.sgx（2026-12-14）:
// sgnano シェル（sgsh）向けストリームエディタ。S:/bin/sed.sgx から PATH で呼ぶ。
//   sed [-n] [-E|-r] [-e script]... [-f scriptfile]... [script] [FILE...]
// 対応: アドレス（行番号 / $ / /regex/ / 範囲 A1,A2 / ! 否定）、
//       コマンド（s///[g][p][i][N], d, p, q, =, a\, i\, c\, y///, h, H, g, G, x, n, N, { }）、
//       正規表現（^ $ . * + ? [...] [^...] \d \s \w キャプチャグループ & \1..\9）。
// SGX_HOST_TEST を定義してコンパイルすると PC ホスト単体試験として実行できる。
#ifndef SGX_HOST_TEST
#include "sgx_api.h"
#endif
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SGX_HOST_TEST
static void *sed_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void sed_free(void *p) { free(p); }
static void sed_out(const char *s, uint32_t n) {
    if (n) (void)fwrite(s, 1, n, stdout);
}
static void sed_err(const char *s) { (void)fputs(s, stderr); }
static bool sed_stop(void) { return false; }
static char *sed_read_file(const char *path, uint32_t *out_len) {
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
static char *sed_read_stdin(uint32_t *out_len) {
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
extern const sgx_api_t *sgx;
#define SED_MAX_BUF (4u * 1024u * 1024u)
static void *sed_alloc(uint32_t n) {
    return sgx->psram_alloc((n ? n : 1u), 4u);
}
static void sed_free(void *p) {
    if (p) sgx->psram_free(p);
}
static void sed_out(const char *s, uint32_t n) {
    if (n) sgx->term_write(s, n);
}
static void sed_err(const char *s) {
    if (sgx->term_write_err)
        sgx->term_write_err(s, (uint32_t)strlen(s));
    else
        sgx->term_write(s, (uint32_t)strlen(s));
}
static bool sed_stop(void) { return sgx->stop_requested(); }
static char *sed_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir) return NULL;
    if (st.size > SED_MAX_BUF) return NULL;
    char *b = (char *)sed_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u) {
        if (sgx->read_file(path, b, st.size, &got) != 0) {
            sed_free(b);
            return NULL;
        }
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
static char *sed_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *p = (char *)sed_alloc(cap + 1u);
    if (!p) return NULL;
    for (;;) {
        if (n >= SED_MAX_BUF || sed_stop()) break;
        if (cap < SED_MAX_BUF && (cap - n) < 4096u) {
            uint32_t ncap = cap * 2u;
            if (ncap > SED_MAX_BUF) ncap = SED_MAX_BUF;
            char *np = (char *)sed_alloc(ncap + 1u);
            if (!np) break;
            memcpy(np, p, n);
            sed_free(p);
            p = np;
            cap = ncap;
        }
        uint32_t ask = cap - n;
        if (ask > 4096u) ask = 4096u;
        const int got = sgx->stdin_read(p + n, ask);
        if (got <= 0) break;
        n += (uint32_t)got;
    }
    p[n] = '\0';
    *out_len = n;
    return p;
}
#endif

static void sed_out_s(const char *s) { sed_out(s, (uint32_t)strlen(s)); }

// ---- 動的文字列バッファ ----
typedef struct {
    char *d;
    uint32_t len;
    uint32_t cap;
} sbuf_t;

static bool sb_reserve(sbuf_t *b, uint32_t need) {
    if (need + 1u <= b->cap) return true;
    uint32_t nc = b->cap ? b->cap : 256u;
    while (nc < need + 1u) {
        if (nc >= (2u * 1024u * 1024u)) return false;
        nc *= 2u;
    }
    char *nd = (char *)sed_alloc(nc);
    if (!nd) return false;
    if (b->d && b->len) memcpy(nd, b->d, b->len);
    nd[b->len] = '\0';
    sed_free(b->d);
    b->d = nd;
    b->cap = nc;
    return true;
}
static void sb_set(sbuf_t *b, const char *s, uint32_t n) {
    b->len = 0;
    if (!sb_reserve(b, n)) return;
    if (n) memcpy(b->d, s, n);
    b->len = n;
    b->d[n] = '\0';
}
static void sb_append(sbuf_t *b, const char *s, uint32_t n) {
    if (!sb_reserve(b, b->len + n)) return;
    if (n) memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = '\0';
}
static void sb_push(sbuf_t *b, char c) { sb_append(b, &c, 1u); }
static void sb_free(sbuf_t *b) {
    sed_free(b->d);
    b->d = NULL;
    b->len = 0;
    b->cap = 0;
}

// ---- 軽量正規表現エンジン（バックトラック、キャプチャ 1..9 対応）----
#define RE_MAX_CAP 10u
#define RE_MAX_TOK 128u
#define RE_MAX_STEPS 200000u

enum {
    RT_LIT = 1,
    RT_ANY,
    RT_BOL,
    RT_EOL,
    RT_CLASS,
    RT_DIGIT,
    RT_SPACE,
    RT_WORD,
    RT_LPAREN,
    RT_RPAREN
};

typedef struct {
    uint8_t type;
    uint8_t quant; // 0=1回, '*', '+', '?'
    uint8_t neg;
    uint8_t grp;
    uint8_t ch;
    uint8_t cset[32]; // 256-bit bitmap for RT_CLASS
} re_tok_t;

typedef struct {
    re_tok_t tok[RE_MAX_TOK];
    uint16_t ntok;
    uint8_t ngroups;
    bool icase;
} regex_t_sg;

typedef struct {
    int32_t s[RE_MAX_CAP];
    int32_t e[RE_MAX_CAP];
} re_match_t;

static void cset_set(uint8_t cset[32], uint8_t c, bool icase) {
    cset[c >> 3] |= (uint8_t)(1u << (c & 7u));
    if (icase) {
        if (c >= 'A' && c <= 'Z') {
            uint8_t l = (uint8_t)(c + 32u);
            cset[l >> 3] |= (uint8_t)(1u << (l & 7u));
        } else if (c >= 'a' && c <= 'z') {
            uint8_t u = (uint8_t)(c - 32u);
            cset[u >> 3] |= (uint8_t)(1u << (u & 7u));
        }
    }
}

static bool re_compile(regex_t_sg *re, const char *pat, bool extended, bool icase) {
    memset(re, 0, sizeof *re);
    re->icase = icase;
    uint8_t gstack[16];
    uint8_t gsp = 0;
    uint8_t next_grp = 1;
    const char *p = pat;
    while (*p && re->ntok < RE_MAX_TOK) {
        re_tok_t t;
        memset(&t, 0, sizeof t);
        if (*p == '^') {
            t.type = RT_BOL;
            p++;
        } else if (*p == '$') {
            t.type = RT_EOL;
            p++;
        } else if (*p == '.') {
            t.type = RT_ANY;
            p++;
        } else if (extended && *p == '(') {
            t.type = RT_LPAREN;
            t.grp = (next_grp < RE_MAX_CAP) ? next_grp++ : 0;
            if (gsp < 16) gstack[gsp++] = t.grp;
            p++;
        } else if (extended && *p == ')') {
            t.type = RT_RPAREN;
            t.grp = gsp ? gstack[--gsp] : 0;
            p++;
        } else if (*p == '[') {
            t.type = RT_CLASS;
            p++;
            if (*p == '^') {
                t.neg = 1;
                p++;
            }
            bool first = true;
            while (*p && (first || *p != ']')) {
                first = false;
                uint8_t c1 = (uint8_t)*p++;
                if (c1 == '\\' && *p) c1 = (uint8_t)*p++;
                if (*p == '-' && p[1] && p[1] != ']') {
                    p++;
                    uint8_t c2 = (uint8_t)*p++;
                    if (c2 == '\\' && *p) c2 = (uint8_t)*p++;
                    if (c1 <= c2) {
                        for (unsigned c = c1; c <= c2; c++)
                            cset_set(t.cset, (uint8_t)c, icase);
                    }
                } else {
                    cset_set(t.cset, c1, icase);
                }
            }
            if (*p == ']') p++;
        } else if (*p == '\\' && p[1]) {
            p++;
            if (!extended && *p == '(') {
                t.type = RT_LPAREN;
                t.grp = (next_grp < RE_MAX_CAP) ? next_grp++ : 0;
                if (gsp < 16) gstack[gsp++] = t.grp;
                p++;
            } else if (!extended && *p == ')') {
                t.type = RT_RPAREN;
                t.grp = gsp ? gstack[--gsp] : 0;
                p++;
            } else if (*p == 'd') {
                t.type = RT_DIGIT;
                p++;
            } else if (*p == 's') {
                t.type = RT_SPACE;
                p++;
            } else if (*p == 'w') {
                t.type = RT_WORD;
                p++;
            } else if (*p == 't') {
                t.type = RT_LIT;
                t.ch = '\t';
                p++;
            } else if (*p == 'n') {
                t.type = RT_LIT;
                t.ch = '\n';
                p++;
            } else {
                t.type = RT_LIT;
                t.ch = (uint8_t)*p++;
            }
        } else {
            t.type = RT_LIT;
            t.ch = (uint8_t)*p++;
        }
        // 量指定子
        if (t.type != RT_BOL && t.type != RT_EOL &&
            t.type != RT_LPAREN && t.type != RT_RPAREN) {
            if (*p == '*') {
                t.quant = '*';
                p++;
            } else if (extended && (*p == '+' || *p == '?')) {
                t.quant = (uint8_t)*p++;
            } else if (!extended && *p == '\\' && (p[1] == '+' || p[1] == '?')) {
                t.quant = (uint8_t)p[1];
                p += 2;
            }
        }
        re->tok[re->ntok++] = t;
    }
    re->ngroups = next_grp;
    return true;
}

static bool tok_match_ch(const re_tok_t *t, uint8_t c, bool icase) {
    switch (t->type) {
    case RT_LIT:
        if (icase) return tolower(c) == tolower(t->ch);
        return c == t->ch;
    case RT_ANY:
        return c != '\n';
    case RT_DIGIT:
        return (c >= '0' && c <= '9');
    case RT_SPACE:
        return (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v');
    case RT_WORD:
        return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_');
    case RT_CLASS: {
        bool in = ((t->cset[c >> 3] & (1u << (c & 7u))) != 0);
        return t->neg ? !in : in;
    }
    default:
        return false;
    }
}

typedef struct {
    const regex_t_sg *re;
    const char *str;
    uint32_t slen;
    re_match_t *m;
    uint32_t steps;
    uint32_t end_pos;
} re_exec_t;

static bool re_run(re_exec_t *ex, uint16_t ti, uint32_t pos) {
    if (++ex->steps > RE_MAX_STEPS) return false;
    if (ti >= ex->re->ntok) {
        ex->end_pos = pos;
        return true;
    }
    const re_tok_t *t = &ex->re->tok[ti];
    if (t->type == RT_BOL) {
        return (pos == 0) && re_run(ex, (uint16_t)(ti + 1u), pos);
    }
    if (t->type == RT_EOL) {
        return (pos == ex->slen) && re_run(ex, (uint16_t)(ti + 1u), pos);
    }
    if (t->type == RT_LPAREN) {
        int32_t prev = (t->grp < RE_MAX_CAP) ? ex->m->s[t->grp] : -1;
        if (t->grp < RE_MAX_CAP) ex->m->s[t->grp] = (int32_t)pos;
        if (re_run(ex, (uint16_t)(ti + 1u), pos)) return true;
        if (t->grp < RE_MAX_CAP) ex->m->s[t->grp] = prev;
        return false;
    }
    if (t->type == RT_RPAREN) {
        int32_t prev = (t->grp < RE_MAX_CAP) ? ex->m->e[t->grp] : -1;
        if (t->grp < RE_MAX_CAP) ex->m->e[t->grp] = (int32_t)pos;
        if (re_run(ex, (uint16_t)(ti + 1u), pos)) return true;
        if (t->grp < RE_MAX_CAP) ex->m->e[t->grp] = prev;
        return false;
    }
    if (t->quant == 0) {
        if (pos < ex->slen && tok_match_ch(t, (uint8_t)ex->str[pos], ex->re->icase))
            return re_run(ex, (uint16_t)(ti + 1u), pos + 1u);
        return false;
    }
    if (t->quant == '?') {
        if (pos < ex->slen && tok_match_ch(t, (uint8_t)ex->str[pos], ex->re->icase)) {
            if (re_run(ex, (uint16_t)(ti + 1u), pos + 1u)) return true;
        }
        return re_run(ex, (uint16_t)(ti + 1u), pos);
    }
    // '*' or '+' (greedy)
    uint32_t min_cnt = (t->quant == '+') ? 1u : 0u;
    uint32_t max_pos = pos;
    while (max_pos < ex->slen &&
           tok_match_ch(t, (uint8_t)ex->str[max_pos], ex->re->icase)) {
        max_pos++;
    }
    if ((max_pos - pos) < min_cnt) return false;
    for (uint32_t p = max_pos;; p--) {
        if (re_run(ex, (uint16_t)(ti + 1u), p)) return true;
        if (p == pos + min_cnt) break;
    }
    return false;
}

static bool re_search(const regex_t_sg *re, const char *str, uint32_t slen,
                      uint32_t start, re_match_t *m) {
    for (uint32_t p = start; p <= slen; p++) {
        for (unsigned g = 0; g < RE_MAX_CAP; g++) {
            m->s[g] = -1;
            m->e[g] = -1;
        }
        re_exec_t ex = {re, str, slen, m, 0, p};
        if (re_run(&ex, 0, p)) {
            m->s[0] = (int32_t)p;
            m->e[0] = (int32_t)ex.end_pos;
            return true;
        }
        if (re->ntok > 0 && re->tok[0].type == RT_BOL) break;
    }
    return false;
}

// ---- sed コマンド定義 ----
#define SED_MAX_CMDS 128u
#define SED_STR_MAX 512u

enum { ADDR_NONE = 0, ADDR_LINE, ADDR_LAST, ADDR_REGEX };

typedef struct {
    uint8_t type;
    uint32_t line;
    regex_t_sg re;
} sed_addr_t;

typedef struct {
    sed_addr_t a1, a2;
    bool has_range;
    bool in_range;
    bool negate;
    char cmd; // s, d, p, q, =, a, i, c, y, h, H, g, G, x, n, N, {
    // s/// 用
    regex_t_sg sub_re;
    char *repl;
    bool fl_global;
    bool fl_print;
    bool fl_icase;
    uint32_t nth;
    // y/// / a / i / c 用
    char *text;
    char *y_dst;
    // { ... } グループ終端（次コマンドのインデックス）
    uint16_t grp_end;
} sed_cmd_t;

static sed_cmd_t *g_cmds;
static uint16_t g_ncmds;
static bool g_extended;
static bool g_quiet;

static char *sed_strdup(const char *s, uint32_t n) {
    char *r = (char *)sed_alloc(n + 1u);
    if (!r) return NULL;
    if (n) memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

// 区切り文字 delim まで読み取る（\delim はエスケープとして残す）
static const char *read_delim(const char *p, char delim, char *out,
                              uint32_t cap, bool keep_bs) {
    uint32_t k = 0;
    while (*p && *p != delim) {
        if (*p == '\\' && p[1]) {
            if (p[1] == delim) {
                if (k + 1u < cap) out[k++] = delim;
                p += 2;
                continue;
            }
            if (keep_bs) {
                if (k + 2u < cap) {
                    out[k++] = p[0];
                    out[k++] = p[1];
                }
                p += 2;
                continue;
            }
            if (p[1] == 'n') {
                if (k + 1u < cap) out[k++] = '\n';
            } else if (p[1] == 't') {
                if (k + 1u < cap) out[k++] = '\t';
            } else {
                if (k + 1u < cap) out[k++] = p[1];
            }
            p += 2;
            continue;
        }
        if (k + 1u < cap) out[k++] = *p;
        p++;
    }
    out[k] = '\0';
    if (*p == delim) p++;
    return p;
}

static const char *parse_addr(const char *p, sed_addr_t *a) {
    while (*p == ' ' || *p == '\t') p++;
    if (*p >= '0' && *p <= '9') {
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10u + (uint32_t)(*p - '0');
            p++;
        }
        a->type = ADDR_LINE;
        a->line = v;
        return p;
    }
    if (*p == '$') {
        a->type = ADDR_LAST;
        return p + 1;
    }
    if (*p == '/' || (*p == '\\' && p[1])) {
        char delim = (*p == '\\') ? p[1] : '/';
        p += (*p == '\\') ? 2 : 1;
        char pat[SED_STR_MAX];
        p = read_delim(p, delim, pat, sizeof pat, true);
        a->type = ADDR_REGEX;
        re_compile(&a->re, pat, g_extended, false);
        return p;
    }
    return p;
}

static bool parse_script(const char *sc) {
    const char *p = sc;
    uint16_t bstack[16];
    uint8_t bsp = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';' || *p == '\r' || *p == '\n')
            p++;
        if (!*p) break;
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (*p == '}') {
            p++;
            if (bsp > 0) {
                uint16_t open_idx = bstack[--bsp];
                g_cmds[open_idx].grp_end = g_ncmds;
            }
            continue;
        }
        if (g_ncmds >= SED_MAX_CMDS) {
            sed_err("sed: too many commands\n");
            return false;
        }
        sed_cmd_t *c = &g_cmds[g_ncmds];
        memset(c, 0, sizeof *c);
        p = parse_addr(p, &c->a1);
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            p++;
            c->has_range = true;
            p = parse_addr(p, &c->a2);
            while (*p == ' ' || *p == '\t') p++;
        }
        if (*p == '!') {
            c->negate = true;
            p++;
            while (*p == ' ' || *p == '\t') p++;
        }
        if (!*p) break;
        c->cmd = *p++;
        if (c->cmd == '{') {
            if (bsp < 16) bstack[bsp++] = g_ncmds;
            c->grp_end = SED_MAX_CMDS;
            g_ncmds++;
            continue;
        }
        if (c->cmd == 's') {
            if (!*p) {
                sed_err("sed: unterminated s command\n");
                return false;
            }
            char delim = *p++;
            char pat[SED_STR_MAX], repl[SED_STR_MAX];
            p = read_delim(p, delim, pat, sizeof pat, true);
            p = read_delim(p, delim, repl, sizeof repl, true);
            while (*p && *p != ';' && *p != '\n' && *p != '\r' && *p != '}') {
                if (*p == 'g') c->fl_global = true;
                else if (*p == 'p') c->fl_print = true;
                else if (*p == 'i' || *p == 'I') c->fl_icase = true;
                else if (*p >= '1' && *p <= '9') {
                    c->nth = 0;
                    while (*p >= '0' && *p <= '9') {
                        c->nth = c->nth * 10u + (uint32_t)(*p - '0');
                        p++;
                    }
                    continue;
                }
                p++;
            }
            re_compile(&c->sub_re, pat, g_extended, c->fl_icase);
            c->repl = sed_strdup(repl, (uint32_t)strlen(repl));
        } else if (c->cmd == 'y') {
            if (!*p) return false;
            char delim = *p++;
            char src[SED_STR_MAX], dst[SED_STR_MAX];
            p = read_delim(p, delim, src, sizeof src, false);
            p = read_delim(p, delim, dst, sizeof dst, false);
            if (strlen(src) != strlen(dst)) {
                sed_err("sed: y strings have different lengths\n");
                return false;
            }
            c->text = sed_strdup(src, (uint32_t)strlen(src));
            c->y_dst = sed_strdup(dst, (uint32_t)strlen(dst));
        } else if (c->cmd == 'a' || c->cmd == 'i' || c->cmd == 'c') {
            if (*p == '\\') p++;
            if (*p == '\r') p++;
            if (*p == '\n') p++;
            while (*p == ' ' || *p == '\t') p++;
            const char *start = p;
            while (*p && *p != '\n' && *p != '\r') p++;
            c->text = sed_strdup(start, (uint32_t)(p - start));
        }
        g_ncmds++;
    }
    return true;
}

static bool addr_matches(const sed_addr_t *a, uint32_t lno, bool is_last,
                         const sbuf_t *pat) {
    if (a->type == ADDR_NONE) return true;
    if (a->type == ADDR_LINE) return lno == a->line;
    if (a->type == ADDR_LAST) return is_last;
    if (a->type == ADDR_REGEX) {
        re_match_t m;
        return re_search(&a->re, pat->d ? pat->d : "", pat->len, 0, &m);
    }
    return false;
}

static bool cmd_applies(sed_cmd_t *c, uint32_t lno, bool is_last,
                        const sbuf_t *pat) {
    bool hit = false;
    if (!c->has_range) {
        hit = addr_matches(&c->a1, lno, is_last, pat);
    } else {
        if (!c->in_range) {
            if (addr_matches(&c->a1, lno, is_last, pat)) {
                hit = true;
                if (!(c->a2.type == ADDR_LINE && c->a2.line <= lno))
                    c->in_range = true;
            }
        } else {
            hit = true;
            if (addr_matches(&c->a2, lno, is_last, pat))
                c->in_range = false;
        }
    }
    return c->negate ? !hit : hit;
}

static void append_repl(sbuf_t *out, const char *repl, const char *src,
                        const re_match_t *m) {
    for (const char *r = repl; *r; r++) {
        if (*r == '&') {
            if (m->s[0] >= 0 && m->e[0] >= m->s[0])
                sb_append(out, src + m->s[0], (uint32_t)(m->e[0] - m->s[0]));
        } else if (*r == '\\' && r[1]) {
            r++;
            if (*r >= '1' && *r <= '9') {
                unsigned g = (unsigned)(*r - '0');
                if (m->s[g] >= 0 && m->e[g] >= m->s[g])
                    sb_append(out, src + m->s[g], (uint32_t)(m->e[g] - m->s[g]));
            } else if (*r == 'n') {
                sb_push(out, '\n');
            } else if (*r == 't') {
                sb_push(out, '\t');
            } else {
                sb_push(out, *r);
            }
        } else {
            sb_push(out, *r);
        }
    }
}

static bool do_subst(const sed_cmd_t *c, sbuf_t *pat) {
    const char *src = pat->d ? pat->d : "";
    uint32_t slen = pat->len;
    sbuf_t out = {0};
    uint32_t pos = 0;
    uint32_t count = 0;
    bool replaced = false;
    uint32_t target = c->nth ? c->nth : 1u;

    while (pos <= slen) {
        re_match_t m;
        if (!re_search(&c->sub_re, src, slen, pos, &m)) break;
        count++;
        uint32_t ms = (uint32_t)m.s[0];
        uint32_t me = (uint32_t)m.e[0];
        sb_append(&out, src + pos, ms - pos);
        if (c->fl_global || count == target) {
            append_repl(&out, c->repl ? c->repl : "", src, &m);
            replaced = true;
            if (!c->fl_global) {
                pos = me;
                break;
            }
        } else {
            sb_append(&out, src + ms, me - ms);
        }
        if (me == ms) {
            if (me < slen) {
                sb_push(&out, src[me]);
                pos = me + 1u;
            } else {
                pos = slen + 1u;
                break;
            }
        } else {
            pos = me;
        }
    }
    if (replaced) {
        if (pos < slen) sb_append(&out, src + pos, slen - pos);
        sb_set(pat, out.d ? out.d : "", out.len);
    }
    sb_free(&out);
    return replaced;
}

static void print_line(const sbuf_t *pat) {
    if (pat->d && pat->len) sed_out(pat->d, pat->len);
    sed_out("\n", 1u);
}

// 入力全体から行を切り出すイテレータ
typedef struct {
    char **bufs;
    uint32_t *lens;
    unsigned nfiles;
    unsigned fi;
    uint32_t pos;
    uint32_t lno;
} line_iter_t;

static bool next_line(line_iter_t *it, sbuf_t *dst, bool *is_last) {
    while (it->fi < it->nfiles) {
        const char *b = it->bufs[it->fi];
        const uint32_t len = it->lens[it->fi];
        if (it->pos >= len) {
            it->fi++;
            it->pos = 0;
            continue;
        }
        uint32_t start = it->pos;
        uint32_t end = start;
        while (end < len && b[end] != '\n') end++;
        uint32_t trim = end;
        if (trim > start && b[trim - 1u] == '\r') trim--;
        sb_set(dst, b + start, trim - start);
        it->pos = (end < len) ? (end + 1u) : len;
        it->lno++;
        // 最終行判定
        bool more = (it->pos < len);
        for (unsigned k = it->fi + 1u; !more && k < it->nfiles; k++) {
            if (it->lens[k] > 0) more = true;
        }
        *is_last = !more;
        return true;
    }
    return false;
}

static int run_sed(int argc, char **argv) {
    g_cmds = (sed_cmd_t *)sed_alloc(SED_MAX_CMDS * sizeof(sed_cmd_t));
    if (!g_cmds) {
        sed_err("sed: out of memory\n");
        return 1;
    }
    g_ncmds = 0;
    g_extended = false;
    g_quiet = false;

    const char *scripts[32];
    bool script_owned[32];
    unsigned nscripts = 0;
    const char *files[32];
    unsigned nfiles = 0;
    bool have_expr_opt = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-n") == 0) {
            g_quiet = true;
        } else if (strcmp(a, "-E") == 0 || strcmp(a, "-r") == 0) {
            g_extended = true;
        } else if (strcmp(a, "-e") == 0 && i + 1 < argc) {
            have_expr_opt = true;
            if (nscripts < 32) {
                scripts[nscripts] = argv[++i];
                script_owned[nscripts++] = false;
            }
        } else if (strcmp(a, "-f") == 0 && i + 1 < argc) {
            have_expr_opt = true;
            uint32_t flen = 0;
            char *fb = sed_read_file(argv[++i], &flen);
            if (!fb) {
                sed_err("sed: cannot read script file\n");
                return 1;
            }
            if (nscripts < 32) {
                scripts[nscripts] = fb;
                script_owned[nscripts++] = true;
            } else {
                sed_free(fb);
            }
        } else if (a[0] == '-' && a[1] != '\0') {
            // 結合オプション (-ne 等)
            for (const char *o = a + 1; *o; o++) {
                if (*o == 'n') g_quiet = true;
                else if (*o == 'E' || *o == 'r') g_extended = true;
            }
        } else if (!have_expr_opt && nscripts == 0) {
            scripts[nscripts] = a;
            script_owned[nscripts++] = false;
        } else if (nfiles < 32) {
            files[nfiles++] = a;
        }
    }

    if (nscripts == 0) {
        sed_err("usage: sed [-n] [-E] [-e script] [-f file] [script] [FILE...]\n");
        sed_free(g_cmds);
        return 1;
    }

    bool ok = true;
    for (unsigned i = 0; i < nscripts; i++) {
        if (ok && !parse_script(scripts[i])) ok = false;
        if (script_owned[i]) sed_free((void *)scripts[i]);
    }
    if (!ok) {
        sed_free(g_cmds);
        return 1;
    }

    char *bufs[32];
    uint32_t lens[32];
    unsigned nb = 0;
    int exit_rc = 0;
    if (nfiles == 0) {
        uint32_t slen = 0;
        char *sb = sed_read_stdin(&slen);
        if (sb) {
            bufs[nb] = sb;
            lens[nb++] = slen;
        }
    } else {
        for (unsigned i = 0; i < nfiles; i++) {
            uint32_t flen = 0;
            char *fb = sed_read_file(files[i], &flen);
            if (!fb) {
                sed_err("sed: cannot open ");
                sed_err(files[i]);
                sed_err("\n");
                exit_rc = 1;
                continue;
            }
            bufs[nb] = fb;
            lens[nb++] = flen;
        }
    }

    line_iter_t it = {bufs, lens, nb, 0, 0, 0};
    sbuf_t pat = {0}, hold = {0}, append_q = {0};
    bool is_last = false;
    bool quit = false;

    while (!quit && !sed_stop() && next_line(&it, &pat, &is_last)) {
        bool deleted = false;
        append_q.len = 0;
        for (uint16_t ci = 0; ci < g_ncmds && !deleted && !quit; ci++) {
            sed_cmd_t *c = &g_cmds[ci];
            if (!cmd_applies(c, it.lno, is_last, &pat)) {
                if (c->cmd == '{' && c->grp_end <= g_ncmds)
                    ci = (uint16_t)(c->grp_end - 1u);
                continue;
            }
            switch (c->cmd) {
            case '{':
                break;
            case 'd':
                deleted = true;
                break;
            case 'p':
                print_line(&pat);
                break;
            case 'q':
                if (!g_quiet) print_line(&pat);
                quit = true;
                deleted = true;
                break;
            case '=': {
                char nb_s[24];
                snprintf(nb_s, sizeof nb_s, "%lu\n", (unsigned long)it.lno);
                sed_out_s(nb_s);
                break;
            }
            case 's':
                if (do_subst(c, &pat) && c->fl_print) print_line(&pat);
                break;
            case 'y':
                if (pat.d && c->text && c->y_dst) {
                    const uint32_t yl = (uint32_t)strlen(c->text);
                    for (uint32_t k = 0; k < pat.len; k++) {
                        for (uint32_t j = 0; j < yl; j++) {
                            if (pat.d[k] == c->text[j]) {
                                pat.d[k] = c->y_dst[j];
                                break;
                            }
                        }
                    }
                }
                break;
            case 'i':
                if (c->text) {
                    sed_out_s(c->text);
                    sed_out("\n", 1u);
                }
                break;
            case 'a':
                if (c->text) {
                    sb_append(&append_q, c->text, (uint32_t)strlen(c->text));
                    sb_push(&append_q, '\n');
                }
                break;
            case 'c':
                if (!c->has_range || !c->in_range) {
                    if (c->text) {
                        sed_out_s(c->text);
                        sed_out("\n", 1u);
                    }
                }
                deleted = true;
                break;
            case 'h':
                sb_set(&hold, pat.d ? pat.d : "", pat.len);
                break;
            case 'H':
                sb_push(&hold, '\n');
                if (pat.d && pat.len) sb_append(&hold, pat.d, pat.len);
                break;
            case 'g':
                sb_set(&pat, hold.d ? hold.d : "", hold.len);
                break;
            case 'G':
                sb_push(&pat, '\n');
                if (hold.d && hold.len) sb_append(&pat, hold.d, hold.len);
                break;
            case 'x': {
                sbuf_t tmp = pat;
                pat = hold;
                hold = tmp;
                break;
            }
            case 'n':
                if (!g_quiet) print_line(&pat);
                if (!next_line(&it, &pat, &is_last)) {
                    deleted = true;
                    quit = true;
                }
                break;
            case 'N': {
                sbuf_t nxt = {0};
                if (next_line(&it, &nxt, &is_last)) {
                    sb_push(&pat, '\n');
                    if (nxt.d && nxt.len) sb_append(&pat, nxt.d, nxt.len);
                    sb_free(&nxt);
                } else {
                    if (!g_quiet) print_line(&pat);
                    deleted = true;
                    quit = true;
                }
                break;
            }
            default:
                break;
            }
        }
        if (!deleted && !g_quiet) print_line(&pat);
        if (append_q.d && append_q.len) sed_out(append_q.d, append_q.len);
    }

    sb_free(&pat);
    sb_free(&hold);
    sb_free(&append_q);
    for (unsigned i = 0; i < nb; i++) sed_free(bufs[i]);
    for (uint16_t i = 0; i < g_ncmds; i++) {
        sed_free(g_cmds[i].repl);
        sed_free(g_cmds[i].text);
        sed_free(g_cmds[i].y_dst);
    }
    sed_free(g_cmds);
    return exit_rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_sed(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_sed(argc, argv);
}
#endif
