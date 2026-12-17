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

static sgcc_tok_t *new_tok(sgcc_tok_kind_t kind, const char *loc, int len,
                           const char *file, int line) {
    sgcc_tok_t *t = (sgcc_tok_t *)calloc(1, sizeof(sgcc_tok_t));
    if (!t) return NULL;
    t->kind = kind;
    t->loc = loc;
    t->len = len;
    t->file = file;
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

sgcc_tok_t *sgcc_tokenize(const char *src, const char *filename, sgcc_diag_t *diag) {
    sgcc_tok_t head = {0};
    sgcc_tok_t *cur = &head;
    const char *p = src;
    int line = 1;

    while (*p) {
        if (*p == '\n') { line++; p++; continue; }
        if (isspace((unsigned char)*p)) { p++; continue; }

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
                sgcc_free_tokens(head.next);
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
                        sgcc_free_tokens(head.next);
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
                sgcc_tok_t *t = new_tok(TK_NUM, start, (int)(p - start), filename, line);
                t->is_f32 = f32;
                t->fval = f32 ? sgcc_round_f32(dv) : dv;
                t->ival = (int64_t)dv;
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
            sgcc_tok_t *t = new_tok(TK_NUM, start, (int)(p - start), filename, line);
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
                sgcc_free_tokens(head.next);
                return NULL;
            }
            p++;
            sgcc_tok_t *t = new_tok(TK_NUM, start, (int)(p - start), filename, line);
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
            if (!buf || (wide && !wbuf)) { free(buf); free(wbuf); sgcc_free_tokens(head.next); return NULL; }
            while (*p && *p != '"') {
                if (*p == '\n') {
                    free(buf); free(wbuf);
                    sgcc_error(diag, filename, line, "unterminated string literal");
                    sgcc_free_tokens(head.next);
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
                    if (!nb) { free(buf); free(wbuf); sgcc_free_tokens(head.next); return NULL; }
                    buf = nb;
                    if (wide) {
                        uint32_t *nw = (uint32_t *)realloc(wbuf, cap * sizeof(uint32_t));
                        if (!nw) { free(buf); free(wbuf); sgcc_free_tokens(head.next); return NULL; }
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
                sgcc_free_tokens(head.next);
                return NULL;
            }
            p++;
            if (wide) wbuf[len] = 0;
            buf[len++] = '\0';
            sgcc_tok_t *t = new_tok(TK_STR, start, (int)(p - start), filename, line);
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
                                sgcc_tok_t *at = new_tok(TK_ATTR, id0, (int)(q - id0), filename, attr_line);
                                if (!at) { sgcc_free_tokens(head.next); return NULL; }
                                at->str = (char *)malloc(nl + 1);
                                if (!at->str) { free(at); sgcc_free_tokens(head.next); return NULL; }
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
            sgcc_tok_t *t = new_tok(k, start, len, filename, line);
            cur->next = t; cur = t;
            continue;
        }

        // 複数文字記号
        int plen = 0;
        for (int i = 0; k_puncts[i]; i++) {
            int l = (int)strlen(k_puncts[i]);
            if (memcmp(p, k_puncts[i], (size_t)l) == 0) { plen = l; break; }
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
            sgcc_tok_t *t = new_tok(TK_PUNCT, loc, tlen, filename, line);
            p += plen;
            cur->next = t; cur = t;
            continue;
        }

        sgcc_error(diag, filename, line, "unexpected character 0x%02x", (unsigned char)*p);
        sgcc_free_tokens(head.next);
        return NULL;
    }

    cur->next = new_tok(TK_EOF, p, 0, filename, line);
    return head.next;
}

void sgcc_free_tokens(sgcc_tok_t *tok) {
    while (tok) {
        sgcc_tok_t *nxt = tok->next;
        free(tok->str);
        free(tok->wstr);
        free(tok);
        tok = nxt;
    }
}
