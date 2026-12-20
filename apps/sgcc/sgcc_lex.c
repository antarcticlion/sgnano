// sgcc_lex.c — C99 字句解析器 (MIT License)
// 2026-12-14
#include "sgcc.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *const k_keywords[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if",
    "inline", "int", "long", "register", "restrict", "return", "short",
    "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
    "unsigned", "void", "volatile", "while", "_Bool", "_Complex", "_Imaginary",
    NULL
};

static const char *const k_puncts[] = {
    "%:%:", "<<=", ">>=", "...",
    "<:", ":>", "<%", "%>", "%:",
    "==", "!=", "<=", ">=", "->", "++", "--", "<<", ">>", "&&", "||",
    "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
    NULL
};

static bool is_kw(const char *s, int len) {
    for (int i = 0; k_keywords[i]; i++) {
        if ((int)strlen(k_keywords[i]) == len && memcmp(s, k_keywords[i], (size_t)len) == 0)
            return true;
    }
    return false;
}

bool sgcc_tok_eq(const sgcc_tok_t *t, const char *s) {
    if (!t || !s) return false;
    int slen = (int)strlen(s);
    return t->len == slen && memcmp(t->loc, s, (size_t)slen) == 0;
}

// トークンはまとめて取る。1 つずつだと、管理の分と合わせて倍近くになる。かたまりの先頭の
// 1 つは、かたまりどうしをつなぐのに使う（next = 次のかたまり、len = 使った数）
#define TOK_BLOCK 128
typedef struct { // 読み飛ばした、標準ヘッダの static 関数
    const char *start, *end, *name;
    int len, line;
    sgcc_tok_t *prev; // この直後に入る
    sgcc_tok_t *last; // 入れたものの終わり（まだなら NULL）
    bool need;
} sys_fn_t;
typedef struct {
    sgcc_tok_t *head;   // 先頭の 1 つ（中身は使わない。next が最初のトークン）
    sgcc_tok_t *block;
    sys_fn_t *fn;
    int nfn, cap;
    bool all; // 実行時ソース: static でない関数も読み飛ばす
    const char *filename;
    sgcc_diag_t *diag;
} lex_t;

static sgcc_tok_t *new_tok(lex_t *lx, sgcc_tok_kind_t kind, const char *loc, int len, int line) {
    if ((lx->block == NULL) || (lx->block->len >= (TOK_BLOCK - 1))) {
        sgcc_tok_t *b = (sgcc_tok_t *)calloc(TOK_BLOCK, sizeof(*b));
        if (b == NULL) {
            sgcc_error(lx->diag, lx->filename, line, "out of memory");
            return NULL;
        }
        b->next = lx->block;
        lx->block = b;
    }
    sgcc_tok_t *t = &lx->block[++lx->block->len];
    t->kind = (uint8_t)kind;
    t->loc = loc;
    t->len = len;
    t->line = line;
    return t;
}

// エスケープ列を読む。値は 32 ビットまで（\x は桁の数を限らない。狭い文字では呼び手が切る）。
// \u / \U は国際文字名（C99 6.4.3）で、*is_ucn に真を返す（狭い文字列では UTF-8 に直すため）
static uint32_t read_escape(const char **pp, bool *is_ucn) {
    const char *p = *pp;
    char c = *p++;
    *pp = p;
    if (is_ucn) *is_ucn = false;
    switch (c) {
    case 'a': return '\a';
    case 'b': return '\b';
    case 'f': return '\f';
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case 'v': return '\v';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case '?': return '?';
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
        uint32_t v = (uint32_t)(c - '0');
        for (int k = 0; k < 2 && **pp >= '0' && **pp <= '7'; k++) {
            v = v * 8u + (uint32_t)(*(*pp)++ - '0');
        }
        return v;
    }
    case 'x': {
        uint32_t v = 0;
        while (isxdigit((unsigned char)**pp)) {
            char h = *(*pp)++;
            v = v * 16u + (uint32_t)(isdigit((unsigned char)h) ? (h - '0')
                                     : (tolower((unsigned char)h) - 'a' + 10));
        }
        return v;
    }
    case 'u':
    case 'U': {
        int nd = (c == 'u') ? 4 : 8;
        uint32_t v = 0;
        for (int k = 0; k < nd && isxdigit((unsigned char)**pp); k++) {
            char h = *(*pp)++;
            v = v * 16u + (uint32_t)(isdigit((unsigned char)h) ? (h - '0')
                                     : (tolower((unsigned char)h) - 'a' + 10));
        }
        if (is_ucn) *is_ucn = true;
        return v;
    }
    default: return (unsigned char)c;
    }
}

// UTF-8 の 1 文字を読む（壊れた並びは 1 バイトをそのまま値にする）
static uint32_t utf8_next(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp;
    uint32_t c = p[0];
    int n = 0;
    if (c >= 0xF0u && c < 0xF8u) { c &= 0x07u; n = 3; }
    else if (c >= 0xE0u) { c &= 0x0Fu; n = 2; }
    else if (c >= 0xC0u) { c &= 0x1Fu; n = 1; }
    if (c >= 0x80u && n == 0) { *pp += 1; return p[0]; }
    for (int k = 1; k <= n; k++) {
        if ((p[k] & 0xC0u) != 0x80u) { *pp += 1; return p[0]; }
        c = (c << 6) | (p[k] & 0x3Fu);
    }
    *pp += 1 + n;
    return c;
}

// コードポイントを UTF-8 で書く（書いたバイトの数）
static int utf8_put(char *d, uint32_t cp) {
    if (cp < 0x80u) { d[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        d[0] = (char)(0xC0u | (cp >> 6));
        d[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        d[0] = (char)(0xE0u | (cp >> 12));
        d[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        d[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    d[0] = (char)(0xF0u | (cp >> 18));
    d[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    d[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    d[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

// 識別子の中の国際文字名（\uXXXX / \UXXXXXXXX、C99 6.4.3）を UTF-8 に直す。
// 文字定数・文字列・注釈の中は触らない。UTF-8 は元の綴りより短いので、その場で縮める
void sgcc_fold_ucn(char *src) {
    char *r = src, *w = src;
    while (*r) {
        if (r[0] == '/' && r[1] == '/') {
            while (*r && *r != '\n') *w++ = *r++;
            continue;
        }
        if (r[0] == '/' && r[1] == '*') {
            *w++ = *r++; *w++ = *r++;
            while (*r && !(r[0] == '*' && r[1] == '/')) *w++ = *r++;
            if (*r) { *w++ = *r++; *w++ = *r++; }
            continue;
        }
        if (*r == '"' || *r == '\'') {
            char q = *r;
            *w++ = *r++;
            while (*r && *r != q && *r != '\n') {
                if (*r == '\\' && r[1]) *w++ = *r++;
                *w++ = *r++;
            }
            if (*r == q) *w++ = *r++;
            continue;
        }
        if (r[0] == '\\' && (r[1] == 'u' || r[1] == 'U')) {
            int nd = (r[1] == 'u') ? 4 : 8;
            uint32_t v = 0;
            int k = 0;
            for (; k < nd && isxdigit((unsigned char)r[2 + k]); k++) {
                char h = r[2 + k];
                v = v * 16u + (uint32_t)(isdigit((unsigned char)h) ? (h - '0')
                                         : (tolower((unsigned char)h) - 'a' + 10));
            }
            if (k == nd) {
                w += utf8_put(w, v);
                r += 2 + nd;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

// UTF-8 識別子文字のバイト長を返す（非識別子文字なら 0）
static int utf8_id_len(const char *p, bool is_start) {
    unsigned char c = (unsigned char)p[0];
    if (c < 0x80u) {
        if (isalpha(c) || c == '_' || (!is_start && isdigit(c))) return 1;
        return 0;
    }
    uint32_t cp = 0;
    int n = 0;
    if ((c & 0xE0u) == 0xC0u && ((unsigned char)p[1] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)((unsigned char)p[1] & 0x3Fu);
        n = 2;
        if (cp < 0x80u) return 0;
    } else if ((c & 0xF0u) == 0xE0u &&
               ((unsigned char)p[1] & 0xC0u) == 0x80u &&
               ((unsigned char)p[2] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c & 0x0Fu) << 12) |
             ((uint32_t)((unsigned char)p[1] & 0x3Fu) << 6) |
             (uint32_t)((unsigned char)p[2] & 0x3Fu);
        n = 3;
        if (cp < 0x800u) return 0;
    } else if ((c & 0xF8u) == 0xF0u &&
               ((unsigned char)p[1] & 0xC0u) == 0x80u &&
               ((unsigned char)p[2] & 0xC0u) == 0x80u &&
               ((unsigned char)p[3] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(c & 0x07u) << 18) |
             ((uint32_t)((unsigned char)p[1] & 0x3Fu) << 12) |
             ((uint32_t)((unsigned char)p[2] & 0x3Fu) << 6) |
             (uint32_t)((unsigned char)p[3] & 0x3Fu);
        n = 4;
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
    } else {
        return 0;
    }
    // 制御文字・NBSP・全角空白・Unicode 空白/句読点・BOM は識別子不可
    if (cp < 0xA0u || cp == 0x00A0u || cp == 0x3000u || cp == 0xFEFFu) return 0;
    if (cp >= 0x2000u && cp <= 0x206Fu) return 0;
    if (cp >= 0x3001u && cp <= 0x3003u) return 0;
    return n;
}

// 注釈・文字列・文字定数なら、その終わりを返す。ほかは p のまま
static const char *skip_quoted(const char *p, int *line) {
    if ((p[0] == '/') && (p[1] == '*')) {
        for (p += 2; (*p != 0) && (!((p[0] == '*') && (p[1] == '/'))); p++) {
            if (*p == '\n') (*line)++;
        }
        return ((*p != 0) ? (p + 2) : p);
    }
    if ((p[0] == '/') && (p[1] == '/')) {
        while ((*p != 0) && (*p != '\n')) p++;
        return p;
    }
    if ((*p == '"') || (*p == '\'')) {
        const char q = *p++;
        while ((*p != 0) && (*p != q) && (*p != '\n')) p += (((*p == '\\') && (p[1] != 0)) ? 2 : 1);
        return ((*p != 0) ? (p + 1) : p);
    }
    return p;
}

// p（static の所）から始まるのが関数の定義か宣言なら、控えて終わりの次を返す。違えば NULL。
// 標準ヘッダの使わない関数を木にしないため（<stdio.h> だけで 2MB 使い、実機で組めなかった）
static const char *sys_skip(lex_t *lx, const char *p, int *line, sgcc_tok_t *prev) {
    const char *const start = p;
    const char *id = NULL;
    const char *name = NULL;
    int id_len = 0;
    int name_len = 0;
    int ln = *line;
    int par = 0;
    int brace = 0;
    char last = 0;
    for (;;) {
        const char *q = skip_quoted(p, &ln);
        if (q != p) {
            p = q;
            continue;
        }
        const char ch = *p;
        if ((ch == 0) || (ch == SGCC_SYS_END)) return NULL;
        if (isalpha((unsigned char)ch) || (ch == '_')) {
            id = p;
            while (isalnum((unsigned char)*p) || (*p == '_')) p++;
            id_len = (int)(p - id);
            last = 'a';
            continue;
        }
        p++;
        if (ch == '\n') ln++;
        if (isspace((unsigned char)ch)) continue;
        if ((ch == '(') && (brace == 0)) {
            if (name == NULL) { // 最初の括弧の前が名前
                if ((id == NULL) || (last != 'a')) return NULL;
                if (is_kw(id, id_len) || (strncmp(id, "__attribute", 11) == 0)) return NULL;
                name = id;
                name_len = id_len;
            }
            par++;
        } else if ((ch == ')') && (brace == 0)) {
            par--;
        } else if ((brace == 0) && (par == 0)) {
            if ((name == NULL) && ((ch == ';') || (ch == '=') || (ch == '{') || (ch == ',') ||
                                   (ch == '['))) return NULL;
            if ((ch == '=') || (ch == ',')) return NULL;
            if (ch == ';') break;
            if (ch == '{') {
                if (last != ')') return NULL;
                brace = 1;
            }
        } else if (ch == '{') {
            brace++;
        } else if ((ch == '}') && (--brace == 0)) {
            break;
        }
        last = ch;
    }
    if (lx->nfn >= lx->cap) {
        const int nc = ((lx->cap != 0) ? (lx->cap * 2) : 64);
        sys_fn_t *nf = (sys_fn_t *)realloc(lx->fn, ((size_t)nc * sizeof(*nf)));
        if (nf == NULL) return NULL;
        lx->fn = nf;
        lx->cap = nc;
    }
    lx->fn[lx->nfn++] = (sys_fn_t){start, p, name, name_len, *line, prev, NULL, false};
    *line = ln;
    return p;
}

static void sys_use(lex_t *lx, const char *s, int len) { // この名前の関数が要る
    for (int i = 0; i < lx->nfn; i++) {
        sys_fn_t *f = &lx->fn[i];
        if ((f->len == len) && (memcmp(f->name, s, (size_t)len) == 0)) f->need = true;
    }
}
static void sys_use_text(lex_t *lx, const char *p, const char *end) { // 文の中の名前を全部
    while (p < end) {
        if (isalpha((unsigned char)*p) || (*p == '_')) {
            const char *id = p;
            while ((p < end) && (isalnum((unsigned char)*p) || (*p == '_'))) p++;
            sys_use(lx, id, (int)(p - id));
        } else {
            p++;
        }
    }
}

static void free_blocks(sgcc_tok_t *b) {
    while (b != NULL) {
        sgcc_tok_t *const nb = b->next;
        for (int i = 1; i <= b->len; i++) {
            if ((b[i].kind != TK_STR) && (b[i].kind != TK_ATTR)) continue;
            free(b[i].str);
            free(b[i].wstr);
        }
        free(b);
        b = nb;
    }
}

// src から end まで（end が NULL なら終わりまで）を読み、cur の後ろにつなぐ。終わりを返す
static sgcc_tok_t *lex_range(lex_t *lx, const char *src, const char *end, int line,
                             sgcc_tok_t *cur) {
    const char *const filename = lx->filename;
    sgcc_diag_t *const diag = lx->diag;
    const char *p = src;
    bool sys = lx->all;
    int depth = 0;

    while ((*p != 0) && ((end == NULL) || (p < end))) {
        if (*p == '\n') { line++; p++; continue; }
        if (isspace((unsigned char)*p)) { p++; continue; }
        if ((*p == SGCC_SYS_BEGIN) || (*p == SGCC_SYS_END)) {
            sys = (*p == SGCC_SYS_BEGIN);
            depth = 0;
            p++;
            continue;
        }
        if (sys) {
            if (*p == '{') depth++;
            if (*p == '}') depth--;
            if ((depth == 0) &&
                (lx->all ? (utf8_id_len(p, true) > 0)
                         : ((strncmp(p, "static", 6) == 0) && isspace((unsigned char)p[6]))) &&
                ((cur->loc == NULL) || (cur->loc[0] == ';') || (cur->loc[0] == '}'))) {
                const char *q = sys_skip(lx, p, &line, cur);
                if (q != NULL) {
                    p = q;
                    continue;
                }
            }
        }

        // 行コメント
        if (p[0] == '/' && p[1] == '/') {
            p += 2;
            while (*p && *p != '\n') p++;
            continue;
        }
        // ブロックコメント
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') line++;
                p++;
            }
            if (!*p) {
                sgcc_error(diag, filename, line, "unterminated block comment");
                return NULL;
            }
            p += 2;
            continue;
        }

        // 数値リテラル (浮動小数点 / 10進 / 16進 / 8進。16 進の浮動小数点 0x1.8p3 も、C99 6.4.4.2)
        if (isdigit((unsigned char)*p) || (p[0] == '.' && isdigit((unsigned char)p[1]))) {
            const char *start = p;
            bool is_hex = (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'));
            const char *q = p;
            bool is_fp = false;
            if (is_hex) {
                q += 2;
                while (isxdigit((unsigned char)*q)) q++;
                if (*q == '.') { is_fp = true; q++; while (isxdigit((unsigned char)*q)) q++; }
                if (*q == 'p' || *q == 'P') is_fp = true;
            } else {
                while (isdigit((unsigned char)*q)) q++;
                if (*q == '.') { is_fp = true; q++; while (isdigit((unsigned char)*q)) q++; }
                if (*q == 'e' || *q == 'E') {
                    is_fp = true; q++;
                    if (*q == '+' || *q == '-') q++;
                    while (isdigit((unsigned char)*q)) q++;
                }
            }
            if (is_fp) {
                double dv = 0.0;
                if (is_hex) {
                    // 仮数を 16 進で読み、2 の冪で桁を合わせる（2 の冪の掛け算は誤差が出ない）
                    const char *r = start + 2;
                    int exp2 = 0;
                    bool frac = false;
                    for (;; r++) {
                        int dg;
                        if (*r == '.') { frac = true; continue; }
                        if (isdigit((unsigned char)*r)) dg = *r - '0';
                        else if (isxdigit((unsigned char)*r)) dg = tolower((unsigned char)*r) - 'a' + 10;
                        else break;
                        if (dv < 4503599627370496.0 * 16.0) {
                            dv = dv * 16.0 + dg;
                            if (frac) exp2 -= 4;
                        } else if (!frac) {
                            exp2 += 4; // 仮数に入りきらない桁は捨てて指数で補う
                        }
                    }
                    if (*r != 'p' && *r != 'P') {
                        sgcc_error(diag, filename, line, "hexadecimal floating constant requires an exponent");
                        return NULL;
                    }
                    r++;
                    int es = 1, ev = 0;
                    if (*r == '+') r++;
                    else if (*r == '-') { es = -1; r++; }
                    while (isdigit((unsigned char)*r)) { if (ev < 100000) ev = ev * 10 + (*r - '0'); r++; }
                    exp2 += es * ev;
                    while (exp2 > 0) { dv *= 2.0; exp2--; }
                    while (exp2 < 0) { dv *= 0.5; exp2++; }
                    p = r;
                } else {
                    char *ep = NULL;
                    dv = strtod(start, &ep);
                    p = ep;
                }
                bool f32 = false;
                bool imag = false;
                while (*p == 'f' || *p == 'F' || *p == 'l' || *p == 'L' ||
                       *p == 'i' || *p == 'I' || *p == 'j' || *p == 'J') {
                    if (*p == 'f' || *p == 'F') f32 = true;
                    if (*p == 'i' || *p == 'I' || *p == 'j' || *p == 'J') imag = true;
                    p++;
                }
                sgcc_tok_t *t = new_tok(lx, TK_NUM, start, (int)(p - start), line);
                t->is_f32 = f32;
                t->fval = f32 ? sgcc_round_f32(dv) : dv;
                t->is_float = true;
                t->is_imag = imag;
                cur->next = t; cur = t;
                continue;
            }
            char *ep = NULL;
            unsigned long long uv = strtoull(p, &ep, 0);
            p = ep;
            bool is_u = false;
            int lcnt = 0;
            while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L') {
                if (*p == 'u' || *p == 'U') is_u = true;
                else lcnt++;
                p++;
            }
            sgcc_tok_t *t = new_tok(lx, TK_NUM, start, (int)(p - start), line);
            t->ival = (int64_t)uv;
            t->is_unsigned = is_u;
            t->is_long = (lcnt >= 1);
            t->is_llong = (lcnt >= 2);
            t->is_dec = (start[0] != '0');
            cur->next = t; cur = t;
            continue;
        }

        // ワイド文字/文字列リテラル接頭辞 L'...' / L"..."
        bool wide = false;
        if (*p == 'L' && (p[1] == '\'' || p[1] == '"')) {
            wide = true;
            p++;
        }

        // 文字定数。ワイドは 1 文字の値（UTF-8 を 1 つのコードポイントに）。
        // 狭い文字定数で複数の文字（'ab'、UTF-8 の多バイト文字）は GCC と同じく 8 ビットずつ詰める
        if (*p == '\'') {
            const char *start = wide ? p - 1 : p;
            p++;
            uint32_t val = 0;
            int nch = 0;
            while (*p && *p != '\'' && *p != '\n') {
                uint32_t ch;
                bool ucn = false;
                if (*p == '\\') {
                    p++;
                    ch = read_escape(&p, &ucn);
                } else if (wide) {
                    ch = utf8_next(&p);
                } else {
                    ch = (unsigned char)*p++;
                }
                if (wide) {
                    if (nch == 0) val = ch;
                } else if (ucn) {
                    char u8[4];
                    int n8 = utf8_put(u8, ch);
                    for (int k = 0; k < n8; k++) val = (val << 8) | (unsigned char)u8[k];
                    nch += n8 - 1;
                } else {
                    val = (val << 8) | (ch & 0xFFu);
                }
                nch++;
            }
            if (*p != '\'' || nch == 0) {
                sgcc_error(diag, filename, line, "unterminated char literal");
                return NULL;
            }
            p++;
            sgcc_tok_t *t = new_tok(lx, TK_NUM, start, (int)(p - start), line);
            t->ival = wide ? (int64_t)(int32_t)val : (int64_t)(nch == 1 ? (int64_t)val : (int64_t)(int32_t)val);
            t->is_wide = wide;
            cur->next = t; cur = t;
            continue;
        }

        // 文字列リテラル（狭い文字列はバイト、\u は UTF-8 に。ワイドは 32 ビットの要素）
        if (*p == '"') {
            const char *start = wide ? p - 1 : p;
            p++;
            size_t cap = 64, len = 0;
            char *buf = (char *)malloc(cap);
            uint32_t *wbuf = wide ? (uint32_t *)malloc(cap * sizeof(uint32_t)) : NULL;
            if (!buf || (wide && !wbuf)) { free(buf); free(wbuf); return NULL; }
            while (*p && *p != '"') {
                if (*p == '\n') {
                    free(buf); free(wbuf);
                    sgcc_error(diag, filename, line, "unterminated string literal");
                    return NULL;
                }
                uint32_t ch;
                bool ucn = false;
                if (*p == '\\') {
                    p++;
                    ch = read_escape(&p, &ucn);
                } else if (wide) {
                    ch = utf8_next(&p);
                } else {
                    ch = (unsigned char)*p++;
                }
                if (len + 6 > cap) {
                    cap *= 2;
                    char *nb = (char *)realloc(buf, cap);
                    if (!nb) { free(buf); free(wbuf); return NULL; }
                    buf = nb;
                    if (wide) {
                        uint32_t *nw = (uint32_t *)realloc(wbuf, cap * sizeof(uint32_t));
                        if (!nw) { free(buf); free(wbuf); return NULL; }
                        wbuf = nw;
                    }
                }
                if (wide) {
                    wbuf[len++] = ch;
                } else if (ucn) {
                    len += (size_t)utf8_put(buf + len, ch);
                } else {
                    buf[len++] = (char)ch;
                }
            }
            if (*p != '"') {
                free(buf); free(wbuf);
                sgcc_error(diag, filename, line, "unterminated string literal");
                return NULL;
            }
            p++;
            if (wide) wbuf[len] = 0;
            buf[len++] = '\0';
            sgcc_tok_t *t = new_tok(lx, TK_STR, start, (int)(p - start), line);
            t->str = buf;
            t->str_len = (int)len;
            t->is_wide = wide;
            t->wstr = wbuf;
            cur->next = t; cur = t;
            continue;
        }

        // 識別子 / キーワード（ASCII および C99 UTF-8 Unicode 識別子対応）
        int id0 = utf8_id_len(p, true);
        if (id0 > 0) {
            const char *start = p;
            p += id0;
            int idn;
            while ((idn = utf8_id_len(p, false)) > 0) p += idn;
            int len = (int)(p - start);
            // GCC __attribute__((...)) を読み飛ばす。section("...") だけは
            // TK_ATTR として残し、宣言（関数・グローバル変数）に付ける。
            if ((len == 13 && memcmp(start, "__attribute__", 13) == 0) ||
                (len == 11 && memcmp(start, "__attribute", 11) == 0)) {
                int attr_line = line;
                while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
                    if (*p == '\n') line++;
                    p++;
                }
                if (*p == '(') {
                    const char *attr_start = ++p;
                    int depth = 1;
                    while (*p && depth > 0) {
                        if (*p == '(') depth++;
                        else if (*p == ')') depth--;
                        else if (*p == '\n') line++;
                        if (depth > 0) p++;
                    }
                    const char *attr_end = p;
                    if (*p == ')') p++;
                    // attr_start..attr_end から section("name") / __section__("name") を拾う
                    for (const char *q = attr_start; q < attr_end; ) {
                        if (isalpha((unsigned char)*q) || *q == '_') {
                            const char *id0 = q;
                            while (q < attr_end && (isalnum((unsigned char)*q) || *q == '_')) q++;
                            size_t idl = (size_t)(q - id0);
                            bool is_sec = (idl == 7 && memcmp(id0, "section", 7) == 0) ||
                                          (idl == 11 && memcmp(id0, "__section__", 11) == 0);
                            if (!is_sec) continue;
                            while (q < attr_end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
                            if (q >= attr_end || *q != '(') continue;
                            q++;
                            while (q < attr_end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
                            if (q >= attr_end || *q != '"') continue;
                            q++;
                            char nm[256];
                            size_t nl = 0;
                            while (q < attr_end && *q != '"') {
                                char ch = *q++;
                                if (ch == '\\' && q < attr_end) ch = *q++;
                                if (nl + 1 < sizeof nm) nm[nl++] = ch;
                            }
                            if (q < attr_end && *q == '"') q++;
                            nm[nl] = 0;
                            if (nl > 0) {
                                sgcc_tok_t *at = new_tok(lx, TK_ATTR, id0, (int)(q - id0), attr_line);
                                if (!at) { return NULL; }
                                at->str = (char *)malloc(nl + 1);
                                if (!at->str) return NULL;
                                memcpy(at->str, nm, nl + 1);
                                cur->next = at; cur = at;
                            }
                        } else {
                            q++;
                        }
                    }
                }
                continue;
            }
            sgcc_tok_kind_t k = is_kw(start, len) ? TK_KW : TK_IDENT;
            sgcc_tok_t *t = new_tok(lx, k, start, len, line);
            cur->next = t; cur = t;
            continue;
        }

        // 複数文字記号
        int plen = 0;
        for (int i = 0; k_puncts[i]; i++) {
            int l = (int)strlen(k_puncts[i]);
            if (strncmp(p, k_puncts[i], (size_t)l) == 0) { plen = l; break; }
        }
        if (plen == 0 && ispunct((unsigned char)*p)) plen = 1;
        if (plen > 0) {
            // ダイグラフ（C99 6.4.6）は元の記号の綴りに置き換える（比較は綴りでするため）
            const char *loc = p;
            int tlen = plen;
            if (plen == 2 && memcmp(p, "<:", 2) == 0) { loc = "["; tlen = 1; }
            else if (plen == 2 && memcmp(p, ":>", 2) == 0) { loc = "]"; tlen = 1; }
            else if (plen == 2 && memcmp(p, "<%", 2) == 0) { loc = "{"; tlen = 1; }
            else if (plen == 2 && memcmp(p, "%>", 2) == 0) { loc = "}"; tlen = 1; }
            else if (plen == 2 && memcmp(p, "%:", 2) == 0) { loc = "#"; tlen = 1; }
            else if (plen == 4) { loc = "##"; tlen = 2; }
            sgcc_tok_t *t = new_tok(lx, TK_PUNCT, loc, tlen, line);
            p += plen;
            cur->next = t; cur = t;
            continue;
        }

        sgcc_error(diag, filename, line, "unexpected character 0x%02x", (unsigned char)*p);
        return NULL;
    }

    return cur;
}

static bool unit_defines(const sgcc_unit_t *u, const char *s, int len) {
    for (const sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if (g->is_func && g->is_defined && (strncmp(g->name, s, (size_t)len) == 0) &&
            (g->name[len] == 0)) return true;
    }
    return false;
}

sgcc_tok_t *sgcc_tokenize(const char *src, const char *filename, sgcc_diag_t *diag) {
    return sgcc_tokenize_needed(src, filename, NULL, NULL, diag);
}

sgcc_tok_t *sgcc_tokenize_needed(const char *src, const char *filename, const sgcc_names_t *need,
                                 const sgcc_unit_t *u, sgcc_diag_t *diag) {
    lex_t lx = {0};
    lx.all = (need != NULL);
    lx.filename = filename;
    lx.diag = diag;
    lx.head = new_tok(&lx, TK_EOF, NULL, 0, 0);
    sgcc_tok_t *const first = ((lx.head != NULL) ? new_tok(&lx, TK_EOF, NULL, 0, 0) : NULL);
    sgcc_tok_t *end = ((lx.head != NULL) ? lex_range(&lx, src, NULL, 1, lx.head) : NULL);
    lx.all = false;
    if (end != NULL) {
        bool has_asm = false;
        for (int i = 0; (need != NULL) && (i < lx.nfn); i++) {
            if (unit_defines(u, lx.fn[i].name, lx.fn[i].len)) lx.fn[i].len = -1;
        }
        for (int i = 0; (need != NULL) && (i < need->n); i++) {
            sys_use(&lx, need->names[i], (int)strcspn(need->names[i], "."));
        }
        for (const sgcc_tok_t *t = lx.head->next; t != NULL; t = t->next) {
            if (t->kind != TK_IDENT) continue;
            if (lx.nfn > 0) sys_use(&lx, t->loc, t->len);
            has_asm = (has_asm || sgcc_tok_eq(t, "asm") || sgcc_tok_eq(t, "__asm__"));
        }
        // アセンブラの文字列の中から呼ばれることがある
        for (const sgcc_tok_t *t = lx.head->next; has_asm && (t != NULL); t = t->next) {
            if (t->kind == TK_STR) sys_use_text(&lx, t->loc, (t->loc + t->len));
        }
        // 読んだ関数の中に出てきた名前の分も。前から順に入れれば、同じ所に入るものも並びが保てる
        for (bool again = true; again;) {
            again = false;
            for (int i = 0; i < lx.nfn; i++) {
                sys_fn_t *f = &lx.fn[i];
                if ((!f->need) || (f->name == NULL)) continue;
                sys_use_text(&lx, f->start, f->end);
                f->name = NULL;
                f->len = -1; // もう見た
                again = true;
            }
        }
        for (int i = (lx.nfn - 1); (i >= 0) && (end != NULL); i--) { // 後ろから入れる
            sys_fn_t *f = &lx.fn[i];
            if (!f->need) continue;
            sgcc_tok_t *next = f->prev->next;
            f->prev->next = NULL;
            sgcc_tok_t *last = lex_range(&lx, f->start, f->end, f->line, f->prev);
            if (last == NULL) {
                end = NULL;
            } else {
                last->next = next;
                if (f->prev == end) end = last;
            }
        }
    }
    sgcc_tok_t *eof = ((end != NULL) ? new_tok(&lx, TK_EOF, (src + strlen(src)), 0, 0) : NULL);
    free(lx.fn);
    if (eof == NULL) {
        free_blocks(lx.block);
        return NULL;
    }
    eof->line = ((end->line > 0) ? end->line : 1);
    end->next = eof;
    // 最初のトークンを head のすぐ後ろへ写し、head にかたまりの並びを控える（返すときに辿る）
    *first = *lx.head->next;
    lx.head->next->kind = TK_PUNCT; // 文字列の持ち主は写した先
    lx.head->next = lx.block;
    return first;
}

void sgcc_free_tokens(sgcc_tok_t *tok) {
    if (tok != NULL) free_blocks(tok[-1].next);
}
