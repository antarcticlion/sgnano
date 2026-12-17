// sgcc_inline_68000.inc — 68000 の C ソース内インラインアセンブラ
// 2026-12-16 (MIT License)
// target_68000.c から include する。asm("...") / __asm__("...") の文字列を
// sgas の 68000 記法で解釈して一時バッファへ組み立て、現在の c->img へ写す。
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MK_NAME_MAX 128
#define MK_MAX_OPS 2

#include <strings.h>

#define MK_NAME_MAX 128
#define MK_MAX_OPS 2

typedef struct { uint8_t *data; uint32_t len, cap; } mbuf_t;
static void mb_reserve(mbuf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) nc *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) { free(b->data); b->data = NULL; b->cap = 0; return; }
    b->data = nd; b->cap = nc;
}
static void mb8(mbuf_t *b, uint8_t v) {
    mb_reserve(b, 1);
    if (b->data && b->len < b->cap) b->data[b->len++] = v;
}

static bool mk_ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}
static char *mk_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}
static bool mk_id_start(int ch) { return isalpha(ch) || ch == '_' || ch == '.' || ch == '?' || ch == '@'; }
static bool mk_id_char(int ch) { return isalnum(ch) || ch == '_' || ch == '.' || ch == '?' || ch == '@'; }

typedef struct {
    char name[MK_NAME_MAX];
    int64_t value;
    int line;
} mksym_t;

typedef struct {
    int width;        // 1, 2, 4 バイト
    uint32_t off;     // 出力のバイト位置
    int64_t min, max;
    bool relative;
    uint32_t rel_base;
    bool no_zero;     // 短い分岐で変位 0 を禁じる
    bool has_sym, has_sym2;
    char sym[MK_NAME_MAX], sym2[MK_NAME_MAX];
    int64_t add;
    int line;
} mkfix_t;

typedef struct {
    t68_ctx_t *t;
    mbuf_t img;
    uint32_t base_origin, pos;
    uint32_t cur_addr; // 式中の $ / * が指す番地（命令の先頭）
    mksym_t *syms;
    int nsyms, capsyms;
    mkfix_t *fixes;
    int nfix, capfix;
    bool raw, has_error, ended;
    int line;
} mkasm_t;

static void mk_err(mkasm_t *c, int line, const char *fmt, ...) {
    if (c->has_error) return;
    c->has_error = true;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    m68k_err(c->t->diag, line, "68000 inline asm: %s", msg);
}
static void me8(mkasm_t *c, uint8_t v) { mb8(&c->img, v); c->pos++; }
static void me16(mkasm_t *c, uint16_t v) {
    me8(c, (uint8_t)(v >> 8));
    me8(c, (uint8_t)v);
}
static int msym_find(const mkasm_t *c, const char *name) {
    for (int i = 0; i < c->nsyms; i++)
        if (strcmp(c->syms[i].name, name) == 0) return i;
    return -1;
}
static void msym_define(mkasm_t *c, const char *name, int64_t value, int line) {
    int i = msym_find(c, name);
    if (i >= 0) {
        mk_err(c, line, "symbol '%s' is already defined (line %d)", name, c->syms[i].line);
        return;
    }
    if (c->nsyms == c->capsyms) {
        int nc = c->capsyms ? c->capsyms * 2 : 64;
        mksym_t *ns = (mksym_t *)realloc(c->syms, (size_t)nc * sizeof *ns);
        if (!ns) { mk_err(c, line, "out of memory"); return; }
        c->syms = ns; c->capsyms = nc;
    }
    mksym_t *s = &c->syms[c->nsyms++];
    snprintf(s->name, sizeof s->name, "%s", name);
    s->value = value; s->line = line;
}

typedef struct {
    int64_t val;
    bool has_sym, has_sym2;
    bool had_sym; // 既に値の決まった記号を参照した式（PC 相対の判定に使う）
    char sym[MK_NAME_MAX], sym2[MK_NAME_MAX];
    int64_t add;
} mval_t;

static mval_t mv_const(int64_t v) { mval_t z; memset(&z, 0, sizeof z); z.val = v; return z; }
static mval_t mv_sym(const char *s) {
    mval_t z; memset(&z, 0, sizeof z); z.has_sym = true; z.had_sym = true;
    snprintf(z.sym, sizeof z.sym, "%s", s); return z;
}

static void mfix_add(mkasm_t *c, int width, uint32_t off, int64_t min, int64_t max,
                     bool relative, uint32_t rel_base, bool no_zero,
                     const mval_t *v, int line) {
    if (c->nfix == c->capfix) {
        int nc = c->capfix ? c->capfix * 2 : 64;
        mkfix_t *nf = (mkfix_t *)realloc(c->fixes, (size_t)nc * sizeof *nf);
        if (!nf) { mk_err(c, line, "out of memory"); return; }
        c->fixes = nf; c->capfix = nc;
    }
    mkfix_t *f = &c->fixes[c->nfix++];
    memset(f, 0, sizeof *f);
    f->width = width; f->off = off; f->min = min; f->max = max;
    f->relative = relative; f->rel_base = rel_base; f->no_zero = no_zero;
    f->has_sym = v->has_sym; f->has_sym2 = v->has_sym2;
    snprintf(f->sym, sizeof f->sym, "%s", v->sym);
    snprintf(f->sym2, sizeof f->sym2, "%s", v->sym2);
    f->add = v->add; f->line = line;
}

typedef struct { mkasm_t *c; const char *p; int line; uint32_t cur; } mxp_t;
static mval_t mx_expr(mxp_t *x);
static void mx_skip(mxp_t *x) { while (*x->p && isspace((unsigned char)*x->p)) x->p++; }
static mval_t mx_primary(mxp_t *x) {
    mx_skip(x);
    char ch = *x->p;
    if (ch == '(') {
        x->p++;
        mval_t v = mx_expr(x);
        mx_skip(x);
        if (*x->p != ')') { mk_err(x->c, x->line, "missing ')' in expression"); return mv_const(0); }
        x->p++;
        return v;
    }
    if (ch == '$') {
        if (isxdigit((unsigned char)x->p[1])) {
            x->p++;
            uint64_t v = 0;
            while (isxdigit((unsigned char)*x->p)) {
                int d = isdigit((unsigned char)*x->p) ? *x->p - '0' : (tolower((unsigned char)*x->p) - 'a' + 10);
                v = (v << 4) | (uint64_t)d; x->p++;
            }
            return mv_const((int64_t)v);
        }
        x->p++;
        {
            mval_t z = mv_const((int64_t)x->cur);
            z.had_sym = true; // 現在地は PC 相対の目標値として扱う
            return z;
        }
    }
    if (ch == '*') {
        x->p++;
        {
            mval_t z = mv_const((int64_t)x->cur);
            z.had_sym = true;
            return z;
        }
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
        if (*x->p != '\'') { mk_err(x->c, x->line, "bad character literal"); return mv_const(0); }
        x->p++;
        return mv_const(v);
    }
    if (isdigit((unsigned char)ch)) {
        const char *s = x->p;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            x->p += 2;
            char *end = NULL;
            uint64_t v = strtoull(x->p, &end, 16);
            if (end == x->p) { mk_err(x->c, x->line, "bad hex number"); return mv_const(0); }
            x->p = end; return mv_const((int64_t)v);
        }
        if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
            x->p += 2;
            uint64_t v = 0; int n = 0;
            while (*x->p == '0' || *x->p == '1') { v = (v << 1) | (uint64_t)(*x->p++ - '0'); n++; }
            if (!n) { mk_err(x->c, x->line, "bad binary number"); return mv_const(0); }
            return mv_const((int64_t)v);
        }
        if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
            x->p += 2;
            char *end = NULL;
            uint64_t v = strtoull(x->p, &end, 8);
            if (end == x->p) { mk_err(x->c, x->line, "bad octal number"); return mv_const(0); }
            x->p = end; return mv_const((int64_t)v);
        }
        const char *st = x->p;
        while (isalnum((unsigned char)*x->p) || *x->p == '_') x->p++;
        size_t l = (size_t)(x->p - st);
        char tok[80];
        if (l >= sizeof tok) { mk_err(x->c, x->line, "number is too long"); return mv_const(0); }
        memcpy(tok, st, l); tok[l] = 0;
        char last = tok[l - 1];
        if ((last == 'h' || last == 'H') && l > 1) {
            for (size_t i = 0; i + 1 < l; i++)
                if (!isxdigit((unsigned char)tok[i])) { mk_err(x->c, x->line, "bad hex number '%s'", tok); return mv_const(0); }
            tok[l - 1] = 0;
            return mv_const((int64_t)strtoull(tok, NULL, 16));
        }
        if ((last == 'b' || last == 'B') && l > 1) {
            bool ok = true;
            for (size_t i = 0; i + 1 < l; i++) if (tok[i] != '0' && tok[i] != '1') ok = false;
            if (ok) { tok[l - 1] = 0; return mv_const((int64_t)strtoull(tok, NULL, 2)); }
        }
        char *end = NULL;
        uint64_t v = strtoull(tok, &end, 10);
        if (!end || *end) { mk_err(x->c, x->line, "bad number '%s'", tok); return mv_const(0); }
        return mv_const((int64_t)v);
    }
    if (ch == '@' && isdigit((unsigned char)x->p[1])) {
        x->p++;
        uint64_t v = 0;
        while (*x->p >= '0' && *x->p <= '7') { v = (v << 3) | (uint64_t)(*x->p++ - '0'); }
        return mv_const((int64_t)v);
    }
    if (ch == '%' && (x->p[1] == '0' || x->p[1] == '1')) {
        x->p++;
        uint64_t v = 0;
        while (*x->p == '0' || *x->p == '1') { v = (v << 1) | (uint64_t)(*x->p++ - '0'); }
        return mv_const((int64_t)v);
    }
    if (mk_id_start((unsigned char)ch)) {
        const char *st = x->p;
        while (mk_id_char((unsigned char)*x->p)) x->p++;
        char nm[MK_NAME_MAX];
        size_t l = (size_t)(x->p - st);
        if (l >= sizeof nm) { mk_err(x->c, x->line, "symbol is too long"); return mv_const(0); }
        memcpy(nm, st, l); nm[l] = 0;
        if (strcmp(nm, ".") == 0) {
            mval_t z = mv_const((int64_t)x->cur);
            z.had_sym = true;
            return z;
        }
        int si = msym_find(x->c, nm);
        if (si >= 0) {
            mval_t z = mv_const(x->c->syms[si].value);
            z.had_sym = true;
            return z;
        }
        return mv_sym(nm);
    }
    mk_err(x->c, x->line, "expected expression");
    return mv_const(0);
}
static mval_t mx_bin(mxp_t *x, mval_t a, mval_t b, char op) {
    bool had = a.had_sym || b.had_sym;
    if (!a.has_sym && !b.has_sym) {
        int64_t av = a.val, bv = b.val;
        mval_t r = mv_const(0);
        switch (op) {
        case '+': r = mv_const(av + bv); break;
        case '-': r = mv_const(av - bv); break;
        case '*': r = mv_const(av * bv); break;
        case '/':
            if (!bv) { mk_err(x->c, x->line, "division by zero"); return mv_const(0); }
            r = mv_const(av / bv); break;
        case '%':
            if (!bv) { mk_err(x->c, x->line, "division by zero"); return mv_const(0); }
            r = mv_const(av % bv); break;
        case '&': r = mv_const(av & bv); break;
        case '|': r = mv_const(av | bv); break;
        case '^': r = mv_const(av ^ bv); break;
        default: {
            int sh = (int)bv;
            if (sh < 0 || sh > 63) { mk_err(x->c, x->line, "shift out of range"); return mv_const(0); }
            r = mv_const(op == '<' ? (int64_t)((uint64_t)av << sh) : (int64_t)((uint64_t)av >> sh));
            break;
        }
        }
        r.had_sym = had;
        return r;
    }
    if (op == '+' && a.has_sym && !b.has_sym) { a.add += b.val; a.had_sym = true; return a; }
    if (op == '+' && !a.has_sym && b.has_sym) { b.add += a.val; b.had_sym = true; return b; }
    if (op == '-' && a.has_sym && !b.has_sym) { a.add -= b.val; a.had_sym = true; return a; }
    if (op == '-' && a.has_sym && !a.has_sym2 && b.has_sym && !b.has_sym2) {
        a.has_sym2 = true;
        snprintf(a.sym2, sizeof a.sym2, "%s", b.sym);
        a.add -= b.add;
        a.had_sym = true;
        return a;
    }
    mk_err(x->c, x->line, "expression with symbols is not supported");
    return mv_const(0);
}
static mval_t mx_unary(mxp_t *x) {
    mx_skip(x);
    char ch = *x->p;
    if (ch == '+' || ch == '-' || ch == '~') {
        x->p++;
        mval_t v = mx_unary(x);
        if (v.has_sym) { mk_err(x->c, x->line, "unary operator on a symbol is not supported"); return mv_const(0); }
        if (ch == '-') v.val = -v.val;
        else if (ch == '~') v.val = ~v.val;
        return v;
    }
    return mx_primary(x);
}
static mval_t mx_mul(mxp_t *x) {
    mval_t a = mx_unary(x);
    for (;;) {
        mx_skip(x);
        char op = *x->p;
        if (op != '*' && op != '/' && op != '%') break;
        x->p++;
        mval_t b = mx_unary(x);
        a = mx_bin(x, a, b, op);
    }
    return a;
}
static mval_t mx_add(mxp_t *x) {
    mval_t a = mx_mul(x);
    for (;;) {
        mx_skip(x);
        char op = *x->p;
        if (op != '+' && op != '-') break;
        x->p++;
        mval_t b = mx_mul(x);
        a = mx_bin(x, a, b, op);
    }
    return a;
}
static mval_t mx_shift(mxp_t *x) {
    mval_t a = mx_add(x);
    for (;;) {
        mx_skip(x);
        if (x->p[0] == '<' && x->p[1] == '<') { x->p += 2; mval_t b = mx_add(x); a = mx_bin(x, a, b, '<'); }
        else if (x->p[0] == '>' && x->p[1] == '>') { x->p += 2; mval_t b = mx_add(x); a = mx_bin(x, a, b, '>'); }
        else break;
    }
    return a;
}
static mval_t mx_and(mxp_t *x) {
    mval_t a = mx_shift(x);
    for (;;) {
        mx_skip(x);
        if (*x->p != '&' || x->p[1] == '&') break;
        x->p++; mval_t b = mx_shift(x); a = mx_bin(x, a, b, '&');
    }
    return a;
}
static mval_t mx_xor(mxp_t *x) {
    mval_t a = mx_and(x);
    for (;;) {
        mx_skip(x);
        if (*x->p != '^') break;
        x->p++; mval_t b = mx_and(x); a = mx_bin(x, a, b, '^');
    }
    return a;
}
static mval_t mx_expr(mxp_t *x) {
    mval_t a = mx_xor(x);
    for (;;) {
        mx_skip(x);
        if (*x->p != '|' || x->p[1] == '|') break;
        x->p++; mval_t b = mx_xor(x); a = mx_bin(x, a, b, '|');
    }
    return a;
}
static mval_t parse_expr(mkasm_t *c, const char *s, int line, uint32_t cur) {
    mxp_t x;
    x.c = c; x.p = s; x.line = line; x.cur = cur;
    mval_t v = mx_expr(&x);
    mx_skip(&x);
    if (*x.p) mk_err(c, line, "unexpected '%s' in expression", x.p);
    return v;
}
static bool eval_const(mkasm_t *c, const char *s, int line, uint32_t cur, int64_t *out) {
    mval_t v = parse_expr(c, s, line, cur);
    if (c->has_error) return false;
    if (v.has_sym || v.has_sym2) { mk_err(c, line, "undefined symbol '%s' (must be a constant expression)", v.sym); return false; }
    *out = v.val;
    return true;
}

static void emit_bytes_be(mkasm_t *c, int width, uint64_t uv) {
    for (int i = width - 1; i >= 0; i--) me8(c, (uint8_t)(uv >> (i * 8)));
}
static void emit_value(mkasm_t *c, int width, const char *expr, int64_t min, int64_t max,
                       int line) {
    if (c->has_error) return;
    mval_t v = parse_expr(c, expr, line, c->cur_addr);
    if (c->has_error) return;
    if (!v.has_sym && !v.has_sym2) {
        if (v.val < min || v.val > max) {
            mk_err(c, line, "%d-byte value %lld is out of range", width, (long long)v.val);
            return;
        }
        emit_bytes_be(c, width, (uint64_t)v.val);
        return;
    }
    uint32_t off = c->img.len;
    for (int i = 0; i < width; i++) me8(c, 0);
    mfix_add(c, width, off, min, max, false, 0, false, &v, line);
}
// 分岐・DBcc などの目標番地つき相対値（式は常に目標番地として扱う）。
static void emit_target_rel(mkasm_t *c, int width, const char *expr, int64_t min, int64_t max,
                            uint32_t rel_base, bool no_zero, int line) {
    if (c->has_error) return;
    mval_t v = parse_expr(c, expr, line, c->cur_addr);
    if (c->has_error) return;
    if (v.has_sym || v.has_sym2) {
        uint32_t off = c->img.len;
        for (int i = 0; i < width; i++) me8(c, 0);
        mfix_add(c, width, off, min, max, true, rel_base, no_zero, &v, line);
        return;
    }
    int64_t diff = v.val - (int64_t)rel_base;
    if (diff < min || diff > max) {
        mk_err(c, line, "relative target is out of range (%lld bytes)", (long long)diff);
        return;
    }
    if (no_zero && diff == 0) {
        mk_err(c, line, "short branch displacement 0 cannot be encoded");
        return;
    }
    emit_bytes_be(c, width, (uint64_t)diff);
}
// PC 相対 EA の変位。記号・現在地を含む式は目標番地、定数だけなら変位そのもの。
static void emit_pc_disp(mkasm_t *c, int width, const char *expr, int64_t min, int64_t max,
                         uint32_t rel_base, int line) {
    if (c->has_error) return;
    mval_t v = parse_expr(c, expr, line, c->cur_addr);
    if (c->has_error) return;
    if (v.has_sym || v.has_sym2) {
        uint32_t off = c->img.len;
        for (int i = 0; i < width; i++) me8(c, 0);
        mfix_add(c, width, off, min, max, true, rel_base, false, &v, line);
        return;
    }
    int64_t val = v.val;
    if (v.had_sym) val -= (int64_t)rel_base;
    if (val < min || val > max) {
        mk_err(c, line, "PC-relative displacement %lld is out of range", (long long)val);
        return;
    }
    emit_bytes_be(c, width, (uint64_t)val);
}

// ---- オペランド ----
#define MK_EXPR_MAX 512

typedef enum {
    MO_NONE = 0,
    MO_DREG, MO_AREG,
    MO_IND,       // (An)
    MO_POSTINC,   // (An)+
    MO_PREDEC,    // -(An)
    MO_D16AN,     // (d16,An) / d16(An)
    MO_IDXAN,     // (d8,An,Xn) / d8(An,Xn)
    MO_ABSW,      // (xxx).W
    MO_ABSL,      // (xxx).L / 裸の式
    MO_PCREL16,   // (d16,PC) / d16(PC)
    MO_PCREL8X,   // (d8,PC,Xn) / d8(PC,Xn)
    MO_IMM,       // #expr
    MO_SR, MO_CCR, MO_USP,
    MO_REGLIST
} mop_kind_t;

typedef struct {
    mop_kind_t kind;
    int mode, reg; // 68000 の EA 符号 (mode/reg)
    int reg_num;   // D/A レジスタ番号
    char expr[MK_EXPR_MAX];
    bool has_index;
    bool idx_is_a;
    int idx_reg, idx_l; // idx_l: 0 = .W, 1 = .L
    uint16_t mask;      // MO_REGLIST
} mop_t;

static bool mo_is_dreg(const mop_t *o) { return o->kind == MO_DREG; }
static bool mo_is_areg(const mop_t *o) { return o->kind == MO_AREG; }
static int mo_ea_bits(const mop_t *o) { return (o->mode << 3) | (o->reg & 7); }
static int mk_reg_lookup(const char *s, bool allow_pc) {
    // 返り値: 0..7 = Dn、8..15 = An（sp は A7）、16 = PC、-1 = レジスタでない
    char b[16];
    size_t n = strlen(s);
    if (n && s[0] == '%') { s++; n--; }
    while (n && isspace((unsigned char)s[0])) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    if (n == 0 || n >= sizeof b) return -1;
    for (size_t i = 0; i < n; i++) b[i] = (char)tolower((unsigned char)s[i]);
    b[n] = 0;
    if (allow_pc && strcmp(b, "pc") == 0) return 16;
    if (strcmp(b, "sp") == 0) return 8 + 7;
    if (n == 2 && (b[0] == 'd' || b[0] == 'a') && b[1] >= '0' && b[1] <= '7')
        return (b[0] == 'd' ? 0 : 8) + (b[1] - '0');
    return -1;
}

static void mo_set_reg(mop_t *o, int r) {
    memset(o, 0, sizeof *o);
    if (r < 8) { o->kind = MO_DREG; o->mode = 0; o->reg = r; o->reg_num = r; }
    else { o->kind = MO_AREG; o->mode = 1; o->reg = r - 8; o->reg_num = r - 8; }
}

// 括弧の対応を調べる（open_idx は '(' の位置）。閉じ位置を返す。
static size_t mk_match_paren(const char *s, size_t open_idx) {
    int depth = 0; char q = 0;
    for (size_t i = open_idx; s[i]; i++) {
        char ch = s[i];
        if (q) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) q = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') { q = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') {
            depth--;
            if (depth == 0) return i;
            if (depth < 0) return (size_t)-1;
        }
    }
    return (size_t)-1;
}

// トップレベルのカンマで分割する（括弧の中・引用符の中は切らない）。
// 空の区間も残す（(,a0) のため）。false は括弧が対応しない等。
static bool mk_split_top(char *s, char **out, int max, int *n_out) {
    int n = 0, depth = 0; char q = 0;
    char *start = s;
    char *p = s;
    for (;;) {
        char ch = *p;
        if (q) {
            if (ch == '\\' && p[1]) { p += 2; continue; }
            if (ch == q) q = 0;
            else if (!ch) return false;
            p++;
            continue;
        }
        if (ch == '"' || ch == '\'') { q = ch; p++; continue; }
        if (ch == '(') { depth++; p++; continue; }
        if (ch == ')') {
            if (depth == 0) return false;
            depth--; p++; continue;
        }
        if ((ch == ',' && depth == 0) || ch == '\0') {
            if (ch == '\0' && depth != 0) return false;
            char *seg = start;
            while (seg < p && isspace((unsigned char)*seg)) seg++;
            char *e = p;
            while (e > seg && isspace((unsigned char)e[-1])) e--;
            if (e < p) *e = 0;
            if (ch == ',') *p = 0;
            if (n >= max) return false;
            out[n++] = seg;
            if (ch == '\0') break;
            start = p + 1;
            p++;
            continue;
        }
        p++;
    }
    *n_out = n;
    return true;
}

static bool mk_parse_index(mkasm_t *c, const char *s, int line, mop_t *o) {
    char buf[128];
    if (strlen(s) >= sizeof buf) { mk_err(c, line, "index register is too long"); return false; }
    snprintf(buf, sizeof buf, "%s", s);
    char *t = mk_trim(buf);
    bool lng = false;
    char *dot = strrchr(t, '.');
    if (dot) {
        char *sfx = mk_trim(dot + 1);
        if (mk_ci_eq(sfx, "w") || mk_ci_eq(sfx, "W")) lng = false;
        else if (mk_ci_eq(sfx, "l") || mk_ci_eq(sfx, "L")) lng = true;
        else { mk_err(c, line, "bad index register size '.%s' (use .w or .l)", sfx); return false; }
        *dot = 0;
        t = mk_trim(t);
    }
    int r = mk_reg_lookup(t, false);
    if (r < 0) { mk_err(c, line, "bad index register '%s'", s); return false; }
    o->has_index = true;
    o->idx_is_a = r >= 8;
    o->idx_reg = r >= 8 ? r - 8 : r;
    o->idx_l = lng ? 1 : 0;
    return true;
}

static bool mk_is_pc_token(const char *s) {
    char buf[32];
    if (strlen(s) >= sizeof buf) return false;
    snprintf(buf, sizeof buf, "%s", s);
    char *t = mk_trim(buf);
    if (*t == '%') t++;
    return mk_ci_eq(t, "PC");
}
static bool mk_is_reg_token(const char *s, int *r_out) {
    char buf[64];
    if (strlen(s) >= sizeof buf) return false;
    snprintf(buf, sizeof buf, "%s", s);
    char *t = mk_trim(buf);
    int r = mk_reg_lookup(t, false);
    if (r < 0) return false;
    if (r_out) *r_out = r;
    return true;
}

static bool mk_parse_reglist(mkasm_t *c, const char *s, int line, mop_t *o) {
    char buf[512];
    if (strlen(s) >= sizeof buf) { mk_err(c, line, "register list is too long"); return false; }
    snprintf(buf, sizeof buf, "%s", s);
    uint16_t mask = 0;
    char *p = buf;
    while (*p) {
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        char *item = mk_trim(p);
        if (!*item) { mk_err(c, line, "empty register list item"); return false; }
        char *dash = strchr(item, '-');
        if (dash) {
            *dash = 0;
            char *a = mk_trim(item), *b = mk_trim(dash + 1);
            int ra = -1, rb = -1;
            if (!mk_is_reg_token(a, &ra) || !mk_is_reg_token(b, &rb)) {
                mk_err(c, line, "bad register range '%s'", item); return false;
            }
            if ((ra < 8) != (rb < 8)) { mk_err(c, line, "register range mixes D and A"); return false; }
            int ia = ra < 8 ? ra : ra - 8;
            int ib = rb < 8 ? rb : rb - 8;
            if (ia > ib) { mk_err(c, line, "register range is reversed"); return false; }
            for (int r = ia; r <= ib; r++) {
                int bit = (ra < 8) ? r : (8 + r);
                mask |= (uint16_t)(1u << bit);
            }
        } else {
            int r = -1;
            if (!mk_is_reg_token(item, &r)) { mk_err(c, line, "bad register '%s'", item); return false; }
            mask |= (uint16_t)(1u << r);
        }
        if (!slash) break;
        p = slash + 1;
        if (!*p) { mk_err(c, line, "empty register list item"); return false; }
    }
    memset(o, 0, sizeof *o);
    o->kind = MO_REGLIST;
    o->mask = mask;
    return true;
}

// 括弧内の1区間（カンマ区切り）を解析する。prefix は d16/d8 の式。
static bool mk_parse_ea_inside(mkasm_t *c, char *inside, const char *prefix, int line, mop_t *o) {
    char *parts[8]; int n = 0;
    if (!mk_split_top(inside, parts, 8, &n) || n == 0) {
        mk_err(c, line, "bad addressing mode"); return false;
    }
    for (int i = 0; i < n; i++) parts[i] = mk_trim(parts[i]);
    if (n == 1) {
        int r = -1;
        if (mk_is_reg_token(parts[0], &r)) {
            if (r >= 8) {
                if (prefix) {
                    memset(o, 0, sizeof *o); o->kind = MO_D16AN; o->mode = 5; o->reg = r - 8; o->reg_num = r - 8;
                    snprintf(o->expr, sizeof o->expr, "%s", *prefix ? prefix : "0");
                    return true;
                }
                memset(o, 0, sizeof *o); o->kind = MO_IND; o->mode = 2; o->reg = r - 8; o->reg_num = r - 8;
                return true;
            }
        }
        if (mk_is_pc_token(parts[0]) && prefix) {
            memset(o, 0, sizeof *o); o->kind = MO_PCREL16; o->mode = 7; o->reg = 2;
            snprintf(o->expr, sizeof o->expr, "%s", *prefix ? prefix : "0");
            return true;
        }
        if (prefix) {
            mk_err(c, line, "bad addressing mode '(%.60s)'", inside); return false;
        }
        // 括弧で囲んだだけの絶対番地（(expr)）は絶対ロングとして扱う
        memset(o, 0, sizeof *o); o->kind = MO_ABSL; o->mode = 7; o->reg = 1;
        snprintf(o->expr, sizeof o->expr, "%s", parts[0]);
        return true;
    }
    if (n == 2) {
        int r0 = -1, r1 = -1;
        bool reg0 = mk_is_reg_token(parts[0], &r0);
        bool reg1 = mk_is_reg_token(parts[1], &r1);
        // (disp,An) / (disp,PC)
        if (reg1 && r1 >= 8 && !prefix) {
            memset(o, 0, sizeof *o); o->kind = MO_D16AN; o->mode = 5; o->reg = r1 - 8; o->reg_num = r1 - 8;
            snprintf(o->expr, sizeof o->expr, "%s", parts[0]);
            return true;
        }
        if (mk_is_pc_token(parts[1]) && !prefix) {
            memset(o, 0, sizeof *o); o->kind = MO_PCREL16; o->mode = 7; o->reg = 2;
            snprintf(o->expr, sizeof o->expr, "%s", parts[0]);
            return true;
        }
        // (An,Xn) / (PC,Xn)（変位なし）または (disp,An,Xn) の変位省略
        bool first_base = (reg0 && r0 >= 8) || mk_is_pc_token(parts[0]);
        if (!prefix && first_base) {
            mop_t tmp;
            memset(&tmp, 0, sizeof tmp);
            if (!mk_parse_index(c, parts[1], line, &tmp)) return false;
            memset(o, 0, sizeof *o);
            bool is_pc = mk_is_pc_token(parts[0]);
            o->kind = is_pc ? MO_PCREL8X : MO_IDXAN;
            o->mode = is_pc ? 7 : 6;
            o->reg = is_pc ? 3 : (r0 - 8);
            if (!is_pc) o->reg_num = r0 - 8;
            o->has_index = true; o->idx_is_a = tmp.idx_is_a; o->idx_reg = tmp.idx_reg; o->idx_l = tmp.idx_l;
            snprintf(o->expr, sizeof o->expr, "0");
            return true;
        }
        // prefix(An,Xn) / prefix(PC,Xn)
        if (prefix && reg0 && r0 >= 8) {
            mop_t tmp;
            if (!mk_parse_index(c, parts[1], line, &tmp)) return false;
            memset(o, 0, sizeof *o); o->kind = MO_IDXAN; o->mode = 6; o->reg = r0 - 8; o->reg_num = r0 - 8;
            o->has_index = true; o->idx_is_a = tmp.idx_is_a; o->idx_reg = tmp.idx_reg; o->idx_l = tmp.idx_l;
            snprintf(o->expr, sizeof o->expr, "%s", *prefix ? prefix : "0");
            return true;
        }
        if (prefix && mk_is_pc_token(parts[0])) {
            mop_t tmp;
            if (!mk_parse_index(c, parts[1], line, &tmp)) return false;
            memset(o, 0, sizeof *o); o->kind = MO_PCREL8X; o->mode = 7; o->reg = 3;
            o->has_index = true; o->idx_is_a = tmp.idx_is_a; o->idx_reg = tmp.idx_reg; o->idx_l = tmp.idx_l;
            snprintf(o->expr, sizeof o->expr, "%s", *prefix ? prefix : "0");
            return true;
        }
        mk_err(c, line, "bad addressing mode '(%.60s)'", inside); return false;
    }
    if (n == 3) {
        if (prefix) { mk_err(c, line, "bad addressing mode '(%.60s)'", inside); return false; }
        int r1 = -1;
        bool reg1 = mk_is_reg_token(parts[1], &r1);
        mop_t tmp;
        if (!mk_parse_index(c, parts[2], line, &tmp)) return false;
        if (reg1 && r1 >= 8) {
            memset(o, 0, sizeof *o); o->kind = MO_IDXAN; o->mode = 6; o->reg = r1 - 8; o->reg_num = r1 - 8;
            o->has_index = true; o->idx_is_a = tmp.idx_is_a; o->idx_reg = tmp.idx_reg; o->idx_l = tmp.idx_l;
            snprintf(o->expr, sizeof o->expr, "%s", *parts[0] ? parts[0] : "0");
            return true;
        }
        if (mk_is_pc_token(parts[1])) {
            memset(o, 0, sizeof *o); o->kind = MO_PCREL8X; o->mode = 7; o->reg = 3;
            o->has_index = true; o->idx_is_a = tmp.idx_is_a; o->idx_reg = tmp.idx_reg; o->idx_l = tmp.idx_l;
            snprintf(o->expr, sizeof o->expr, "%s", *parts[0] ? parts[0] : "0");
            return true;
        }
        mk_err(c, line, "bad addressing mode '(%.60s)'", inside); return false;
    }
    mk_err(c, line, "too many parts in addressing mode '(%.60s)'", inside);
    return false;
}

static bool mk_parse_operand(mkasm_t *c, const char *raw, int line, mop_t *o) {
    memset(o, 0, sizeof *o);
    char buf[1024];
    if (strlen(raw) >= sizeof buf) { mk_err(c, line, "operand is too long"); return false; }
    snprintf(buf, sizeof buf, "%s", raw);
    char *s = mk_trim(buf);
    if (!*s) { o->kind = MO_NONE; return true; }
    {
        char *sp = s;
        if (*sp == '%') sp++;
        if (mk_ci_eq(sp, "SR")) { o->kind = MO_SR; return true; }
        if (mk_ci_eq(sp, "CCR")) { o->kind = MO_CCR; return true; }
        if (mk_ci_eq(sp, "USP")) { o->kind = MO_USP; return true; }
    }
    int r = mk_reg_lookup(s, false);
    if (r >= 0) { mo_set_reg(o, r); return true; }
    if (*s == '#') {
        char *ex = mk_trim(s + 1);
        if (!*ex) { mk_err(c, line, "missing immediate value"); return false; }
        o->kind = MO_IMM; o->mode = 7; o->reg = 4;
        if (strlen(ex) >= sizeof o->expr) { mk_err(c, line, "immediate expression is too long"); return false; }
        snprintf(o->expr, sizeof o->expr, "%s", ex);
        return true;
    }
    // -(An)
    if (*s == '-' ) {
        char *t = mk_trim(s + 1);
        if (*t == '(') {
            size_t cl = mk_match_paren(t, 0);
            char *rest = (cl != (size_t)-1) ? mk_trim(t + cl + 1) : (char *)"";
            if (cl != (size_t)-1 && !*rest) {
                char in[128];
                if (cl - 1 < sizeof in) {
                    memcpy(in, t + 1, cl - 1); in[cl - 1] = 0;
                    int an = -1;
                    if (mk_is_reg_token(mk_trim(in), &an) && an >= 8) {
                        o->kind = MO_PREDEC; o->mode = 4; o->reg = an - 8; o->reg_num = an - 8;
                        return true;
                    }
                }
            }
        }
    }
    // 先頭が '(' の形
    if (*s == '(') {
        size_t cl = mk_match_paren(s, 0);
        if (cl == (size_t)-1) { mk_err(c, line, "unbalanced '(' in operand"); return false; }
        char *rest = mk_trim(s + cl + 1);
        char inside[512];
        if (cl - 1 >= sizeof inside) { mk_err(c, line, "operand is too long"); return false; }
        memcpy(inside, s + 1, cl - 1); inside[cl - 1] = 0;
        if (*rest == '+' && !*mk_trim(rest + 1)) {
            int an = -1;
            if (mk_is_reg_token(mk_trim(inside), &an) && an >= 8) {
                o->kind = MO_POSTINC; o->mode = 3; o->reg = an - 8; o->reg_num = an - 8;
                return true;
            }
            mk_err(c, line, "postincrement needs an address register"); return false;
        }
        if (mk_ci_eq(rest, ".w") || mk_ci_eq(rest, ".W")) {
            o->kind = MO_ABSW; o->mode = 7; o->reg = 0;
            char *ex = mk_trim(inside);
            if (!*ex) { mk_err(c, line, "missing absolute address"); return false; }
            if (strlen(ex) >= sizeof o->expr) { mk_err(c, line, "operand is too long"); return false; }
            snprintf(o->expr, sizeof o->expr, "%s", ex);
            return true;
        }
        if (mk_ci_eq(rest, ".l") || mk_ci_eq(rest, ".L")) {
            o->kind = MO_ABSL; o->mode = 7; o->reg = 1;
            char *ex = mk_trim(inside);
            if (!*ex) { mk_err(c, line, "missing absolute address"); return false; }
            if (strlen(ex) >= sizeof o->expr) { mk_err(c, line, "operand is too long"); return false; }
            snprintf(o->expr, sizeof o->expr, "%s", ex);
            return true;
        }
        if (!*rest) return mk_parse_ea_inside(c, inside, NULL, line, o);
        mk_err(c, line, "bad trailing text after ')' in operand"); return false;
    }
    // prefix(inside) の GNU 風の形（4(a0), label(pc), label(a0,d0.w) 等）
    int depth = 0; char q = 0;
    char *open = NULL;
    for (char *p = s; *p; p++) {
        char ch = *p;
        if (q) { if (ch == '\\' && p[1]) { p++; continue; } if (ch == q) q = 0; continue; }
        if (ch == '"' || ch == '\'') { q = ch; continue; }
        if (ch == '(') { if (depth == 0) { open = p; break; } depth++; }
        else if (ch == ')') depth--;
    }
    if (open) {
        size_t cl = mk_match_paren(s, (size_t)(open - s));
        if (cl != (size_t)-1) {
            char *rest = mk_trim(s + cl + 1);
            if (!*rest && open > s) {
                *open = 0;
                char *prefix = mk_trim(s);
                char inside[512];
                size_t il = cl - (size_t)(open - s) - 1;
                if (!*prefix || il >= sizeof inside) { mk_err(c, line, "bad addressing mode"); return false; }
                memcpy(inside, open + 1, il); inside[il] = 0;
                return mk_parse_ea_inside(c, inside, prefix, line, o);
            }
        }
    }
    // 裸の式（絶対ロング）。末尾の .w/.l は絶対ショート/ロングの指定。
    size_t l = strlen(s);
    if (l > 2 && s[l - 2] == '.' && (s[l - 1] == 'w' || s[l - 1] == 'W' ||
                                      s[l - 1] == 'l' || s[l - 1] == 'L')) {
        bool w = (s[l - 1] == 'w' || s[l - 1] == 'W');
        s[l - 2] = 0;
        char *ex = mk_trim(s);
        if (*ex) {
            o->kind = w ? MO_ABSW : MO_ABSL;
            o->mode = 7; o->reg = w ? 0 : 1;
            if (strlen(ex) >= sizeof o->expr) { mk_err(c, line, "operand is too long"); return false; }
            snprintf(o->expr, sizeof o->expr, "%s", ex);
            return true;
        }
    }
    o->kind = MO_ABSL; o->mode = 7; o->reg = 1;
    if (strlen(s) >= sizeof o->expr) { mk_err(c, line, "operand is too long"); return false; }
    snprintf(o->expr, sizeof o->expr, "%s", s);
    return true;
}

static uint16_t mk_index_bits(const mop_t *o) {
    return (uint16_t)((o->idx_is_a ? 0x8000u : 0u) |
                      ((uint16_t)(o->idx_reg & 7) << 12) |
                      (o->idx_l ? 0x0800u : 0u));
}

// EA の拡張語（即値・変位・絶対番地・index 語）を出力する。size: 0=B,1=W,2=L
static void mk_emit_ea_ext(mkasm_t *c, const mop_t *o, int size, int line) {
    if (c->has_error) return;
    switch (o->kind) {
    case MO_DREG: case MO_AREG: case MO_IND: case MO_POSTINC: case MO_PREDEC:
    case MO_SR: case MO_CCR: case MO_USP: case MO_NONE: case MO_REGLIST:
        return;
    case MO_D16AN:
        emit_value(c, 2, o->expr, -32768, 32767, line);
        return;
    case MO_IDXAN: {
        uint16_t hi = mk_index_bits(o);
        mval_t v = parse_expr(c, o->expr, line, c->cur_addr);
        if (c->has_error) return;
        uint32_t base_off = c->img.len;
        me8(c, (uint8_t)(hi >> 8));
        me8(c, 0);
        if (v.has_sym || v.has_sym2) {
            mfix_add(c, 1, base_off + 1, -128, 127, false, 0, false, &v, line);
        } else {
            if (v.val < -128 || v.val > 127) {
                mk_err(c, line, "8-bit displacement %lld is out of range", (long long)v.val);
                return;
            }
            c->img.data[base_off + 1] = (uint8_t)v.val;
        }
        return;
    }
    case MO_ABSW:
        emit_value(c, 2, o->expr, -32768, 65535, line);
        return;
    case MO_ABSL:
        emit_value(c, 4, o->expr, -(int64_t)0x80000000LL, (int64_t)0xFFFFFFFFLL, line);
        return;
    case MO_PCREL16: {
        uint32_t base = c->pos;
        emit_pc_disp(c, 2, o->expr, -32768, 32767, base, line);
        return;
    }
    case MO_PCREL8X: {
        uint32_t base = c->pos;
        uint16_t hi = mk_index_bits(o);
        mval_t v = parse_expr(c, o->expr, line, c->cur_addr);
        if (c->has_error) return;
        uint32_t off = c->img.len;
        me8(c, (uint8_t)(hi >> 8));
        me8(c, 0);
        if (v.has_sym || v.has_sym2) {
            mfix_add(c, 1, off + 1, -128, 127, true, base, false, &v, line);
        } else {
            int64_t d = v.val;
            if (v.had_sym) d -= (int64_t)base;
            if (d < -128 || d > 127) {
                mk_err(c, line, "PC-relative 8-bit displacement %lld is out of range", (long long)d);
                return;
            }
            c->img.data[off + 1] = (uint8_t)d;
        }
        return;
    }
    case MO_IMM:
        if (size == 0) emit_value(c, 2, o->expr, -128, 255, line);
        else if (size == 1) emit_value(c, 2, o->expr, -32768, 65535, line);
        else emit_value(c, 4, o->expr, -(int64_t)0x80000000LL, (int64_t)0xFFFFFFFFLL, line);
        return;
    }
}

static void mk_emit_imm_data(mkasm_t *c, int size, const char *expr, int line) {
    if (size == 0) emit_value(c, 2, expr, -128, 255, line);
    else if (size == 1) emit_value(c, 2, expr, -32768, 65535, line);
    else emit_value(c, 4, expr, -(int64_t)0x80000000LL, (int64_t)0xFFFFFFFFLL, line);
}


// ---- 68000 命令の組み立て ----
typedef struct {
    char base[32];
    int suffix; // -1 なし、0=.B、1=.W、2=.L、3=.S、-2=不正
} mk_mn_t;

static void mk_split_mnemonic(const char *mnem, mk_mn_t *m) {
    memset(m, 0, sizeof *m);
    const char *dot = strchr(mnem, '.');
    size_t bl = dot ? (size_t)(dot - mnem) : strlen(mnem);
    if (bl >= sizeof m->base) bl = sizeof m->base - 1;
    memcpy(m->base, mnem, bl);
    m->base[bl] = 0;
    m->suffix = -1;
    if (!dot) return;
    const char *s = dot + 1;
    if (mk_ci_eq(s, "B")) m->suffix = 0;
    else if (mk_ci_eq(s, "W")) m->suffix = 1;
    else if (mk_ci_eq(s, "L")) m->suffix = 2;
    else if (mk_ci_eq(s, "S")) m->suffix = 3;
    else m->suffix = -2;
}

static bool mk_bad_suffix(mkasm_t *c, const mk_mn_t *m, int line) {
    if (m->suffix != -2) return false;
    mk_err(c, line, "unknown size suffix for '%s'", m->base);
    return true;
}

static bool mk_check_size(mkasm_t *c, const mk_mn_t *m, int allowed_mask,
                          int default_size, int *out, int line) {
    if (mk_bad_suffix(c, m, line)) return false;
    if (m->suffix == 3) {
        mk_err(c, line, "size suffix .S is only for branch instructions");
        return false;
    }
    if (m->suffix == -1) { *out = default_size; return true; }
    if ((allowed_mask & (1 << m->suffix)) == 0) {
        static const char sc[3] = { 'B', 'W', 'L' };
        mk_err(c, line, "instruction '%s' does not support .%c", m->base,
               m->suffix >= 0 && m->suffix <= 2 ? sc[m->suffix] : '?');
        return false;
    }
    *out = m->suffix;
    return true;
}

static bool mk_check_no_suffix(mkasm_t *c, const mk_mn_t *m, int line) {
    if (mk_bad_suffix(c, m, line)) return false;
    if (m->suffix != -1) {
        mk_err(c, line, "instruction '%s' does not take a size suffix", m->base);
        return false;
    }
    return true;
}

static int mk_cond_code(const char *s) {
    if (!s || !*s) return -1;
    if (mk_ci_eq(s, "T") || mk_ci_eq(s, "TRUE")) return 0;
    if (mk_ci_eq(s, "F") || mk_ci_eq(s, "FALSE")) return 1;
    if (mk_ci_eq(s, "HI")) return 2;
    if (mk_ci_eq(s, "LS")) return 3;
    if (mk_ci_eq(s, "CC") || mk_ci_eq(s, "HS")) return 4;
    if (mk_ci_eq(s, "CS") || mk_ci_eq(s, "LO")) return 5;
    if (mk_ci_eq(s, "NE")) return 6;
    if (mk_ci_eq(s, "EQ")) return 7;
    if (mk_ci_eq(s, "VC")) return 8;
    if (mk_ci_eq(s, "VS")) return 9;
    if (mk_ci_eq(s, "PL")) return 10;
    if (mk_ci_eq(s, "MI")) return 11;
    if (mk_ci_eq(s, "GE")) return 12;
    if (mk_ci_eq(s, "LT")) return 13;
    if (mk_ci_eq(s, "GT")) return 14;
    if (mk_ci_eq(s, "LE")) return 15;
    return -1;
}

static int mk_get_raw_ops(mkasm_t *c, const char *rest, int line, char *buf,
                          size_t bufsz, char **raw, int max) {
    if (strlen(rest) >= bufsz) {
        mk_err(c, line, "operand line is too long");
        return -1;
    }
    snprintf(buf, bufsz, "%s", rest);
    char *s = mk_trim(buf);
    if (!*s) return 0;
    int n = 0;
    if (!mk_split_top(s, raw, max, &n)) {
        mk_err(c, line, "too many operands or unbalanced parentheses");
        return -1;
    }
    return n;
}

static bool mk_data_src(const mop_t *o, bool allow_an) {
    switch (o->kind) {
    case MO_DREG: case MO_IND: case MO_POSTINC: case MO_PREDEC:
    case MO_D16AN: case MO_IDXAN: case MO_ABSW: case MO_ABSL:
    case MO_PCREL16: case MO_PCREL8X: case MO_IMM:
        return true;
    case MO_AREG:
        return allow_an;
    default:
        return false;
    }
}

static bool mk_control_ea(const mop_t *o) {
    switch (o->kind) {
    case MO_IND: case MO_D16AN: case MO_IDXAN: case MO_ABSW: case MO_ABSL:
    case MO_PCREL16: case MO_PCREL8X:
        return true;
    default:
        return false;
    }
}

static bool mk_alterable_ea(const mop_t *o) {
    switch (o->kind) {
    case MO_DREG: case MO_IND: case MO_POSTINC: case MO_PREDEC:
    case MO_D16AN: case MO_IDXAN: case MO_ABSW: case MO_ABSL:
        return true;
    default:
        return false;
    }
}

static bool mk_mem_alterable(const mop_t *o) {
    switch (o->kind) {
    case MO_IND: case MO_POSTINC: case MO_PREDEC:
    case MO_D16AN: case MO_IDXAN: case MO_ABSW: case MO_ABSL:
        return true;
    default:
        return false;
    }
}

static bool mk_need_nops(mkasm_t *c, int nraw, int want, const char *mnem, int line) {
    if (nraw == want) return true;
    if (want == 0)
        mk_err(c, line, "%s takes no operands", mnem);
    else
        mk_err(c, line, "%s needs %d operand%s", mnem, want, want == 1 ? "" : "s");
    return false;
}

static void mk_emit_branch(mkasm_t *c, int cc, int is_short, const char *expr,
                           int line) {
    uint32_t inst = c->cur_addr;
    if (is_short) {
        mval_t v = parse_expr(c, expr, line, inst);
        if (c->has_error) return;
        uint16_t hi = (uint16_t)(0x6000u | ((uint16_t)(cc & 15) << 8));
        if (v.has_sym || v.has_sym2) {
            uint32_t off = c->img.len;
            me16(c, hi);
            mfix_add(c, 1, off + 1u, -128, 127, true, inst + 2u, true, &v, line);
            return;
        }
        int64_t diff = v.val - (int64_t)(inst + 2u);
        if (diff < -128 || diff > 127) {
            mk_err(c, line, "short branch target is out of range (%lld bytes)",
                   (long long)diff);
            return;
        }
        if (diff == 0) {
            mk_err(c, line, "short branch displacement 0 cannot be encoded");
            return;
        }
        me16(c, (uint16_t)(hi | ((uint8_t)diff & 0xFFu)));
        return;
    }
    me16(c, (uint16_t)(0x6000u | ((uint16_t)(cc & 15) << 8)));
    emit_target_rel(c, 2, expr, -32768, 32767, inst + 2u, false, line);
}

static void mk_encode_shift(mkasm_t *c, const mk_mn_t *m, int type, bool left,
                            char **raw, int nraw, int line) {
    int size = 1;
    if (nraw == 0 || nraw > 2) {
        mk_err(c, line, "bad operands for %s", m->base);
        return;
    }
    if (nraw == 2) {
        if (!mk_check_size(c, m, 7, 1, &size, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (!mo_is_dreg(&o1)) {
            mk_err(c, line, "%s destination must be a data register", m->base);
            return;
        }
        uint16_t op = (uint16_t)(0xE000u | ((uint16_t)(size & 3) << 6) |
                                 ((left ? 1u : 0u) << 8) |
                                 ((uint16_t)(type & 3) << 3) |
                                 (uint16_t)(o1.reg & 7));
        if (mo_is_dreg(&o0)) {
            op |= (uint16_t)(((uint16_t)(o0.reg & 7) << 9) | 0x0020u);
        } else if (o0.kind == MO_IMM) {
            int64_t cnt = 0;
            if (!eval_const(c, o0.expr, line, c->cur_addr, &cnt)) return;
            if (cnt < 1 || cnt > 8) {
                mk_err(c, line, "shift count %lld must be 1..8", (long long)cnt);
                return;
            }
            op |= (uint16_t)(((uint16_t)(cnt & 7) << 9));
        } else {
            mk_err(c, line, "%s count must be #1..#8 or a data register", m->base);
            return;
        }
        me16(c, op);
        return;
    }
    // 1 オペランド: メモリシフト（語）か、Dn を 1 回シフト
    mop_t o0;
    if (!mk_parse_operand(c, raw[0], line, &o0)) return;
    if (mo_is_dreg(&o0)) {
        if (!mk_check_size(c, m, 7, 1, &size, line)) return;
        uint16_t op = (uint16_t)(0xE000u | (1u << 9) |
                                 ((left ? 1u : 0u) << 8) |
                                 ((uint16_t)(size & 3) << 6) |
                                 ((uint16_t)(type & 3) << 3) |
                                 (uint16_t)(o0.reg & 7));
        me16(c, op);
        return;
    }
    if (!mk_mem_alterable(&o0)) {
        mk_err(c, line, "%s needs a data register or alterable memory operand", m->base);
        return;
    }
    if (!mk_check_size(c, m, 2, 1, &size, line)) return;
    uint16_t op = (uint16_t)(0xE0C0u | ((uint16_t)(type & 3) << 9) |
                             ((left ? 1u : 0u) << 8) |
                             (uint16_t)mo_ea_bits(&o0));
    me16(c, op);
    mk_emit_ea_ext(c, &o0, 1, line);
}

static void mk_encode_bitop(mkasm_t *c, const char *base, int bop, const mk_mn_t *m,
                            char **raw, int nraw, int line) {
    if (mk_bad_suffix(c, m, line)) return;
    if (m->suffix == 1) {
        mk_err(c, line, "%s does not support .W", base);
        return;
    }
    if (m->suffix != -1 && m->suffix != 0 && m->suffix != 2) {
        mk_err(c, line, "%s does not support .S", base);
        return;
    }
    if (!mk_need_nops(c, nraw, 2, base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    bool ok_dst = (bop == 0)
        ? (mo_is_dreg(&o1) || o1.kind == MO_IND || o1.kind == MO_POSTINC ||
           o1.kind == MO_PREDEC || o1.kind == MO_D16AN || o1.kind == MO_IDXAN ||
           o1.kind == MO_ABSW || o1.kind == MO_ABSL ||
           o1.kind == MO_PCREL16 || o1.kind == MO_PCREL8X || o1.kind == MO_IMM)
        : mk_alterable_ea(&o1);
    if (!ok_dst) {
        mk_err(c, line, "bad destination for %s", base);
        return;
    }
    if (o0.kind == MO_DREG) {
        uint16_t op = (uint16_t)(0x0100u | ((uint16_t)(o0.reg & 7) << 9) |
                                 ((uint16_t)(bop & 3) << 6) |
                                 (uint16_t)mo_ea_bits(&o1));
        me16(c, op);
        mk_emit_ea_ext(c, &o1, 0, line);
        return;
    }
    if (o0.kind == MO_IMM) {
        int64_t bit = 0;
        if (!eval_const(c, o0.expr, line, c->cur_addr, &bit)) return;
        int maxbit = mo_is_dreg(&o1) ? 31 : 7;
        if (bit < 0 || bit > maxbit) {
            mk_err(c, line, "bit number %lld is out of range (0..%d)", (long long)bit, maxbit);
            return;
        }
        uint16_t op = (uint16_t)(0x0800u | ((uint16_t)(bop & 3) << 6) |
                                 (uint16_t)mo_ea_bits(&o1));
        me16(c, op);
        me16(c, (uint16_t)bit);
        mk_emit_ea_ext(c, &o1, 0, line);
        return;
    }
    mk_err(c, line, "%s bit number must be #imm or a data register", base);
}

static void mk_encode_move(mkasm_t *c, const mk_mn_t *m, bool is_movea,
                           char **raw, int nraw, int line) {
    if (mk_bad_suffix(c, m, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    // SR / CCR / USP の特別な形
    if (o0.kind == MO_USP || o1.kind == MO_USP) {
        if (m->suffix != -1 && m->suffix != 2) {
            mk_err(c, line, "MOVE USP does not take this size suffix");
            return;
        }
        if (o0.kind == MO_USP && mo_is_areg(&o1)) {
            me16(c, (uint16_t)(0x4E68u | (uint16_t)(o1.reg & 7)));
            return;
        }
        if (o1.kind == MO_USP && mo_is_areg(&o0)) {
            me16(c, (uint16_t)(0x4E60u | (uint16_t)(o0.reg & 7)));
            return;
        }
        mk_err(c, line, "MOVE USP needs an address register");
        return;
    }
    if (o0.kind == MO_SR || o0.kind == MO_CCR || o1.kind == MO_SR ||
        o1.kind == MO_CCR) {
        if (m->suffix != -1 && m->suffix != 1) {
            mk_err(c, line, "MOVE SR/CCR is a word operation");
            return;
        }
        if (o0.kind == MO_SR) {
            if (!mk_alterable_ea(&o1)) {
                mk_err(c, line, "bad destination for MOVE SR");
                return;
            }
            me16(c, (uint16_t)(0x40C0u | (uint16_t)mo_ea_bits(&o1)));
            mk_emit_ea_ext(c, &o1, 1, line);
            return;
        }
        if (o1.kind == MO_SR || o1.kind == MO_CCR) {
            if (!mk_data_src(&o0, false)) {
                mk_err(c, line, "bad source for MOVE to SR/CCR");
                return;
            }
            uint16_t base = (o1.kind == MO_SR) ? 0x46C0u : 0x44C0u;
            me16(c, (uint16_t)(base | (uint16_t)mo_ea_bits(&o0)));
            mk_emit_ea_ext(c, &o0, 1, line);
            return;
        }
        mk_err(c, line, "MOVE CCR cannot be a source");
        return;
    }
    int size = 1;
    int allowed = is_movea ? 6 : 7;
    if (!mk_check_size(c, m, allowed, 1, &size, line)) return;
    if (!mk_data_src(&o0, true)) {
        mk_err(c, line, "bad source operand for %s", m->base);
        return;
    }
    if (size == 0 && mo_is_areg(&o0)) {
        mk_err(c, line, "MOVE.B cannot use an address register");
        return;
    }
    if (mo_is_areg(&o1)) {
        if (size == 0) {
            mk_err(c, line, "MOVEA does not support byte size");
            return;
        }
    } else if (!mk_alterable_ea(&o1)) {
        mk_err(c, line, "bad destination operand for %s", m->base);
        return;
    }
    if (is_movea && !mo_is_areg(&o1)) {
        mk_err(c, line, "MOVEA destination must be an address register");
        return;
    }
    int code = (size == 0) ? 1 : (size == 2 ? 2 : 3);
    uint16_t op = (uint16_t)((code << 12) |
                             ((uint16_t)(o1.reg & 7) << 9) |
                             ((uint16_t)(o1.mode & 7) << 6) |
                             ((uint16_t)(o0.mode & 7) << 3) |
                             (uint16_t)(o0.reg & 7));
    me16(c, op);
    mk_emit_ea_ext(c, &o0, size, line);
    mk_emit_ea_ext(c, &o1, size, line);
}

static void mk_encode_moveq(mkasm_t *c, const mk_mn_t *m, char **raw, int nraw,
                            int line) {
    if (mk_bad_suffix(c, m, line)) return;
    if (m->suffix != -1 && m->suffix != 2) {
        mk_err(c, line, "MOVEQ is always long-sized");
        return;
    }
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (o0.kind != MO_IMM || !mo_is_dreg(&o1)) {
        mk_err(c, line, "MOVEQ needs #imm,Dn");
        return;
    }
    uint16_t op = (uint16_t)(0x7000u | ((uint16_t)(o1.reg & 7) << 9));
    mval_t v = parse_expr(c, o0.expr, line, c->cur_addr);
    if (c->has_error) return;
    if (v.has_sym || v.has_sym2) {
        uint32_t off = c->img.len;
        me16(c, op);
        mfix_add(c, 1, off + 1u, -128, 127, false, 0, false, &v, line);
        return;
    }
    if (v.val < -128 || v.val > 127) {
        mk_err(c, line, "MOVEQ immediate %lld is out of range (-128..127)",
               (long long)v.val);
        return;
    }
    me16(c, (uint16_t)(op | ((uint32_t)v.val & 0xFFu)));
}

static void mk_encode_alu_ea_dn(mkasm_t *c, const mk_mn_t *m, uint16_t base,
                                char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (mo_is_dreg(&o1)) {
        if (!mk_data_src(&o0, size != 0)) {
            mk_err(c, line, "bad source operand for %s", m->base);
            return;
        }
        uint16_t op = (uint16_t)(base | ((uint16_t)(o1.reg & 7) << 9) |
                                 ((uint16_t)(size & 3) << 6) |
                                 (uint16_t)mo_ea_bits(&o0));
        me16(c, op);
        mk_emit_ea_ext(c, &o0, size, line);
        return;
    }
    if (mo_is_dreg(&o0) && mk_alterable_ea(&o1)) {
        uint16_t op = (uint16_t)(base | ((uint16_t)(o0.reg & 7) << 9) |
                                 ((uint16_t)((4 + size) & 7) << 6) |
                                 (uint16_t)mo_ea_bits(&o1));
        me16(c, op);
        mk_emit_ea_ext(c, &o1, size, line);
        return;
    }
    mk_err(c, line, "bad operands for %s", m->base);
}

static void mk_encode_addr_alu(mkasm_t *c, const mk_mn_t *m, uint16_t base,
                               char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 6, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (!mo_is_areg(&o1)) {
        mk_err(c, line, "%s destination must be an address register", m->base);
        return;
    }
    if (!mk_data_src(&o0, true)) {
        mk_err(c, line, "bad source operand for %s", m->base);
        return;
    }
    int opmode = (size == 1) ? 3 : 7;
    uint16_t op = (uint16_t)(base | ((uint16_t)(o1.reg & 7) << 9) |
                             ((uint16_t)(opmode & 7) << 6) |
                             (uint16_t)mo_ea_bits(&o0));
    me16(c, op);
    mk_emit_ea_ext(c, &o0, size, line);
}

static void mk_encode_cmp(mkasm_t *c, const mk_mn_t *m, char **raw, int nraw,
                          int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (!mo_is_dreg(&o1)) {
        mk_err(c, line, "CMP destination must be a data register (use CMPA for An)");
        return;
    }
    if (!mk_data_src(&o0, size != 0)) {
        mk_err(c, line, "bad source operand for CMP");
        return;
    }
    uint16_t op = (uint16_t)(0xB000u | ((uint16_t)(o1.reg & 7) << 9) |
                             ((uint16_t)(size & 3) << 6) |
                             (uint16_t)mo_ea_bits(&o0));
    me16(c, op);
    mk_emit_ea_ext(c, &o0, size, line);
}

static void mk_encode_eor(mkasm_t *c, const mk_mn_t *m, char **raw, int nraw,
                          int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (!mo_is_dreg(&o0) || !mk_alterable_ea(&o1)) {
        mk_err(c, line, "bad operands for EOR");
        return;
    }
    uint16_t op = (uint16_t)(0xB000u | ((uint16_t)(o0.reg & 7) << 9) |
                             ((uint16_t)((4 + size) & 7) << 6) |
                             (uint16_t)mo_ea_bits(&o1));
    me16(c, op);
    mk_emit_ea_ext(c, &o1, size, line);
}

static void mk_encode_imm_group(mkasm_t *c, const mk_mn_t *m, int sub,
                                const char *base, char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (o0.kind != MO_IMM) {
        mk_err(c, line, "%s needs #imm,<ea>", base);
        return;
    }
    // ORI/ANDI/EORI の CCR / SR 形
    if (o1.kind == MO_CCR || o1.kind == MO_SR) {
        if (sub != 0 && sub != 1 && sub != 5) {
            mk_err(c, line, "%s cannot target CCR/SR", base);
            return;
        }
        if (o1.kind == MO_CCR) {
            if (m->suffix != -1 && m->suffix != 0) {
                mk_err(c, line, "%s to CCR is a byte operation", base);
                return;
            }
        } else {
            if (m->suffix != -1 && m->suffix != 1) {
                mk_err(c, line, "%s to SR is a word operation", base);
                return;
            }
        }
        uint16_t op;
        if (sub == 0) op = (o1.kind == MO_SR) ? 0x007Cu : 0x003Cu;
        else if (sub == 1) op = (o1.kind == MO_SR) ? 0x027Cu : 0x023Cu;
        else op = (o1.kind == MO_SR) ? 0x0A7Cu : 0x0A3Cu;
        me16(c, op);
        emit_value(c, 2, o0.expr, -32768, 65535, line);
        return;
    }
    bool dst_ok = mk_alterable_ea(&o1);
    if (sub == 6 && (o1.kind == MO_PCREL16 || o1.kind == MO_PCREL8X))
        dst_ok = true;
    if (!dst_ok) {
        mk_err(c, line, "bad destination for %s", base);
        return;
    }
    uint16_t op = (uint16_t)(((uint16_t)(sub & 7) << 9) |
                             ((uint16_t)(size & 3) << 6) |
                             (uint16_t)mo_ea_bits(&o1));
    me16(c, op);
    mk_emit_imm_data(c, size, o0.expr, line);
    mk_emit_ea_ext(c, &o1, size, line);
}

static void mk_encode_addq_subq(mkasm_t *c, const mk_mn_t *m, bool is_sub,
                                char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (o0.kind != MO_IMM) {
        mk_err(c, line, "%s needs #1..#8,<ea>", m->base);
        return;
    }
    int64_t cnt = 0;
    if (!eval_const(c, o0.expr, line, c->cur_addr, &cnt)) return;
    if (cnt < 1 || cnt > 8) {
        mk_err(c, line, "%s immediate %lld must be 1..8", m->base, (long long)cnt);
        return;
    }
    if (mo_is_areg(&o1)) {
        if (size == 0) {
            mk_err(c, line, "%s to an address register cannot be byte-sized", m->base);
            return;
        }
    } else if (!mk_alterable_ea(&o1)) {
        mk_err(c, line, "bad destination for %s", m->base);
        return;
    }
    uint16_t op = (uint16_t)(0x5000u | (is_sub ? 0x0100u : 0u) |
                             ((uint16_t)(cnt & 7) << 9) |
                             ((uint16_t)(size & 3) << 6) |
                             (uint16_t)mo_ea_bits(&o1));
    me16(c, op);
    mk_emit_ea_ext(c, &o1, size, line);
}

static void mk_encode_addx_subx(mkasm_t *c, const mk_mn_t *m, uint16_t base,
                                char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (mo_is_dreg(&o0) && mo_is_dreg(&o1)) {
        uint16_t op = (uint16_t)(base | ((uint16_t)(o1.reg & 7) << 9) |
                                 ((uint16_t)((4 + size) & 7) << 6) |
                                 (uint16_t)(o0.reg & 7));
        me16(c, op);
        return;
    }
    if (o0.kind == MO_PREDEC && o1.kind == MO_PREDEC) {
        uint16_t op = (uint16_t)(base | ((uint16_t)(o1.reg & 7) << 9) |
                                 ((uint16_t)((4 + size) & 7) << 6) | 0x0008u |
                                 (uint16_t)(o0.reg & 7));
        me16(c, op);
        return;
    }
    mk_err(c, line, "%s needs Dy,Dx or -(Ay),-(Ax)", m->base);
}

static void mk_encode_bcd(mkasm_t *c, const mk_mn_t *m, uint16_t base,
                          char **raw, int nraw, int line) {
    if (mk_bad_suffix(c, m, line)) return;
    if (m->suffix != -1 && m->suffix != 0) {
        mk_err(c, line, "%s is a byte operation", m->base);
        return;
    }
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    if (mo_is_dreg(&o0) && mo_is_dreg(&o1)) {
        me16(c, (uint16_t)(base | ((uint16_t)(o1.reg & 7) << 9) |
                           (uint16_t)(o0.reg & 7)));
        return;
    }
    if (o0.kind == MO_PREDEC && o1.kind == MO_PREDEC) {
        me16(c, (uint16_t)(base | 0x0008u | ((uint16_t)(o1.reg & 7) << 9) |
                           (uint16_t)(o0.reg & 7)));
        return;
    }
    mk_err(c, line, "%s needs Dy,Dx or -(Ay),-(Ax)", m->base);
}

static void mk_encode_movem(mkasm_t *c, const mk_mn_t *m, char **raw, int nraw,
                            int line) {
    int size = 1;
    if (!mk_check_size(c, m, 6, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    bool has0 = strchr(raw[0], '(') != NULL;
    bool has1 = strchr(raw[1], '(') != NULL;
    if (has0 == has1) {
        mk_err(c, line, "MOVEM needs a register list and a memory operand");
        return;
    }
    mop_t ea, rl;
    bool to_regs;
    if (has0) {
        if (!mk_parse_operand(c, raw[0], line, &ea)) return;
        if (!mk_parse_reglist(c, raw[1], line, &rl)) return;
        to_regs = true;
    } else {
        if (!mk_parse_reglist(c, raw[0], line, &rl)) return;
        if (!mk_parse_operand(c, raw[1], line, &ea)) return;
        to_regs = false;
    }
    uint16_t mask = rl.mask;
    if (to_regs) {
        bool ok = (ea.kind == MO_IND || ea.kind == MO_POSTINC ||
                   ea.kind == MO_D16AN || ea.kind == MO_IDXAN ||
                   ea.kind == MO_ABSW || ea.kind == MO_ABSL ||
                   ea.kind == MO_PCREL16 || ea.kind == MO_PCREL8X);
        if (!ok) {
            mk_err(c, line, "bad source operand for MOVEM memory-to-register");
            return;
        }
    } else {
        bool ok = (ea.kind == MO_IND || ea.kind == MO_PREDEC ||
                   ea.kind == MO_D16AN || ea.kind == MO_IDXAN ||
                   ea.kind == MO_ABSW || ea.kind == MO_ABSL);
        if (!ok) {
            mk_err(c, line, "bad destination operand for MOVEM register-to-memory");
            return;
        }
        if (ea.kind == MO_PREDEC) {
            uint16_t rev = 0;
            for (int i = 0; i < 16; i++)
                if (mask & (1u << i)) rev |= (uint16_t)(1u << (15 - i));
            mask = rev;
        }
    }
    uint16_t op = (uint16_t)((to_regs ? 0x4C80u : 0x4880u) |
                             (size == 2 ? 0x0040u : 0u) |
                             (uint16_t)mo_ea_bits(&ea));
    me16(c, op);
    me16(c, mask);
    mk_emit_ea_ext(c, &ea, size, line);
}

static void mk_encode_movep(mkasm_t *c, const mk_mn_t *m, char **raw, int nraw,
                            int line) {
    int size = 1;
    if (!mk_check_size(c, m, 6, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
    mop_t o0, o1;
    if (!mk_parse_operand(c, raw[0], line, &o0) ||
        !mk_parse_operand(c, raw[1], line, &o1)) return;
    bool to_mem;
    mop_t dn, ea;
    if (mo_is_dreg(&o0) && o1.kind == MO_D16AN) {
        dn = o0; ea = o1; to_mem = true;
    } else if (o0.kind == MO_D16AN && mo_is_dreg(&o1)) {
        ea = o0; dn = o1; to_mem = false;
    } else {
        mk_err(c, line, "MOVEP needs Dn,(d16,An) or (d16,An),Dn");
        return;
    }
    uint16_t op = (uint16_t)(0x0108u | ((uint16_t)(dn.reg & 7) << 9) |
                             (to_mem ? 0x0080u : 0u) |
                             (size == 2 ? 0x0040u : 0u) |
                             (uint16_t)(ea.reg & 7));
    me16(c, op);
    emit_value(c, 2, ea.expr, -32768, 32767, line);
}

static void mk_encode_single_rmw(mkasm_t *c, const mk_mn_t *m, int sub,
                                 const char *base, char **raw, int nraw, int line) {
    int size = 1;
    if (!mk_check_size(c, m, 7, 1, &size, line)) return;
    if (!mk_need_nops(c, nraw, 1, base, line)) return;
    mop_t o0;
    if (!mk_parse_operand(c, raw[0], line, &o0)) return;
    bool ok = mk_alterable_ea(&o0);
    if (sub == 5 && (o0.kind == MO_PCREL16 || o0.kind == MO_PCREL8X))
        ok = true;
    if (!ok) {
        mk_err(c, line, "bad operand for %s", base);
        return;
    }
    uint16_t op = (uint16_t)(0x4000u | ((uint16_t)(sub & 7) << 9) |
                             ((uint16_t)(size & 3) << 6) |
                             (uint16_t)mo_ea_bits(&o0));
    me16(c, op);
    mk_emit_ea_ext(c, &o0, size, line);
}

static void mk_encode_misc_one(mkasm_t *c, const mk_mn_t *m, int kind,
                               char **raw, int nraw, int line) {
    // kind: 0=JMP, 1=JSR, 2=LEA, 3=PEA, 4=SWAP, 5=EXT, 6=UNLK
    if (mk_bad_suffix(c, m, line)) return;
    if (kind == 0 || kind == 1) {
        if (m->suffix != -1 && m->suffix != 2) {
            mk_err(c, line, "%s does not take this size suffix", m->base);
            return;
        }
        if (!mk_need_nops(c, nraw, 1, m->base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mk_control_ea(&o0)) {
            mk_err(c, line, "%s needs a control addressing mode", m->base);
            return;
        }
        me16(c, (uint16_t)((kind == 0 ? 0x4EC0u : 0x4E80u) |
                           (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 2, line);
        return;
    }
    if (kind == 2) { // LEA <ea>,An
        int size = 2;
        if (!mk_check_size(c, m, 4, 2, &size, line)) return;
        if (!mk_need_nops(c, nraw, 2, m->base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (!mk_control_ea(&o0) || !mo_is_areg(&o1)) {
            mk_err(c, line, "LEA needs <control ea>,An");
            return;
        }
        me16(c, (uint16_t)(0x41C0u | ((uint16_t)(o1.reg & 7) << 9) |
                           (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 2, line);
        return;
    }
    if (kind == 3) { // PEA <ea>
        int size = 2;
        if (!mk_check_size(c, m, 4, 2, &size, line)) return;
        if (!mk_need_nops(c, nraw, 1, m->base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mk_control_ea(&o0)) {
            mk_err(c, line, "PEA needs a control addressing mode");
            return;
        }
        me16(c, (uint16_t)(0x4840u | (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 2, line);
        return;
    }
    if (kind == 4) { // SWAP Dn
        int size = 1;
        if (!mk_check_size(c, m, 2, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 1, m->base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mo_is_dreg(&o0)) { mk_err(c, line, "SWAP needs Dn"); return; }
        me16(c, (uint16_t)(0x4840u | (uint16_t)(o0.reg & 7)));
        return;
    }
    if (kind == 5) { // EXT.W/L Dn
        int size = 1;
        if (!mk_check_size(c, m, 6, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 1, m->base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mo_is_dreg(&o0)) { mk_err(c, line, "EXT needs Dn"); return; }
        me16(c, (uint16_t)((size == 1 ? 0x4880u : 0x48C0u) |
                           (uint16_t)(o0.reg & 7)));
        return;
    }
    if (kind == 6) { // UNLK An
        if (!mk_check_no_suffix(c, m, line)) return;
        if (!mk_need_nops(c, nraw, 1, m->base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mo_is_areg(&o0)) { mk_err(c, line, "UNLK needs An"); return; }
        me16(c, (uint16_t)(0x4E58u | (uint16_t)(o0.reg & 7)));
    }
}

static void mk_assemble_insn(mkasm_t *c, const char *mnem, const char *rest,
                             int line) {
    mk_mn_t m;
    mk_split_mnemonic(mnem, &m);
    if (mk_bad_suffix(c, &m, line)) return;
    char opbuf[1024];
    char *raw[2] = { NULL, NULL };
    int nraw = mk_get_raw_ops(c, rest, line, opbuf, sizeof opbuf, raw, 2);
    if (nraw < 0 || c->has_error) return;
    const char *base = m.base;

    // オペランドのない固定命令
    struct { const char *n; uint16_t op; } fixed[] = {
        {"NOP", 0x4E71}, {"RTS", 0x4E75}, {"RTR", 0x4E77}, {"RTE", 0x4E73},
        {"TRAPV", 0x4E76}, {"RESET", 0x4E70}, {"ILLEGAL", 0x4AFC},
    };
    for (unsigned i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
        if (mk_ci_eq(base, fixed[i].n)) {
            if (!mk_check_no_suffix(c, &m, line)) return;
            if (!mk_need_nops(c, nraw, 0, base, line)) return;
            me16(c, fixed[i].op);
            return;
        }
    }

    // 分岐命令 BRA/BSR/Bcc
    int bcc = -1;
    if (mk_ci_eq(base, "BRA")) bcc = 0;
    else if (mk_ci_eq(base, "BSR")) bcc = 1;
    else if ((base[0] == 'B' || base[0] == 'b') && base[1]) {
        int cc = mk_cond_code(base + 1);
        if (cc >= 0) bcc = cc;
    }
    if (bcc >= 0) {
        if (!mk_need_nops(c, nraw, 1, base, line)) return;
        bool is_short;
        if (m.suffix == 3 || m.suffix == 0) is_short = true;
        else if (m.suffix == -1 || m.suffix == 1) is_short = false;
        else { mk_err(c, line, "branch '%s' supports .S/.W only", base); return; }
        mk_emit_branch(c, bcc, is_short, raw[0], line);
        return;
    }

    // DBcc Dn,label
    if ((base[0] == 'D' || base[0] == 'd') &&
        (base[1] == 'B' || base[1] == 'b') && base[2]) {
        const char *r = base + 2;
        int cc = mk_ci_eq(r, "RA") ? 1 : mk_cond_code(r);
        if (cc >= 0) {
            if (m.suffix != -1 && m.suffix != 1) {
                mk_err(c, line, "DBcc supports .W only (or no suffix)");
                return;
            }
            if (!mk_need_nops(c, nraw, 2, base, line)) return;
            mop_t o0;
            if (!mk_parse_operand(c, raw[0], line, &o0)) return;
            if (!mo_is_dreg(&o0)) {
                mk_err(c, line, "DBcc counter must be a data register");
                return;
            }
            uint16_t op = (uint16_t)(0x50C8u | ((uint16_t)(cc & 15) << 8) |
                                     (uint16_t)(o0.reg & 7));
            me16(c, op);
            emit_target_rel(c, 2, raw[1], -32768, 32767,
                            c->cur_addr + 2u, false, line);
            return;
        }
    }

    // Scc <ea>
    if ((base[0] == 'S' || base[0] == 's') && base[1]) {
        int cc = mk_cond_code(base + 1);
        if (cc >= 0) {
            if (m.suffix != -1 && m.suffix != 0) {
                mk_err(c, line, "Scc is a byte operation");
                return;
            }
            if (!mk_need_nops(c, nraw, 1, base, line)) return;
            mop_t o0;
            if (!mk_parse_operand(c, raw[0], line, &o0)) return;
            if (!mk_alterable_ea(&o0)) {
                mk_err(c, line, "bad operand for %s", base);
                return;
            }
            me16(c, (uint16_t)(0x50C0u | ((uint16_t)(cc & 15) << 8) |
                               (uint16_t)mo_ea_bits(&o0)));
            mk_emit_ea_ext(c, &o0, 0, line);
            return;
        }
    }

    if (mk_ci_eq(base, "MOVE")) {
        mk_encode_move(c, &m, false, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "MOVEA")) {
        mk_encode_move(c, &m, true, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "MOVEQ")) {
        mk_encode_moveq(c, &m, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "MOVEM")) {
        mk_encode_movem(c, &m, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "MOVEP")) {
        mk_encode_movep(c, &m, raw, nraw, line); return;
    }

    if (mk_ci_eq(base, "ADD")) {
        if (nraw == 2 && raw[0][0] == '#') {
            mk_encode_imm_group(c, &m, 3, "ADDI", raw, nraw, line);
        } else {
            mk_encode_alu_ea_dn(c, &m, 0xD000u, raw, nraw, line);
        }
        return;
    }
    if (mk_ci_eq(base, "SUB")) {
        if (nraw == 2 && raw[0][0] == '#') {
            mk_encode_imm_group(c, &m, 2, "SUBI", raw, nraw, line);
        } else {
            mk_encode_alu_ea_dn(c, &m, 0x9000u, raw, nraw, line);
        }
        return;
    }
    if (mk_ci_eq(base, "AND")) {
        if (nraw == 2 && raw[0][0] == '#') {
            mk_encode_imm_group(c, &m, 1, "ANDI", raw, nraw, line);
        } else {
            mk_encode_alu_ea_dn(c, &m, 0xC000u, raw, nraw, line);
        }
        return;
    }
    if (mk_ci_eq(base, "OR")) {
        if (nraw == 2 && raw[0][0] == '#') {
            mk_encode_imm_group(c, &m, 0, "ORI", raw, nraw, line);
        } else {
            mk_encode_alu_ea_dn(c, &m, 0x8000u, raw, nraw, line);
        }
        return;
    }
    if (mk_ci_eq(base, "EOR")) {
        mk_encode_eor(c, &m, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "CMP")) {
        if (nraw == 2 && raw[0][0] == '#') {
            mk_encode_imm_group(c, &m, 6, "CMPI", raw, nraw, line);
        } else {
            mk_encode_cmp(c, &m, raw, nraw, line);
        }
        return;
    }
    if (mk_ci_eq(base, "CMPM")) {
        int size = 1;
        if (!mk_check_size(c, &m, 7, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 2, base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (o0.kind != MO_POSTINC || o1.kind != MO_POSTINC) {
            mk_err(c, line, "CMPM needs (Ay)+,(Ax)+"); return;
        }
        uint16_t op = (uint16_t)(0xB000u | ((uint16_t)(o1.reg & 7) << 9) |
                                 ((uint16_t)((4 + size) & 7) << 6) | 0x0008u |
                                 (uint16_t)(o0.reg & 7));
        me16(c, op);
        return;
    }
    if (mk_ci_eq(base, "ADDA")) {
        mk_encode_addr_alu(c, &m, 0xD000u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "SUBA")) {
        mk_encode_addr_alu(c, &m, 0x9000u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "CMPA")) {
        mk_encode_addr_alu(c, &m, 0xB000u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ORI")) {
        mk_encode_imm_group(c, &m, 0, "ORI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ANDI")) {
        mk_encode_imm_group(c, &m, 1, "ANDI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "SUBI")) {
        mk_encode_imm_group(c, &m, 2, "SUBI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ADDI")) {
        mk_encode_imm_group(c, &m, 3, "ADDI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "EORI")) {
        mk_encode_imm_group(c, &m, 5, "EORI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "CMPI")) {
        mk_encode_imm_group(c, &m, 6, "CMPI", raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ADDQ")) {
        mk_encode_addq_subq(c, &m, false, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "SUBQ")) {
        mk_encode_addq_subq(c, &m, true, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ADDX")) {
        mk_encode_addx_subx(c, &m, 0xD000u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "SUBX")) {
        mk_encode_addx_subx(c, &m, 0x9000u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "ABCD")) {
        mk_encode_bcd(c, &m, 0xC100u, raw, nraw, line); return;
    }
    if (mk_ci_eq(base, "SBCD")) {
        mk_encode_bcd(c, &m, 0x8100u, raw, nraw, line); return;
    }

    if (mk_ci_eq(base, "NEG")) { mk_encode_single_rmw(c, &m, 2, base, raw, nraw, line); return; }
    if (mk_ci_eq(base, "NEGX")) { mk_encode_single_rmw(c, &m, 0, base, raw, nraw, line); return; }
    if (mk_ci_eq(base, "CLR")) { mk_encode_single_rmw(c, &m, 1, base, raw, nraw, line); return; }
    if (mk_ci_eq(base, "NOT")) { mk_encode_single_rmw(c, &m, 3, base, raw, nraw, line); return; }
    if (mk_ci_eq(base, "TST")) { mk_encode_single_rmw(c, &m, 5, base, raw, nraw, line); return; }

    if (mk_ci_eq(base, "NBCD")) {
        if (m.suffix != -1 && m.suffix != 0) {
            mk_err(c, line, "NBCD is a byte operation"); return;
        }
        if (!mk_need_nops(c, nraw, 1, base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mk_alterable_ea(&o0)) { mk_err(c, line, "bad operand for NBCD"); return; }
        me16(c, (uint16_t)(0x4800u | (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 0, line);
        return;
    }
    if (mk_ci_eq(base, "TAS")) {
        if (m.suffix != -1 && m.suffix != 0) {
            mk_err(c, line, "TAS is a byte operation"); return;
        }
        if (!mk_need_nops(c, nraw, 1, base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0)) return;
        if (!mk_alterable_ea(&o0)) { mk_err(c, line, "bad operand for TAS"); return; }
        me16(c, (uint16_t)(0x4AC0u | (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 0, line);
        return;
    }
    if (mk_ci_eq(base, "CHK")) {
        int size = 1;
        if (!mk_check_size(c, &m, 2, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 2, base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (!mk_data_src(&o0, false) || !mo_is_dreg(&o1)) {
            mk_err(c, line, "CHK needs <ea>,Dn"); return;
        }
        me16(c, (uint16_t)(0x4180u | ((uint16_t)(o1.reg & 7) << 9) |
                           (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 1, line);
        return;
    }
    if (mk_ci_eq(base, "MULU") || mk_ci_eq(base, "MULS") ||
        mk_ci_eq(base, "DIVU") || mk_ci_eq(base, "DIVS")) {
        int size = 1;
        if (!mk_check_size(c, &m, 2, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 2, base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (!mk_data_src(&o0, false) || !mo_is_dreg(&o1)) {
            mk_err(c, line, "%s needs <ea>,Dn", base); return;
        }
        uint16_t b = mk_ci_eq(base, "MULU") ? 0xC0C0u :
                     mk_ci_eq(base, "MULS") ? 0xC1C0u :
                     mk_ci_eq(base, "DIVU") ? 0x80C0u : 0x81C0u;
        me16(c, (uint16_t)(b | ((uint16_t)(o1.reg & 7) << 9) |
                           (uint16_t)mo_ea_bits(&o0)));
        mk_emit_ea_ext(c, &o0, 1, line);
        return;
    }
    if (mk_ci_eq(base, "LEA")) { mk_encode_misc_one(c, &m, 2, raw, nraw, line); return; }
    if (mk_ci_eq(base, "PEA")) { mk_encode_misc_one(c, &m, 3, raw, nraw, line); return; }
    if (mk_ci_eq(base, "SWAP")) { mk_encode_misc_one(c, &m, 4, raw, nraw, line); return; }
    if (mk_ci_eq(base, "EXT")) { mk_encode_misc_one(c, &m, 5, raw, nraw, line); return; }
    if (mk_ci_eq(base, "UNLK")) { mk_encode_misc_one(c, &m, 6, raw, nraw, line); return; }
    if (mk_ci_eq(base, "JMP")) { mk_encode_misc_one(c, &m, 0, raw, nraw, line); return; }
    if (mk_ci_eq(base, "JSR")) { mk_encode_misc_one(c, &m, 1, raw, nraw, line); return; }

    if (mk_ci_eq(base, "EXG")) {
        if (!mk_check_no_suffix(c, &m, line)) return;
        if (!mk_need_nops(c, nraw, 2, base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (mo_is_dreg(&o0) && mo_is_dreg(&o1)) {
            me16(c, (uint16_t)(0xC140u | ((uint16_t)(o0.reg & 7) << 9) |
                               (uint16_t)(o1.reg & 7)));
            return;
        }
        if (mo_is_areg(&o0) && mo_is_areg(&o1)) {
            me16(c, (uint16_t)(0xC148u | ((uint16_t)(o0.reg & 7) << 9) |
                               (uint16_t)(o1.reg & 7)));
            return;
        }
        int d = -1, a = -1;
        if (mo_is_dreg(&o0) && mo_is_areg(&o1)) { d = o0.reg; a = o1.reg; }
        else if (mo_is_areg(&o0) && mo_is_dreg(&o1)) { d = o1.reg; a = o0.reg; }
        if (d >= 0 && a >= 0) {
            me16(c, (uint16_t)(0xC188u | ((uint16_t)(d & 7) << 9) |
                               (uint16_t)(a & 7)));
            return;
        }
        mk_err(c, line, "EXG needs data/address registers");
        return;
    }
    if (mk_ci_eq(base, "LINK")) {
        int size = 1;
        if (!mk_check_size(c, &m, 2, 1, &size, line)) return;
        if (!mk_need_nops(c, nraw, 2, base, line)) return;
        mop_t o0, o1;
        if (!mk_parse_operand(c, raw[0], line, &o0) ||
            !mk_parse_operand(c, raw[1], line, &o1)) return;
        if (!mo_is_areg(&o0) ||
            !(o1.kind == MO_IMM || o1.kind == MO_ABSL)) {
            mk_err(c, line, "LINK needs An,#d16"); return;
        }
        me16(c, (uint16_t)(0x4E50u | (uint16_t)(o0.reg & 7)));
        emit_value(c, 2, o1.expr, -32768, 32767, line);
        return;
    }

    // シフト・回転
    {
        int type = -1;
        bool left = false;
        if (mk_ci_eq(base, "ASL")) { type = 0; left = true; }
        else if (mk_ci_eq(base, "ASR")) { type = 0; left = false; }
        else if (mk_ci_eq(base, "LSL")) { type = 1; left = true; }
        else if (mk_ci_eq(base, "LSR")) { type = 1; left = false; }
        else if (mk_ci_eq(base, "ROXL")) { type = 2; left = true; }
        else if (mk_ci_eq(base, "ROXR")) { type = 2; left = false; }
        else if (mk_ci_eq(base, "ROL")) { type = 3; left = true; }
        else if (mk_ci_eq(base, "ROR")) { type = 3; left = false; }
        if (type >= 0) {
            mk_encode_shift(c, &m, type, left, raw, nraw, line);
            return;
        }
    }
    if (mk_ci_eq(base, "BTST")) { mk_encode_bitop(c, base, 0, &m, raw, nraw, line); return; }
    if (mk_ci_eq(base, "BCHG")) { mk_encode_bitop(c, base, 1, &m, raw, nraw, line); return; }
    if (mk_ci_eq(base, "BCLR")) { mk_encode_bitop(c, base, 2, &m, raw, nraw, line); return; }
    if (mk_ci_eq(base, "BSET")) { mk_encode_bitop(c, base, 3, &m, raw, nraw, line); return; }

    if (mk_ci_eq(base, "TRAP")) {
        if (!mk_check_no_suffix(c, &m, line)) return;
        if (!mk_need_nops(c, nraw, 1, base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0) || o0.kind != MO_IMM) {
            if (!c->has_error) mk_err(c, line, "TRAP needs #0..#15");
            return;
        }
        int64_t v = 0;
        if (!eval_const(c, o0.expr, line, c->cur_addr, &v)) return;
        if (v < 0 || v > 15) { mk_err(c, line, "TRAP vector is out of range (0..15)"); return; }
        me16(c, (uint16_t)(0x4E40u | (uint16_t)(v & 15)));
        return;
    }
    if (mk_ci_eq(base, "STOP")) {
        if (m.suffix != -1 && m.suffix != 1) {
            mk_err(c, line, "STOP is a word operation"); return;
        }
        if (!mk_need_nops(c, nraw, 1, base, line)) return;
        mop_t o0;
        if (!mk_parse_operand(c, raw[0], line, &o0) || o0.kind != MO_IMM) {
            if (!c->has_error) mk_err(c, line, "STOP needs #imm");
            return;
        }
        me16(c, 0x4E72u);
        emit_value(c, 2, o0.expr, -32768, 65535, line);
        return;
    }

    mk_err(c, line, "unknown instruction '%s'", mnem);
}

// ---- ディレクティブ・行・ファイル ----
static void mk_strip_comment(char *s) {
    char q = 0;
    for (char *p = s; *p; p++) {
        if (q) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) q = 0;
        } else if (*p == '"' || *p == '\'') {
            q = *p;
        } else if (*p == ';') {
            *p = 0;
            break;
        }
    }
}

static bool mk_emit_string(mkasm_t *c, const char *raw, bool nul, int line) {
    const char *p = raw;
    if (*p != '"' && *p != '\'') {
        mk_err(c, line, "expected string literal");
        return false;
    }
    char q = *p++;
    bool closed = false;
    while (*p) {
        if (*p == q) { closed = true; p++; break; }
        if (*p == '\\') {
            p++;
            char e = *p ? *p++ : 0;
            int v;
            if (e == 'n') v = '\n';
            else if (e == 'r') v = '\r';
            else if (e == 't') v = '\t';
            else if (e == '0') v = 0;
            else if (e == '\\') v = '\\';
            else if (e == '"') v = '"';
            else if (e == '\'') v = '\'';
            else if (e == 'x' && isxdigit((unsigned char)p[0]) &&
                     isxdigit((unsigned char)p[1])) {
                char b[3] = { p[0], p[1], 0 };
                v = (int)strtoul(b, NULL, 16);
                p += 2;
            } else v = (unsigned char)e;
            me8(c, (uint8_t)v);
        } else {
            me8(c, (unsigned char)*p++);
        }
    }
    if (!closed) {
        mk_err(c, line, "unterminated string literal");
        return false;
    }
    if (nul) me8(c, 0);
    return true;
}

static void mk_emit_data_list(mkasm_t *c, const char *args, int width,
                              bool allow_string, int line) {
    char buf[1024];
    if (strlen(args) >= sizeof buf) {
        mk_err(c, line, "data directive line is too long");
        return;
    }
    snprintf(buf, sizeof buf, "%s", args);
    char *raw[128];
    int n = 0;
    char *s = mk_trim(buf);
    if (!*s) { mk_err(c, line, "missing data for directive"); return; }
    if (!mk_split_top(s, raw, 128, &n) || n == 0) {
        mk_err(c, line, "too many data items or unbalanced parentheses");
        return;
    }
    for (int i = 0; i < n && !c->has_error; i++) {
        char *it = mk_trim(raw[i]);
        if (!*it) { mk_err(c, line, "empty data item"); return; }
        if (allow_string && (*it == '"' || *it == '\'')) {
            mk_emit_string(c, it, false, line);
        } else if (width == 1) {
            emit_value(c, 1, it, -128, 255, line);
        } else if (width == 2) {
            emit_value(c, 2, it, -32768, 65535, line);
        } else {
            emit_value(c, 4, it, -(int64_t)0x80000000LL,
                       (int64_t)0xFFFFFFFFLL, line);
        }
    }
}

static bool mk_word_is(const char *s, const char *w, char **after) {
    size_t l = strlen(w);
    if (strncasecmp(s, w, l) != 0) return false;
    char n = s[l];
    if (n && !isspace((unsigned char)n) && n != ',') return false;
    if (after) {
        while (isspace((unsigned char)s[l])) l++;
        if (s[l] == ',') {
            l++;
            while (isspace((unsigned char)s[l])) l++;
        }
        *after = (char *)(s + l);
    }
    return true;
}

static bool mk_directive_name(const char *n) {
    static const char *const names[] = {
        "org", "equ", "set", "byte", "word", "short", "int", "long", "db", "dw", "dl",
        "dc.b", "dc.w", "dc.l", "ds", "ds.b", "ds.w", "ds.l", "defb", "defw",
        "ascii", "asciz", "asciiz", "string", "defm", "fill", "space", "skip",
        "zero", "resb", "align", "balign", "p2align", "even", "text", "data",
        "rodata", "bss", "code", "global", "globl", "section", "list", "nolist",
        "extern", "xref", "xdef", "end", NULL
    };
    for (int i = 0; names[i]; i++)
        if (mk_ci_eq(n, names[i])) return true;
    return false;
}

static void mk_handle_directive(mkasm_t *c, const char *dname, const char *rest,
                                int line, uint32_t ins_addr) {
    char d[64];
    const char *src = dname;
    if (*src == '.') src++;
    if (strlen(src) >= sizeof d) { mk_err(c, line, "directive name is too long"); return; }
    snprintf(d, sizeof d, "%s", src);
    char *s = mk_trim((char *)(rest ? rest : ""));

    if (mk_ci_eq(d, "text") || mk_ci_eq(d, "data") || mk_ci_eq(d, "rodata") ||
        mk_ci_eq(d, "bss") || mk_ci_eq(d, "code") || mk_ci_eq(d, "global") || mk_ci_eq(d, "globl") ||
        mk_ci_eq(d, "section") || mk_ci_eq(d, "list") || mk_ci_eq(d, "nolist") ||
        mk_ci_eq(d, "extern") || mk_ci_eq(d, "xref") || mk_ci_eq(d, "xdef"))
        return;
    if (mk_ci_eq(d, "end")) { c->ended = true; return; }
    if (mk_ci_eq(d, "org")) {
        mk_err(c, line, ".org is not supported in inline assembly");
        return;
    }
    if (mk_ci_eq(d, "equ") || mk_ci_eq(d, "set")) {
        if (!mk_id_start((unsigned char)*s)) {
            mk_err(c, line, ".equ needs a symbol name");
            return;
        }
        char nm[128];
        char *p = s;
        size_t l = 0;
        while (mk_id_char((unsigned char)*p) && l + 1 < sizeof nm) nm[l++] = *p++;
        nm[l] = 0;
        p = mk_trim(p);
        if (*p == ',') p = mk_trim(p + 1);
        if (!*p) { mk_err(c, line, ".equ needs a value"); return; }
        int64_t v = 0;
        if (!eval_const(c, p, line, ins_addr, &v)) return;
        msym_define(c, nm, v, line);
        return;
    }
    if (mk_ci_eq(d, "byte") || mk_ci_eq(d, "db") || mk_ci_eq(d, "dc.b") ||
        mk_ci_eq(d, "defb")) {
        mk_emit_data_list(c, s, 1, true, line);
        return;
    }
    if (mk_ci_eq(d, "word") || mk_ci_eq(d, "short") || mk_ci_eq(d, "int") ||
        mk_ci_eq(d, "dw") || mk_ci_eq(d, "dc.w") || mk_ci_eq(d, "defw")) {
        mk_emit_data_list(c, s, 2, false, line);
        return;
    }
    if (mk_ci_eq(d, "long") || mk_ci_eq(d, "dl") || mk_ci_eq(d, "dc.l")) {
        mk_emit_data_list(c, s, 4, false, line);
        return;
    }
    if (mk_ci_eq(d, "ascii") || mk_ci_eq(d, "asciz") || mk_ci_eq(d, "asciiz") ||
        mk_ci_eq(d, "string") || mk_ci_eq(d, "defm")) {
        bool nul = !mk_ci_eq(d, "ascii");
        char buf[1024];
        if (strlen(s) >= sizeof buf) { mk_err(c, line, "string directive is too long"); return; }
        snprintf(buf, sizeof buf, "%s", s);
        char *raw[64];
        int n = 0;
        if (!*mk_trim(buf) || !mk_split_top(mk_trim(buf), raw, 64, &n) || n == 0) {
            mk_err(c, line, "missing string for directive");
            return;
        }
        for (int i = 0; i < n && !c->has_error; i++)
            mk_emit_string(c, mk_trim(raw[i]), nul, line);
        return;
    }
    if (mk_ci_eq(d, "fill") || mk_ci_eq(d, "space") || mk_ci_eq(d, "skip") ||
        mk_ci_eq(d, "zero") || mk_ci_eq(d, "resb") ||
        mk_ci_eq(d, "ds") || mk_ci_eq(d, "ds.b")) {
        char buf[512];
        if (strlen(s) >= sizeof buf) { mk_err(c, line, "fill directive is too long"); return; }
        snprintf(buf, sizeof buf, "%s", s);
        char *raw[3];
        int n = 0;
        if (!*mk_trim(buf) || !mk_split_top(mk_trim(buf), raw, 3, &n) || n < 1) {
            mk_err(c, line, "missing count for %s", d);
            return;
        }
        int64_t cnt = 0, fill = 0;
        if (!eval_const(c, raw[0], line, ins_addr, &cnt)) return;
        if (n >= 2 && !eval_const(c, raw[1], line, ins_addr, &fill)) return;
        if (cnt < 0 || cnt > 0x1000000) { mk_err(c, line, "fill count is out of range"); return; }
        if (fill < -128 || fill > 255) { mk_err(c, line, "fill byte is out of range"); return; }
        for (int64_t i = 0; i < cnt; i++) me8(c, (uint8_t)fill);
        return;
    }
    if (mk_ci_eq(d, "align") || mk_ci_eq(d, "balign") || mk_ci_eq(d, "p2align") ||
        mk_ci_eq(d, "even")) {
        int64_t av = 2;
        if (!mk_ci_eq(d, "even")) {
            if (!eval_const(c, s, line, ins_addr, &av)) return;
            if (mk_ci_eq(d, "p2align")) {
                if (av < 0 || av > 20) { mk_err(c, line, "p2align count is out of range"); return; }
                av = (int64_t)1 << av;
            }
        }
        if (av <= 0 || av > 0x100000 || (av & (av - 1)) != 0) {
            mk_err(c, line, "alignment must be a power of two");
            return;
        }
        while ((c->pos & (uint32_t)(av - 1)) != 0) me8(c, 0);
        return;
    }
    mk_err(c, line, "unknown directive '%s'", dname);
}

static void mk_parse_line(mkasm_t *c, char *line, int line_no) {
    c->line = line_no;
    c->cur_addr = c->pos;
    mk_strip_comment(line);
    char *s = mk_trim(line);
    if (!*s) return;
    if (s[0] == '*') {
        char *q = mk_trim(s + 1);
        if (*q != '=') return; // Motorola 風の * 始まりコメント
        mk_handle_directive(c, "org", mk_trim(q + 1), line_no, c->cur_addr);
        return;
    }
    // ラベル（同じ行に複数可）
    for (;;) {
        s = mk_trim(s);
        if (!mk_id_start((unsigned char)*s)) break;
        char *p = s;
        while (mk_id_char((unsigned char)*p)) p++;
        char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != ':') break;
        char save = *p; *p = 0;
        msym_define(c, s, (int64_t)c->pos, line_no);
        *p = save;
        if (c->has_error) return;
        s = mk_trim(q + 1);
        if (!*s) return;
    }
    // NAME = expr / NAME equ expr
    if (mk_id_start((unsigned char)*s)) {
        char *p = s;
        while (mk_id_char((unsigned char)*p)) p++;
        char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '=' && q[1] != '=') {
            char save = *p; *p = 0;
            int64_t v = 0;
            if (eval_const(c, mk_trim(q + 1), line_no, c->cur_addr, &v))
                msym_define(c, s, v, line_no);
            *p = save;
            return;
        }
        char *ex = NULL;
        if (mk_word_is(q, "equ", &ex) || mk_word_is(q, "set", &ex)) {
            char save = *p; *p = 0;
            int64_t v = 0;
            if (eval_const(c, mk_trim(ex), line_no, c->cur_addr, &v))
                msym_define(c, s, v, line_no);
            *p = save;
            return;
        }
    }
    char *p = s;
    while (*p && !isspace((unsigned char)*p)) p++;
    if (*p) { *p = 0; p++; }
    const char *name = s;
    char *rest = mk_trim(p);
    if (name[0] == '.' || mk_directive_name(name)) {
        mk_handle_directive(c, name, rest, line_no, c->cur_addr);
        return;
    }
    mk_assemble_insn(c, name, rest, line_no);
}


// ---- インラインアセンブラ本体 ----
static bool im68_word_is_mnem(const char *w) {
    static const char *const m[] = {
        "NOP","RTS","RTE","RTR","RESET","TRAPV","ILLEGAL","STOP","TRAP","LINK",
        "UNLK","LEA","PEA","SWAP","EXT","JMP","JSR","BRA","BSR","BCC","BCS",
        "BEQ","BNE","BGE","BGT","BLE","BLT","BHI","BLS","BMI","BPL","BVC","BVS",
        "DBCC","DBCS","DBEQ","DBNE","DBGE","DBGT","DBLE","DBLT","DBHI","DBLS",
        "DBMI","DBPL","DBVC","DBVS","SCC","SCS","SEQ","SNE","SGE","SGT","SLE",
        "SLT","SHI","SLS","SMI","SPL","SVC","SVS","MOVE","MOVEA","MOVEQ",
        "MOVEM","ADD","ADDA","ADDI","ADDQ","ADDX","SUB","SUBA","SUBI","SUBQ",
        "SUBX","CMP","CMPA","CMPI","CMPM","AND","ANDI","OR","ORI","EOR","EORI",
        "MULU","MULS","DIVU","DIVS","CLR","TST","NEG","NEGX","NOT","NBCD",
        "TAS","EXG","ASL","ASR","LSL","LSR","ROXL","ROXR","ROL","ROR","BTST",
        "BCHG","BCLR","BSET","CHK","MOVEP","MOVEQ","MOVE","OR","AND","EOR",
        "SWAP","EXT","STOP","TRAP","NOP","RTS",NULL
    };
    for (int i = 0; m[i]; i++) if (mk_ci_eq(w, m[i])) return true;
    return false;
}
static bool im68_directive_word(const char *w) {
    static const char *const d[] = {
        "byte","word","long","short","int","db","dw","dl","dc.b","dc.w","dc.l",
        "ds","ds.b","ds.w","ds.l","defb","defw","ascii","asciz","asciiz","string",
        "defm","fill","space","skip","zero","resb","align","balign","p2align",
        "even","equ","set",NULL
    };
    for (int i = 0; d[i]; i++) if (mk_ci_eq(w, d[i])) return true;
    return false;
}
static bool im68_looks_like_line(const char *s) {
    s = mk_trim((char *)s);
    if (!*s) return false;
    if (*s == '.') return true;
    if (!mk_id_start((unsigned char)*s)) return false;
    char w[32]; int n = 0;
    const char *p = s;
    while (mk_id_char((unsigned char)*p) && n < 31) w[n++] = *p++;
    w[n] = '\0';
    const char *q = p;
    while (*q && isspace((unsigned char)*q)) q++;
    if (*q == ':') return true;
    if (*q == '=' && q[1] != '=') return true;
    if (mk_ci_eq(w, "equ") || mk_ci_eq(w, "set")) return false;
    return im68_word_is_mnem(w) || im68_directive_word(w);
}
static void im68_free(mkasm_t *z) {
    free(z->img.data);
    free(z->syms);
    free(z->fixes);
}

static void emit_inline_asm_68000(t68_ctx_t *t, const char *text, int line_no) {
    if (!text || !*text || t->diag->has_error) return;
    mkasm_t z;
    memset(&z, 0, sizeof z);
    z.t = t;
    z.raw = true;
    z.base_origin = (uint32_t)t->img.len;
    z.pos = z.base_origin;
    z.cur_addr = z.pos;
    char *copy = (char *)malloc(strlen(text) + 1);
    if (!copy) {
        m68k_err(t->diag, line_no, "68000 inline asm: out of memory");
        return;
    }
    strcpy(copy, text);
    char *ln = copy;
    int lno = line_no;
    while (*ln && !z.has_error && !t->diag->has_error) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = '\0';
        char *cur = ln;
        while (*cur && !z.has_error && !t->diag->has_error) {
            bool inq = false; char q = 0;
            char *semi = NULL;
            for (char *p = cur; *p; p++) {
                if (inq) {
                    if (*p == '\\' && p[1]) { p++; continue; }
                    if (*p == q) inq = false;
                    continue;
                }
                if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
                if (*p == ';') { semi = p; break; }
            }
            char *seg = cur;
            char *next = NULL;
            if (semi) {
                *semi = '\0';
                char *after = mk_trim(semi + 1);
                if (*after && im68_looks_like_line(after)) next = after;
            }
            char *linebuf = (char *)malloc(strlen(seg) + 1);
            if (!linebuf) break;
            strcpy(linebuf, seg);
            mk_parse_line(&z, linebuf, lno);
            free(linebuf);
            if (!next) break;
            cur = next;
            lno++;
        }
        if (!nl) break;
        ln = nl + 1;
        lno++;
    }
    free(copy);
    if (z.has_error || t->diag->has_error) {
        im68_free(&z);
        return;
    }
    uint32_t base = (uint32_t)t->img.len;
    uint32_t nbytes = z.img.len;
    for (uint32_t i = 0; i < nbytes; i++) b8(&t->img, z.img.data[i]);
    for (int i = 0; i < z.nfix && !t->diag->has_error; i++) {
        mkfix_t *f = &z.fixes[i];
        int s1 = f->has_sym ? msym_find(&z, f->sym) : -1;
        int s2 = f->has_sym2 ? msym_find(&z, f->sym2) : -1;
        bool ext1 = f->has_sym && s1 < 0;
        bool ext2 = f->has_sym2 && s2 < 0;
        if (ext1 && ext2) {
            m68k_err(t->diag, f->line, "68000 inline asm: expression with two external symbols is not supported");
            break;
        }
        int64_t val = f->add;
        if (f->has_sym && !ext1) val += z.syms[s1].value;
        if (f->has_sym2 && !ext2) val -= z.syms[s2].value;
        if (!ext1 && !ext2) {
            if (f->relative) val -= (int64_t)f->rel_base;
            if (val < f->min || val > f->max) {
                m68k_err(t->diag, f->line, "68000 inline asm: %s value %lld is out of range",
                         f->relative ? "relative" : "constant", (long long)val);
                break;
            }
            if (f->no_zero && val == 0) {
                m68k_err(t->diag, f->line, "68000 inline asm: short branch displacement 0 cannot be encoded");
                break;
            }
            uint32_t off = base + f->off;
            if (off + (uint32_t)f->width > t->img.len) {
                m68k_err(t->diag, f->line, "68000 inline asm: fixup is outside the image");
                break;
            }
            uint64_t uv = (uint64_t)val;
            for (int k = 0; k < f->width; k++)
                t->img.data[off + (uint32_t)k] = (uint8_t)(uv >> (8 * (f->width - 1 - k)));
            continue;
        }
        // 外部シンボル
        const char *extsym = ext1 ? f->sym : f->sym2;
        int32_t addend = (int32_t)f->add;
        if (ext1 && f->has_sym2 && !ext2) addend -= (int32_t)z.syms[s2].value;
        if (ext2) {
            m68k_err(t->diag, f->line, "68000 inline asm: subtracting an external symbol is not supported");
            break;
        }
        mark_builtin(t, extsym);
        uint32_t off = base + f->off;
        if (f->relative) {
            if (f->width == 2) {
                fix_add_kind(t, off, M68K_FIX_PCREL16, extsym, addend);
            } else if (f->width == 1) {
                m68k_err(t->diag, f->line,
                         "68000 inline asm: short branch to external symbol '%s' is not supported", extsym);
                break;
            } else {
                m68k_err(t->diag, f->line, "68000 inline asm: unsupported relative relocation width");
                break;
            }
        } else if (f->width == 4) {
            fix_add_kind(t, off, M68K_FIX_ABS32, extsym, addend);
        } else {
            m68k_err(t->diag, f->line,
                     "68000 inline asm: %d-byte absolute reference to external symbol '%s' is not supported",
                     f->width, extsym);
            break;
        }
    }
    im68_free(&z);
}
