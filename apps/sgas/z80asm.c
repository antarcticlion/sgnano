// z80asm.c — sgas の Z80 (Zilog Z80) バックエンド（2026-12-15）
//   sgas --target=z80 input.s -o out.com
// CP/M-80 .COM（既定の起点 0x100）または --raw のフラットバイナリを出力する。
#include "z80asm.h"
#include "sgas_obj.h"
#include "sgas_pp.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ZA_NAME_MAX 128
#define ZA_MAX_OPS 2

// ---- バッファ ----
typedef struct { uint8_t *data; uint32_t len, cap; } zbuf_t;
static void zb_reserve(zbuf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) nc *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) { free(b->data); b->data = NULL; b->cap = 0; return; }
    b->data = nd; b->cap = nc;
}
static void zb8(zbuf_t *b, uint8_t v) {
    zb_reserve(b, 1);
    if (b->data && b->len < b->cap) b->data[b->len++] = v;
}

// ---- 小道具 ----
static char *zs_dup_n(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, s, n); r[n] = '\0';
    return r;
}
static bool zs_ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}
static char *zs_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}
static bool id_start(int ch) { return isalpha(ch) || ch == '_' || ch == '.' || ch == '?' || ch == '@'; }
static bool id_char(int ch) { return isalnum(ch) || ch == '_' || ch == '.' || ch == '?' || ch == '@'; }

// ---- 記号と修正 ----
typedef struct {
    char name[ZA_NAME_MAX];
    int64_t value;
    int line;
    bool label; // 番地（false = .equ の数）
} zsym_t;

typedef enum { ZFX_A8, ZFX_D8, ZFX_A16, ZFX_R8 } zfx_kind_t;
typedef struct {
    zfx_kind_t kind;
    uint32_t off;
    uint32_t base;
    bool has_sym, has_sym2;
    char sym[ZA_NAME_MAX], sym2[ZA_NAME_MAX];
    int64_t val;
    int line;
} zfix_t;

typedef struct {
    zbuf_t img;
    uint32_t base_origin, pos;
    zsym_t *syms;
    int nsyms, capsyms;
    zfix_t *fixes;
    int nfix, capfix;
    bool raw, has_error, ended;
    int line;
    const char *filename;
    z80asm_error_fn errfn;
    sgas_obj_t *obj; // -c のとき
    uint32_t align;
} zasm_t;

#define ZA_TEXT "$text" // -c: .text の頭を指す記号（名前に使えない字で始める）

static void zerr(zasm_t *c, int line, const char *fmt, ...) {
    if (c->has_error) return;
    c->has_error = true;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    char out[600];
    snprintf(out, sizeof out, "sgas: z80: %s:%d: %s\n",
             c->filename ? c->filename : "?", line, msg);
    if (c->errfn) c->errfn(out);
}
static void zemit8(zasm_t *c, uint8_t v) { zb8(&c->img, v); c->pos++; }
static void zemit16(zasm_t *c, uint16_t v) { zemit8(c, (uint8_t)v); zemit8(c, (uint8_t)(v >> 8)); }

static int sym_find(const zasm_t *c, const char *name) {
    for (int i = 0; i < c->nsyms; i++)
        if (strcmp(c->syms[i].name, name) == 0) return i;
    return -1;
}
static void sym_define(zasm_t *c, const char *name, int64_t value, bool label, int line) {
    int i = sym_find(c, name);
    if (i >= 0) {
        zerr(c, line, "symbol '%s' is already defined (line %d)", name, c->syms[i].line);
        return;
    }
    if (c->nsyms == c->capsyms) {
        int nc = c->capsyms ? c->capsyms * 2 : 64;
        zsym_t *ns = (zsym_t *)realloc(c->syms, (size_t)nc * sizeof *ns);
        if (!ns) { zerr(c, line, "out of memory"); return; }
        c->syms = ns; c->capsyms = nc;
    }
    zsym_t *s = &c->syms[c->nsyms++];
    snprintf(s->name, sizeof s->name, "%s", name);
    s->value = value; s->line = line; s->label = label;
}
static void add_fix2(zasm_t *c, zfx_kind_t kind, uint32_t off, uint32_t base,
                     bool has_sym, const char *sym, const char *sym2, int64_t val, int line) {
    if (c->nfix == c->capfix) {
        int nc = c->capfix ? c->capfix * 2 : 64;
        zfix_t *nf = (zfix_t *)realloc(c->fixes, (size_t)nc * sizeof *nf);
        if (!nf) { zerr(c, line, "out of memory"); return; }
        c->fixes = nf; c->capfix = nc;
    }
    zfix_t *f = &c->fixes[c->nfix++];
    memset(f, 0, sizeof *f);
    f->kind = kind; f->off = off; f->base = base;
    f->has_sym = has_sym;
    f->has_sym2 = sym2 != NULL;
    if (has_sym && sym) snprintf(f->sym, sizeof f->sym, "%s", sym);
    if (sym2) snprintf(f->sym2, sizeof f->sym2, "%s", sym2);
    f->val = val; f->line = line;
}
static void add_fix(zasm_t *c, zfx_kind_t kind, uint32_t off, uint32_t base,
                    bool has_sym, const char *sym, int64_t val, int line) {
    add_fix2(c, kind, off, base, has_sym, sym, NULL, val, line);
}

// ---- 値と式 ----
typedef struct {
    int64_t val;
    bool has_sym, has_sym2;
    char sym[ZA_NAME_MAX], sym2[ZA_NAME_MAX];
    int64_t add;
} zval_t;

static zval_t zv_const(int64_t v) {
    zval_t z; memset(&z, 0, sizeof z); z.val = v; return z;
}
static zval_t zv_sym(const char *s) {
    zval_t z; memset(&z, 0, sizeof z); z.has_sym = true;
    snprintf(z.sym, sizeof z.sym, "%s", s); return z;
}
typedef struct { zasm_t *c; const char *p; int line; uint32_t cur; } zxp_t;
static zval_t zp_expr(zxp_t *x);
static void zp_skip(zxp_t *x) { while (*x->p && isspace((unsigned char)*x->p)) x->p++; }
static zval_t zp_primary(zxp_t *x) {
    zp_skip(x);
    char ch = *x->p;
    if (ch == '(') {
        x->p++;
        zval_t v = zp_expr(x);
        zp_skip(x);
        if (*x->p != ')') { zerr(x->c, x->line, "missing ')' in expression"); return zv_const(0); }
        x->p++;
        return v;
    }
    if (ch == '$') {
        if (isxdigit((unsigned char)x->p[1])) {
            x->p++;
            uint64_t v = 0; int n = 0;
            while (isxdigit((unsigned char)*x->p)) {
                int d = isdigit((unsigned char)*x->p) ? *x->p - '0' : (tolower((unsigned char)*x->p) - 'a' + 10);
                v = (v << 4) | (uint64_t)d; x->p++; n++;
            }
            (void)n; return zv_const((int64_t)v);
        }
        x->p++;
        if (x->c->obj) {
            zval_t z = zv_sym(ZA_TEXT);
            z.add = (int64_t)x->cur;
            return z;
        }
        return zv_const((int64_t)x->cur);
    }
    if (ch == '\'') {
        x->p++;
        int v = 0;
        if (*x->p == '\\') {
            x->p++;
            char e = *x->p ? *x->p++ : 0;
            v = (e == 'n') ? '\n' : (e == 'r') ? '\r' : (e == 't') ? '\t' :
                (e == '0') ? 0 : (e == '\\') ? '\\' : (e == '\'') ? '\'' : (unsigned char)e;
        } else v = (unsigned char)*x->p++;
        if (*x->p != '\'') { zerr(x->c, x->line, "bad character literal"); return zv_const(0); }
        x->p++;
        return zv_const(v);
    }
    if (isdigit((unsigned char)ch)) {
        const char *s = x->p;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            x->p += 2;
            char *end = NULL;
            uint64_t v = strtoull(x->p, &end, 16);
            if (end == x->p) { zerr(x->c, x->line, "bad hex number"); return zv_const(0); }
            x->p = end; return zv_const((int64_t)v);
        }
        if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
            x->p += 2;
            uint64_t v = 0; int n = 0;
            while (*x->p == '0' || *x->p == '1') { v = (v << 1) | (uint64_t)(*x->p++ - '0'); n++; }
            if (!n) { zerr(x->c, x->line, "bad binary number"); return zv_const(0); }
            return zv_const((int64_t)v);
        }
        if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
            x->p += 2;
            char *end = NULL;
            uint64_t v = strtoull(x->p, &end, 8);
            if (end == x->p) { zerr(x->c, x->line, "bad octal number"); return zv_const(0); }
            x->p = end; return zv_const((int64_t)v);
        }
        const char *st = x->p;
        while (isalnum((unsigned char)*x->p) || *x->p == '_') x->p++;
        size_t l = (size_t)(x->p - st);
        char tok[80];
        if (l >= sizeof tok) { zerr(x->c, x->line, "number is too long"); return zv_const(0); }
        memcpy(tok, st, l); tok[l] = 0;
        char last = tok[l - 1];
        if ((last == 'h' || last == 'H') && l > 1) {
            for (size_t i = 0; i + 1 < l; i++)
                if (!isxdigit((unsigned char)tok[i])) { zerr(x->c, x->line, "bad hex number '%s'", tok); return zv_const(0); }
            tok[l - 1] = 0;
            return zv_const((int64_t)strtoull(tok, NULL, 16));
        }
        if ((last == 'b' || last == 'B') && l > 1) {
            bool ok = true;
            for (size_t i = 0; i + 1 < l; i++) if (tok[i] != '0' && tok[i] != '1') ok = false;
            if (ok) { tok[l - 1] = 0; return zv_const((int64_t)strtoull(tok, NULL, 2)); }
        }
        char *end = NULL;
        uint64_t v = strtoull(tok, &end, 10);
        if (!end || *end) { zerr(x->c, x->line, "bad number '%s'", tok); return zv_const(0); }
        return zv_const((int64_t)v);
    }
    if (ch == '%' && (x->p[1] == '0' || x->p[1] == '1')) {
        x->p++;
        uint64_t v = 0; int n = 0;
        while (*x->p == '0' || *x->p == '1') { v = (v << 1) | (uint64_t)(*x->p++ - '0'); n++; }
        (void)n; return zv_const((int64_t)v);
    }
    if (id_start((unsigned char)ch)) {
        const char *st = x->p;
        while (id_char((unsigned char)*x->p)) x->p++;
        char nm[ZA_NAME_MAX];
        size_t l = (size_t)(x->p - st);
        if (l >= sizeof nm) { zerr(x->c, x->line, "symbol is too long"); return zv_const(0); }
        memcpy(nm, st, l); nm[l] = 0;
        int si = sym_find(x->c, nm);
        if (si >= 0 && x->c->obj && x->c->syms[si].label) {
            // -c: 置き場がまだ決まらないので、ラベルは数にせず「.text の頭 + 位置」のまま持つ
            zval_t z = zv_sym(ZA_TEXT);
            z.add = x->c->syms[si].value;
            return z;
        }
        if (si >= 0) return zv_const(x->c->syms[si].value);
        return zv_sym(nm);
    }
    zerr(x->c, x->line, "expected expression");
    return zv_const(0);
}
static zval_t zp_bin(zxp_t *x, zval_t a, zval_t b, char op) {
    if (!a.has_sym && !b.has_sym) {
        int64_t av = a.val, bv = b.val;
        switch (op) {
        case '+': return zv_const(av + bv);
        case '-': return zv_const(av - bv);
        case '*': return zv_const(av * bv);
        case '/':
            if (!bv) { zerr(x->c, x->line, "division by zero"); return zv_const(0); }
            return zv_const(av / bv);
        case '%':
            if (!bv) { zerr(x->c, x->line, "division by zero"); return zv_const(0); }
            return zv_const(av % bv);
        case '&': return zv_const(av & bv);
        case '|': return zv_const(av | bv);
        case '^': return zv_const(av ^ bv);
        default: {
            int sh = (int)bv;
            if (sh < 0 || sh > 63) { zerr(x->c, x->line, "shift out of range"); return zv_const(0); }
            return zv_const(op == '<' ? (int64_t)((uint64_t)av << sh) : (int64_t)((uint64_t)av >> sh));
        }
        }
    }
    if (op == '+' && a.has_sym && !b.has_sym) { a.add += b.val; return a; }
    if (op == '+' && !a.has_sym && b.has_sym) { b.add += a.val; return b; }
    if (op == '-' && a.has_sym && !b.has_sym) { a.add -= b.val; return a; }
    if (op == '-' && a.has_sym && !a.has_sym2 && b.has_sym && !b.has_sym2) {
        if (strcmp(a.sym, b.sym) == 0) return zv_const(a.add - b.add);
        a.has_sym2 = true;
        snprintf(a.sym2, sizeof a.sym2, "%s", b.sym);
        a.add -= b.add;
        return a;
    }
    zerr(x->c, x->line, "expression with symbols is not supported");
    return zv_const(0);
}
static zval_t zp_unary(zxp_t *x) {
    zp_skip(x);
    char ch = *x->p;
    if (ch == '+' || ch == '-' || ch == '~') {
        x->p++;
        zval_t v = zp_unary(x);
        if (v.has_sym) { zerr(x->c, x->line, "unary operator on a symbol is not supported"); return zv_const(0); }
        if (ch == '-') v.val = -v.val;
        else if (ch == '~') v.val = ~v.val;
        return v;
    }
    return zp_primary(x);
}
static zval_t zp_mul(zxp_t *x) {
    zval_t a = zp_unary(x);
    for (;;) {
        zp_skip(x);
        char op = *x->p;
        if (op != '*' && op != '/' && op != '%') break;
        x->p++;
        zval_t b = zp_unary(x);
        a = zp_bin(x, a, b, op);
    }
    return a;
}
static zval_t zp_add(zxp_t *x) {
    zval_t a = zp_mul(x);
    for (;;) {
        zp_skip(x);
        char op = *x->p;
        if (op != '+' && op != '-') break;
        x->p++;
        zval_t b = zp_mul(x);
        a = zp_bin(x, a, b, op);
    }
    return a;
}
static zval_t zp_shift(zxp_t *x) {
    zval_t a = zp_add(x);
    for (;;) {
        zp_skip(x);
        if (x->p[0] == '<' && x->p[1] == '<') {
            x->p += 2; zval_t b = zp_add(x); a = zp_bin(x, a, b, '<');
        } else if (x->p[0] == '>' && x->p[1] == '>') {
            x->p += 2; zval_t b = zp_add(x); a = zp_bin(x, a, b, '>');
        } else break;
    }
    return a;
}
static zval_t zp_and(zxp_t *x) {
    zval_t a = zp_shift(x);
    for (;;) {
        zp_skip(x);
        if (*x->p != '&' || x->p[1] == '&') break;
        x->p++; zval_t b = zp_shift(x); a = zp_bin(x, a, b, '&');
    }
    return a;
}
static zval_t zp_xor(zxp_t *x) {
    zval_t a = zp_and(x);
    for (;;) {
        zp_skip(x);
        if (*x->p != '^') break;
        x->p++; zval_t b = zp_and(x); a = zp_bin(x, a, b, '^');
    }
    return a;
}
static zval_t zp_expr(zxp_t *x) {
    zval_t a = zp_xor(x);
    for (;;) {
        zp_skip(x);
        if (*x->p != '|' || x->p[1] == '|') break;
        x->p++; zval_t b = zp_xor(x); a = zp_bin(x, a, b, '|');
    }
    return a;
}
static zval_t parse_expr(zasm_t *c, const char *s, int line, uint32_t cur) {
    zxp_t x;
    x.c = c; x.p = s; x.line = line; x.cur = cur;
    zval_t v = zp_expr(&x);
    zp_skip(&x);
    if (*x.p) zerr(c, line, "unexpected '%s' in expression", x.p);
    return v;
}
static bool eval_const(zasm_t *c, const char *s, int line, uint32_t cur, int64_t *out) {
    zval_t v = parse_expr(c, s, line, cur);
    if (c->has_error) return false;
    if (v.has_sym || v.has_sym2) { zerr(c, line, "undefined symbol '%s' (must be a constant expression)", v.sym); return false; }
    *out = v.val;
    return true;
}

// ---- 出力（定数・修正） ----
static void emit_val8(zasm_t *c, const char *s, int line, uint32_t ins_addr) {
    zval_t v = parse_expr(c, s, line, ins_addr);
    if (c->has_error) return;
    if (!v.has_sym && !v.has_sym2) {
        if (v.val < -128 || v.val > 255) { zerr(c, line, "8-bit value %lld is out of range", (long long)v.val); return; }
        zemit8(c, (uint8_t)v.val);
    } else {
        uint32_t off = c->img.len;
        zemit8(c, 0);
        add_fix2(c, ZFX_A8, off, ins_addr, true, v.sym, v.has_sym2 ? v.sym2 : NULL, v.add, line);
    }
}
static void emit_val16(zasm_t *c, const char *s, int line, uint32_t ins_addr) {
    zval_t v = parse_expr(c, s, line, ins_addr);
    if (c->has_error) return;
    if (!v.has_sym && !v.has_sym2) {
        if (v.val < -32768 || v.val > 65535) { zerr(c, line, "16-bit value %lld is out of range", (long long)v.val); return; }
        zemit16(c, (uint16_t)v.val);
    } else {
        uint32_t off = c->img.len;
        zemit16(c, 0);
        add_fix2(c, ZFX_A16, off, ins_addr, true, v.sym, v.has_sym2 ? v.sym2 : NULL, v.add, line);
    }
}
static void emit_disp8(zasm_t *c, const char *s, int line, uint32_t ins_addr) {
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) { zemit8(c, 0); return; }
    zval_t v = parse_expr(c, p, line, ins_addr);
    if (c->has_error) return;
    if (!v.has_sym && !v.has_sym2) {
        if (v.val < -128 || v.val > 127) { zerr(c, line, "displacement %lld is out of range (-128..127)", (long long)v.val); return; }
        zemit8(c, (uint8_t)v.val);
    } else {
        uint32_t off = c->img.len;
        zemit8(c, 0);
        add_fix2(c, ZFX_D8, off, ins_addr, true, v.sym, v.has_sym2 ? v.sym2 : NULL, v.add, line);
    }
}
static void emit_rel8(zasm_t *c, const char *s, int line, uint32_t ins_addr) {
    zval_t v = parse_expr(c, s, line, ins_addr);
    if (c->has_error) return;
    uint32_t off = c->img.len;
    zemit8(c, 0);
    if (v.has_sym || v.has_sym2)
        add_fix2(c, ZFX_R8, off, ins_addr + 2u, true, v.sym, v.has_sym2 ? v.sym2 : NULL, v.add, line);
    else add_fix(c, ZFX_R8, off, ins_addr + 2u, false, "", v.val, line);
}

// ---- 文字列・分割 ----
static bool split_ops(char *s, char **out, int max, int *n_out) {
    int n = 0, depth = 0;
    char quote = 0;
    char *start = s;
    for (char *p = s;; p++) {
        char ch = *p;
        if (quote) {
            if (ch == '\\' && p[1]) { p++; continue; }
            if (ch == quote) quote = 0;
            if (!ch) return false;
            continue;
        }
        if (ch == '\'' && p > s && (isalnum((unsigned char)p[-1]) || p[-1] == '_' || p[-1] == ')')) {
            // AF' のアポストロフィは引用符ではない
        } else if (ch == '"' || ch == '\'') { quote = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') { if (depth > 0) depth--; }
        if ((ch == ',' && depth == 0) || ch == '\0') {
            if (ch == '\0' && depth != 0) return false;
            char *seg = start;
            while (seg < p && isspace((unsigned char)*seg)) seg++;
            char *e = p;
            while (e > seg && isspace((unsigned char)e[-1])) e--;
            *e = 0;
            if (seg != e || ch == ',') {
                if (n >= max) return false;
                out[n++] = seg;
            }
            if (ch == '\0') break;
            start = p + 1;
        }
    }
    *n_out = n;
    return true;
}
static bool emit_string(zasm_t *c, const char *s, bool nul, int line) {
    char q = s[0];
    if (q != '"' && q != '\'') { zerr(c, line, "expected string literal"); return false; }
    const char *p = s + 1;
    bool closed = false;
    while (*p) {
        if (*p == q) { closed = true; break; }
        if (*p == '\\') {
            p++;
            char e = *p ? *p++ : 0;
            int v;
            if (e == 'n') v = '\n'; else if (e == 'r') v = '\r'; else if (e == 't') v = '\t';
            else if (e == '0') v = 0; else if (e == '\\') v = '\\';
            else if (e == '"') v = '"'; else if (e == '\'') v = '\'';
            else if (e == 'x' && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1])) {
                const char b[3] = { p[0], p[1], 0 }; v = (int)strtoul(b, NULL, 16); p += 2;
            } else v = (unsigned char)e;
            zemit8(c, (uint8_t)v);
        } else zemit8(c, (unsigned char)*p++);
    }
    if (!closed) { zerr(c, line, "unterminated string literal"); return false; }
    if (nul) zemit8(c, 0);
    return true;
}

// ---- オペランド ----
enum {
    ZOP_NONE = 0, ZOP_R8, ZOP_PAIR, ZOP_I, ZOP_R, ZOP_AF2,
    ZOP_MEM_HL, ZOP_MEM_BC, ZOP_MEM_DE, ZOP_MEM_SP, ZOP_MEM_C, ZOP_MEM_IX, ZOP_MEM_IY,
    ZOP_MEM_ABS, ZOP_EXPR
};
enum { ZPR_BC = 0, ZPR_DE = 1, ZPR_HL = 2, ZPR_SP = 3, ZPR_AF = 4, ZPR_IX = 5, ZPR_IY = 6 };
typedef struct {
    int kind;
    int reg;   // r8 index (0..7) or pair code
    int idx;   // 1 = IX, 2 = IY (half register / indexed memory)
    char expr[256];
} zop_t;

static bool outer_parens(const char *s) {
    if (s[0] != '(') return false;
    int d = 0; char q = 0;
    for (size_t i = 0; s[i]; i++) {
        char ch = s[i];
        if (q) { if (ch == q) q = 0; continue; }
        if (ch == '"' || ch == '\'') { q = ch; continue; }
        if (ch == '(') d++;
        else if (ch == ')') { d--; if (d == 0) return s[i + 1] == 0; if (d < 0) return false; }
    }
    return false;
}
static void parse_operand(zasm_t *c, char *s, int line, zop_t *o) {
    memset(o, 0, sizeof *o);
    s = zs_trim(s);
    if (!*s) { o->kind = ZOP_NONE; return; }
    static const struct { const char *n; int r; } r8s[] = {
        {"B",0},{"C",1},{"D",2},{"E",3},{"H",4},{"L",5},{"A",7}
    };
    for (unsigned i = 0; i < sizeof r8s / sizeof r8s[0]; i++)
        if (zs_ci_eq(s, r8s[i].n)) { o->kind = ZOP_R8; o->reg = r8s[i].r; return; }
    if (zs_ci_eq(s, "IXH") || zs_ci_eq(s, "XH")) { o->kind = ZOP_R8; o->reg = 4; o->idx = 1; return; }
    if (zs_ci_eq(s, "IXL") || zs_ci_eq(s, "XL")) { o->kind = ZOP_R8; o->reg = 5; o->idx = 1; return; }
    if (zs_ci_eq(s, "IYH") || zs_ci_eq(s, "YH")) { o->kind = ZOP_R8; o->reg = 4; o->idx = 2; return; }
    if (zs_ci_eq(s, "IYL") || zs_ci_eq(s, "YL")) { o->kind = ZOP_R8; o->reg = 5; o->idx = 2; return; }
    static const struct { const char *n; int p; } pairs[] = {
        {"BC",ZPR_BC},{"DE",ZPR_DE},{"HL",ZPR_HL},{"SP",ZPR_SP},
        {"AF",ZPR_AF},{"IX",ZPR_IX},{"IY",ZPR_IY}
    };
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++)
        if (zs_ci_eq(s, pairs[i].n)) { o->kind = ZOP_PAIR; o->reg = pairs[i].p; return; }
    if (zs_ci_eq(s, "AF'")) { o->kind = ZOP_AF2; return; }
    if (zs_ci_eq(s, "I")) { o->kind = ZOP_I; return; }
    if (zs_ci_eq(s, "R")) { o->kind = ZOP_R; return; }
    if (outer_parens(s)) {
        char inner[256];
        size_t l = strlen(s);
        if (l < 3 || l - 2 >= sizeof inner) { zerr(c, line, "operand is too long"); return; }
        memcpy(inner, s + 1, l - 2); inner[l - 2] = 0;
        char *in = zs_trim(inner);
        if (zs_ci_eq(in, "HL")) { o->kind = ZOP_MEM_HL; return; }
        if (zs_ci_eq(in, "BC")) { o->kind = ZOP_MEM_BC; return; }
        if (zs_ci_eq(in, "DE")) { o->kind = ZOP_MEM_DE; return; }
        if (zs_ci_eq(in, "SP")) { o->kind = ZOP_MEM_SP; return; }
        if (zs_ci_eq(in, "C")) { o->kind = ZOP_MEM_C; return; }
        bool ix = (tolower((unsigned char)in[0]) == 'i' && tolower((unsigned char)in[1]) == 'x');
        bool iy = (tolower((unsigned char)in[0]) == 'i' && tolower((unsigned char)in[1]) == 'y');
        if ((ix || iy) && !id_char((unsigned char)in[2])) {
            o->kind = ix ? ZOP_MEM_IX : ZOP_MEM_IY;
            o->idx = ix ? 1 : 2;
            const char *p = in + 2;
            while (*p && isspace((unsigned char)*p)) p++;
            if (*p == '+' || *p == '-') {
                snprintf(o->expr, sizeof o->expr, "%s", p);
            } else if (*p) {
                zerr(c, line, "bad indexed operand '(%.40s)'", s);
                return;
            }
            return;
        }
        o->kind = ZOP_MEM_ABS;
        snprintf(o->expr, sizeof o->expr, "%s", in);
        return;
    }
    o->kind = ZOP_EXPR;
    if (strlen(s) >= sizeof o->expr) { zerr(c, line, "operand is too long"); return; }
    snprintf(o->expr, sizeof o->expr, "%s", s);
}
static bool parse_cond(const char *s, int *out) {
    static const char *const conds[8] = {"NZ","Z","NC","C","PO","PE","P","M"};
    for (int i = 0; i < 8; i++) if (zs_ci_eq(s, conds[i])) { *out = i; return true; }
    return false;
}
static bool is_mem_hl(const zop_t *o) {
    return o->kind == ZOP_MEM_HL || o->kind == ZOP_MEM_IX || o->kind == ZOP_MEM_IY;
}
static int pair_for_rp(const zop_t *o) {
    if (o->kind != ZOP_PAIR) return -1;
    if (o->reg == ZPR_BC) return 0;
    if (o->reg == ZPR_DE) return 1;
    if (o->reg == ZPR_HL || o->reg == ZPR_IX || o->reg == ZPR_IY) return 2;
    if (o->reg == ZPR_SP) return 3;
    return -1;
}

// ---- 命令の組み立て ----
static void emit_mem_prefix_disp(zasm_t *c, const zop_t *o, int line, uint32_t ins_addr, int *prefix, int *disp) {
    *prefix = 0; *disp = 0;
    if (o->kind == ZOP_MEM_HL) return;
    if (o->kind == ZOP_MEM_IX || o->kind == ZOP_MEM_IY) {
        *prefix = (o->kind == ZOP_MEM_IX) ? 0xDD : 0xFD;
        *disp = 1;
        (void)line; (void)ins_addr; (void)c;
    }
}
static bool is_r8_half(const zop_t *o) { return o->kind == ZOP_R8 && o->idx != 0; }
static bool r8_plain(const zop_t *o) { return o->kind == ZOP_R8 && o->idx == 0 && o->reg != 6; }

static void assemble_insn(zasm_t *c, const char *mnem, const char *rest, int line) {
    uint32_t ins_addr = c->pos;
    char m[32];
    size_t ml = strlen(mnem);
    if (ml >= sizeof m) { zerr(c, line, "unknown instruction '%s'", mnem); return; }
    for (size_t i = 0; i <= ml; i++) m[i] = (char)toupper((unsigned char)mnem[i]);
    char opsbuf[512];
    snprintf(opsbuf, sizeof opsbuf, "%s", rest ? rest : "");
    char *raw[ZA_MAX_OPS];
    int nraw = 0;
    if (*zs_trim(opsbuf)) {
        if (!split_ops(opsbuf, raw, ZA_MAX_OPS, &nraw)) {
            zerr(c, line, "too many operands or unbalanced parentheses");
            return;
        }
    }
    zop_t o0, o1;
    memset(&o0, 0, sizeof o0); memset(&o1, 0, sizeof o1);
    if (nraw >= 1) parse_operand(c, raw[0], line, &o0);
    if (nraw >= 2) parse_operand(c, raw[1], line, &o1);
    if (c->has_error) return;

    // オペランドなしの命令
    static const struct { const char *mn; uint8_t b0, b1; } imp[] = {
        {"NOP",0,0},{"HALT",0x76,0},{"DI",0xF3,0},{"EI",0xFB,0},{"EXX",0xD9,0},
        {"DAA",0x27,0},{"CPL",0x2F,0},{"SCF",0x37,0},{"CCF",0x3F,0},
        {"RLCA",0x07,0},{"RRCA",0x0F,0},{"RLA",0x17,0},{"RRA",0x1F,0},
        {"RET",0xC9,0},{"RETI",0xED,0x4D},{"RETN",0xED,0x45},
        {"NEG",0xED,0x44},{"RLD",0xED,0x6F},{"RRD",0xED,0x67},
        {"LDI",0xED,0xA0},{"LDD",0xED,0xA8},{"LDIR",0xED,0xB0},{"LDDR",0xED,0xB8},
        {"CPI",0xED,0xA1},{"CPD",0xED,0xA9},{"CPIR",0xED,0xB1},{"CPDR",0xED,0xB9},
        {"INI",0xED,0xA2},{"IND",0xED,0xAA},{"INIR",0xED,0xB2},{"INDR",0xED,0xBA},
        {"OUTI",0xED,0xA3},{"OUTD",0xED,0xAB},{"OTIR",0xED,0xB3},{"OTDR",0xED,0xBB},
    };
    for (unsigned i = 0; i < sizeof imp / sizeof imp[0]; i++) {
        if (strcmp(m, imp[i].mn) == 0 && !(strcmp(m, "RET") == 0 && nraw > 0)) {
            if (nraw) { zerr(c, line, "'%s' takes no operands", mnem); return; }
            zemit8(c, imp[i].b0);
            if (imp[i].b1) zemit8(c, imp[i].b1);
            return;
        }
    }
    // EX
    if (!strcmp(m, "EX")) {
        if (o0.kind == ZOP_AF2 && o1.kind == ZOP_AF2) { zemit8(c, 0x08); return; }
        if (o0.kind == ZOP_PAIR && o0.reg == ZPR_AF && o1.kind == ZOP_AF2) { zemit8(c, 0x08); return; }
        if (o0.kind == ZOP_AF2 && o1.kind == ZOP_PAIR && o1.reg == ZPR_AF) { zemit8(c, 0x08); return; }
        if (o0.kind == ZOP_PAIR && o1.kind == ZOP_PAIR &&
            ((o0.reg == ZPR_DE && o1.reg == ZPR_HL) || (o0.reg == ZPR_HL && o1.reg == ZPR_DE))) {
            zemit8(c, 0xEB); return;
        }
        if (o0.kind == ZOP_MEM_SP && o1.kind == ZOP_PAIR &&
            (o1.reg == ZPR_HL || o1.reg == ZPR_IX || o1.reg == ZPR_IY)) {
            if (o1.reg == ZPR_IX) zemit8(c, 0xDD);
            if (o1.reg == ZPR_IY) zemit8(c, 0xFD);
            zemit8(c, 0xE3); return;
        }
        if (o1.kind == ZOP_MEM_SP && o0.kind == ZOP_PAIR &&
            (o0.reg == ZPR_HL || o0.reg == ZPR_IX || o0.reg == ZPR_IY)) {
            if (o0.reg == ZPR_IX) zemit8(c, 0xDD);
            if (o0.reg == ZPR_IY) zemit8(c, 0xFD);
            zemit8(c, 0xE3); return;
        }
        zerr(c, line, "bad operands for EX"); return;
    }
    // LD
    if (!strcmp(m, "LD")) {
        if (nraw != 2) { zerr(c, line, "LD needs two operands"); return; }
        // LD A,I/R ; LD I/R,A
        if (o0.kind == ZOP_R8 && o0.reg == 7 && o0.idx == 0 && o1.kind == ZOP_I) { zemit8(c, 0xED); zemit8(c, 0x57); return; }
        if (o0.kind == ZOP_R8 && o0.reg == 7 && o0.idx == 0 && o1.kind == ZOP_R) { zemit8(c, 0xED); zemit8(c, 0x5F); return; }
        if (o0.kind == ZOP_I && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0) { zemit8(c, 0xED); zemit8(c, 0x47); return; }
        if (o0.kind == ZOP_R && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0) { zemit8(c, 0xED); zemit8(c, 0x4F); return; }
        // 8-bit LD r,r' / r,(HL) / (HL),r
        bool d8 = r8_plain(&o0) || is_r8_half(&o0);
        bool s8 = r8_plain(&o1) || is_r8_half(&o1);
        if (d8 && s8) {
            int pre = 0;
            if (is_r8_half(&o0)) pre = (o0.idx == 1) ? 0xDD : 0xFD;
            if (is_r8_half(&o1)) {
                int p2 = (o1.idx == 1) ? 0xDD : 0xFD;
                if (pre && pre != p2) { zerr(c, line, "cannot mix IX and IY half registers"); return; }
                pre = p2;
            }
            int rs = o1.reg, rd = o0.reg;
            if (pre && !is_r8_half(&o0) && (rd == 4 || rd == 5)) {
                zerr(c, line, "use IXH/IXL/IYH/IYL for half-index register operands");
                return;
            }
            if (pre && !is_r8_half(&o1) && (rs == 4 || rs == 5)) {
                zerr(c, line, "use IXH/IXL/IYH/IYL for half-index register operands");
                return;
            }
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, (uint8_t)(0x40 | (rd << 3) | rs));
            return;
        }
        if ((d8) && is_mem_hl(&o1)) {
            if (is_r8_half(&o0)) { zerr(c, line, "bad destination register with indexed memory"); return; }
            int pre, disp;
            emit_mem_prefix_disp(c, &o1, line, ins_addr, &pre, &disp);
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, (uint8_t)(0x46 | (o0.reg << 3)));
            if (o1.kind == ZOP_MEM_IX || o1.kind == ZOP_MEM_IY) emit_disp8(c, o1.expr, line, ins_addr);
            (void)disp;
            return;
        }
        if (is_mem_hl(&o0) && s8) {
            if (is_r8_half(&o1)) { zerr(c, line, "bad source register with indexed memory"); return; }
            int pre, disp;
            emit_mem_prefix_disp(c, &o0, line, ins_addr, &pre, &disp);
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, (uint8_t)(0x70 | o1.reg));
            if (o0.kind == ZOP_MEM_IX || o0.kind == ZOP_MEM_IY) emit_disp8(c, o0.expr, line, ins_addr);
            return;
        }
        // LD r,n / LD (HL)/(IX+d),n
        if ((d8 && o1.kind == ZOP_EXPR)) {
            int pre = is_r8_half(&o0) ? ((o0.idx == 1) ? 0xDD : 0xFD) : 0;
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, (uint8_t)(0x06 | (o0.reg << 3)));
            emit_val8(c, o1.expr, line, ins_addr);
            return;
        }
        if (is_mem_hl(&o0) && o1.kind == ZOP_EXPR) {
            int pre, disp;
            emit_mem_prefix_disp(c, &o0, line, ins_addr, &pre, &disp);
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, 0x36);
            if (o0.kind == ZOP_MEM_IX || o0.kind == ZOP_MEM_IY) emit_disp8(c, o0.expr, line, ins_addr);
            emit_val8(c, o1.expr, line, ins_addr);
            return;
        }
        // LD A,(BC/DE/nn) / LD (BC/DE/nn),A
        if (o0.kind == ZOP_R8 && o0.reg == 7 && o0.idx == 0) {
            if (o1.kind == ZOP_MEM_BC) { zemit8(c, 0x0A); return; }
            if (o1.kind == ZOP_MEM_DE) { zemit8(c, 0x1A); return; }
            if (o1.kind == ZOP_MEM_ABS) { zemit8(c, 0x3A); emit_val16(c, o1.expr, line, ins_addr); return; }
        }
        if (o0.kind == ZOP_MEM_BC && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0) { zemit8(c, 0x02); return; }
        if (o0.kind == ZOP_MEM_DE && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0) { zemit8(c, 0x12); return; }
        if (o0.kind == ZOP_MEM_ABS && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0) { zemit8(c, 0x32); emit_val16(c, o0.expr, line, ins_addr); return; }
        // LD (nn),HL/IX/IY/BC/DE/SP  /  LD HL/IX/IY/BC/DE/SP,(nn)
        if (o0.kind == ZOP_MEM_ABS && o1.kind == ZOP_PAIR) {
            switch (o1.reg) {
            case ZPR_HL: zemit8(c, 0x22); emit_val16(c, o0.expr, line, ins_addr); return;
            case ZPR_IX: zemit8(c, 0xDD); zemit8(c, 0x22); emit_val16(c, o0.expr, line, ins_addr); return;
            case ZPR_IY: zemit8(c, 0xFD); zemit8(c, 0x22); emit_val16(c, o0.expr, line, ins_addr); return;
            case ZPR_BC: zemit8(c, 0xED); zemit8(c, 0x43); emit_val16(c, o0.expr, line, ins_addr); return;
            case ZPR_DE: zemit8(c, 0xED); zemit8(c, 0x53); emit_val16(c, o0.expr, line, ins_addr); return;
            case ZPR_SP: zemit8(c, 0xED); zemit8(c, 0x73); emit_val16(c, o0.expr, line, ins_addr); return;
            default: break;
            }
        }
        if (o1.kind == ZOP_MEM_ABS && o0.kind == ZOP_PAIR) {
            switch (o0.reg) {
            case ZPR_HL: zemit8(c, 0x2A); emit_val16(c, o1.expr, line, ins_addr); return;
            case ZPR_IX: zemit8(c, 0xDD); zemit8(c, 0x2A); emit_val16(c, o1.expr, line, ins_addr); return;
            case ZPR_IY: zemit8(c, 0xFD); zemit8(c, 0x2A); emit_val16(c, o1.expr, line, ins_addr); return;
            case ZPR_BC: zemit8(c, 0xED); zemit8(c, 0x4B); emit_val16(c, o1.expr, line, ins_addr); return;
            case ZPR_DE: zemit8(c, 0xED); zemit8(c, 0x5B); emit_val16(c, o1.expr, line, ins_addr); return;
            case ZPR_SP: zemit8(c, 0xED); zemit8(c, 0x7B); emit_val16(c, o1.expr, line, ins_addr); return;
            default: break;
            }
        }
        // LD SP,HL/IX/IY
        if (o0.kind == ZOP_PAIR && o0.reg == ZPR_SP && o1.kind == ZOP_PAIR &&
            (o1.reg == ZPR_HL || o1.reg == ZPR_IX || o1.reg == ZPR_IY)) {
            if (o1.reg == ZPR_IX) zemit8(c, 0xDD);
            if (o1.reg == ZPR_IY) zemit8(c, 0xFD);
            zemit8(c, 0xF9); return;
        }
        // LD dd,nn (BC/DE/HL/SP/IX/IY)
        if (o0.kind == ZOP_PAIR && o1.kind == ZOP_EXPR) {
            if (o0.reg == ZPR_IX || o0.reg == ZPR_IY) {
                zemit8(c, o0.reg == ZPR_IX ? 0xDD : 0xFD);
                zemit8(c, 0x21); emit_val16(c, o1.expr, line, ins_addr); return;
            }
            int p = pair_for_rp(&o0);
            if (p >= 0 && o0.reg != ZPR_AF) {
                zemit8(c, (uint8_t)(0x01 | (p << 4)));
                emit_val16(c, o1.expr, line, ins_addr); return;
            }
        }
        zerr(c, line, "bad operands for LD"); return;
    }
    // PUSH / POP
    if (!strcmp(m, "PUSH") || !strcmp(m, "POP")) {
        bool push = m[1] == 'U';
        if (nraw != 1 || o0.kind != ZOP_PAIR) { zerr(c, line, "%s needs a register pair", m); return; }
        if (o0.reg == ZPR_IX || o0.reg == ZPR_IY) { zemit8(c, o0.reg == ZPR_IX ? 0xDD : 0xFD); zemit8(c, push ? 0xE5 : 0xE1); return; }
        int q;
        if (o0.reg == ZPR_BC) q = 0; else if (o0.reg == ZPR_DE) q = 1;
        else if (o0.reg == ZPR_HL) q = 2; else if (o0.reg == ZPR_AF) q = 3;
        else { zerr(c, line, "bad register pair for %s", m); return; }
        zemit8(c, (uint8_t)((push ? 0xC5 : 0xC1) | (q << 4)));
        return;
    }
    // INC / DEC
    if (!strcmp(m, "INC") || !strcmp(m, "DEC")) {
        bool dec = m[0] == 'D';
        if (nraw != 1) { zerr(c, line, "%s needs one operand", m); return; }
        if (r8_plain(&o0) || is_r8_half(&o0)) {
            int pre = is_r8_half(&o0) ? ((o0.idx == 1) ? 0xDD : 0xFD) : 0;
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, (uint8_t)((dec ? 0x05 : 0x04) | (o0.reg << 3)));
            return;
        }
        if (is_mem_hl(&o0)) {
            int pre, disp;
            emit_mem_prefix_disp(c, &o0, line, ins_addr, &pre, &disp);
            if (pre) zemit8(c, (uint8_t)pre);
            zemit8(c, dec ? 0x35 : 0x34);
            if (o0.kind == ZOP_MEM_IX || o0.kind == ZOP_MEM_IY) emit_disp8(c, o0.expr, line, ins_addr);
            return;
        }
        if (o0.kind == ZOP_PAIR) {
            if (o0.reg == ZPR_IX || o0.reg == ZPR_IY) {
                zemit8(c, o0.reg == ZPR_IX ? 0xDD : 0xFD);
                zemit8(c, dec ? 0x2B : 0x23); return;
            }
            if (o0.reg == ZPR_AF) { zerr(c, line, "AF has no %s", m); return; }
            int p = pair_for_rp(&o0);
            if (p >= 0) { zemit8(c, (uint8_t)((dec ? 0x0B : 0x03) | (p << 4))); return; }
        }
        zerr(c, line, "bad operand for %s", m); return;
    }
    // ADC/SBC HL,rr (ED)
    if ((!strcmp(m, "ADC") || !strcmp(m, "SBC")) && nraw == 2 &&
        o0.kind == ZOP_PAIR && o0.reg == ZPR_HL && o1.kind == ZOP_PAIR) {
        int rr = -1;
        if (o1.reg == ZPR_BC) rr = 0; else if (o1.reg == ZPR_DE) rr = 1;
        else if (o1.reg == ZPR_HL) rr = 2; else if (o1.reg == ZPR_SP) rr = 3;
        if (rr >= 0) {
            zemit8(c, 0xED);
            zemit8(c, (uint8_t)((!strcmp(m, "ADC") ? 0x4A : 0x42) | (rr << 4)));
            return;
        }
    }
    // 8-bit ALU: ADD/ADC/SUB/SBC/AND/XOR/OR/CP
    {
        static const struct { const char *mn; int op; } alus[] = {
            {"ADD",0},{"ADC",1},{"SUB",2},{"SBC",3},{"AND",4},{"XOR",5},{"OR",6},{"CP",7}
        };
        int aop = -1;
        for (unsigned i = 0; i < sizeof alus / sizeof alus[0]; i++) if (!strcmp(m, alus[i].mn)) aop = alus[i].op;
        if (aop >= 0) {
            const zop_t *src = &o1;
            if (nraw == 1) src = &o0;
            else if (nraw == 2) {
                if (!(r8_plain(&o0) && o0.reg == 7)) {
                    // ADD HL,rr / ADD IX,rr / ADD IY,rr
                    if (aop == 0 && o0.kind == ZOP_PAIR &&
                        (o0.reg == ZPR_HL || o0.reg == ZPR_IX || o0.reg == ZPR_IY)) {
                        if (o1.kind != ZOP_PAIR) { zerr(c, line, "bad operands for ADD"); return; }
                        int pre = 0, rr = -1;
                        if (o0.reg == ZPR_HL) {
                            if (o1.reg == ZPR_BC) rr = 0; else if (o1.reg == ZPR_DE) rr = 1;
                            else if (o1.reg == ZPR_HL) rr = 2; else if (o1.reg == ZPR_SP) rr = 3;
                        } else {
                            pre = (o0.reg == ZPR_IX) ? 0xDD : 0xFD;
                            if (o1.reg == ZPR_BC) rr = 0; else if (o1.reg == ZPR_DE) rr = 1;
                            else if (o1.reg == o0.reg) rr = 2; else if (o1.reg == ZPR_SP) rr = 3;
                        }
                        if (rr < 0) { zerr(c, line, "bad register pair for ADD"); return; }
                        if (pre) zemit8(c, (uint8_t)pre);
                        zemit8(c, (uint8_t)(0x09 | (rr << 4)));
                        return;
                    }
                    zerr(c, line, "bad operands for %s", m); return;
                }
            } else { zerr(c, line, "%s needs operands", m); return; }
            if (r8_plain(src) || is_r8_half(src)) {
                int pre = is_r8_half(src) ? ((src->idx == 1) ? 0xDD : 0xFD) : 0;
                if (pre) zemit8(c, (uint8_t)pre);
                zemit8(c, (uint8_t)(0x80 | (aop << 3) | src->reg));
                return;
            }
            if (is_mem_hl(src)) {
                int pre, disp;
                emit_mem_prefix_disp(c, src, line, ins_addr, &pre, &disp);
                if (pre) zemit8(c, (uint8_t)pre);
                zemit8(c, (uint8_t)(0x80 | (aop << 3) | 6));
                if (src->kind == ZOP_MEM_IX || src->kind == ZOP_MEM_IY) emit_disp8(c, src->expr, line, ins_addr);
                return;
            }
            if (src->kind == ZOP_EXPR) {
                zemit8(c, (uint8_t)(0xC6 | (aop << 3)));
                emit_val8(c, src->expr, line, ins_addr);
                return;
            }
            zerr(c, line, "bad operand for %s", m); return;
        }
    }
    // 16-bit ADC/SBC HL,rr (ED)
    if (!strcmp(m, "ADC") || !strcmp(m, "SBC")) {
        // 上で 8 ビットとして拾われなかった形はない（ADC/SBC は aop>=0 のブロックで処理）
    }
    // CB ローテート・ビット
    {
        static const struct { const char *mn; int y; } cbs[] = {
            {"RLC",0},{"RRC",1},{"RL",2},{"RR",3},{"SLA",4},{"SRA",5},{"SLL",6},{"SLI",6},{"SRL",7}
        };
        for (unsigned i = 0; i < sizeof cbs / sizeof cbs[0]; i++) {
            if (strcmp(m, cbs[i].mn) != 0) continue;
            if (nraw != 1) { zerr(c, line, "%s needs one operand", m); return; }
            int y = cbs[i].y;
            if (r8_plain(&o0)) { zemit8(c, 0xCB); zemit8(c, (uint8_t)((y << 3) | o0.reg)); return; }
            if (is_mem_hl(&o0)) {
                if (o0.kind == ZOP_MEM_HL) { zemit8(c, 0xCB); zemit8(c, (uint8_t)((y << 3) | 6)); return; }
                zemit8(c, o0.kind == ZOP_MEM_IX ? 0xDD : 0xFD);
                zemit8(c, 0xCB); emit_disp8(c, o0.expr, line, ins_addr);
                zemit8(c, (uint8_t)((y << 3) | 6));
                return;
            }
            zerr(c, line, "bad operand for %s", m); return;
        }
        if (!strcmp(m, "BIT") || !strcmp(m, "RES") || !strcmp(m, "SET")) {
            if (nraw != 2 || o0.kind != ZOP_EXPR) { zerr(c, line, "%s needs bit,operand", m); return; }
            int64_t b = 0;
            if (!eval_const(c, o0.expr, line, ins_addr, &b) || b < 0 || b > 7) {
                if (!c->has_error) zerr(c, line, "bit number is out of range (0..7)");
                return;
            }
            int base = (m[0] == 'B') ? 0x40 : ((m[0] == 'R') ? 0x80 : 0xC0);
            if (r8_plain(&o1)) { zemit8(c, 0xCB); zemit8(c, (uint8_t)(base | (b << 3) | o1.reg)); return; }
            if (is_mem_hl(&o1)) {
                if (o1.kind == ZOP_MEM_HL) { zemit8(c, 0xCB); zemit8(c, (uint8_t)(base | (b << 3) | 6)); return; }
                zemit8(c, o1.kind == ZOP_MEM_IX ? 0xDD : 0xFD);
                zemit8(c, 0xCB); emit_disp8(c, o1.expr, line, ins_addr);
                zemit8(c, (uint8_t)(base | (b << 3) | 6));
                return;
            }
            zerr(c, line, "bad operand for %s", m); return;
        }
    }
    // 分岐・呼び出し
    if (!strcmp(m, "JP")) {
        if (nraw == 1) {
            if (o0.kind == ZOP_MEM_HL) { zemit8(c, 0xE9); return; }
            if (o0.kind == ZOP_MEM_IX) { zemit8(c, 0xDD); zemit8(c, 0xE9); return; }
            if (o0.kind == ZOP_MEM_IY) { zemit8(c, 0xFD); zemit8(c, 0xE9); return; }
            if (o0.kind == ZOP_EXPR) { zemit8(c, 0xC3); emit_val16(c, o0.expr, line, ins_addr); return; }
        } else if (nraw == 2) {
            int cc;
            const char *c0 = zs_trim(raw[0]);
            if (parse_cond(c0, &cc)) {
                if (o1.kind != ZOP_EXPR) { zerr(c, line, "bad JP operands"); return; }
                zemit8(c, (uint8_t)(0xC2 | (cc << 3)));
                emit_val16(c, o1.expr, line, ins_addr); return;
            }
        }
        zerr(c, line, "bad operands for JP"); return;
    }
    if (!strcmp(m, "JR")) {
        if (nraw == 1 && o0.kind == ZOP_EXPR) { zemit8(c, 0x18); emit_rel8(c, o0.expr, line, ins_addr); return; }
        if (nraw == 2 && o1.kind == ZOP_EXPR) {
            int cc;
            const char *c0 = zs_trim(raw[0]);
            if (parse_cond(c0, &cc) && cc < 4) {
                zemit8(c, (uint8_t)(0x20 | (cc << 3)));
                emit_rel8(c, o1.expr, line, ins_addr); return;
            }
        }
        zerr(c, line, "bad operands for JR"); return;
    }
    if (!strcmp(m, "DJNZ")) {
        if (nraw != 1 || o0.kind != ZOP_EXPR) { zerr(c, line, "bad operands for DJNZ"); return; }
        zemit8(c, 0x10); emit_rel8(c, o0.expr, line, ins_addr); return;
    }
    if (!strcmp(m, "CALL")) {
        if (nraw == 1 && o0.kind == ZOP_EXPR) { zemit8(c, 0xCD); emit_val16(c, o0.expr, line, ins_addr); return; }
        if (nraw == 2 && o1.kind == ZOP_EXPR) {
            int cc;
            const char *c0 = zs_trim(raw[0]);
            if (parse_cond(c0, &cc)) {
                zemit8(c, (uint8_t)(0xC4 | (cc << 3)));
                emit_val16(c, o1.expr, line, ins_addr); return;
            }
        }
        zerr(c, line, "bad operands for CALL"); return;
    }
    if (!strcmp(m, "RET") || !strcmp(m, "RETI") || !strcmp(m, "RETN")) { /* 無オペランドは上で処理 */ }
    if (!strcmp(m, "RET") && nraw == 1) {
        int cc;
        if (parse_cond(zs_trim(raw[0]), &cc)) {
            zemit8(c, (uint8_t)(0xC0 | (cc << 3))); return;
        }
        zerr(c, line, "bad condition for RET"); return;
    }
    if (!strcmp(m, "RST")) {
        if (nraw != 1 || o0.kind != ZOP_EXPR) { zerr(c, line, "bad operand for RST"); return; }
        int64_t v = 0;
        if (!eval_const(c, o0.expr, line, ins_addr, &v)) return;
        if (v < 0 || v > 0x38 || (v & 7)) { zerr(c, line, "RST address must be a multiple of 8 in 0..38h"); return; }
        zemit8(c, (uint8_t)(0xC7 | (unsigned)v)); return;
    }
    if (!strcmp(m, "IM")) {
        if (nraw != 1 || o0.kind != ZOP_EXPR) { zerr(c, line, "bad operand for IM"); return; }
        int64_t v = 0;
        if (!eval_const(c, o0.expr, line, ins_addr, &v)) return;
        if (v < 0 || v > 2) { zerr(c, line, "IM mode must be 0, 1 or 2"); return; }
        zemit8(c, 0xED); zemit8(c, (uint8_t)(v == 0 ? 0x46 : v == 1 ? 0x56 : 0x5E)); return;
    }
    if (!strcmp(m, "IN")) {
        if (nraw == 2 && o0.kind == ZOP_R8 && o0.reg == 7 && o0.idx == 0 && o1.kind == ZOP_MEM_ABS) {
            zemit8(c, 0xDB); emit_val8(c, o1.expr, line, ins_addr); return;
        }
        if (nraw == 1 && o0.kind == ZOP_MEM_C) { zemit8(c, 0xED); zemit8(c, 0x70); return; }
        if (nraw == 2 && o1.kind == ZOP_MEM_C) {
            if (o0.kind == ZOP_EXPR && zs_ci_eq(o0.expr, "F")) { zemit8(c, 0xED); zemit8(c, 0x70); return; }
            if (r8_plain(&o0) && o0.reg != 6) {
                zemit8(c, 0xED); zemit8(c, (uint8_t)(0x40 | (o0.reg << 3))); return;
            }
        }
        zerr(c, line, "bad operands for IN"); return;
    }
    if (!strcmp(m, "OUT")) {
        if (nraw == 2 && o1.kind == ZOP_R8 && o1.reg == 7 && o1.idx == 0 && o0.kind == ZOP_MEM_ABS) {
            zemit8(c, 0xD3); emit_val8(c, o0.expr, line, ins_addr); return;
        }
        if (nraw == 2 && o0.kind == ZOP_MEM_C) {
            if (o1.kind == ZOP_EXPR) {
                int64_t v = 0;
                if (eval_const(c, o1.expr, line, ins_addr, &v) && v == 0) {
                    zemit8(c, 0xED); zemit8(c, 0x71); return;
                }
                if (c->has_error) return;
            }
            if (r8_plain(&o1) && o1.reg != 6) {
                zemit8(c, 0xED); zemit8(c, (uint8_t)(0x41 | (o1.reg << 3))); return;
            }
        }
        zerr(c, line, "bad operands for OUT"); return;
    }
    (void)o0; (void)o1;
    zerr(c, line, "unknown instruction '%s'", mnem);
}

// ---- 行とディレクティブ ----
static void strip_comment(char *s) {
    char q = 0;
    for (char *p = s; *p; p++) {
        if (q) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) q = 0;
        } else if (*p == '\'' && p > s && (isalnum((unsigned char)p[-1]) || p[-1] == '_' || p[-1] == ')')) {
            // AF' のアポストロフィ
        } else if (*p == '"' || *p == '\'') q = *p;
        else if (*p == ';') { *p = 0; break; }
    }
}
static bool word_is(const char *s, const char *w, char **after) {
    size_t l = strlen(w);
    if (strncasecmp(s, w, l) != 0) return false;
    char n = s[l];
    if (n && !isspace((unsigned char)n) && n != ',') return false;
    if (after) {
        while (isspace((unsigned char)s[l])) l++;
        *after = (char *)(s + l);
    }
    return true;
}
static void handle_directive(zasm_t *c, const char *dname, char *rest, int line, uint32_t ins_addr) {
    const char *d = dname;
    if (*d == '.') d++;
    char *s = zs_trim(rest ? rest : "");
    if (zs_ci_eq(d, "text") || zs_ci_eq(d, "data") || zs_ci_eq(d, "rodata") ||
        zs_ci_eq(d, "code") || zs_ci_eq(d, "extern") ||
        zs_ci_eq(d, "section") || zs_ci_eq(d, "list") || zs_ci_eq(d, "nolist")) return;
    if (zs_ci_eq(d, "global") || zs_ci_eq(d, "globl")) {
        if (c->obj) sgas_obj_global(c->obj, s);
        return;
    }
    if (zs_ci_eq(d, "end")) { c->ended = true; return; }
    if (zs_ci_eq(d, "org")) {
        if (c->obj) { zerr(c, line, ".org cannot be used with -c"); return; }
        int64_t v = 0;
        if (!eval_const(c, s, line, ins_addr, &v)) return;
        if (v < 0 || v > 0xFFFF) { zerr(c, line, ".org address is out of 16-bit range"); return; }
        uint32_t addr = (uint32_t)v;
        if (!c->raw && addr < 0x100u) {
            zerr(c, line, ".org must be >= 0x0100 in CP/M-80 mode");
            return;
        }
        if (c->img.len == 0 && c->pos == c->base_origin) {
            c->base_origin = addr; c->pos = addr;
        } else if (addr < c->pos) {
            zerr(c, line, ".org address 0x%X is before current position 0x%X", addr, c->pos);
        } else {
            while (c->pos < addr) zemit8(c, 0);
        }
        return;
    }
    if (zs_ci_eq(d, "equ") || zs_ci_eq(d, "set")) {
        char *raw[2]; int n = 0;
        char tmp[512]; snprintf(tmp, sizeof tmp, "%s", s);
        if (!split_ops(tmp, raw, 2, &n) || n != 2) { zerr(c, line, ".%s needs name, expression", d); return; }
        char *nm = zs_trim(raw[0]);
        if (!id_start((unsigned char)nm[0])) { zerr(c, line, "invalid symbol '%s'", nm); return; }
        int64_t v = 0;
        if (!eval_const(c, raw[1], line, ins_addr, &v)) return;
        sym_define(c, nm, v, false, line);
        return;
    }
    if (zs_ci_eq(d, "byte") || zs_ci_eq(d, "db") || zs_ci_eq(d, "defb")) {
        char *raw[128]; int n = 0;
        char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", s);
        if (!split_ops(tmp, raw, 128, &n) || n == 0) { zerr(c, line, "missing data for %s", d); return; }
        for (int i = 0; i < n && !c->has_error; i++) {
            const char *it = zs_trim(raw[i]);
            if (it[0] == '"' || it[0] == '\'') emit_string(c, it, false, line);
            else emit_val8(c, it, line, ins_addr);
        }
        return;
    }
    if (zs_ci_eq(d, "word") || zs_ci_eq(d, "dw") || zs_ci_eq(d, "defw")) {
        char *raw[128]; int n = 0;
        char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", s);
        if (!split_ops(tmp, raw, 128, &n) || n == 0) { zerr(c, line, "missing data for %s", d); return; }
        for (int i = 0; i < n && !c->has_error; i++) emit_val16(c, zs_trim(raw[i]), line, ins_addr);
        return;
    }
    if (zs_ci_eq(d, "ascii") || zs_ci_eq(d, "asciiz") || zs_ci_eq(d, "asciz") ||
        zs_ci_eq(d, "string") || zs_ci_eq(d, "defm")) {
        bool nul = zs_ci_eq(d, "asciz") || zs_ci_eq(d, "asciiz") || zs_ci_eq(d, "string");
        char *raw[64]; int n = 0;
        char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", s);
        if (!split_ops(tmp, raw, 64, &n) || n == 0) { zerr(c, line, "missing string for %s", d); return; }
        for (int i = 0; i < n && !c->has_error; i++) emit_string(c, zs_trim(raw[i]), nul, line);
        return;
    }
    if (zs_ci_eq(d, "fill") || zs_ci_eq(d, "space") || zs_ci_eq(d, "skip") ||
        zs_ci_eq(d, "zero") || zs_ci_eq(d, "resb") || zs_ci_eq(d, "ds") || zs_ci_eq(d, "defs")) {
        char *raw[3]; int n = 0;
        char tmp[512]; snprintf(tmp, sizeof tmp, "%s", s);
        if (!split_ops(tmp, raw, 3, &n) || n < 1) { zerr(c, line, "missing count for %s", d); return; }
        int64_t cnt = 0, fill = 0;
        if (!eval_const(c, raw[0], line, ins_addr, &cnt)) return;
        if (n >= 2 && !eval_const(c, raw[1], line, ins_addr, &fill)) return;
        if (cnt < 0 || cnt > 65536) { zerr(c, line, "fill count is out of range"); return; }
        for (int64_t i = 0; i < cnt; i++) zemit8(c, (uint8_t)fill);
        return;
    }
    if (zs_ci_eq(d, "align") || zs_ci_eq(d, "balign") || zs_ci_eq(d, "p2align")) {
        int64_t av = 0;
        if (!eval_const(c, s, line, ins_addr, &av)) return;
        if (zs_ci_eq(d, "p2align")) { av = 1LL << (av & 31); }
        if (av <= 0 || av > 0x10000 || (av & (av - 1))) { zerr(c, line, "alignment must be a power of two"); return; }
        if ((uint32_t)av > c->align) c->align = (uint32_t)av;
        while ((c->pos & (uint32_t)(av - 1)) != 0) zemit8(c, 0);
        return;
    }
    zerr(c, line, "unknown directive '.%s'", d);
}

static void parse_line(zasm_t *c, char *line, int line_no) {
    c->line = line_no;
    strip_comment(line);
    char *s = zs_trim(line);
    if (!*s || c->ended) return;
    // ラベル: （複数可）
    for (;;) {
        s = zs_trim(s);
        if (!id_start((unsigned char)*s)) break;
        char *p = s;
        while (id_char((unsigned char)*p)) p++;
        char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != ':') break;
        char save = *p; *p = 0;
        sym_define(c, s, (int64_t)c->pos, true, line_no);
        *p = save;
        if (c->has_error) return;
        s = zs_trim(q + 1);
        if (!*s) return;
    }
    // NAME = expr / NAME equ expr
    if (id_start((unsigned char)*s)) {
        char *p = s;
        while (id_char((unsigned char)*p)) p++;
        char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '=' && q[1] != '=') {
            char save = *p; *p = 0;
            int64_t v = 0;
            if (eval_const(c, zs_trim(q + 1), line_no, c->pos, &v)) sym_define(c, s, v, false, line_no);
            *p = save;
            return;
        }
        char save = *p; *p = 0;
        char *ex = NULL;
        if (word_is(q, "equ", &ex) || word_is(q, "set", &ex)) {
            int64_t v = 0;
            if (eval_const(c, zs_trim(ex), line_no, c->pos, &v)) sym_define(c, s, v, false, line_no);
            *p = save;
            return;
        }
        *p = save;
    }
    // 最初の語
    char *p = s;
    while (*p && !isspace((unsigned char)*p)) p++;
    if (*p) { *p = 0; p++; }
    const char *name = s;
    char *rest = zs_trim(p);
    if (strcmp(name, "*") == 0 && *rest == '=') {
        handle_directive(c, ".org", zs_trim(rest + 1), line_no, c->pos);
        return;
    }
    if (name[0] == '.' || word_is(name, "org", NULL) || word_is(name, "db", NULL) ||
        word_is(name, "dw", NULL) || word_is(name, "ds", NULL) || word_is(name, "defb", NULL) ||
        word_is(name, "defw", NULL) || word_is(name, "defs", NULL) || word_is(name, "defm", NULL) ||
        word_is(name, "equ", NULL) || word_is(name, "byte", NULL) || word_is(name, "word", NULL) ||
        word_is(name, "ascii", NULL) || word_is(name, "asciz", NULL) || word_is(name, "asciiz", NULL) ||
        word_is(name, "string", NULL) || word_is(name, "fill", NULL) || word_is(name, "space", NULL) ||
        word_is(name, "skip", NULL) || word_is(name, "zero", NULL) || word_is(name, "resb", NULL) ||
        word_is(name, "align", NULL) || word_is(name, "balign", NULL) || word_is(name, "p2align", NULL) ||
        word_is(name, "end", NULL) || word_is(name, "text", NULL) || word_is(name, "data", NULL) ||
        word_is(name, "code", NULL) || word_is(name, "global", NULL) || word_is(name, "section", NULL)) {
        handle_directive(c, name, rest, line_no, c->pos);
        return;
    }
    assemble_insn(c, name, rest, line_no);
}

// ---- 修正の解決とファイル入出力 ----
static bool resolve_fixes(zasm_t *c) {
    for (int i = 0; i < c->nfix && !c->has_error; i++) {
        zfix_t *f = &c->fixes[i];
        int64_t target = f->val;
        if (c->obj) {
            // 記号を .text の中の位置に直す。よそで定義される名前は ext に残す
            int64_t v[2] = {0, 0};
            const char *ext = NULL;
            const char *nm[2] = {f->has_sym ? f->sym : NULL, f->has_sym2 ? f->sym2 : NULL};
            int nlab = 0;
            for (int k = 0; k < 2; k++) {
                if (!nm[k]) continue;
                int si = sym_find(c, nm[k]);
                if (si >= 0) v[k] = c->syms[si].value;
                if (strcmp(nm[k], ZA_TEXT) == 0 || (si >= 0 && c->syms[si].label))
                    nlab += k ? -1 : 1;
                else if (si < 0) {
                    if (nm[1]) { zerr(c, f->line, "undefined symbol '%s'", nm[k]); break; }
                    ext = nm[k];
                }
            }
            if (c->has_error) break;
            target = f->val + v[0] - v[1];
            if (nlab == -1) { zerr(c, f->line, "cannot subtract an address from a constant"); break; }
            const bool addr = (ext != NULL) || (nlab == 1);
            if (f->kind == ZFX_R8 && !addr) {
                zerr(c, f->line, "jump to an absolute address cannot be used with -c");
                break;
            }
            if (addr && (f->kind == ZFX_A8 || f->kind == ZFX_D8)) {
                zerr(c, f->line, "an address does not fit in 8 bits");
                break;
            }
            if (f->kind == ZFX_A16 && addr) {
                sgas_obj_reloc(c->obj, f->off, SGAS_R_Z80_16, ext ? ext : ZA_TEXT, (int32_t)target);
                continue;
            }
            if (f->kind == ZFX_R8 && ext) {
                sgas_obj_reloc(c->obj, f->off, SGAS_R_Z80_BR8, ext, (int32_t)target);
                continue;
            }
        } else if (f->has_sym) {
            int si = sym_find(c, f->sym);
            if (si < 0) { zerr(c, f->line, "undefined symbol '%s'", f->sym); break; }
            target = c->syms[si].value + f->val;
            if (f->has_sym2) {
                int si2 = sym_find(c, f->sym2);
                if (si2 < 0) { zerr(c, f->line, "undefined symbol '%s'", f->sym2); break; }
                target -= c->syms[si2].value;
            }
        }
        uint32_t field_addr = c->base_origin + f->off;
        switch (f->kind) {
        case ZFX_A8:
            if (target < -128 || target > 255) { zerr(c, f->line, "8-bit value %lld is out of range", (long long)target); break; }
            c->img.data[f->off] = (uint8_t)target;
            break;
        case ZFX_D8:
            if (target < -128 || target > 127) { zerr(c, f->line, "displacement %lld is out of range", (long long)target); break; }
            c->img.data[f->off] = (uint8_t)target;
            break;
        case ZFX_A16:
            if (target < -32768 || target > 65535) { zerr(c, f->line, "16-bit value %lld is out of range", (long long)target); break; }
            c->img.data[f->off] = (uint8_t)target;
            c->img.data[f->off + 1] = (uint8_t)((uint64_t)target >> 8);
            break;
        case ZFX_R8: {
            int64_t diff = target - (int64_t)f->base;
            if (diff < -128 || diff > 127) { zerr(c, f->line, "relative jump target is out of range (%lld bytes)", (long long)diff); break; }
            c->img.data[f->off] = (uint8_t)diff;
            (void)field_addr;
            break;
        }
        }
    }
    return !c->has_error;
}
bool z80asm_assemble_file(const char *in_path, const char *out_path, bool raw, bool obj,
                          z80asm_error_fn errfn) {
    bool pp_reported = false;
    char *src = sgas_pp_load(in_path, errfn, &pp_reported);
    if (!src && pp_reported) return false;
    if (!src) {
        char msg[512];
        snprintf(msg, sizeof msg, "sgas: cannot open '%s'\n", in_path);
        if (errfn) errfn(msg);
        return false;
    }
    zasm_t c;
    memset(&c, 0, sizeof c);
    c.raw = raw; c.filename = in_path; c.errfn = errfn;
    c.align = 1u;
    if (obj) {
        c.raw = raw = true;
        c.obj = sgas_obj_new(SGAS_EM_Z80, 0u, false);
        if (!c.obj) zerr(&c, 0, "out of memory");
    }
    c.base_origin = c.pos = raw ? 0u : 0x100u;
    const char *p = src;
    int line_no = 0;
    while (*p && !c.has_error && !c.ended) {
        line_no++;
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        char *line = zs_dup_n(p, l);
        if (!line) { zerr(&c, line_no, "out of memory"); break; }
        p = nl ? nl + 1 : p + l;
        parse_line(&c, line, line_no);
        free(line);
    }
    if (!c.has_error && c.pos - c.base_origin > 0x10000u)
        zerr(&c, 0, "output exceeds 64KB (end at 0x%X)", c.pos);
    bool ok = !c.has_error && resolve_fixes(&c);
    if (ok && c.obj) {
        sgas_obj_define(c.obj, ZA_TEXT, SGAS_SEC_TEXT, 0u, false);
        for (int i = 0; i < c.nsyms; i++)
            sgas_obj_define(c.obj, c.syms[i].name, c.syms[i].label ? SGAS_SEC_TEXT : SGAS_SEC_ABS,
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
            if (c.img.len && fwrite(c.img.data, 1, c.img.len, fp) != c.img.len) ok = false;
            fclose(fp);
        }
    }
    sgas_obj_free(c.obj);
    free(c.syms); free(c.fixes); free(c.img.data); free(src);
    return ok;
}
