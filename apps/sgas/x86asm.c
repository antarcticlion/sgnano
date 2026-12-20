// x86asm.c — sgas の x86 (Intel 8086/80186/80286 + 8087/287) バックエンド
// 2026-12-15 (MIT License)
//
//   sgas --target=x86 [--cpu=8086|186|286] [--fpu=none|8087|287] input.s -o out.com
//
// 16 ビットの Intel 構文（.intel_syntax noprefix 風）を組み、DOS .COM（既定の
// 起点 0x100）または --raw の生バイナリ（起点 0）を直接出力する。命令は 8086 の
// 範囲を基本に、--cpu に応じて 186/286、--fpu に応じて 8087/287 の命令を許す。
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x86asm.h"
#include "sgas_obj.h"
#include "sgas_pp.h"

#define XA_NAME_MAX 128
#define XA_MAX_OPS 8

// ---- バイトバッファ ----
typedef struct {
    uint8_t *data;
    uint32_t len, cap;
} xbuf_t;

static void xb_reserve(xbuf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) nc *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) return;
    b->data = nd;
    b->cap = nc;
}
static void xb8(xbuf_t *b, uint8_t v) {
    xb_reserve(b, 1);
    if (b->len < b->cap) b->data[b->len++] = v;
}
static void xb_zeros(xbuf_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) xb8(b, 0);
}
static void xb_patch8(xbuf_t *b, uint32_t off, uint8_t v) {
    if (off < b->len) b->data[off] = v;
}
static void xb_patch16(xbuf_t *b, uint32_t off, uint16_t v) {
    xb_patch8(b, off, (uint8_t)(v & 0xFFu));
    xb_patch8(b, off + 1u, (uint8_t)(v >> 8));
}
static void xb_patch32(xbuf_t *b, uint32_t off, uint32_t v) {
    xb_patch16(b, off, (uint16_t)(v & 0xFFFFu));
    xb_patch16(b, off + 2u, (uint16_t)(v >> 16));
}

// ---- 文字列の小道具 ----
static char *xstrdup_n(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    return xstrdup_n(s, n);
}
static bool ci_cmp(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}
static bool ci_ncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
        if (x == '\0') return true;
    }
    return true;
}
static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}
static bool is_ident_start(char ch) {
    unsigned char c = (unsigned char)ch;
    return isalpha(c) || c == '_' || c == '.' || c == '?' || c == '@' || c == '$';
}
static bool is_ident_char(char ch) {
    unsigned char c = (unsigned char)ch;
    return isalnum(c) || c == '_' || c == '.' || c == '?' || c == '@' || c == '$';
}
static bool word_is(const char *s, const char *kw) {
    size_t n = strlen(kw);
    if (!ci_ncmp(s, kw, n)) return false;
    char c = s[n];
    return !(isalnum((unsigned char)c) || c == '_' || c == '.' || c == '?' || c == '@' || c == '$');
}
static char *skip_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    return s;
}
static const char *skip_ws_c(const char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    return s;
}

// ---- x86 の値（定数・シンボル・数値ローカルラベル）----
typedef enum { XV_CONST = 0, XV_SYM = 1, XV_LOCAL = 2 } xv_kind_t;
typedef struct {
    xv_kind_t kind;
    int64_t val; // 定数値、またはシンボル/ローカルラベルへの加算値
    char name[XA_NAME_MAX];
    int local_num;
    bool local_fwd;
} xval_t;

static xval_t xv_const(int64_t v) {
    xval_t r;
    memset(&r, 0, sizeof r);
    r.kind = XV_CONST;
    r.val = v;
    return r;
}
static xval_t xv_sym(const char *name, int64_t add) {
    xval_t r;
    memset(&r, 0, sizeof r);
    r.kind = XV_SYM;
    r.val = add;
    snprintf(r.name, sizeof r.name, "%s", name);
    return r;
}
static xval_t xv_local(int num, bool fwd, int64_t add) {
    xval_t r;
    memset(&r, 0, sizeof r);
    r.kind = XV_LOCAL;
    r.val = add;
    r.local_num = num;
    r.local_fwd = fwd;
    return r;
}

typedef struct {
    char *name;
    int64_t value;
    bool is_const;
} xa_sym_t;

typedef struct {
    int num;
    uint32_t addr;
} xa_local_t;

typedef enum {
    FXA_ABS8 = 0,
    FXA_ABS16 = 1,
    FXA_ABS32 = 2,
    FXA_REL8 = 3,
    FXA_REL16 = 4
} xfix_kind_t;

typedef struct {
    xfix_kind_t kind;
    uint32_t field_off; // img の中の書き換え位置
    uint32_t ref_abs;   // 数値ローカルラベルの前後判定に使う参照番地
    xv_kind_t target_kind;
    int64_t addend; // 定数なら目標値、シンボル/ローカルなら加算値
    char sym[XA_NAME_MAX];
    int local_num;
    bool local_fwd;
    int line;
    int relax_idx;    // >=0 なら短いジャンプの自動拡張の番号
    uint8_t relax_kind; // 0: jmp short->near, 1: jcc short->反転jcc+JMP near
} xa_fix_t;

typedef struct {
    xasm_cpu_t cpu;
    xasm_fpu_t fpu;
    bool raw;

    xbuf_t img;
    xa_sym_t *syms;
    int n_syms, cap_syms;
    xa_local_t *locals;
    int n_locals, cap_locals;
    xa_fix_t *fixups;
    int n_fixups, cap_fixups;

    uint8_t *relax;
    int n_relax, cap_relax;
    int relax_ord;
    bool pass_changed;

    uint32_t initial_origin;
    uint32_t base_origin; // .org で最初に変わる
    uint32_t pos;         // 次のバイトの絶対番地（セグメント内オフセット）
    uint32_t insn_addr;   // 今の命令の先頭番地（ローカルラベル判定用）
    bool in_data;

    int line_no;
    const char *filename;
    x86asm_error_fn errfn;
    bool has_error;
    sgas_obj_t *obj; // -c のとき
    uint32_t align;
} xasm_t;

#define XA_TEXT "$text" // -c: .text の頭を指す記号（名前に使えない字で始める）

static void xerr(xasm_t *c, int line, const char *fmt, ...) {
    if (c->has_error) return;
    c->has_error = true;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    char full[640];
    if (c->filename && line > 0)
        snprintf(full, sizeof full, "sgas: %s:%d: error: %s\n", c->filename, line, msg);
    else
        snprintf(full, sizeof full, "sgas: error: %s\n", msg);
    if (c->errfn) c->errfn(full);
}

static void img_emit8(xasm_t *c, uint8_t v) {
    xb8(&c->img, v);
    c->pos++;
}
static void img_emit16(xasm_t *c, uint16_t v) {
    img_emit8(c, (uint8_t)(v & 0xFFu));
    img_emit8(c, (uint8_t)(v >> 8));
}
static void img_emit32(xasm_t *c, uint32_t v) {
    img_emit16(c, (uint16_t)(v & 0xFFFFu));
    img_emit16(c, (uint16_t)(v >> 16));
}
static void img_emit64(xasm_t *c, uint64_t v) {
    img_emit32(c, (uint32_t)(v & 0xFFFFFFFFu));
    img_emit32(c, (uint32_t)(v >> 32));
}

// ---- シンボル・ローカルラベル・fixup ----
static void sym_define(xasm_t *c, const char *name, int64_t value, bool is_const, int line) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) {
            if (is_const && c->syms[i].is_const) {
                c->syms[i].value = value;
                return;
            }
            xerr(c, line, "symbol '%s' is already defined", name);
            return;
        }
    }
    if (c->n_syms >= c->cap_syms) {
        int nc = c->cap_syms ? c->cap_syms * 2 : 64;
        xa_sym_t *ns = (xa_sym_t *)realloc(c->syms, (size_t)nc * sizeof(xa_sym_t));
        if (!ns) { xerr(c, line, "out of memory"); return; }
        c->syms = ns;
        c->cap_syms = nc;
    }
    c->syms[c->n_syms].name = xstrdup(name);
    c->syms[c->n_syms].value = value;
    c->syms[c->n_syms].is_const = is_const;
    c->n_syms++;
}
static xa_sym_t *sym_find(xasm_t *c, const char *name) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) return &c->syms[i];
    }
    return NULL;
}
static void add_local(xasm_t *c, int num, uint32_t addr) {
    if (c->n_locals >= c->cap_locals) {
        int nc = c->cap_locals ? c->cap_locals * 2 : 32;
        xa_local_t *nl = (xa_local_t *)realloc(c->locals, (size_t)nc * sizeof(xa_local_t));
        if (!nl) { xerr(c, c->line_no, "out of memory"); return; }
        c->locals = nl;
        c->cap_locals = nc;
    }
    c->locals[c->n_locals].num = num;
    c->locals[c->n_locals].addr = addr;
    c->n_locals++;
}
static bool resolve_local(const xasm_t *c, int num, bool fwd, uint32_t ref_addr, uint32_t *out) {
    if (fwd) {
        for (int i = 0; i < c->n_locals; i++) {
            if (c->locals[i].num == num && c->locals[i].addr > ref_addr) {
                *out = c->locals[i].addr;
                return true;
            }
        }
    } else {
        for (int i = c->n_locals - 1; i >= 0; i--) {
            if (c->locals[i].num == num && c->locals[i].addr <= ref_addr) {
                *out = c->locals[i].addr;
                return true;
            }
        }
    }
    return false;
}
static void fixup_add(xasm_t *c, xfix_kind_t kind, uint32_t field_off, uint32_t ref_abs,
                      const xval_t *v, int line, int relax_idx, uint8_t relax_kind) {
    if (c->n_fixups >= c->cap_fixups) {
        int nc = c->cap_fixups ? c->cap_fixups * 2 : 128;
        xa_fix_t *nf = (xa_fix_t *)realloc(c->fixups, (size_t)nc * sizeof(xa_fix_t));
        if (!nf) { xerr(c, line, "out of memory"); return; }
        c->fixups = nf;
        c->cap_fixups = nc;
    }
    xa_fix_t *f = &c->fixups[c->n_fixups++];
    memset(f, 0, sizeof *f);
    f->kind = kind;
    f->field_off = field_off;
    f->ref_abs = ref_abs;
    f->target_kind = v->kind;
    f->addend = v->val;
    f->line = line;
    f->relax_idx = relax_idx;
    f->relax_kind = relax_kind;
    if (v->kind == XV_SYM) {
        snprintf(f->sym, sizeof f->sym, "%s", v->name);
    } else if (v->kind == XV_LOCAL) {
        f->local_num = v->local_num;
        f->local_fwd = v->local_fwd;
    }
}
// 途中のパスでも使える、エラーを出さない fixup 先の解決
static bool fix_target_soft(const xasm_t *c, const xa_fix_t *f, int64_t *out) {
    if (f->target_kind == XV_CONST) {
        *out = f->addend;
        return true;
    }
    if (f->target_kind == XV_SYM) {
        xa_sym_t *s = sym_find((xasm_t *)c, f->sym);
        if (!s) return false;
        *out = s->value + f->addend;
        return true;
    }
    uint32_t a = 0;
    if (!resolve_local(c, f->local_num, f->local_fwd, f->ref_abs, &a)) return false;
    *out = (int64_t)a + f->addend;
    return true;
}

// ---- コメント除去・オペランド分割・文字列 ----
static void strip_comment(char *s) {
    bool in_str = false;
    char q = 0;
    for (char *p = s; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) in_str = false;
            continue;
        }
        if (*p == '"' || *p == '\'') { in_str = true; q = *p; continue; }
        if (*p == ';' || *p == '#' || (p[0] == '/' && p[1] == '/')) {
            *p = '\0';
            return;
        }
    }
}

// カンマ区切りの分割（[] () "" '' の中のカンマは見ない）
static int split_commas(char *s, char **out, int max_ops) {
    int n = 0;
    char *p = s;
    while (*p && n < max_ops) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *start = p;
        int brk = 0, par = 0;
        bool in_str = false;
        char q = 0;
        while (*p) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == q) in_str = false;
                p++;
                continue;
            }
            if (*p == '"' || *p == '\'') { in_str = true; q = *p; p++; continue; }
            if (*p == '[') brk++;
            else if (*p == ']') brk--;
            else if (*p == '(') par++;
            else if (*p == ')') par--;
            else if (*p == ',' && brk == 0 && par == 0) {
                *p++ = '\0';
                break;
            }
            p++;
        }
        out[n++] = trim_ws(start);
    }
    return n;
}

static bool emit_string_literal(xasm_t *c, const char *s, bool nul_term, int line) {
    s = skip_ws_c(s);
    if (*s != '"' && *s != '\'') {
        xerr(c, line, "expected string literal");
        return false;
    }
    char q = *s++;
    bool closed = false;
    while (*s) {
        if (*s == q) { s++; closed = true; break; }
        if (*s == '\\' && s[1]) {
            s++;
            switch (*s++) {
            case 'n': img_emit8(c, '\n'); break;
            case 'r': img_emit8(c, '\r'); break;
            case 't': img_emit8(c, '\t'); break;
            case '0': img_emit8(c, '\0'); break;
            case '\\': img_emit8(c, '\\'); break;
            case '"': img_emit8(c, '"'); break;
            case '\'': img_emit8(c, '\''); break;
            case 'x': {
                int v = 0, nd = 0;
                while (nd < 2 && isxdigit((unsigned char)*s)) {
                    char ch = *s++;
                    v = v * 16 + (isdigit((unsigned char)ch) ? ch - '0' : (tolower((unsigned char)ch) - 'a' + 10));
                    nd++;
                }
                if (nd == 0) v = 'x';
                img_emit8(c, (uint8_t)v);
                break;
            }
            default: img_emit8(c, (uint8_t)s[-1]); break;
            }
        } else {
            img_emit8(c, (uint8_t)*s++);
        }
    }
    if (!closed) {
        xerr(c, line, "unterminated string literal");
        return false;
    }
    s = skip_ws_c(s);
    if (*s != '\0') {
        xerr(c, line, "unexpected text after string literal: '%s'", s);
        return false;
    }
    if (nul_term) img_emit8(c, 0);
    return true;
}

// ---- 式の評価 ----
typedef struct {
    xasm_t *c;
    const char *p;
    int line;
} xparser_t;

static xval_t xp_expr(xparser_t *xp);

static void xp_skip(xparser_t *xp) {
    xp->p = skip_ws_c(xp->p);
}
static bool str_is_digits(const char *s, size_t n) {
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i])) return false;
    }
    return true;
}
static bool str_is_hex(const char *s, size_t n) {
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

// 数字や 123h / 0x12 / 1f などを読む。ローカルラベルは const にせず XV_LOCAL を作る
static xval_t xp_primary(xparser_t *xp) {
    xasm_t *c = xp->c;
    xp_skip(xp);
    if (c->has_error) return xv_const(0);
    const char *p = xp->p;

    if (*p == '(') {
        xp->p++;
        xval_t v = xp_expr(xp);
        xp_skip(xp);
        if (*xp->p == ')') xp->p++;
        else xerr(c, xp->line, "expected ')' in expression");
        return v;
    }

    if (*p == '\'') {
        p++;
        int ch = 0;
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p++) {
            case 'n': ch = '\n'; break;
            case 'r': ch = '\r'; break;
            case 't': ch = '\t'; break;
            case '0': ch = 0; break;
            case '\\': ch = '\\'; break;
            case '\'': ch = '\''; break;
            case 'x': {
                int v = 0, nd = 0;
                while (nd < 2 && isxdigit((unsigned char)*p)) {
                    char h = *p++;
                    v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                    nd++;
                }
                ch = nd ? v : 'x';
                break;
            }
            default: ch = (unsigned char)p[-1]; break;
            }
        } else {
            ch = (unsigned char)*p++;
        }
        if (*p == '\'') {
            p++;
        } else {
            xerr(c, xp->line, "invalid character literal");
            xp->p = p;
            return xv_const(0);
        }
        xp->p = p;
        return xv_const(ch);
    }

    if (*p == '$') {
        if (p[1] == '$') {
            xp->p = p + 2;
            if (c->obj) return xv_sym(XA_TEXT, 0);
            return xv_const((int64_t)c->base_origin);
        }
        if (!is_ident_char(p[1])) {
            xp->p = p + 1;
            if (c->obj) return xv_sym(XA_TEXT, (int64_t)c->pos);
            return xv_const((int64_t)c->pos);
        }
    }

    if (isdigit((unsigned char)*p)) {
        const char *start = p;
        while (isalnum((unsigned char)*p) || *p == '_') p++;
        size_t len = (size_t)(p - start);
        char tok[128];
        if (len >= sizeof tok) len = sizeof tok - 1;
        memcpy(tok, start, len);
        tok[len] = '\0';
        xp->p = p;

        // 数値ローカルラベル (1f / 12b)
        if (len >= 2 && (tok[len - 1] == 'f' || tok[len - 1] == 'F' ||
                         tok[len - 1] == 'b' || tok[len - 1] == 'B') &&
            str_is_digits(tok, len - 1)) {
            int num = atoi(tok);
            bool fwd = (tok[len - 1] == 'f' || tok[len - 1] == 'F');
            return xv_local(num, fwd, 0);
        }

        uint64_t v = 0;
        bool ok = true;
        if (len >= 2 && (tok[len - 1] == 'h' || tok[len - 1] == 'H') &&
            str_is_hex(tok, len - 1)) {
            for (size_t i = 0; i + 1 < len; i++) {
                char h = tok[i];
                int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
        } else if (len >= 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
            if (len < 3 || !str_is_hex(tok + 2, len - 2)) ok = false;
            else {
                for (size_t i = 2; i < len; i++) {
                    char h = tok[i];
                    int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                    v = v * 16u + (uint64_t)d;
                }
            }
        } else if (len >= 2 && tok[0] == '0' && (tok[1] == 'b' || tok[1] == 'B')) {
            if (len < 3) ok = false;
            else {
                for (size_t i = 2; i < len; i++) {
                    if (tok[i] != '0' && tok[i] != '1') { ok = false; break; }
                    v = v * 2u + (uint64_t)(tok[i] - '0');
                }
            }
        } else if (len >= 2 && tok[0] == '0' && (tok[1] == 'o' || tok[1] == 'O')) {
            if (len < 3) ok = false;
            else {
                for (size_t i = 2; i < len; i++) {
                    if (tok[i] < '0' || tok[i] > '7') { ok = false; break; }
                    v = v * 8u + (uint64_t)(tok[i] - '0');
                }
            }
        } else if (str_is_digits(tok, len)) {
            for (size_t i = 0; i < len; i++) v = v * 10u + (uint64_t)(tok[i] - '0');
        } else {
            ok = false;
        }
        if (!ok) {
            xerr(c, xp->line, "invalid number '%s'", tok);
            return xv_const(0);
        }
        return xv_const((int64_t)v);
    }

    if (is_ident_start(*p)) {
        const char *start = p;
        p++;
        while (is_ident_char(*p)) p++;
        size_t len = (size_t)(p - start);
        char tok[XA_NAME_MAX];
        if (len >= sizeof tok) len = sizeof tok - 1;
        memcpy(tok, start, len);
        tok[len] = '\0';
        xp->p = p;
        xa_sym_t *s = sym_find(c, tok);
        // -c: 置き場がまだ決まらないので、ラベルは数にせず「.text の頭 + 位置」のまま持つ
        if (s && c->obj && !s->is_const) return xv_sym(XA_TEXT, s->value);
        if (s) return xv_const(s->value);
        return xv_sym(tok, 0);
    }

    if (*p) {
        xerr(c, xp->line, "unexpected character '%c' in expression", *p);
        xp->p = p + 1;
    } else {
        xerr(c, xp->line, "missing expression");
    }
    return xv_const(0);
}

static xval_t xv_addsub(xparser_t *xp, xval_t a, xval_t b, bool sub) {
    xasm_t *c = xp->c;
    if (a.kind == XV_CONST && b.kind == XV_CONST) {
        return xv_const(sub ? a.val - b.val : a.val + b.val);
    }
    if (!sub) {
        if (a.kind == XV_CONST && b.kind == XV_SYM) {
            b.val += a.val;
            return b;
        }
        if (a.kind == XV_SYM && b.kind == XV_CONST) {
            a.val += b.val;
            return a;
        }
        if (a.kind == XV_CONST && b.kind == XV_LOCAL) {
            b.val += a.val;
            return b;
        }
        if (a.kind == XV_LOCAL && b.kind == XV_CONST) {
            a.val += b.val;
            return a;
        }
    } else {
        if (a.kind == XV_SYM && b.kind == XV_CONST) {
            a.val -= b.val;
            return a;
        }
        if (a.kind == XV_LOCAL && b.kind == XV_CONST) {
            a.val -= b.val;
            return a;
        }
        if (a.kind == XV_SYM && b.kind == XV_SYM && strcmp(a.name, b.name) == 0) {
            return xv_const(a.val - b.val);
        }
    }
    xerr(c, xp->line, "unsupported symbol arithmetic in expression");
    return xv_const(0);
}

static xval_t xp_unary(xparser_t *xp);

static xval_t xp_mul(xparser_t *xp) {
    xval_t v = xp_unary(xp);
    for (;;) {
        xp_skip(xp);
        char op = *xp->p;
        if (op != '*' && op != '/' && op != '%') break;
        if (op == '*' && xp->p[1] == '*') break;
        xp->p++;
        xval_t r = xp_unary(xp);
        if (v.kind != XV_CONST || r.kind != XV_CONST) {
            xerr(xp->c, xp->line, "operator '%c' needs constant operands", op);
            return xv_const(0);
        }
        if ((op == '/' || op == '%') && r.val == 0) {
            xerr(xp->c, xp->line, "division by zero in expression");
            return xv_const(0);
        }
        if (op == '*') v.val *= r.val;
        else if (op == '/') v.val /= r.val;
        else v.val %= r.val;
    }
    return v;
}
static xval_t xp_add(xparser_t *xp) {
    xval_t v = xp_mul(xp);
    for (;;) {
        xp_skip(xp);
        if (*xp->p == '+') {
            xp->p++;
            xval_t r = xp_mul(xp);
            v = xv_addsub(xp, v, r, false);
        } else if (*xp->p == '-') {
            xp->p++;
            xval_t r = xp_mul(xp);
            v = xv_addsub(xp, v, r, true);
        } else break;
    }
    return v;
}
static xval_t xp_shift(xparser_t *xp) {
    xval_t v = xp_add(xp);
    for (;;) {
        xp_skip(xp);
        int dir = 0;
        if (xp->p[0] == '<' && xp->p[1] == '<') dir = 1;
        else if (xp->p[0] == '>' && xp->p[1] == '>') dir = -1;
        else break;
        xp->p += 2;
        xval_t r = xp_add(xp);
        if (v.kind != XV_CONST || r.kind != XV_CONST) {
            xerr(xp->c, xp->line, "shift needs constant operands");
            return xv_const(0);
        }
        if (dir > 0) v.val = (int64_t)((uint64_t)v.val << (r.val & 63));
        else v.val = (int64_t)((uint64_t)v.val >> (r.val & 63));
    }
    return v;
}
static xval_t xp_and(xparser_t *xp) {
    xval_t v = xp_shift(xp);
    for (;;) {
        xp_skip(xp);
        if (*xp->p != '&' || xp->p[1] == '&') break;
        xp->p++;
        xval_t r = xp_shift(xp);
        if (v.kind != XV_CONST || r.kind != XV_CONST) {
            xerr(xp->c, xp->line, "'&' needs constant operands");
            return xv_const(0);
        }
        v.val &= r.val;
    }
    return v;
}
static xval_t xp_xor(xparser_t *xp) {
    xval_t v = xp_and(xp);
    for (;;) {
        xp_skip(xp);
        if (*xp->p != '^') break;
        xp->p++;
        xval_t r = xp_and(xp);
        if (v.kind != XV_CONST || r.kind != XV_CONST) {
            xerr(xp->c, xp->line, "'^' needs constant operands");
            return xv_const(0);
        }
        v.val ^= r.val;
    }
    return v;
}
static xval_t xp_or(xparser_t *xp) {
    xval_t v = xp_xor(xp);
    for (;;) {
        xp_skip(xp);
        if (*xp->p != '|' || xp->p[1] == '|') break;
        xp->p++;
        xval_t r = xp_xor(xp);
        if (v.kind != XV_CONST || r.kind != XV_CONST) {
            xerr(xp->c, xp->line, "'|' needs constant operands");
            return xv_const(0);
        }
        v.val |= r.val;
    }
    return v;
}
static xval_t xp_unary(xparser_t *xp) {
    xp_skip(xp);
    if (word_is(xp->p, "offset")) {
        xp->p += 6;
        return xp_unary(xp);
    }
    if (*xp->p == '+') { xp->p++; return xp_unary(xp); }
    if (*xp->p == '-') {
        xp->p++;
        xval_t v = xp_unary(xp);
        if (v.kind != XV_CONST) {
            xerr(xp->c, xp->line, "unary '-' needs a constant");
            return xv_const(0);
        }
        v.val = -v.val;
        return v;
    }
    if (*xp->p == '~') {
        xp->p++;
        xval_t v = xp_unary(xp);
        if (v.kind != XV_CONST) {
            xerr(xp->c, xp->line, "unary '~' needs a constant");
            return xv_const(0);
        }
        v.val = ~v.val;
        return v;
    }
    return xp_primary(xp);
}
static xval_t xp_expr(xparser_t *xp) {
    return xp_or(xp);
}
static xval_t parse_expr_str(xasm_t *c, const char *s, int line) {
    xparser_t xp;
    xp.c = c;
    xp.p = s;
    xp.line = line;
    xval_t v = xp_expr(&xp);
    xp_skip(&xp);
    if (!c->has_error && *xp.p != '\0') {
        xerr(c, line, "unexpected text '%s' in expression", xp.p);
    }
    return v;
}
static bool parse_const_str(xasm_t *c, const char *s, int64_t *out, int line) {
    xval_t v = parse_expr_str(c, s, line);
    if (c->has_error) return false;
    if (v.kind != XV_CONST) {
        xerr(c, line, "constant expression required");
        return false;
    }
    *out = v.val;
    return true;
}

// ---- オペランド ----
typedef enum {
    OPR_NONE = 0,
    OPR_REG8,
    OPR_REG16,
    OPR_SREG,
    OPR_FPU,
    OPR_MEM,
    OPR_IMM
} opr_kind_t;

typedef enum {
    SZ_NONE = 0,
    SZ_BYTE = 1,
    SZ_WORD = 2,
    SZ_DWORD = 4,
    SZ_FWORD = 6,
    SZ_QWORD = 8,
    SZ_TBYTE = 10
} xosize_t;

typedef struct {
    opr_kind_t kind;
    int reg;          // レジスタ番号（8/16 ビット）、セグメント番号、FPU 番号
    xosize_t size;    // メモリのサイズ指定（byte/word ptr など）
    int seg_prefix;   // -1 またはセグメント上書きの接頭辞（0x26 等）
    bool direct;      // ベース/インデックスなしの直接番地
    int rm;           // 16 ビットアドレッシングの rm コード（direct なら -1）
    bool has_disp;
    xval_t disp;
    xval_t imm;
    bool far;
} xop_t;

static const char *const k_r8_names[8] = {
    "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"
};
static const char *const k_r16_names[8] = {
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di"
};
static const char *const k_sreg_names[4] = { "es", "cs", "ss", "ds" };
static const int k_seg_prefixes[4] = { 0x26, 0x2E, 0x36, 0x3E };

static int parse_fpureg_exact(const char *s) {
    if (ci_cmp(s, "st")) return 0;
    if ((s[0] == 's' || s[0] == 'S') && (s[1] == 't' || s[1] == 'T')) {
        const char *p = s + 2;
        if (*p == '(') {
            p++;
            if (*p >= '0' && *p <= '7' && p[1] == ')' && p[2] == '\0') return *p - '0';
        } else if (*p >= '0' && *p <= '7' && p[1] == '\0') {
            return *p - '0';
        }
    }
    return -1;
}
static int seg_prefix_from_name(const char *s, size_t n) {
    for (int i = 0; i < 4; i++) {
        if (strlen(k_sreg_names[i]) == n && ci_ncmp(s, k_sreg_names[i], n))
            return k_seg_prefixes[i];
    }
    return -1;
}
static bool parse_cpu_reg_exact(const char *s, opr_kind_t *kind, int *reg) {
    for (int i = 0; i < 8; i++) {
        if (ci_cmp(s, k_r8_names[i])) { *kind = OPR_REG8; *reg = i; return true; }
    }
    for (int i = 0; i < 8; i++) {
        if (ci_cmp(s, k_r16_names[i])) { *kind = OPR_REG16; *reg = i; return true; }
    }
    for (int i = 0; i < 4; i++) {
        if (ci_cmp(s, k_sreg_names[i])) { *kind = OPR_SREG; *reg = i; return true; }
    }
    return false;
}
static bool is_32bit_reg_name(const char *s) {
    static const char *const names[] = {
        "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
        "fs", "gs", "cr0", "cr2", "cr3", "dr0", "dr1", "dr2", "dr3",
        "dr6", "dr7", NULL
    };
    for (int i = 0; names[i]; i++) {
        if (ci_cmp(s, names[i])) return true;
    }
    return false;
}
static bool parse_mem_reg_exact(const char *s, int *which) {
    // which: 0=bx,1=bp,2=si,3=di
    if (ci_cmp(s, "bx")) { *which = 0; return true; }
    if (ci_cmp(s, "bp")) { *which = 1; return true; }
    if (ci_cmp(s, "si")) { *which = 2; return true; }
    if (ci_cmp(s, "di")) { *which = 3; return true; }
    return false;
}

// "es:" のような上書きを先頭から読む。読んだら接頭辞のバイトを返し *pp を進める
static int try_consume_seg_override(char **pp) {
    char *s = skip_ws(*pp);
    char *q = s;
    if (!isalpha((unsigned char)*q)) return -1;
    while (isalpha((unsigned char)*q)) q++;
    size_t n = (size_t)(q - s);
    int pfx = seg_prefix_from_name(s, n);
    if (pfx < 0) return -1;
    char *r = skip_ws(q);
    if (*r != ':') return -1;
    *pp = skip_ws(r + 1);
    return pfx;
}

static void parse_mem_inner(xasm_t *c, char *inner, xop_t *op, int line) {
    char *s = trim_ws(inner);
    int seg_in = try_consume_seg_override(&s);
    if (seg_in >= 0) op->seg_prefix = seg_in;

    bool has_bx = false, has_bp = false, has_si = false, has_di = false;
    bool has_disp = false;
    xval_t disp = xv_const(0);
    char *p = s;
    while (*p && !c->has_error) {
        p = skip_ws(p);
        if (!*p) break;
        int sign = 1;
        if (*p == '+') {
            p++;
            p = skip_ws(p);
        } else if (*p == '-') {
            sign = -1;
            p++;
            p = skip_ws(p);
        }
        if (!*p) {
            xerr(c, line, "missing term in memory operand");
            return;
        }
        char *start = p;
        int par = 0;
        bool in_str = false;
        char q = 0;
        while (*p) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == q) in_str = false;
                p++;
                continue;
            }
            if (*p == '\'' || *p == '"') { in_str = true; q = *p; p++; continue; }
            if (*p == '(') par++;
            else if (*p == ')' && par > 0) par--;
            else if (par == 0 && (*p == '+' || *p == '-')) break;
            p++;
        }
        char saved = *p;
        *p = '\0';
        char *term = trim_ws(start);
        if (!*term) {
            if (saved) *p = saved;
            xerr(c, line, "missing term in memory operand");
            return;
        }
        int which = -1;
        if (parse_mem_reg_exact(term, &which)) {
            if (sign < 0) {
                xerr(c, line, "cannot subtract a register in memory operand");
                return;
            }
            if (which == 0) {
                if (has_bx) { xerr(c, line, "duplicate 'bx' in memory operand"); return; }
                has_bx = true;
            } else if (which == 1) {
                if (has_bp) { xerr(c, line, "duplicate 'bp' in memory operand"); return; }
                has_bp = true;
            } else if (which == 2) {
                if (has_si) { xerr(c, line, "duplicate 'si' in memory operand"); return; }
                has_si = true;
            } else {
                if (has_di) { xerr(c, line, "duplicate 'di' in memory operand"); return; }
                has_di = true;
            }
        } else {
            opr_kind_t rk;
            int rr;
            if (parse_cpu_reg_exact(term, &rk, &rr)) {
                xerr(c, line, "register '%s' cannot be used in a 16-bit memory operand", term);
                return;
            }
            if (is_32bit_reg_name(term)) {
                xerr(c, line, "32-bit register '%s' is not supported (8086/286)", term);
                return;
            }
            xval_t tv = parse_expr_str(c, term, line);
            if (c->has_error) {
                if (saved) *p = saved;
                return;
            }
            if (sign < 0) {
                if (tv.kind != XV_CONST) {
                    xerr(c, line, "cannot negate a symbol in memory operand");
                    if (saved) *p = saved;
                    return;
                }
                tv.val = -tv.val;
            }
            if (!has_disp) {
                disp = tv;
                has_disp = true;
            } else {
                xparser_t tmp;
                tmp.c = c;
                tmp.p = "";
                tmp.line = line;
                disp = xv_addsub(&tmp, disp, tv, false);
            }
        }
        if (saved) *p = saved;
        else break;
    }
    if (c->has_error) return;

    if (has_bx && has_bp) { xerr(c, line, "'bx' and 'bp' cannot be used together"); return; }
    if (has_si && has_di) { xerr(c, line, "'si' and 'di' cannot be used together"); return; }

    if (!has_bx && !has_bp && !has_si && !has_di) {
        if (!has_disp) { xerr(c, line, "empty memory operand"); return; }
        op->direct = true;
        op->rm = -1;
        op->has_disp = true;
        op->disp = disp;
    } else {
        op->direct = false;
        if (has_bx && has_si) op->rm = 0;
        else if (has_bx && has_di) op->rm = 1;
        else if (has_bp && has_si) op->rm = 2;
        else if (has_bp && has_di) op->rm = 3;
        else if (has_si) op->rm = 4;
        else if (has_di) op->rm = 5;
        else if (has_bp) op->rm = 6;
        else op->rm = 7;
        op->has_disp = has_disp;
        if (has_disp) op->disp = disp;
    }
}

static void parse_operand(xasm_t *c, const char *text, xop_t *op, int line) {
    memset(op, 0, sizeof *op);
    op->seg_prefix = -1;
    op->rm = -1;
    char *buf = xstrdup(text);
    if (!buf) { xerr(c, line, "out of memory"); return; }
    char *s = trim_ws(buf);
    if (!*s) {
        xerr(c, line, "empty operand");
        free(buf);
        return;
    }

    // レジスタだけのオペランド
    int f = parse_fpureg_exact(s);
    if (f >= 0) {
        op->kind = OPR_FPU;
        op->reg = f;
        free(buf);
        return;
    }
    opr_kind_t rk;
    int rr = 0;
    if (parse_cpu_reg_exact(s, &rk, &rr)) {
        op->kind = rk;
        op->reg = rr;
        free(buf);
        return;
    }
    if (is_32bit_reg_name(s)) {
        xerr(c, line, "32-bit register '%s' is not supported (8086/286)", s);
        free(buf);
        return;
    }

    xosize_t size = SZ_NONE;
    bool is_far = false;
    int seg = -1;
    for (;;) {
        s = skip_ws(s);
        int pfx = try_consume_seg_override(&s);
        if (pfx >= 0) { seg = pfx; continue; }
        if (word_is(s, "byte")) { size = SZ_BYTE; s = skip_ws(s + 4); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "word")) { size = SZ_WORD; s = skip_ws(s + 4); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "dword")) { size = SZ_DWORD; s = skip_ws(s + 5); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "fword")) { size = SZ_FWORD; s = skip_ws(s + 5); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "qword")) { size = SZ_QWORD; s = skip_ws(s + 5); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "tbyte")) { size = SZ_TBYTE; s = skip_ws(s + 5); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "tword")) { size = SZ_TBYTE; s = skip_ws(s + 5); if (word_is(s, "ptr")) s = skip_ws(s + 3); continue; }
        if (word_is(s, "far")) {
            is_far = true;
            s = skip_ws(s + 3);
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            continue;
        }
        if (word_is(s, "near")) {
            s = skip_ws(s + 4);
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            continue;
        }
        if (word_is(s, "ptr") || word_is(s, "strict")) {
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            else s = skip_ws(s + 6);
            continue;
        }
        break;
    }

    if (*s == '[') {
        char *close = strchr(s + 1, ']');
        if (!close) {
            xerr(c, line, "missing ']' in memory operand");
            free(buf);
            return;
        }
        *close = '\0';
        char *after = trim_ws(close + 1);
        if (*after) {
            xerr(c, line, "unexpected text '%s' after ']'", after);
            free(buf);
            return;
        }
        op->kind = OPR_MEM;
        op->size = size;
        op->seg_prefix = seg;
        op->far = is_far;
        parse_mem_inner(c, s + 1, op, line);
        free(buf);
        return;
    }

    bool force_offset = false;
    s = skip_ws(s);
    if (word_is(s, "offset")) {
        force_offset = true;
        s = skip_ws(s + 6);
    }
    xval_t v = parse_expr_str(c, s, line);
    if (c->has_error) {
        free(buf);
        return;
    }
    bool has_qual = (size != SZ_NONE) || (seg >= 0) || is_far;
    if (!force_offset && (v.kind != XV_CONST || has_qual)) {
        // GNU as の Intel 構文に合わせ、裸のシンボルは直接メモリ番地として扱う。
        // アドレスを即値にしたいときは offset sym と書く。
        op->kind = OPR_MEM;
        op->size = size;
        op->seg_prefix = seg;
        op->far = is_far;
        op->direct = true;
        op->rm = -1;
        op->has_disp = true;
        op->disp = v;
    } else {
        op->kind = OPR_IMM;
        op->imm = v;
    }
    free(buf);
}

static bool op_is_rm(const xop_t *o) {
    return o->kind == OPR_REG8 || o->kind == OPR_REG16 || o->kind == OPR_MEM;
}
static int find_mem_seg(const xop_t *ops, int nops) {
    int seg = -1;
    for (int i = 0; i < nops; i++) {
        if (ops[i].kind == OPR_MEM && ops[i].seg_prefix >= 0 && seg < 0)
            seg = ops[i].seg_prefix;
    }
    return seg;
}

// ---- 出力の小道具 ----
static void emit_pre(xasm_t *c, const uint8_t *prefixes, int npre, int seg_prefix) {
    for (int i = 0; i < npre; i++) img_emit8(c, prefixes[i]);
    if (seg_prefix >= 0) img_emit8(c, (uint8_t)seg_prefix);
}

static bool range_ok(int64_t v, int bytes) {
    if (bytes == 1) return v >= -128 && v <= 255;
    if (bytes == 2) return v >= -32768 && v <= 65535;
    if (bytes == 4) return v >= -2147483648LL && v <= 4294967295LL;
    return true;
}

// 値（定数またはシンボル）を bytes バイトで書く。シンボルなら fixup を登録
static void emit_value_at(xasm_t *c, const xval_t *v, int bytes, uint32_t ref_abs, int line) {
    if (v->kind == XV_CONST) {
        if (!range_ok(v->val, bytes)) {
            xerr(c, line, "value %lld does not fit in %d byte(s)", (long long)v->val, bytes);
            return;
        }
        if (bytes == 1) img_emit8(c, (uint8_t)(v->val & 0xFF));
        else if (bytes == 2) img_emit16(c, (uint16_t)(v->val & 0xFFFF));
        else if (bytes == 4) img_emit32(c, (uint32_t)v->val & 0xFFFFFFFFu);
        return;
    }
    xfix_kind_t kind = (bytes == 1) ? FXA_ABS8 : (bytes == 2) ? FXA_ABS16 : FXA_ABS32;
    uint32_t field = c->img.len;
    fixup_add(c, kind, field, ref_abs, v, line, -1, 0);
    xb_zeros(&c->img, (uint32_t)bytes);
    c->pos += (uint32_t)bytes;
}
static void emit_imm8(xasm_t *c, const xval_t *v, int line) {
    emit_value_at(c, v, 1, c->insn_addr, line);
}
static void emit_imm16(xasm_t *c, const xval_t *v, int line) {
    emit_value_at(c, v, 2, c->insn_addr, line);
}

// ModRM（reg フィールドと r/m オペランド）。メモリの変位もここで出す
static void emit_modrm(xasm_t *c, int reg_field, const xop_t *rm, int line) {
    reg_field &= 7;
    if (rm->kind == OPR_REG8 || rm->kind == OPR_REG16 || rm->kind == OPR_SREG) {
        img_emit8(c, (uint8_t)(0xC0u | (uint8_t)(reg_field << 3) | (uint8_t)(rm->reg & 7)));
        return;
    }
    if (rm->kind != OPR_MEM) {
        xerr(c, line, "expected register or memory operand");
        return;
    }
    if (rm->direct) {
        img_emit8(c, (uint8_t)((reg_field << 3) | 6));
        if (!rm->has_disp) {
            xerr(c, line, "missing direct address");
            return;
        }
        emit_value_at(c, &rm->disp, 2, c->insn_addr, line);
        return;
    }
    int mod = 0;
    int dbytes = 0;
    uint8_t d8 = 0;
    bool symdisp = false;
    int64_t cval = 0;
    bool have_cval = false;
    if (!rm->has_disp) {
        if (rm->rm == 6) { mod = 1; dbytes = 1; d8 = 0; }
        else mod = 0;
    } else if (rm->disp.kind == XV_CONST) {
        cval = rm->disp.val;
        have_cval = true;
        if (cval >= -128 && cval <= 127) {
            if (cval == 0 && rm->rm != 6) {
                mod = 0;
            } else {
                mod = 1;
                dbytes = 1;
                d8 = (uint8_t)(cval & 0xFF);
            }
        } else if (cval >= -32768 && cval <= 65535) {
            mod = 2;
            dbytes = 2;
        } else {
            xerr(c, line, "displacement %lld is out of range", (long long)cval);
            return;
        }
    } else {
        mod = 2;
        dbytes = 2;
        symdisp = true;
    }
    img_emit8(c, (uint8_t)((mod << 6) | (reg_field << 3) | (rm->rm & 7)));
    if (dbytes == 1) img_emit8(c, d8);
    else if (dbytes == 2) {
        if (symdisp) emit_value_at(c, &rm->disp, 2, c->insn_addr, line);
        else if (have_cval) img_emit16(c, (uint16_t)(cval & 0xFFFF));
    }
}

static void emit_branch_rel(xasm_t *c, const xval_t *target, int bytes, int relax_idx,
                            uint8_t relax_kind, int line) {
    xfix_kind_t kind = (bytes == 1) ? FXA_REL8 : FXA_REL16;
    uint32_t field = c->img.len;
    fixup_add(c, kind, field, c->insn_addr, target, line, relax_idx, relax_kind);
    if (bytes == 1) img_emit8(c, 0);
    else img_emit16(c, 0);
}

// ---- ディレクティブ ----
static void emit_align(xasm_t *c, uint32_t align, int fill, int line) {
    if (align == 0 || align > 65536u) {
        xerr(c, line, "alignment must be between 1 and 65536");
        return;
    }
    if (align > c->align) c->align = align;
    uint32_t rem = c->pos % align;
    uint32_t pad = rem ? (align - rem) : 0;
    for (uint32_t i = 0; i < pad; i++) img_emit8(c, (uint8_t)fill);
}

static bool handle_directive(xasm_t *c, const char *mnem, char *rest, int line) {
    const char *d = mnem;
    if (*d == '.') d++;
    char opsbuf[512];
    snprintf(opsbuf, sizeof opsbuf, "%s", rest ? rest : "");
    char *ops_str = trim_ws(opsbuf);
    char *ops[XA_MAX_OPS];
    int nops = split_commas(ops_str, ops, XA_MAX_OPS);

    if (ci_cmp(d, "text") || ci_cmp(d, "code")) {
        c->in_data = false;
        return true;
    }
    if (ci_cmp(d, "data") || ci_cmp(d, "rodata") || ci_cmp(d, "bss")) {
        c->in_data = true;
        return true;
    }
    if (ci_cmp(d, "section")) {
        if (nops >= 1) c->in_data = (strstr(ops[0], "data") != NULL || strstr(ops[0], "bss") != NULL);
        return true;
    }
    if (c->obj && (ci_cmp(d, "global") || ci_cmp(d, "globl") || ci_cmp(d, "public"))) {
        for (int i = 0; i < nops; i++) sgas_obj_global(c->obj, ops[i]);
        return true;
    }
    if (ci_cmp(d, "global") || ci_cmp(d, "globl") || ci_cmp(d, "extern") ||
        ci_cmp(d, "public") || ci_cmp(d, "type") || ci_cmp(d, "size") ||
        ci_cmp(d, "intel_syntax") || ci_cmp(d, "code16") || ci_cmp(d, "arch") ||
        ci_cmp(d, "cpu") || ci_cmp(d, "fpu") || ci_cmp(d, "syntax") ||
        ci_cmp(d, "list") || ci_cmp(d, "nolist")) {
        return true;
    }
    if (ci_cmp(d, "org")) {
        if (c->obj) { xerr(c, line, ".org cannot be used with -c"); return true; }
        int64_t v = 0;
        if (!parse_const_str(c, ops_str, &v, line)) return true;
        if (v < 0 || v > 0xFFFF) {
            xerr(c, line, ".org address %lld is out of 16-bit range", (long long)v);
            return true;
        }
        uint32_t addr = (uint32_t)v;
        if (c->img.len == 0 && c->pos == c->base_origin) {
            c->base_origin = addr;
            c->pos = addr;
        } else if (addr < c->pos) {
            xerr(c, line, ".org address 0x%X is before the current position 0x%X", addr, c->pos);
        } else {
            while (c->pos < addr) img_emit8(c, 0);
        }
        return true;
    }
    if (ci_cmp(d, "equ") || ci_cmp(d, "set") || ci_cmp(d, "equiv")) {
        if (nops != 2) {
            xerr(c, line, "invalid .%s (expected name, expression)", d);
            return true;
        }
        int64_t v = 0;
        if (!parse_const_str(c, ops[1], &v, line)) return true;
        sym_define(c, ops[0], v, true, line);
        return true;
    }
    if (ci_cmp(d, "byte") || ci_cmp(d, "db")) {
        if (nops == 0) { xerr(c, line, "missing data for .byte/db"); return true; }
        for (int i = 0; i < nops && !c->has_error; i++) {
            char *item = ops[i];
            if (*item == '"' || *item == '\'') {
                if (!emit_string_literal(c, item, false, line)) return true;
            } else {
                c->insn_addr = c->pos;
                xval_t v = parse_expr_str(c, item, line);
                if (c->has_error) return true;
                emit_value_at(c, &v, 1, c->insn_addr, line);
            }
        }
        return true;
    }
    if (ci_cmp(d, "word") || ci_cmp(d, "dw") || ci_cmp(d, "hword") ||
        ci_cmp(d, "short") || ci_cmp(d, "2byte")) {
        if (nops == 0) { xerr(c, line, "missing data for .word/dw"); return true; }
        for (int i = 0; i < nops && !c->has_error; i++) {
            c->insn_addr = c->pos;
            xval_t v = parse_expr_str(c, ops[i], line);
            if (c->has_error) return true;
            emit_value_at(c, &v, 2, c->insn_addr, line);
        }
        return true;
    }
    if (ci_cmp(d, "long") || ci_cmp(d, "dd") || ci_cmp(d, "4byte")) {
        if (nops == 0) { xerr(c, line, "missing data for .long/dd"); return true; }
        for (int i = 0; i < nops && !c->has_error; i++) {
            c->insn_addr = c->pos;
            xval_t v = parse_expr_str(c, ops[i], line);
            if (c->has_error) return true;
            emit_value_at(c, &v, 4, c->insn_addr, line);
        }
        return true;
    }
    if (ci_cmp(d, "quad") || ci_cmp(d, "dq") || ci_cmp(d, "8byte")) {
        if (nops == 0) { xerr(c, line, "missing data for .quad/dq"); return true; }
        for (int i = 0; i < nops && !c->has_error; i++) {
            xval_t v = parse_expr_str(c, ops[i], line);
            if (c->has_error) return true;
            if (v.kind != XV_CONST) {
                xerr(c, line, ".quad/.dq requires a constant expression");
                return true;
            }
            img_emit64(c, (uint64_t)v.val);
        }
        return true;
    }
    if (ci_cmp(d, "ascii")) {
        for (int i = 0; i < nops && !c->has_error; i++) {
            if (!emit_string_literal(c, ops[i], false, line)) return true;
        }
        return true;
    }
    if (ci_cmp(d, "asciz") || ci_cmp(d, "string")) {
        for (int i = 0; i < nops && !c->has_error; i++) {
            if (!emit_string_literal(c, ops[i], true, line)) return true;
        }
        return true;
    }
    if (ci_cmp(d, "space") || ci_cmp(d, "skip") || ci_cmp(d, "zero") || ci_cmp(d, "resb")) {
        int64_t cnt = 0, fill = 0;
        if (nops < 1 || !parse_const_str(c, ops[0], &cnt, line)) return true;
        if (nops >= 2) (void)parse_const_str(c, ops[1], &fill, line);
        if (cnt < 0 || cnt > 65536) {
            xerr(c, line, "invalid space count %lld", (long long)cnt);
            return true;
        }
        for (int64_t i = 0; i < cnt; i++) img_emit8(c, (uint8_t)fill);
        return true;
    }
    if (ci_cmp(d, "resw")) {
        int64_t cnt = 0;
        if (nops < 1 || !parse_const_str(c, ops[0], &cnt, line)) return true;
        if (cnt < 0 || cnt > 32768) { xerr(c, line, "invalid resw count"); return true; }
        for (int64_t i = 0; i < cnt * 2; i++) img_emit8(c, 0);
        return true;
    }
    if (ci_cmp(d, "resd")) {
        int64_t cnt = 0;
        if (nops < 1 || !parse_const_str(c, ops[0], &cnt, line)) return true;
        if (cnt < 0 || cnt > 16384) { xerr(c, line, "invalid resd count"); return true; }
        for (int64_t i = 0; i < cnt * 4; i++) img_emit8(c, 0);
        return true;
    }
    if (ci_cmp(d, "align") || ci_cmp(d, "balign") || ci_cmp(d, "p2align")) {
        int64_t al = 1, fill = -1;
        if (nops >= 1 && !parse_const_str(c, ops[0], &al, line)) return true;
        if (nops >= 2 && !parse_const_str(c, ops[1], &fill, line)) return true;
        if (ci_cmp(d, "p2align")) {
            if (al < 0 || al > 16) { xerr(c, line, "invalid .p2align exponent"); return true; }
            al = 1LL << al;
        }
        int f = (fill >= 0) ? (int)(fill & 0xFF) : (c->in_data ? 0 : 0x90);
        emit_align(c, (uint32_t)al, f, line);
        return true;
    }
    xerr(c, line, "unknown directive '.%s'", d);
    return true;
}

// ---- 命令エンコードの共通部分 ----
static int cond_from_jcc(const char *m) {
    if (ci_cmp(m, "jo")) return 0;
    if (ci_cmp(m, "jno")) return 1;
    if (ci_cmp(m, "jb") || ci_cmp(m, "jnae") || ci_cmp(m, "jc")) return 2;
    if (ci_cmp(m, "jae") || ci_cmp(m, "jnb") || ci_cmp(m, "jnc")) return 3;
    if (ci_cmp(m, "je") || ci_cmp(m, "jz")) return 4;
    if (ci_cmp(m, "jne") || ci_cmp(m, "jnz")) return 5;
    if (ci_cmp(m, "jbe") || ci_cmp(m, "jna")) return 6;
    if (ci_cmp(m, "ja") || ci_cmp(m, "jnbe")) return 7;
    if (ci_cmp(m, "js")) return 8;
    if (ci_cmp(m, "jns")) return 9;
    if (ci_cmp(m, "jp") || ci_cmp(m, "jpe")) return 10;
    if (ci_cmp(m, "jnp") || ci_cmp(m, "jpo")) return 11;
    if (ci_cmp(m, "jl") || ci_cmp(m, "jnge")) return 12;
    if (ci_cmp(m, "jge") || ci_cmp(m, "jnl")) return 13;
    if (ci_cmp(m, "jle") || ci_cmp(m, "jng")) return 14;
    if (ci_cmp(m, "jg") || ci_cmp(m, "jnle")) return 15;
    return -1;
}

static int prefix_byte_for(const char *m) {
    if (ci_cmp(m, "lock")) return 0xF0;
    if (ci_cmp(m, "rep") || ci_cmp(m, "repe") || ci_cmp(m, "repz")) return 0xF3;
    if (ci_cmp(m, "repne") || ci_cmp(m, "repnz")) return 0xF2;
    if (ci_cmp(m, "es") || ci_cmp(m, "es:")) return 0x26;
    if (ci_cmp(m, "cs") || ci_cmp(m, "cs:")) return 0x2E;
    if (ci_cmp(m, "ss") || ci_cmp(m, "ss:")) return 0x36;
    if (ci_cmp(m, "ds") || ci_cmp(m, "ds:")) return 0x3E;
    return -1;
}

static int next_relax(xasm_t *c) {
    int idx = c->relax_ord++;
    if (idx >= c->cap_relax) {
        int nc = c->cap_relax ? c->cap_relax * 2 : 64;
        while (nc <= idx) nc *= 2;
        uint8_t *nr = (uint8_t *)realloc(c->relax, (size_t)nc);
        if (!nr) {
            xerr(c, c->line_no, "out of memory");
            return 0;
        }
        memset(nr + c->cap_relax, 0, (size_t)(nc - c->cap_relax));
        c->relax = nr;
        c->cap_relax = nc;
    }
    if (idx >= c->n_relax) c->n_relax = idx + 1;
    return idx;
}
static uint8_t relax_state(const xasm_t *c, int idx) {
    if (idx < 0 || idx >= c->n_relax || !c->relax) return 0;
    return c->relax[idx];
}

// ---- 分岐オペランド ----
typedef struct {
    bool is_target;
    xval_t target;
    xop_t op;
    int hint; // 0 なし, 1 short, 2 near, 3 far
    bool far_ptr;
    xval_t far_seg, far_off;
} xbranch_t;

static void parse_branch_operand(xasm_t *c, const char *raw, xbranch_t *br, int line) {
    memset(br, 0, sizeof *br);
    br->op.seg_prefix = -1;
    br->op.rm = -1;
    char *buf = xstrdup(raw);
    if (!buf) { xerr(c, line, "out of memory"); return; }
    char *s = trim_ws(buf);
    for (;;) {
        s = skip_ws(s);
        if (word_is(s, "short")) {
            br->hint = 1; s = skip_ws(s + 5);
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            continue;
        }
        if (word_is(s, "near")) {
            br->hint = 2; s = skip_ws(s + 4);
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            continue;
        }
        if (word_is(s, "far")) {
            br->hint = 3; s = skip_ws(s + 3);
            if (word_is(s, "ptr")) s = skip_ws(s + 3);
            continue;
        }
        break;
    }
    if (!*s) {
        xerr(c, line, "missing branch target");
        free(buf);
        return;
    }
    // 間接（レジスタ・[...]・サイズ修飾子つきメモリ）か直接ターゲットか
    bool indirect = (strchr(s, '[') != NULL);
    opr_kind_t rk;
    int rr = 0;
    if (!indirect && parse_cpu_reg_exact(s, &rk, &rr)) indirect = true;
    if (!indirect) {
        char *q = s;
        opr_kind_t dummy_k;
        int dummy_r;
        if (word_is(q, "byte") || word_is(q, "word") || word_is(q, "dword") ||
            word_is(q, "qword") || word_is(q, "tbyte") || word_is(q, "fword") ||
            word_is(q, "tword") || word_is(q, "ptr")) {
            // 修飾子のあとにレジスタ/メモリが来るなら間接
            (void)dummy_k; (void)dummy_r;
            indirect = true;
        }
    }
    if (!indirect) {
        // seg:off の far ポインタ（例: 0xF000:0xFFF0）か、ふつうの式か
        const char *colon = NULL;
        int par = 0;
        bool in_str = false;
        char q = 0;
        for (const char *p = s; *p; p++) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p++; continue; }
                if (*p == q) in_str = false;
                continue;
            }
            if (*p == '\'' || *p == '"') { in_str = true; q = *p; continue; }
            if (*p == '(') par++;
            else if (*p == ')' && par > 0) par--;
            else if (*p == ':' && par == 0) { colon = p; break; }
        }
        if (colon) {
            char *left = xstrdup_n(s, (size_t)(colon - s));
            char *right = xstrdup(colon + 1);
            if (!left || !right) {
                free(left); free(right); free(buf);
                xerr(c, line, "out of memory");
                return;
            }
            br->far_seg = parse_expr_str(c, trim_ws(left), line);
            br->far_off = parse_expr_str(c, trim_ws(right), line);
            br->far_ptr = true;
            br->is_target = true;
            free(left);
            free(right);
            free(buf);
            return;
        }
        br->target = parse_expr_str(c, s, line);
        br->is_target = true;
        free(buf);
        return;
    }
    parse_operand(c, s, &br->op, line);
    if (br->hint == 3) br->op.far = true;
    br->is_target = false;
    free(buf);
}

static void enc_branch(xasm_t *c, int br_kind, int cond, const char *raw,
                       const uint8_t *prefixes, int npre, int line) {
    // br_kind: 0=jmp, 1=jcc, 2=call
    xbranch_t br;
    parse_branch_operand(c, raw, &br, line);
    if (c->has_error) return;

    if (br.is_target) {
        if (br_kind == 2) { // call
            if (br.far_ptr || br.hint == 3) {
                if (!br.far_ptr) {
                    xerr(c, line, "far call needs a seg:off operand");
                    return;
                }
                emit_pre(c, prefixes, npre, -1);
                img_emit8(c, 0x9A);
                emit_value_at(c, &br.far_off, 2, c->insn_addr, line);
                emit_value_at(c, &br.far_seg, 2, c->insn_addr, line);
                return;
            }
            if (br.hint == 1) {
                xerr(c, line, "call has no short form");
                return;
            }
            emit_pre(c, prefixes, npre, -1);
            img_emit8(c, 0xE8);
            emit_branch_rel(c, &br.target, 2, -1, 0, line);
            return;
        }
        if (br_kind == 0) { // jmp
            if (br.far_ptr || br.hint == 3) {
                if (!br.far_ptr) {
                    xerr(c, line, "far jmp needs a seg:off operand");
                    return;
                }
                emit_pre(c, prefixes, npre, -1);
                img_emit8(c, 0xEA);
                emit_value_at(c, &br.far_off, 2, c->insn_addr, line);
                emit_value_at(c, &br.far_seg, 2, c->insn_addr, line);
                return;
            }
            if (br.hint == 1) {
                emit_pre(c, prefixes, npre, -1);
                img_emit8(c, 0xEB);
                emit_branch_rel(c, &br.target, 1, -1, 0, line);
                return;
            }
            if (br.hint == 2) {
                emit_pre(c, prefixes, npre, -1);
                img_emit8(c, 0xE9);
                emit_branch_rel(c, &br.target, 2, -1, 0, line);
                return;
            }
            int ridx = next_relax(c);
            emit_pre(c, prefixes, npre, -1);
            if (relax_state(c, ridx) == 0) {
                img_emit8(c, 0xEB);
                emit_branch_rel(c, &br.target, 1, ridx, 0, line);
            } else {
                img_emit8(c, 0xE9);
                emit_branch_rel(c, &br.target, 2, -1, 0, line);
            }
            return;
        }
        // jcc
        if (br.hint == 3) {
            xerr(c, line, "conditional jump has no far form");
            return;
        }
        if (br.hint == 1) {
            emit_pre(c, prefixes, npre, -1);
            img_emit8(c, (uint8_t)(0x70 + cond));
            emit_branch_rel(c, &br.target, 1, -1, 0, line);
            return;
        }
        if (br.hint == 2) {
            emit_pre(c, prefixes, npre, -1);
            img_emit8(c, (uint8_t)(0x70 + (cond ^ 1)));
            img_emit8(c, 0x03);
            img_emit8(c, 0xE9);
            emit_branch_rel(c, &br.target, 2, -1, 0, line);
            return;
        }
        int ridx = next_relax(c);
        emit_pre(c, prefixes, npre, -1);
        if (relax_state(c, ridx) == 0) {
            img_emit8(c, (uint8_t)(0x70 + cond));
            emit_branch_rel(c, &br.target, 1, ridx, 1, line);
        } else {
            img_emit8(c, (uint8_t)(0x70 + (cond ^ 1)));
            img_emit8(c, 0x03);
            img_emit8(c, 0xE9);
            emit_branch_rel(c, &br.target, 2, -1, 0, line);
        }
        return;
    }

    // 間接分岐
    if (br_kind == 1) {
        xerr(c, line, "conditional jump cannot use an indirect operand");
        return;
    }
    xop_t *op = &br.op;
    if (op->kind == OPR_REG16) {
        if (br.hint == 3 || op->far) {
            xerr(c, line, "far branch needs a memory operand");
            return;
        }
        int ext = (br_kind == 2) ? 2 : 4;
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, 0xFF);
        emit_modrm(c, ext, op, line);
        return;
    }
    if (op->kind == OPR_MEM) {
        bool is_far = (br.hint == 3) || op->far || (op->size == SZ_DWORD) || (op->size == SZ_FWORD);
        if (op->size != SZ_NONE && op->size != SZ_WORD && !is_far) {
            xerr(c, line, "invalid operand size for indirect branch");
            return;
        }
        int ext;
        if (br_kind == 2) ext = is_far ? 3 : 2;
        else ext = is_far ? 5 : 4;
        emit_pre(c, prefixes, npre, find_mem_seg(&br.op, 1));
        img_emit8(c, 0xFF);
        emit_modrm(c, ext, op, line);
        return;
    }
    xerr(c, line, "invalid branch operand");
}

// ---- 演算・転送の命令 ----
static int size_for_rm(const xop_t *o) {
    if (o->kind == OPR_REG8) return 1;
    if (o->kind == OPR_REG16) return 2;
    if (o->kind == OPR_MEM) return (int)o->size;
    return 0;
}
static bool check_mem_size(xasm_t *c, const xop_t *o, int want, int line) {
    if (o->kind != OPR_MEM) return true;
    if (o->size != SZ_NONE && (int)o->size != want) {
        xerr(c, line, "operand size mismatch (expected %s ptr)", want == 1 ? "byte" : "word");
        return false;
    }
    return true;
}
static bool require_word_mem(xasm_t *c, const xop_t *o, const char *what, int line) {
    if (o->kind != OPR_MEM) {
        xerr(c, line, "%s expects a memory operand", what);
        return false;
    }
    if (o->size != SZ_NONE && o->size != SZ_WORD) {
        xerr(c, line, "%s expects a word memory operand", what);
        return false;
    }
    return true;
}
static int require_rm_size(xasm_t *c, const xop_t *o, const char *mnem, int line) {
    int sz = size_for_rm(o);
    if (sz != 1 && sz != 2) {
        if (o->kind == OPR_MEM && o->size == SZ_NONE)
            xerr(c, line, "operand size is needed for '%s' (use byte ptr or word ptr)", mnem);
        else
            xerr(c, line, "invalid operand for '%s'", mnem);
        return 0;
    }
    return sz;
}

static void enc_alu(xasm_t *c, int alu, const char *mnem, xop_t *ops, int nops,
                    const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) {
        xerr(c, line, "'%s' expects 2 operands", mnem);
        return;
    }
    int ext = alu & 7;
    uint8_t base = (uint8_t)(alu * 8);
    xop_t *a = &ops[0], *b = &ops[1];

    if (op_is_rm(a) && b->kind == OPR_IMM) {
        int sz = require_rm_size(c, a, mnem, line);
        if (!sz) return;
        if (a->kind == OPR_MEM && !check_mem_size(c, a, sz, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        if (sz == 1) {
            if (a->kind == OPR_REG8 && a->reg == 0) {
                img_emit8(c, (uint8_t)(base + 4));
                emit_imm8(c, &b->imm, line);
            } else {
                img_emit8(c, 0x80);
                emit_modrm(c, ext, a, line);
                emit_imm8(c, &b->imm, line);
            }
        } else {
            if (b->imm.kind == XV_CONST && b->imm.val >= -128 && b->imm.val <= 127) {
                img_emit8(c, 0x83);
                emit_modrm(c, ext, a, line);
                emit_imm8(c, &b->imm, line);
            } else if (a->kind == OPR_REG16 && a->reg == 0) {
                img_emit8(c, (uint8_t)(base + 5));
                emit_imm16(c, &b->imm, line);
            } else {
                img_emit8(c, 0x81);
                emit_modrm(c, ext, a, line);
                emit_imm16(c, &b->imm, line);
            }
        }
        return;
    }
    if (op_is_rm(a) && (b->kind == OPR_REG8 || b->kind == OPR_REG16)) {
        int sa = size_for_rm(a);
        int sb = (b->kind == OPR_REG8) ? 1 : 2;
        if (sa == 0) {
            if (a->kind == OPR_MEM && a->size == SZ_NONE) sa = sb;
            else { (void)require_rm_size(c, a, mnem, line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for '%s'", mnem); return; }
        if (!check_mem_size(c, a, sa, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(base + (sa == 2 ? 1 : 0)));
        emit_modrm(c, b->reg, a, line);
        return;
    }
    if ((a->kind == OPR_REG8 || a->kind == OPR_REG16) && op_is_rm(b)) {
        int sa = (a->kind == OPR_REG8) ? 1 : 2;
        int sb = size_for_rm(b);
        if (sb == 0) {
            if (b->kind == OPR_MEM && b->size == SZ_NONE) sb = sa;
            else { (void)require_rm_size(c, b, mnem, line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for '%s'", mnem); return; }
        if (!check_mem_size(c, b, sa, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(base + (sa == 2 ? 3 : 2)));
        emit_modrm(c, a->reg, b, line);
        return;
    }
    xerr(c, line, "invalid operands for '%s'", mnem);
}

static void enc_test(xasm_t *c, xop_t *ops, int nops,
                     const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) { xerr(c, line, "'test' expects 2 operands"); return; }
    xop_t *a = &ops[0], *b = &ops[1];
    if (op_is_rm(a) && b->kind == OPR_IMM) {
        int sz = require_rm_size(c, a, "test", line);
        if (!sz) return;
        if (!check_mem_size(c, a, sz, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        if (sz == 1) {
            if (a->kind == OPR_REG8 && a->reg == 0) {
                img_emit8(c, 0xA8);
                emit_imm8(c, &b->imm, line);
            } else {
                img_emit8(c, 0xF6);
                emit_modrm(c, 0, a, line);
                emit_imm8(c, &b->imm, line);
            }
        } else {
            if (a->kind == OPR_REG16 && a->reg == 0) {
                img_emit8(c, 0xA9);
                emit_imm16(c, &b->imm, line);
            } else {
                img_emit8(c, 0xF7);
                emit_modrm(c, 0, a, line);
                emit_imm16(c, &b->imm, line);
            }
        }
        return;
    }
    if (op_is_rm(a) && (b->kind == OPR_REG8 || b->kind == OPR_REG16)) {
        int sa = size_for_rm(a);
        int sb = (b->kind == OPR_REG8) ? 1 : 2;
        if (sa == 0) {
            if (a->kind == OPR_MEM && a->size == SZ_NONE) sa = sb;
            else { (void)require_rm_size(c, a, "test", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'test'"); return; }
        if (!check_mem_size(c, a, sa, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x85 : 0x84));
        emit_modrm(c, b->reg, a, line);
        return;
    }
    if ((a->kind == OPR_REG8 || a->kind == OPR_REG16) && op_is_rm(b)) {
        int sa = (a->kind == OPR_REG8) ? 1 : 2;
        int sb = size_for_rm(b);
        if (sb == 0) {
            if (b->kind == OPR_MEM && b->size == SZ_NONE) sb = sa;
            else { (void)require_rm_size(c, b, "test", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'test'"); return; }
        if (!check_mem_size(c, b, sa, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x85 : 0x84));
        emit_modrm(c, a->reg, b, line);
        return;
    }
    xerr(c, line, "invalid operands for 'test'");
}

static void enc_mov(xasm_t *c, xop_t *ops, int nops,
                    const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) { xerr(c, line, "'mov' expects 2 operands"); return; }
    xop_t *a = &ops[0], *b = &ops[1];
    int seg = find_mem_seg(ops, nops);

    // セグメントレジスタへの mov（CS へは不可）
    if (a->kind == OPR_SREG) {
        if (a->reg == 1) { xerr(c, line, "cannot mov into cs"); return; }
        if (!op_is_rm(b)) { xerr(c, line, "invalid mov to segment register"); return; }
        int sb = size_for_rm(b);
        if (sb == 0) {
            if (b->kind == OPR_MEM && b->size == SZ_NONE) sb = 2;
            else { (void)require_rm_size(c, b, "mov", line); return; }
        }
        if (sb != 2) { xerr(c, line, "operand size mismatch for 'mov'"); return; }
        if (!check_mem_size(c, b, 2, line)) return;
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x8E);
        emit_modrm(c, a->reg, b, line);
        return;
    }
    if (b->kind == OPR_SREG) {
        if (!op_is_rm(a)) { xerr(c, line, "invalid mov from segment register"); return; }
        int sa = size_for_rm(a);
        if (sa == 0) {
            if (a->kind == OPR_MEM && a->size == SZ_NONE) sa = 2;
            else { (void)require_rm_size(c, a, "mov", line); return; }
        }
        if (sa != 2) { xerr(c, line, "operand size mismatch for 'mov'"); return; }
        if (!check_mem_size(c, a, 2, line)) return;
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x8C);
        emit_modrm(c, b->reg, a, line);
        return;
    }

    // mov r/m, r
    if (op_is_rm(a) && (b->kind == OPR_REG8 || b->kind == OPR_REG16)) {
        int sa = size_for_rm(a);
        int sb = (b->kind == OPR_REG8) ? 1 : 2;
        if (sa == 0) {
            if (a->kind == OPR_MEM && a->size == SZ_NONE) sa = sb;
            else { (void)require_rm_size(c, a, "mov", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'mov'"); return; }
        if (!check_mem_size(c, a, sa, line)) return;
        if (a->kind == OPR_MEM && a->direct) {
            // AX/AL と直接番地は A2/A3 の専用形
            if (sa == 1 && b->kind == OPR_REG8 && b->reg == 0) {
                emit_pre(c, prefixes, npre, seg);
                img_emit8(c, 0xA2);
                emit_value_at(c, &a->disp, 2, c->insn_addr, line);
                return;
            }
            if (sa == 2 && b->kind == OPR_REG16 && b->reg == 0) {
                emit_pre(c, prefixes, npre, seg);
                img_emit8(c, 0xA3);
                emit_value_at(c, &a->disp, 2, c->insn_addr, line);
                return;
            }
        }
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x89 : 0x88));
        emit_modrm(c, b->reg, a, line);
        return;
    }
    // mov r, r/m
    if ((a->kind == OPR_REG8 || a->kind == OPR_REG16) && op_is_rm(b)) {
        int sa = (a->kind == OPR_REG8) ? 1 : 2;
        int sb = size_for_rm(b);
        if (sb == 0) {
            if (b->kind == OPR_MEM && b->size == SZ_NONE) sb = sa;
            else { (void)require_rm_size(c, b, "mov", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'mov'"); return; }
        if (!check_mem_size(c, b, sa, line)) return;
        if (b->kind == OPR_MEM && b->direct) {
            if (sa == 1 && a->kind == OPR_REG8 && a->reg == 0) {
                emit_pre(c, prefixes, npre, seg);
                img_emit8(c, 0xA0);
                emit_value_at(c, &b->disp, 2, c->insn_addr, line);
                return;
            }
            if (sa == 2 && a->kind == OPR_REG16 && a->reg == 0) {
                emit_pre(c, prefixes, npre, seg);
                img_emit8(c, 0xA1);
                emit_value_at(c, &b->disp, 2, c->insn_addr, line);
                return;
            }
        }
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x8B : 0x8A));
        emit_modrm(c, a->reg, b, line);
        return;
    }
    // mov r, imm
    if ((a->kind == OPR_REG8 || a->kind == OPR_REG16) && b->kind == OPR_IMM) {
        int sa = (a->kind == OPR_REG8) ? 1 : 2;
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, (uint8_t)((sa == 2 ? 0xB8 : 0xB0) + a->reg));
        if (sa == 2) emit_imm16(c, &b->imm, line);
        else emit_imm8(c, &b->imm, line);
        return;
    }
    // mov r/m, imm
    if (op_is_rm(a) && b->kind == OPR_IMM) {
        int sa = require_rm_size(c, a, "mov", line);
        if (!sa) return;
        if (!check_mem_size(c, a, sa, line)) return;
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0xC7 : 0xC6));
        emit_modrm(c, 0, a, line);
        if (sa == 2) emit_imm16(c, &b->imm, line);
        else emit_imm8(c, &b->imm, line);
        return;
    }
    xerr(c, line, "invalid operands for 'mov'");
}

static void enc_lea_lds_les(xasm_t *c, const char *mnem, xop_t *ops, int nops,
                            const uint8_t *prefixes, int npre, int line) {
    if (nops != 2 || ops[0].kind != OPR_REG16 || ops[1].kind != OPR_MEM) {
        xerr(c, line, "'%s' expects a 16-bit register and a memory operand", mnem);
        return;
    }
    uint8_t opc = ci_cmp(mnem, "lea") ? 0x8D : ci_cmp(mnem, "lds") ? 0xC5 : 0xC4;
    int seg = find_mem_seg(ops, nops);
    emit_pre(c, prefixes, npre, seg);
    img_emit8(c, opc);
    emit_modrm(c, ops[0].reg, &ops[1], line);
}

static void enc_incdec(xasm_t *c, bool dec, xop_t *ops, int nops,
                       const uint8_t *prefixes, int npre, int line) {
    const char *mnem = dec ? "dec" : "inc";
    if (nops != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
    xop_t *a = &ops[0];
    if (a->kind == OPR_REG16) {
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, (uint8_t)((dec ? 0x48 : 0x40) + a->reg));
        return;
    }
    if (!op_is_rm(a)) { xerr(c, line, "invalid operand for '%s'", mnem); return; }
    int sz = require_rm_size(c, a, mnem, line);
    if (!sz) return;
    if (!check_mem_size(c, a, sz, line)) return;
    int seg = find_mem_seg(ops, nops);
    emit_pre(c, prefixes, npre, seg);
    img_emit8(c, (uint8_t)(sz == 1 ? 0xFE : 0xFF));
    emit_modrm(c, dec ? 1 : 0, a, line);
}

static void enc_unary_grp(xasm_t *c, int ext, const char *mnem, xop_t *ops, int nops,
                          const uint8_t *prefixes, int npre, int line) {
    if (nops != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
    xop_t *a = &ops[0];
    if (!op_is_rm(a)) { xerr(c, line, "invalid operand for '%s'", mnem); return; }
    int sz = require_rm_size(c, a, mnem, line);
    if (!sz) return;
    if (!check_mem_size(c, a, sz, line)) return;
    int seg = find_mem_seg(ops, nops);
    emit_pre(c, prefixes, npre, seg);
    img_emit8(c, (uint8_t)(sz == 2 ? 0xF7 : 0xF6));
    emit_modrm(c, ext, a, line);
}

static void enc_imul(xasm_t *c, xop_t *ops, int nops,
                     const uint8_t *prefixes, int npre, int line) {
    if (nops == 1) {
        enc_unary_grp(c, 5, "imul", ops, nops, prefixes, npre, line);
        return;
    }
    if (c->cpu < XASM_CPU_186) {
        xerr(c, line, "two/three-operand imul requires --cpu=186 or later");
        return;
    }
    if (nops == 2 && ops[0].kind == OPR_REG16 && ops[1].kind == OPR_IMM) {
        // imul r16, imm => imul r16, r16, imm
        xop_t tmp[3];
        tmp[0] = ops[0];
        tmp[1] = ops[0];
        tmp[2] = ops[1];
        enc_imul(c, tmp, 3, prefixes, npre, line);
        return;
    }
    if (nops == 2 && ops[0].kind == OPR_REG16 && op_is_rm(&ops[1])) {
        if (size_for_rm(&ops[1]) != 2 || !check_mem_size(c, &ops[1], 2, line)) {
            if (!c->has_error) xerr(c, line, "operand size mismatch for 'imul'");
            return;
        }
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x0F);
        img_emit8(c, 0xAF);
        emit_modrm(c, ops[0].reg, &ops[1], line);
        return;
    }
    if (nops == 3 && ops[0].kind == OPR_REG16 && op_is_rm(&ops[1]) && ops[2].kind == OPR_IMM) {
        if (size_for_rm(&ops[1]) != 2 || !check_mem_size(c, &ops[1], 2, line)) {
            if (!c->has_error) xerr(c, line, "operand size mismatch for 'imul'");
            return;
        }
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        if (ops[2].imm.kind == XV_CONST && ops[2].imm.val >= -128 && ops[2].imm.val <= 127) {
            img_emit8(c, 0x6B);
            emit_modrm(c, ops[0].reg, &ops[1], line);
            emit_imm8(c, &ops[2].imm, line);
        } else {
            img_emit8(c, 0x69);
            emit_modrm(c, ops[0].reg, &ops[1], line);
            emit_imm16(c, &ops[2].imm, line);
        }
        return;
    }
    xerr(c, line, "invalid operands for 'imul'");
}

static void enc_shift(xasm_t *c, int ext, const char *mnem, xop_t *ops, int nops,
                      const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) { xerr(c, line, "'%s' expects 2 operands", mnem); return; }
    xop_t *a = &ops[0], *b = &ops[1];
    if (!op_is_rm(a)) { xerr(c, line, "invalid destination for '%s'", mnem); return; }
    int sz = require_rm_size(c, a, mnem, line);
    if (!sz) return;
    if (!check_mem_size(c, a, sz, line)) return;
    int seg = find_mem_seg(ops, nops);
    if (b->kind == OPR_REG8 && b->reg == 1) { // CL
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sz == 2 ? 0xD3 : 0xD2));
        emit_modrm(c, ext, a, line);
        return;
    }
    if (b->kind == OPR_IMM) {
        if (b->imm.kind == XV_CONST && b->imm.val == 1) {
            emit_pre(c, prefixes, npre, seg);
            img_emit8(c, (uint8_t)(sz == 2 ? 0xD1 : 0xD0));
            emit_modrm(c, ext, a, line);
            return;
        }
        if (c->cpu < XASM_CPU_186) {
            xerr(c, line, "immediate shift count (other than 1) requires --cpu=186 or later; use cl on 8086");
            return;
        }
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sz == 2 ? 0xC1 : 0xC0));
        emit_modrm(c, ext, a, line);
        emit_imm8(c, &b->imm, line);
        return;
    }
    xerr(c, line, "invalid shift count for '%s' (use 1, cl, or imm8 on 186+)", mnem);
}

static void enc_push(xasm_t *c, xop_t *ops, int nops,
                     const uint8_t *prefixes, int npre, int line) {
    if (nops != 1) { xerr(c, line, "'push' expects 1 operand"); return; }
    xop_t *a = &ops[0];
    if (a->kind == OPR_REG16) {
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, (uint8_t)(0x50 + a->reg));
        return;
    }
    if (a->kind == OPR_SREG) {
        static const uint8_t opc[4] = { 0x06, 0x0E, 0x16, 0x1E };
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, opc[a->reg]);
        return;
    }
    if (a->kind == OPR_MEM) {
        if (!require_word_mem(c, a, "push", line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0xFF);
        emit_modrm(c, 6, a, line);
        return;
    }
    if (a->kind == OPR_IMM) {
        if (c->cpu < XASM_CPU_186) {
            xerr(c, line, "push immediate requires --cpu=186 or later");
            return;
        }
        emit_pre(c, prefixes, npre, -1);
        if (a->imm.kind == XV_CONST && a->imm.val >= -128 && a->imm.val <= 127) {
            img_emit8(c, 0x6A);
            emit_imm8(c, &a->imm, line);
        } else {
            img_emit8(c, 0x68);
            emit_imm16(c, &a->imm, line);
        }
        return;
    }
    xerr(c, line, "invalid operand for 'push'");
}

static void enc_pop(xasm_t *c, xop_t *ops, int nops,
                    const uint8_t *prefixes, int npre, int line) {
    if (nops != 1) { xerr(c, line, "'pop' expects 1 operand"); return; }
    xop_t *a = &ops[0];
    if (a->kind == OPR_REG16) {
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, (uint8_t)(0x58 + a->reg));
        return;
    }
    if (a->kind == OPR_SREG) {
        emit_pre(c, prefixes, npre, -1);
        if (a->reg == 0) img_emit8(c, 0x07);
        else if (a->reg == 2) img_emit8(c, 0x17);
        else if (a->reg == 3) img_emit8(c, 0x1F);
        else xerr(c, line, "cannot pop cs");
        return;
    }
    if (a->kind == OPR_MEM) {
        if (!require_word_mem(c, a, "pop", line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x8F);
        emit_modrm(c, 0, a, line);
        return;
    }
    xerr(c, line, "invalid operand for 'pop'");
}

static void enc_xchg(xasm_t *c, xop_t *ops, int nops,
                     const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) { xerr(c, line, "'xchg' expects 2 operands"); return; }
    xop_t *a = &ops[0], *b = &ops[1];
    int seg = find_mem_seg(ops, nops);
    if (a->kind == OPR_REG16 && b->kind == OPR_REG16) {
        emit_pre(c, prefixes, npre, -1);
        if (a->reg == 0) { img_emit8(c, (uint8_t)(0x90 + b->reg)); return; }
        if (b->reg == 0) { img_emit8(c, (uint8_t)(0x90 + a->reg)); return; }
        img_emit8(c, 0x87);
        emit_modrm(c, b->reg, a, line);
        return;
    }
    if (op_is_rm(a) && (b->kind == OPR_REG8 || b->kind == OPR_REG16)) {
        int sa = size_for_rm(a);
        int sb = (b->kind == OPR_REG8) ? 1 : 2;
        if (sa == 0) {
            if (a->kind == OPR_MEM && a->size == SZ_NONE) sa = sb;
            else { (void)require_rm_size(c, a, "xchg", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'xchg'"); return; }
        if (!check_mem_size(c, a, sa, line)) return;
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x87 : 0x86));
        emit_modrm(c, b->reg, a, line);
        return;
    }
    if ((a->kind == OPR_REG8 || a->kind == OPR_REG16) && op_is_rm(b)) {
        int sa = (a->kind == OPR_REG8) ? 1 : 2;
        int sb = size_for_rm(b);
        if (sb == 0) {
            if (b->kind == OPR_MEM && b->size == SZ_NONE) sb = sa;
            else { (void)require_rm_size(c, b, "xchg", line); return; }
        }
        if (sa != sb) { xerr(c, line, "operand size mismatch for 'xchg'"); return; }
        if (!check_mem_size(c, b, sa, line)) return;
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, (uint8_t)(sa == 2 ? 0x87 : 0x86));
        emit_modrm(c, a->reg, b, line);
        return;
    }
    xerr(c, line, "invalid operands for 'xchg'");
}

static void enc_in_out(xasm_t *c, bool is_out, xop_t *ops, int nops,
                       const uint8_t *prefixes, int npre, int line) {
    if (nops != 2) { xerr(c, line, "'%s' expects 2 operands", is_out ? "out" : "in"); return; }
    xop_t *port = is_out ? &ops[0] : &ops[1];
    xop_t *acc = is_out ? &ops[1] : &ops[0];
    int sz = 0;
    if (acc->kind == OPR_REG8 && acc->reg == 0) sz = 1;
    else if (acc->kind == OPR_REG16 && acc->reg == 0) sz = 2;
    if (!sz) { xerr(c, line, "'%s' needs al or ax", is_out ? "out" : "in"); return; }
    emit_pre(c, prefixes, npre, -1);
    if (port->kind == OPR_REG16 && port->reg == 2) { // dx
        if (is_out) img_emit8(c, (uint8_t)(sz == 1 ? 0xEE : 0xEF));
        else img_emit8(c, (uint8_t)(sz == 1 ? 0xEC : 0xED));
        return;
    }
    if (port->kind == OPR_IMM) {
        if (is_out) img_emit8(c, (uint8_t)(sz == 1 ? 0xE6 : 0xE7));
        else img_emit8(c, (uint8_t)(sz == 1 ? 0xE4 : 0xE5));
        emit_imm8(c, &port->imm, line);
        return;
    }
    xerr(c, line, "invalid port operand for '%s'", is_out ? "out" : "in");
}

static void enc_ret(xasm_t *c, const char *mnem, xop_t *ops, int nops,
                    const uint8_t *prefixes, int npre, int line) {
    bool far = ci_cmp(mnem, "retf") || ci_cmp(mnem, "retfar");
    if (nops > 1) { xerr(c, line, "'%s' expects 0 or 1 operands", mnem); return; }
    emit_pre(c, prefixes, npre, -1);
    if (nops == 0) {
        img_emit8(c, (uint8_t)(far ? 0xCB : 0xC3));
        return;
    }
    if (ops[0].kind != OPR_IMM) { xerr(c, line, "'%s' expects an immediate", mnem); return; }
    img_emit8(c, (uint8_t)(far ? 0xCA : 0xC2));
    emit_imm16(c, &ops[0].imm, line);
}

static void enc_enter(xasm_t *c, xop_t *ops, int nops,
                      const uint8_t *prefixes, int npre, int line) {
    if (c->cpu < XASM_CPU_186) {
        xerr(c, line, "'enter' requires --cpu=186 or later");
        return;
    }
    if (nops != 2 || ops[0].kind != OPR_IMM || ops[1].kind != OPR_IMM) {
        xerr(c, line, "'enter' expects two immediate operands");
        return;
    }
    emit_pre(c, prefixes, npre, -1);
    img_emit8(c, 0xC8);
    emit_imm16(c, &ops[0].imm, line);
    emit_imm8(c, &ops[1].imm, line);
}

static void enc_bound(xasm_t *c, xop_t *ops, int nops,
                      const uint8_t *prefixes, int npre, int line) {
    if (c->cpu < XASM_CPU_186) {
        xerr(c, line, "'bound' requires --cpu=186 or later");
        return;
    }
    if (nops != 2 || ops[0].kind != OPR_REG16 || ops[1].kind != OPR_MEM) {
        xerr(c, line, "'bound' expects a 16-bit register and a memory operand");
        return;
    }
    int seg = find_mem_seg(ops, nops);
    emit_pre(c, prefixes, npre, seg);
    img_emit8(c, 0x62);
    emit_modrm(c, ops[0].reg, &ops[1], line);
}

static void enc_aam_aad(xasm_t *c, bool aad, xop_t *ops, int nops,
                        const uint8_t *prefixes, int npre, int line) {
    if (nops > 1 || (nops == 1 && ops[0].kind != OPR_IMM)) {
        xerr(c, line, "'%s' expects 0 or 1 immediate operands", aad ? "aad" : "aam");
        return;
    }
    emit_pre(c, prefixes, npre, -1);
    img_emit8(c, (uint8_t)(aad ? 0xD5 : 0xD4));
    if (nops == 1) emit_imm8(c, &ops[0].imm, line);
    else img_emit8(c, 0x0A);
}

static void enc_286_pmode(xasm_t *c, const char *mnem, xop_t *ops, int nops,
                          const uint8_t *prefixes, int npre, int line) {
    if (c->cpu < XASM_CPU_286) {
        xerr(c, line, "'%s' requires --cpu=286 or later", mnem);
        return;
    }
    if (ci_cmp(mnem, "clts")) {
        if (nops != 0) { xerr(c, line, "'clts' takes no operands"); return; }
        emit_pre(c, prefixes, npre, -1);
        img_emit8(c, 0x0F); img_emit8(c, 0x06);
        return;
    }
    if (ci_cmp(mnem, "lgdt") || ci_cmp(mnem, "lidt") || ci_cmp(mnem, "sgdt") || ci_cmp(mnem, "sidt")) {
        if (nops != 1 || ops[0].kind != OPR_MEM) {
            xerr(c, line, "'%s' expects a memory operand", mnem);
            return;
        }
        int ext = ci_cmp(mnem, "sgdt") ? 0 : ci_cmp(mnem, "sidt") ? 1 : ci_cmp(mnem, "lgdt") ? 2 : 3;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x0F); img_emit8(c, 0x01);
        emit_modrm(c, ext, &ops[0], line);
        return;
    }
    if (ci_cmp(mnem, "sldt") || ci_cmp(mnem, "str") || ci_cmp(mnem, "lldt") ||
        ci_cmp(mnem, "ltr") || ci_cmp(mnem, "verr") || ci_cmp(mnem, "verw") ||
        ci_cmp(mnem, "lmsw") || ci_cmp(mnem, "smsw")) {
        if (nops != 1 || !op_is_rm(&ops[0])) {
            xerr(c, line, "'%s' expects a 16-bit register or memory operand", mnem);
            return;
        }
        int sz = size_for_rm(&ops[0]);
        if (sz == 0) {
            if (ops[0].kind == OPR_MEM && ops[0].size == SZ_NONE) sz = 2;
            else { xerr(c, line, "'%s' expects a word operand", mnem); return; }
        }
        if (sz != 2) { xerr(c, line, "'%s' expects a word operand", mnem); return; }
        if (!check_mem_size(c, &ops[0], 2, line)) return;
        int op2 = 0x00, ext = 0;
        if (ci_cmp(mnem, "sldt")) { op2 = 0x00; ext = 0; }
        else if (ci_cmp(mnem, "str")) { op2 = 0x00; ext = 1; }
        else if (ci_cmp(mnem, "lldt")) { op2 = 0x00; ext = 2; }
        else if (ci_cmp(mnem, "ltr")) { op2 = 0x00; ext = 3; }
        else if (ci_cmp(mnem, "verr")) { op2 = 0x00; ext = 4; }
        else if (ci_cmp(mnem, "verw")) { op2 = 0x00; ext = 5; }
        else if (ci_cmp(mnem, "smsw")) { op2 = 0x01; ext = 4; }
        else { op2 = 0x01; ext = 6; } // lmsw
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x0F); img_emit8(c, (uint8_t)op2);
        emit_modrm(c, ext, &ops[0], line);
        return;
    }
    if (ci_cmp(mnem, "lar") || ci_cmp(mnem, "lsl")) {
        if (nops != 2 || ops[0].kind != OPR_REG16 || !op_is_rm(&ops[1])) {
            xerr(c, line, "'%s' expects a 16-bit register and a register/memory operand", mnem);
            return;
        }
        int sb = size_for_rm(&ops[1]);
        if (sb == 0) {
            if (ops[1].kind == OPR_MEM && ops[1].size == SZ_NONE) sb = 2;
            else { xerr(c, line, "'%s' expects a word operand", mnem); return; }
        }
        if (sb != 2) { xerr(c, line, "'%s' expects a word operand", mnem); return; }
        if (!check_mem_size(c, &ops[1], 2, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x0F);
        img_emit8(c, ci_cmp(mnem, "lar") ? 0x02 : 0x03);
        emit_modrm(c, ops[0].reg, &ops[1], line);
        return;
    }
    if (ci_cmp(mnem, "arpl")) {
        if (nops != 2 || !op_is_rm(&ops[0]) || ops[1].kind != OPR_REG16) {
            xerr(c, line, "'arpl' expects a register/memory operand and a 16-bit register");
            return;
        }
        int sz = size_for_rm(&ops[0]);
        if (sz == 0 && ops[0].kind == OPR_MEM && ops[0].size == SZ_NONE) sz = 2;
        if (sz != 2) {
            xerr(c, line, "'arpl' expects a word operand");
            return;
        }
        if (!check_mem_size(c, &ops[0], 2, line)) return;
        int seg = find_mem_seg(ops, nops);
        emit_pre(c, prefixes, npre, seg);
        img_emit8(c, 0x63);
        emit_modrm(c, ops[1].reg, &ops[0], line);
        return;
    }
    xerr(c, line, "unknown instruction '%s'", mnem);
}

// ---- x87 FPU (8087 / 287) ----
static bool fpu_ready(xasm_t *c, const char *mnem, int line) {
    if (c->fpu == XASM_FPU_NONE) {
        xerr(c, line, "floating-point instruction '%s' requires --fpu=8087 or --fpu=287", mnem);
        return false;
    }
    return true;
}
static void emit_fpu_mem(xasm_t *c, const uint8_t *pre, int npre, uint8_t opc, int ext,
                         const xop_t *mem, int line) {
    emit_pre(c, pre, npre, mem->seg_prefix);
    img_emit8(c, opc);
    emit_modrm(c, ext, mem, line);
}
static int fpu_mem_size(xasm_t *c, const xop_t *o, const char *mnem, int line) {
    if (o->kind != OPR_MEM) {
        xerr(c, line, "'%s' expects a memory or ST(i) operand", mnem);
        return 0;
    }
    if (o->size == SZ_NONE) {
        xerr(c, line, "'%s' needs an operand size (word/dword/qword/tbyte ptr)", mnem);
        return 0;
    }
    return (int)o->size;
}

static void enc_fpu_arith(xasm_t *c, int kind, bool pop, const char *mnem, xop_t *ops, int nops,
                          const uint8_t *pre, int npre, int line) {
    // kind: 0=fadd,1=fmul,2=fsub,3=fsubr,4=fdiv,5=fdivr
    static const uint8_t base84[6] = { 0xC0, 0xC8, 0xE0, 0xE8, 0xF0, 0xF8 }; // D8 ST0,STi
    static const uint8_t base_dc[6] = { 0xC0, 0xC8, 0xE8, 0xE0, 0xF8, 0xF0 }; // DC STi,ST0
    static const int mext[6] = { 0, 1, 4, 5, 6, 7 };

    if (pop) {
        int idx = 1;
        if (nops == 0) {
            idx = 1;
        } else if (nops == 1) {
            if (ops[0].kind != OPR_FPU) { xerr(c, line, "invalid operands for '%s'", mnem); return; }
            idx = ops[0].reg;
        } else if (nops == 2) {
            if (ops[0].kind != OPR_FPU || ops[1].kind != OPR_FPU || ops[1].reg != 0) {
                xerr(c, line, "'%s' expects st(i), st(0)", mnem);
                return;
            }
            idx = ops[0].reg;
        } else {
            xerr(c, line, "invalid operands for '%s'", mnem);
            return;
        }
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xDE);
        img_emit8(c, (uint8_t)(base_dc[kind] + idx));
        return;
    }

    if (nops == 1 && ops[0].kind == OPR_MEM) {
        int sz = fpu_mem_size(c, &ops[0], mnem, line);
        if (!sz) return;
        if (sz != 4 && sz != 8) {
            xerr(c, line, "'%s' expects dword ptr or qword ptr", mnem);
            return;
        }
        emit_fpu_mem(c, pre, npre, (uint8_t)(sz == 4 ? 0xD8 : 0xDC), mext[kind], &ops[0], line);
        return;
    }
    if (nops == 1 && ops[0].kind == OPR_FPU) {
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xD8);
        img_emit8(c, (uint8_t)(base84[kind] + ops[0].reg));
        return;
    }
    if (nops == 2 && ops[0].kind == OPR_FPU && ops[1].kind == OPR_FPU) {
        if (ops[0].reg == 0) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xD8);
            img_emit8(c, (uint8_t)(base84[kind] + ops[1].reg));
            return;
        }
        if (ops[1].reg == 0) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xDC);
            img_emit8(c, (uint8_t)(base_dc[kind] + ops[0].reg));
            return;
        }
        xerr(c, line, "one operand of '%s' must be st(0)", mnem);
        return;
    }
    xerr(c, line, "invalid operands for '%s'", mnem);
}

static void enc_fpu_compare(xasm_t *c, bool comp, const char *mnem, xop_t *ops, int nops,
                            const uint8_t *pre, int npre, int line) {
    if (nops == 0) {
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xD8);
        img_emit8(c, (uint8_t)(comp ? 0xD9 : 0xD1));
        return;
    }
    if (nops != 1) { xerr(c, line, "'%s' expects 0 or 1 operands", mnem); return; }
    if (ops[0].kind == OPR_FPU) {
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xD8);
        img_emit8(c, (uint8_t)((comp ? 0xD8 : 0xD0) + ops[0].reg));
        return;
    }
    if (ops[0].kind == OPR_MEM) {
        int sz = fpu_mem_size(c, &ops[0], mnem, line);
        if (!sz) return;
        if (sz != 4 && sz != 8) {
            xerr(c, line, "'%s' expects dword ptr or qword ptr", mnem);
            return;
        }
        emit_fpu_mem(c, pre, npre, (uint8_t)(sz == 4 ? 0xD8 : 0xDC), comp ? 3 : 2, &ops[0], line);
        return;
    }
    xerr(c, line, "invalid operand for '%s'", mnem);
}

static void enc_fpu_misc0(xasm_t *c, uint8_t op1, uint8_t op2, const char *mnem, xop_t *ops, int nops,
                          const uint8_t *pre, int npre, int line) {
    (void)ops;
    if (nops != 0) { xerr(c, line, "'%s' takes no operands", mnem); return; }
    emit_pre(c, pre, npre, -1);
    if (op1) img_emit8(c, op1);
    img_emit8(c, op2);
}

static void enc_fpu(xasm_t *c, const char *mnem, xop_t *ops, int nops,
                    const uint8_t *pre, int npre, int line) {
    if (!fpu_ready(c, mnem, line)) return;

    if (ci_cmp(mnem, "fsin") || ci_cmp(mnem, "fcos") || ci_cmp(mnem, "fsincos") ||
        ci_cmp(mnem, "fprem1") || ci_cmp(mnem, "fucom") || ci_cmp(mnem, "fucomp") ||
        ci_cmp(mnem, "fucompp")) {
        xerr(c, line, "'%s' requires 387 or later (not supported up to 287)", mnem);
        return;
    }

    // 四則演算
    if (ci_cmp(mnem, "fadd")) { enc_fpu_arith(c, 0, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fmul")) { enc_fpu_arith(c, 1, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fsub")) { enc_fpu_arith(c, 2, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fsubr")) { enc_fpu_arith(c, 3, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fdiv")) { enc_fpu_arith(c, 4, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fdivr")) { enc_fpu_arith(c, 5, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "faddp")) { enc_fpu_arith(c, 0, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fmulp")) { enc_fpu_arith(c, 1, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fsubp")) { enc_fpu_arith(c, 2, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fsubrp")) { enc_fpu_arith(c, 3, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fdivp")) { enc_fpu_arith(c, 4, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fdivrp")) { enc_fpu_arith(c, 5, true, mnem, ops, nops, pre, npre, line); return; }

    if (ci_cmp(mnem, "fcom")) { enc_fpu_compare(c, false, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fcomp")) { enc_fpu_compare(c, true, mnem, ops, nops, pre, npre, line); return; }
    if (ci_cmp(mnem, "fcompp")) {
        if (nops != 0) { xerr(c, line, "'fcompp' takes no operands"); return; }
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xDE); img_emit8(c, 0xD9);
        return;
    }

    if (ci_cmp(mnem, "fld")) {
        if (nops != 1) { xerr(c, line, "'fld' expects 1 operand"); return; }
        if (ops[0].kind == OPR_FPU) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xD9); img_emit8(c, (uint8_t)(0xC0 + ops[0].reg));
            return;
        }
        int sz = fpu_mem_size(c, &ops[0], mnem, line);
        if (!sz) return;
        if (sz == 4) emit_fpu_mem(c, pre, npre, 0xD9, 0, &ops[0], line);
        else if (sz == 8) emit_fpu_mem(c, pre, npre, 0xDD, 0, &ops[0], line);
        else if (sz == 10) emit_fpu_mem(c, pre, npre, 0xDB, 5, &ops[0], line);
        else xerr(c, line, "'fld' expects dword, qword or tbyte ptr");
        return;
    }
    if (ci_cmp(mnem, "fst") || ci_cmp(mnem, "fstp")) {
        bool pop = ci_cmp(mnem, "fstp");
        if (nops != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
        if (ops[0].kind == OPR_FPU) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xDD);
            img_emit8(c, (uint8_t)((pop ? 0xD8 : 0xD0) + ops[0].reg));
            return;
        }
        int sz = fpu_mem_size(c, &ops[0], mnem, line);
        if (!sz) return;
        if (sz == 4) emit_fpu_mem(c, pre, npre, pop ? 0xD9 : 0xD9, pop ? 3 : 2, &ops[0], line);
        else if (sz == 8) emit_fpu_mem(c, pre, npre, 0xDD, pop ? 3 : 2, &ops[0], line);
        else if (sz == 10 && pop) emit_fpu_mem(c, pre, npre, 0xDB, 7, &ops[0], line);
        else xerr(c, line, "'%s' expects dword/qword ptr%s", mnem, pop ? " or tbyte ptr" : "");
        return;
    }
    if (ci_cmp(mnem, "fild") || ci_cmp(mnem, "fist") || ci_cmp(mnem, "fistp")) {
        if (nops != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
        int sz = fpu_mem_size(c, &ops[0], mnem, line);
        if (!sz) return;
        if (ci_cmp(mnem, "fild")) {
            if (sz == 2) emit_fpu_mem(c, pre, npre, 0xDF, 0, &ops[0], line);
            else if (sz == 4) emit_fpu_mem(c, pre, npre, 0xDB, 0, &ops[0], line);
            else if (sz == 8) emit_fpu_mem(c, pre, npre, 0xDF, 5, &ops[0], line);
            else xerr(c, line, "'fild' expects word, dword or qword ptr");
        } else if (ci_cmp(mnem, "fist")) {
            if (sz == 2) emit_fpu_mem(c, pre, npre, 0xDF, 2, &ops[0], line);
            else if (sz == 4) emit_fpu_mem(c, pre, npre, 0xDB, 2, &ops[0], line);
            else xerr(c, line, "'fist' expects word or dword ptr");
        } else {
            if (sz == 2) emit_fpu_mem(c, pre, npre, 0xDF, 3, &ops[0], line);
            else if (sz == 4) emit_fpu_mem(c, pre, npre, 0xDB, 3, &ops[0], line);
            else if (sz == 8) emit_fpu_mem(c, pre, npre, 0xDF, 7, &ops[0], line);
            else xerr(c, line, "'fistp' expects word, dword or qword ptr");
        }
        return;
    }

    if (ci_cmp(mnem, "fldcw") || ci_cmp(mnem, "fnstcw") || ci_cmp(mnem, "fstcw")) {
        if (nops != 1 || ops[0].kind != OPR_MEM) {
            xerr(c, line, "'%s' expects a memory operand", mnem);
            return;
        }
        if (ops[0].size != SZ_NONE && ops[0].size != SZ_WORD) {
            xerr(c, line, "'%s' expects a word memory operand", mnem);
            return;
        }
        if (ci_cmp(mnem, "fldcw")) emit_fpu_mem(c, pre, npre, 0xD9, 5, &ops[0], line);
        else {
            emit_pre(c, pre, npre, ops[0].seg_prefix);
            if (!ci_cmp(mnem, "fnstcw")) img_emit8(c, 0x9B);
            img_emit8(c, 0xD9);
            emit_modrm(c, 7, &ops[0], line);
        }
        return;
    }
    if (ci_cmp(mnem, "fnstsw") || ci_cmp(mnem, "fstsw")) {
        bool wait = ci_cmp(mnem, "fstsw");
        if (nops != 1) { xerr(c, line, "'%s' expects 1 operand (ax or memory)", mnem); return; }
        if (ops[0].kind == OPR_REG16 && ops[0].reg == 0) {
            emit_pre(c, pre, npre, -1);
            if (wait) img_emit8(c, 0x9B);
            img_emit8(c, 0xDF); img_emit8(c, 0xE0);
            return;
        }
        if (ops[0].kind == OPR_MEM) {
            if (ops[0].size != SZ_NONE && ops[0].size != SZ_WORD) {
                xerr(c, line, "'%s' expects word ptr [mem] or ax", mnem);
                return;
            }
            emit_pre(c, pre, npre, ops[0].seg_prefix);
            if (wait) img_emit8(c, 0x9B);
            img_emit8(c, 0xDD);
            emit_modrm(c, 7, &ops[0], line);
            return;
        }
        xerr(c, line, "'%s' expects ax or a memory operand", mnem);
        return;
    }
    if (ci_cmp(mnem, "fldenv") || ci_cmp(mnem, "fnstenv") || ci_cmp(mnem, "fstenv") ||
        ci_cmp(mnem, "frstor") || ci_cmp(mnem, "fnsave") || ci_cmp(mnem, "fsave")) {
        if (nops != 1 || ops[0].kind != OPR_MEM) {
            xerr(c, line, "'%s' expects a memory operand", mnem);
            return;
        }
        bool wait = ci_cmp(mnem, "fstenv") || ci_cmp(mnem, "fsave");
        uint8_t opc = (ci_cmp(mnem, "frstor") || ci_cmp(mnem, "fnsave") || ci_cmp(mnem, "fsave")) ? 0xDD : 0xD9;
        int ext = 0;
        if (ci_cmp(mnem, "fldenv")) ext = 4;
        else if (ci_cmp(mnem, "frstor")) ext = 4;
        else if (ci_cmp(mnem, "fnstenv") || ci_cmp(mnem, "fstenv")) ext = 6;
        else ext = 6; // fnsave/fsave
        emit_pre(c, pre, npre, ops[0].seg_prefix);
        if (wait) img_emit8(c, 0x9B);
        img_emit8(c, opc);
        emit_modrm(c, ext, &ops[0], line);
        return;
    }
    if (ci_cmp(mnem, "fninit") || ci_cmp(mnem, "finit") ||
        ci_cmp(mnem, "fnclex") || ci_cmp(mnem, "fclex")) {
        if (nops != 0) { xerr(c, line, "'%s' takes no operands", mnem); return; }
        emit_pre(c, pre, npre, -1);
        if (ci_cmp(mnem, "finit") || ci_cmp(mnem, "fclex")) img_emit8(c, 0x9B);
        img_emit8(c, 0xDB);
        img_emit8(c, (uint8_t)((ci_cmp(mnem, "fninit") || ci_cmp(mnem, "finit")) ? 0xE3 : 0xE2));
        return;
    }
    if (ci_cmp(mnem, "fsetpm")) {
        if (c->fpu != XASM_FPU_287) {
            xerr(c, line, "'fsetpm' requires --fpu=287 (not available on 8087)");
            return;
        }
        if (nops != 0) { xerr(c, line, "'fsetpm' takes no operands"); return; }
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xDB); img_emit8(c, 0xE4);
        return;
    }
    if (ci_cmp(mnem, "fxch")) {
        if (nops == 0) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xD9); img_emit8(c, 0xC9);
            return;
        }
        if (nops == 1 && ops[0].kind == OPR_FPU) {
            emit_pre(c, pre, npre, -1);
            img_emit8(c, 0xD9); img_emit8(c, (uint8_t)(0xC8 + ops[0].reg));
            return;
        }
        xerr(c, line, "'fxch' expects st(i) or no operand");
        return;
    }
    if (ci_cmp(mnem, "ffree")) {
        if (nops != 1 || ops[0].kind != OPR_FPU) {
            xerr(c, line, "'ffree' expects st(i)");
            return;
        }
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xDD); img_emit8(c, (uint8_t)(0xC0 + ops[0].reg));
        return;
    }

    // オペランドなしの定数・演算
    struct { const char *name; uint8_t a, b; } const0[] = {
        { "fld1", 0xD9, 0xE8 }, { "fldl2t", 0xD9, 0xE9 },
        { "fldl2e", 0xD9, 0xEA }, { "fldpi", 0xD9, 0xEB },
        { "fldlg2", 0xD9, 0xEC }, { "fldln2", 0xD9, 0xED },
        { "fldz", 0xD9, 0xEE }, { "fchs", 0xD9, 0xE0 },
        { "fabs", 0xD9, 0xE1 }, { "ftst", 0xD9, 0xE4 },
        { "fxam", 0xD9, 0xE5 }, { "f2xm1", 0xD9, 0xF0 },
        { "fyl2x", 0xD9, 0xF1 }, { "fptan", 0xD9, 0xF2 },
        { "fpatan", 0xD9, 0xF3 }, { "fxtract", 0xD9, 0xF4 },
        { "fdecstp", 0xD9, 0xF6 }, { "fincstp", 0xD9, 0xF7 },
        { "fprem", 0xD9, 0xF8 }, { "fyl2xp1", 0xD9, 0xF9 },
        { "fsqrt", 0xD9, 0xFA }, { "frndint", 0xD9, 0xFC },
        { "fscale", 0xD9, 0xFD }, { "fnop", 0xD9, 0xD0 },
    };
    for (size_t i = 0; i < sizeof const0 / sizeof const0[0]; i++) {
        if (ci_cmp(mnem, const0[i].name)) {
            enc_fpu_misc0(c, const0[i].a, const0[i].b, mnem, ops, nops, pre, npre, line);
            return;
        }
    }
    xerr(c, line, "unknown instruction '%s'", mnem);
}

// ---- 命令の振り分け ----
static void enc_noop(xasm_t *c, uint8_t op, const char *mnem, int nops,
                     const uint8_t *pre, int npre, int line) {
    if (nops != 0) { xerr(c, line, "'%s' takes no operands", mnem); return; }
    emit_pre(c, pre, npre, -1);
    img_emit8(c, op);
}

static void assemble_insn(xasm_t *c, const char *mnem, char **raws, int nraw,
                          const uint8_t *pre, int npre, int line) {
    // 分岐はオペランド文字列をそのまま渡す（short/near/far や直接ターゲット判定がある）
    if (ci_cmp(mnem, "jmp")) {
        if (nraw != 1) { xerr(c, line, "'jmp' expects 1 operand"); return; }
        enc_branch(c, 0, 0, raws[0], pre, npre, line);
        return;
    }
    int jc = cond_from_jcc(mnem);
    if (jc >= 0) {
        if (nraw != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
        enc_branch(c, 1, jc, raws[0], pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "call")) {
        if (nraw != 1) { xerr(c, line, "'call' expects 1 operand"); return; }
        enc_branch(c, 2, 0, raws[0], pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "loop") || ci_cmp(mnem, "loope") || ci_cmp(mnem, "loopz") ||
        ci_cmp(mnem, "loopne") || ci_cmp(mnem, "loopnz") || ci_cmp(mnem, "jcxz")) {
        if (nraw != 1) { xerr(c, line, "'%s' expects 1 operand", mnem); return; }
        xbranch_t br;
        parse_branch_operand(c, raws[0], &br, line);
        if (c->has_error) return;
        if (!br.is_target || br.hint == 3 || br.far_ptr) {
            xerr(c, line, "'%s' needs a direct short target", mnem);
            return;
        }
        uint8_t opc = 0xE2;
        if (ci_cmp(mnem, "loope") || ci_cmp(mnem, "loopz")) opc = 0xE1;
        else if (ci_cmp(mnem, "loopne") || ci_cmp(mnem, "loopnz")) opc = 0xE0;
        else if (ci_cmp(mnem, "jcxz")) opc = 0xE3;
        emit_pre(c, pre, npre, -1);
        img_emit8(c, opc);
        emit_branch_rel(c, &br.target, 1, -1, 0, line);
        return;
    }

    if (nraw < 0 || nraw > XA_MAX_OPS) {
        xerr(c, line, "too many operands");
        return;
    }
    xop_t ops[XA_MAX_OPS];
    memset(ops, 0, sizeof ops);
    int mem_count = 0;
    for (int i = 0; i < nraw; i++) {
        parse_operand(c, raws[i], &ops[i], line);
        if (c->has_error) return;
        if (ops[i].kind == OPR_MEM) mem_count++;
    }
    if (mem_count > 1) {
        xerr(c, line, "an instruction cannot have two memory operands");
        return;
    }

    // FPU（f... で始まる命令。fwait は CPU 命令として先に処理する）
    if (ci_cmp(mnem, "wait") || ci_cmp(mnem, "fwait")) {
        enc_noop(c, 0x9B, mnem, nraw, pre, npre, line);
        return;
    }
    if ((mnem[0] == 'f' || mnem[0] == 'F')) {
        enc_fpu(c, mnem, ops, nraw, pre, npre, line);
        return;
    }

    if (ci_cmp(mnem, "add")) { enc_alu(c, 0, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "or")) { enc_alu(c, 1, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "adc")) { enc_alu(c, 2, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "sbb")) { enc_alu(c, 3, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "and")) { enc_alu(c, 4, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "sub")) { enc_alu(c, 5, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "xor")) { enc_alu(c, 6, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cmp")) { enc_alu(c, 7, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "test")) { enc_test(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "mov")) { enc_mov(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "lea") || ci_cmp(mnem, "lds") || ci_cmp(mnem, "les")) {
        enc_lea_lds_les(c, mnem, ops, nraw, pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "inc")) { enc_incdec(c, false, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "dec")) { enc_incdec(c, true, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "not")) { enc_unary_grp(c, 2, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "neg")) { enc_unary_grp(c, 3, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "mul")) { enc_unary_grp(c, 4, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "imul")) { enc_imul(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "div")) { enc_unary_grp(c, 6, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "idiv")) { enc_unary_grp(c, 7, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "xchg")) { enc_xchg(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "push")) { enc_push(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "pop")) { enc_pop(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "pusha")) {
        if (c->cpu < XASM_CPU_186) { xerr(c, line, "'pusha' requires --cpu=186 or later"); return; }
        enc_noop(c, 0x60, mnem, nraw, pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "popa")) {
        if (c->cpu < XASM_CPU_186) { xerr(c, line, "'popa' requires --cpu=186 or later"); return; }
        enc_noop(c, 0x61, mnem, nraw, pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "rol")) { enc_shift(c, 0, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "ror")) { enc_shift(c, 1, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "rcl")) { enc_shift(c, 2, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "rcr")) { enc_shift(c, 3, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "shl") || ci_cmp(mnem, "sal")) { enc_shift(c, 4, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "shr")) { enc_shift(c, 5, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "sar")) { enc_shift(c, 7, mnem, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "in")) { enc_in_out(c, false, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "out")) { enc_in_out(c, true, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "ret") || ci_cmp(mnem, "retn") || ci_cmp(mnem, "retf") || ci_cmp(mnem, "retfar")) {
        enc_ret(c, mnem, ops, nraw, pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "enter")) { enc_enter(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "leave")) {
        if (c->cpu < XASM_CPU_186) { xerr(c, line, "'leave' requires --cpu=186 or later"); return; }
        enc_noop(c, 0xC9, mnem, nraw, pre, npre, line);
        return;
    }
    if (ci_cmp(mnem, "bound")) { enc_bound(c, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "aam")) { enc_aam_aad(c, false, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "aad")) { enc_aam_aad(c, true, ops, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "int")) {
        if (nraw != 1 || ops[0].kind != OPR_IMM) { xerr(c, line, "'int' expects an immediate operand"); return; }
        emit_pre(c, pre, npre, -1);
        img_emit8(c, 0xCD);
        emit_imm8(c, &ops[0].imm, line);
        return;
    }
    if (ci_cmp(mnem, "int3")) { enc_noop(c, 0xCC, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "into")) { enc_noop(c, 0xCE, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "iret")) { enc_noop(c, 0xCF, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "nop")) { enc_noop(c, 0x90, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "hlt")) { enc_noop(c, 0xF4, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cli")) { enc_noop(c, 0xFA, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "sti")) { enc_noop(c, 0xFB, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cld")) { enc_noop(c, 0xFC, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "std")) { enc_noop(c, 0xFD, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "clc")) { enc_noop(c, 0xF8, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "stc")) { enc_noop(c, 0xF9, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cmc")) { enc_noop(c, 0xF5, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cbw")) { enc_noop(c, 0x98, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cwd")) { enc_noop(c, 0x99, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "xlat") || ci_cmp(mnem, "xlatb")) { enc_noop(c, 0xD7, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "pushf")) { enc_noop(c, 0x9C, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "popf")) { enc_noop(c, 0x9D, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "lahf")) { enc_noop(c, 0x9F, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "sahf")) { enc_noop(c, 0x9E, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "daa")) { enc_noop(c, 0x27, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "das")) { enc_noop(c, 0x2F, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "aaa")) { enc_noop(c, 0x37, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "aas")) { enc_noop(c, 0x3F, mnem, nraw, pre, npre, line); return; }

    // 文字列命令
    if (ci_cmp(mnem, "movsb")) { enc_noop(c, 0xA4, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "movsw")) { enc_noop(c, 0xA5, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cmpsb")) { enc_noop(c, 0xA6, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "cmpsw")) { enc_noop(c, 0xA7, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "stosb")) { enc_noop(c, 0xAA, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "stosw")) { enc_noop(c, 0xAB, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "lodsb")) { enc_noop(c, 0xAC, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "lodsw")) { enc_noop(c, 0xAD, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "scasb")) { enc_noop(c, 0xAE, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "scasw")) { enc_noop(c, 0xAF, mnem, nraw, pre, npre, line); return; }
    if (ci_cmp(mnem, "insb") || ci_cmp(mnem, "insw") || ci_cmp(mnem, "outsb") || ci_cmp(mnem, "outsw")) {
        if (c->cpu < XASM_CPU_186) {
            xerr(c, line, "'%s' requires --cpu=186 or later", mnem);
            return;
        }
        uint8_t opc = ci_cmp(mnem, "insb") ? 0x6C : ci_cmp(mnem, "insw") ? 0x6D :
                      ci_cmp(mnem, "outsb") ? 0x6E : 0x6F;
        enc_noop(c, opc, mnem, nraw, pre, npre, line);
        return;
    }

    // 286 保護モード
    if (ci_cmp(mnem, "clts") || ci_cmp(mnem, "lgdt") || ci_cmp(mnem, "lidt") ||
        ci_cmp(mnem, "sgdt") || ci_cmp(mnem, "sidt") || ci_cmp(mnem, "sldt") ||
        ci_cmp(mnem, "str") || ci_cmp(mnem, "lldt") || ci_cmp(mnem, "ltr") ||
        ci_cmp(mnem, "verr") || ci_cmp(mnem, "verw") || ci_cmp(mnem, "lmsw") ||
        ci_cmp(mnem, "smsw") || ci_cmp(mnem, "lar") || ci_cmp(mnem, "lsl") ||
        ci_cmp(mnem, "arpl")) {
        enc_286_pmode(c, mnem, ops, nraw, pre, npre, line);
        return;
    }

    xerr(c, line, "unknown instruction '%s'", mnem);
}

// ---- 行の解析 ----
static bool all_digits_str(const char *s) {
    if (!*s) return false;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
    }
    return true;
}
static bool is_bare_directive(const char *m) {
    static const char *const dirs[] = {
        "byte", "word", "long", "quad", "ascii", "asciz", "string",
        "space", "skip", "zero", "resb", "resw", "resd", "org", "equ",
        "align", "balign", "p2align", "db", "dw", "dd", "dq", "short",
        "section", "global", "globl", "extern", "public", "type", "size",
        "text", "data", "rodata", "bss", "code", NULL
    };
    for (int i = 0; dirs[i]; i++) {
        if (ci_cmp(m, dirs[i])) return true;
    }
    return false;
}

static void assemble_line(xasm_t *c, char *line, int line_no) {
    c->line_no = line_no;
    strip_comment(line);
    char *s = trim_ws(line);
    if (!*s) return;

    // ラベル（同じ行に複数可）
    for (;;) {
        char *p = s;
        while (*p && !isspace((unsigned char)*p) && *p != ':' && *p != '[' && *p != ',') p++;
        if (*p != ':') break;
        size_t l = (size_t)(p - s);
        if (l == 0 || l >= XA_NAME_MAX) break;
        char lname[XA_NAME_MAX];
        memcpy(lname, s, l);
        lname[l] = '\0';
        // セグメント上書きの "es:" などはラベルではない
        if (ci_cmp(lname, "es") || ci_cmp(lname, "cs") ||
            ci_cmp(lname, "ss") || ci_cmp(lname, "ds")) break;
        *p = '\0';
        if (all_digits_str(lname)) {
            add_local(c, atoi(lname), c->pos);
        } else {
            sym_define(c, lname, (int64_t)c->pos, false, line_no);
        }
        s = trim_ws(p + 1);
        c->insn_addr = c->pos;
        if (!*s || c->has_error) return;
    }
    c->insn_addr = c->pos;

    // NASM 風の "NAME equ EXPR" / "NAME = EXPR"
    {
        char *sp = s;
        while (*sp && !isspace((unsigned char)*sp)) sp++;
        size_t fl = (size_t)(sp - s);
        if (fl > 0 && fl < XA_NAME_MAX && is_ident_start(s[0])) {
            bool valid = true;
            for (size_t i = 0; i < fl; i++) {
                if (!is_ident_char(s[i])) { valid = false; break; }
            }
            if (valid) {
                char firstName[XA_NAME_MAX];
                memcpy(firstName, s, fl);
                firstName[fl] = '\0';
                char *rest = skip_ws(sp);
                if (word_is(rest, "equ")) {
                    char *expr = skip_ws(rest + 3);
                    int64_t v = 0;
                    if (parse_const_str(c, expr, &v, line_no))
                        sym_define(c, firstName, v, true, line_no);
                    return;
                }
                if (*rest == '=' && rest[1] != '=') {
                    char *expr = skip_ws(rest + 1);
                    int64_t v = 0;
                    if (parse_const_str(c, expr, &v, line_no))
                        sym_define(c, firstName, v, true, line_no);
                    return;
                }
            }
        }
    }

    // 接頭辞（lock / rep / セグメント上書き）
    uint8_t prefixes[8];
    int npre = 0;
    char mnem[64];
    char *rest = NULL;
    char *cur = s;
    for (;;) {
        cur = skip_ws(cur);
        char *sp = cur;
        while (*sp && !isspace((unsigned char)*sp)) sp++;
        size_t ml = (size_t)(sp - cur);
        if (ml == 0) { xerr(c, line_no, "missing instruction"); return; }
        char tok[64];
        if (ml >= sizeof tok) {
            xerr(c, line_no, "unknown instruction or directive");
            return;
        }
        memcpy(tok, cur, ml);
        tok[ml] = '\0';
        char *after = skip_ws(sp);
        int pb = prefix_byte_for(tok);
        if (pb >= 0) {
            if (!*after) {
                xerr(c, line_no, "prefix '%s' is missing an instruction", tok);
                return;
            }
            if (npre >= (int)sizeof prefixes) {
                xerr(c, line_no, "too many prefixes");
                return;
            }
            prefixes[npre++] = (uint8_t)pb;
            cur = after;
            continue;
        }
        snprintf(mnem, sizeof mnem, "%s", tok);
        rest = after;
        break;
    }

    if (mnem[0] == '.' || is_bare_directive(mnem)) {
        if (npre > 0) { xerr(c, line_no, "prefix cannot be used on a directive"); return; }
        (void)handle_directive(c, mnem, rest, line_no);
        return;
    }

    char *raws[XA_MAX_OPS];
    int nraw = 0;
    if (rest && *rest) nraw = split_commas(rest, raws, XA_MAX_OPS);
    assemble_insn(c, mnem, raws, nraw, prefixes, npre, line_no);
}

// ---- 複数パスの組み立てとファイル入出力 ----

static void reset_pass(xasm_t *c) {
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    c->n_syms = 0;
    c->n_locals = 0;
    c->n_fixups = 0;
    c->img.len = 0;
    c->base_origin = c->initial_origin;
    c->pos = c->initial_origin;
    c->relax_ord = 0;
    c->pass_changed = false;
    c->in_data = false;
    c->line_no = 0;
}
static void free_xasm(xasm_t *c) {
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    free(c->syms);
    free(c->locals);
    free(c->fixups);
    free(c->relax);
    free(c->img.data);
}

static bool run_one_pass(xasm_t *c, const char *src) {
    reset_pass(c);
    const char *p = src;
    int line_no = 0;
    while (*p && !c->has_error) {
        line_no++;
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        char *line = xstrdup_n(p, l);
        if (!line) { xerr(c, line_no, "out of memory"); break; }
        p = nl ? nl + 1 : p + l;
        assemble_line(c, line, line_no);
        free(line);
    }
    if (c->has_error) return false;

    // 短いジャンプが範囲外なら、次のパスで広げる
    for (int i = 0; i < c->n_fixups; i++) {
        xa_fix_t *f = &c->fixups[i];
        if (f->kind != FXA_REL8 || f->relax_idx < 0) continue;
        int64_t target = 0;
        if (!fix_target_soft(c, f, &target)) {
            // -c: よそで定義される名前へは、いつも長い形で
            if (c->obj && f->target_kind == XV_SYM && relax_state(c, f->relax_idx) == 0) {
                c->relax[f->relax_idx] = 1;
                c->pass_changed = true;
            }
            continue;
        }
        int64_t field_abs = (int64_t)c->base_origin + (int64_t)f->field_off;
        int64_t diff = target - (field_abs + 1);
        if (diff < -128 || diff > 127) {
            if (relax_state(c, f->relax_idx) == 0) {
                c->relax[f->relax_idx] = 1;
                c->pass_changed = true;
            }
        }
    }
    return !c->has_error;
}

static bool resolve_fixups(xasm_t *c) {
    for (int i = 0; i < c->n_fixups && !c->has_error; i++) {
        xa_fix_t *f = &c->fixups[i];
        int64_t target = 0;
        if (c->obj) {
            const xa_sym_t *s = (f->target_kind == XV_SYM) ? sym_find(c, f->sym) : NULL;
            const bool rel = (f->kind == FXA_REL8 || f->kind == FXA_REL16);
            const char *ext = NULL;
            if (f->target_kind == XV_SYM && !s && strcmp(f->sym, XA_TEXT) != 0) ext = f->sym;
            const bool is_num = (f->target_kind == XV_CONST) || (s && s->is_const);
            if (rel && is_num) {
                xerr(c, f->line, "jump to an absolute address cannot be used with -c");
                break;
            }
            if (ext) target = f->addend;
            else if (f->target_kind == XV_SYM && !s) target = f->addend; // $text
            else if (!fix_target_soft(c, f, &target)) {
                xerr(c, f->line, "undefined local label %d%c", f->local_num, f->local_fwd ? 'f' : 'b');
                break;
            }
            if (!is_num && (ext || !rel)) {
                if (f->kind == FXA_ABS16) {
                    sgas_obj_reloc(c->obj, f->field_off, SGAS_R_386_16, ext ? ext : XA_TEXT,
                                   (int32_t)target);
                } else if (f->kind == FXA_REL16) {
                    sgas_obj_reloc(c->obj, f->field_off, SGAS_R_386_PC16, ext, (int32_t)(target - 2));
                } else {
                    xerr(c, f->line, "with -c an address can be used only in a 16-bit field");
                }
                continue;
            }
        } else if (f->target_kind == XV_CONST) {
            target = f->addend;
        } else if (f->target_kind == XV_SYM) {
            xa_sym_t *s = sym_find(c, f->sym);
            if (!s) {
                xerr(c, f->line, "undefined symbol '%s'", f->sym);
                break;
            }
            target = s->value + f->addend;
        } else {
            uint32_t a = 0;
            if (!resolve_local(c, f->local_num, f->local_fwd, f->ref_abs, &a)) {
                xerr(c, f->line, "undefined local label %d%c", f->local_num, f->local_fwd ? 'f' : 'b');
                break;
            }
            target = (int64_t)a + f->addend;
        }
        switch (f->kind) {
        case FXA_ABS8:
            if (target < -128 || target > 255) {
                xerr(c, f->line, "8-bit value %lld is out of range", (long long)target);
                break;
            }
            xb_patch8(&c->img, f->field_off, (uint8_t)(target & 0xFF));
            break;
        case FXA_ABS16:
            if (target < -32768 || target > 65535) {
                xerr(c, f->line, "16-bit value %lld is out of range", (long long)target);
                break;
            }
            xb_patch16(&c->img, f->field_off, (uint16_t)(target & 0xFFFF));
            break;
        case FXA_ABS32:
            if (target < -2147483648LL || target > 4294967295LL) {
                xerr(c, f->line, "32-bit value %lld is out of range", (long long)target);
                break;
            }
            xb_patch32(&c->img, f->field_off, (uint32_t)target & 0xFFFFFFFFu);
            break;
        case FXA_REL8: {
            int64_t field_abs = (int64_t)c->base_origin + (int64_t)f->field_off;
            int64_t diff = target - (field_abs + 1);
            if (diff < -128 || diff > 127) {
                xerr(c, f->line, "short branch target is out of range (%lld bytes)", (long long)diff);
                break;
            }
            xb_patch8(&c->img, f->field_off, (uint8_t)(diff & 0xFF));
            break;
        }
        case FXA_REL16: {
            int64_t field_abs = (int64_t)c->base_origin + (int64_t)f->field_off;
            int64_t diff = target - (field_abs + 2);
            xb_patch16(&c->img, f->field_off, (uint16_t)(diff & 0xFFFF));
            break;
        }
        default:
            break;
        }
    }
    return !c->has_error;
}

bool x86asm_assemble_file(const char *in_path, const char *out_path,
                          int cpu, int fpu, bool raw, bool obj, x86asm_error_fn errfn) {
    if (cpu < 0 || cpu > 2 || fpu < 0 || fpu > 2) {
        if (errfn) errfn("sgas: error: invalid x86 CPU/FPU selection\n");
        return false;
    }
    bool pp_reported = false;
    char *src = sgas_pp_load(in_path, errfn, &pp_reported);
    if (!src && pp_reported) return false;
    if (!src) {
        char msg[512];
        snprintf(msg, sizeof msg, "sgas: cannot open '%s'\n", in_path);
        if (errfn) errfn(msg);
        return false;
    }
    xasm_t c;
    memset(&c, 0, sizeof c);
    c.cpu = (xasm_cpu_t)cpu;
    c.fpu = (xasm_fpu_t)fpu;
    c.raw = raw;
    c.filename = in_path;
    c.errfn = errfn;
    c.align = 1u;
    if (obj) {
        c.raw = raw = true;
        c.obj = sgas_obj_new(SGAS_EM_X86, (uint32_t)cpu | ((uint32_t)fpu << 8), false);
        if (!c.obj) xerr(&c, 0, "out of memory");
    }
    c.initial_origin = raw ? 0u : 0x100u;
    c.base_origin = c.initial_origin;
    c.pos = c.initial_origin;

    bool converged = false;
    for (int pass = 0; pass < 64; pass++) {
        if (!run_one_pass(&c, src)) break;
        if (!c.pass_changed) { converged = true; break; }
    }
    if (!c.has_error && !converged) {
        xerr(&c, 0, "assembly did not converge while expanding jumps");
    }
    if (!c.has_error && c.pos > 0x10000u) {
        xerr(&c, 0, "output exceeds 64KB segment (end at 0x%X)", c.pos);
    }
    bool ok = !c.has_error;
    if (ok && !resolve_fixups(&c)) ok = false;

    if (ok && c.obj) {
        sgas_obj_define(c.obj, XA_TEXT, SGAS_SEC_TEXT, 0u, false);
        for (int i = 0; i < c.n_syms; i++)
            sgas_obj_define(c.obj, c.syms[i].name, c.syms[i].is_const ? SGAS_SEC_ABS : SGAS_SEC_TEXT,
                            (uint32_t)c.syms[i].value, false);
        ok = sgas_obj_write(c.obj, c.img.data, c.img.len, c.align, 0u, out_path, errfn);
    } else if (ok) {
        FILE *fp = fopen(out_path, "wb");
        if (!fp) {
            char msg[512];
            snprintf(msg, sizeof msg, "sgas: cannot open '%s' for writing\n", out_path);
            if (errfn) errfn(msg);
            ok = false;
        } else {
            if (c.img.len > 0 && fwrite(c.img.data, 1, c.img.len, fp) != c.img.len) ok = false;
            fclose(fp);
        }
    }
    sgas_obj_free(c.obj);
    free_xasm(&c);
    free(src);
    return ok;
}
