// sgcc_inline_m33.inc — ARM Cortex-M33 (ARMv8-M Mainline / Thumb-2) の
// C ソース内インラインアセンブラ (MIT License, 2026-12-16)
// target_m33.c から include する。asm("...") / __asm__("...") の文字列を
// sgas と同じ Thumb-2 記法で解釈し、一時バッファへ組み立ててから c->img へ写す。
// 外部シンボルは target_m33 の fixup (BL / B.W / Bcc.W / 32-bit 絶対) へ渡す。
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char name[80];
    int64_t val;
} ia33_equ_t;

typedef struct {
    char name[80];
    uint32_t off;
} ia33_label_t;

typedef struct {
    int num;
    uint32_t off;
} ia33_numlab_t;

enum {
    IA33_FIX_B = 1,
    IA33_FIX_BL,
    IA33_FIX_BCOND,
    IA33_FIX_ADR,
    IA33_FIX_WORD
};

typedef struct {
    int kind;
    uint32_t off;
    uint32_t ref_off;
    int cond;
    int reg;
    int num;       // >=0: 数値ローカルラベル参照
    int dir;       // 0 = 後ろ(b), 1 = 前(f)
    char sym[96];  // シンボル名 (なければ定数)
    int32_t add;
    int line;
} ia33_fix_t;

typedef struct {
    m33_ctx_t *t;
    buf_t z;
    uint32_t base;
    int line;
    bool err;
    ia33_equ_t *equs;
    int nequs, capequs;
    ia33_label_t *labels;
    int nlabels, caplabels;
    ia33_numlab_t *numlabs;
    int nnumlabs, capnumlabs;
    ia33_fix_t *fixes;
    int nfixes, capfixes;
} ia33_t;

static bool ia33_ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static char *ia33_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}

static void ia33_err(ia33_t *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ia33_err(ia33_t *a, const char *fmt, ...) {
    if (a->err || a->t->diag->has_error) { a->err = true; return; }
    a->err = true;
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    sgcc_error(a->t->diag, NULL, a->line, "M33 inline asm: %s", msg);
}

static void ia33_emit8(ia33_t *a, uint8_t v) {
    buf_reserve(&a->z, 1u);
    if (a->z.len < a->z.cap) a->z.data[a->z.len++] = v;
}

static uint32_t ia33_abs_addr(const ia33_t *a) {
    return a->base + a->z.len;
}

static void ia33_align_abs(ia33_t *a, uint32_t al) {
    if (al < 2u) return;
    if ((al & (al - 1u)) == 0) {
        while ((ia33_abs_addr(a) & (al - 1u)) != 0) {
            if ((ia33_abs_addr(a) & 1u) != 0) ia33_emit8(a, 0);
            else emit16(&a->z, 0xBF00u); // NOP
        }
    } else {
        while ((ia33_abs_addr(a) % al) != 0) ia33_emit8(a, 0);
    }
}

static void ia33_align4_abs(ia33_t *a) {
    ia33_align_abs(a, 4u);
}

// ---- 定数 (.equ/.set) ----
static bool ia33_equ_find(const ia33_t *a, const char *name, int64_t *val) {
    for (int i = 0; i < a->nequs; i++) {
        if (strcmp(a->equs[i].name, name) == 0) {
            if (val) *val = a->equs[i].val;
            return true;
        }
    }
    return false;
}

static void ia33_equ_set(ia33_t *a, const char *name, int64_t val) {
    for (int i = 0; i < a->nequs; i++) {
        if (strcmp(a->equs[i].name, name) == 0) {
            a->equs[i].val = val;
            return;
        }
    }
    if (a->nequs >= a->capequs) {
        int nc = a->capequs ? a->capequs * 2 : 16;
        ia33_equ_t *ne = (ia33_equ_t *)realloc(a->equs, (size_t)nc * sizeof(*ne));
        if (!ne) { ia33_err(a, "out of memory"); return; }
        a->equs = ne;
        a->capequs = nc;
    }
    ia33_equ_t *e = &a->equs[a->nequs++];
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%s", name);
    e->val = val;
}

// ---- ラベル ----
static bool ia33_label_find(const ia33_t *a, const char *name, uint32_t *off) {
    for (int i = 0; i < a->nlabels; i++) {
        if (strcmp(a->labels[i].name, name) == 0) {
            if (off) *off = a->labels[i].off;
            return true;
        }
    }
    return false;
}

static void ia33_label_define(ia33_t *a, const char *name, uint32_t off) {
    if (ia33_label_find(a, name, NULL)) {
        ia33_err(a, "label '%s' is already defined", name);
        return;
    }
    if (a->nlabels >= a->caplabels) {
        int nc = a->caplabels ? a->caplabels * 2 : 32;
        ia33_label_t *nl = (ia33_label_t *)realloc(a->labels, (size_t)nc * sizeof(*nl));
        if (!nl) { ia33_err(a, "out of memory"); return; }
        a->labels = nl;
        a->caplabels = nc;
    }
    ia33_label_t *l = &a->labels[a->nlabels++];
    snprintf(l->name, sizeof l->name, "%s", name);
    l->off = off;
}

static void ia33_numlab_add(ia33_t *a, int num, uint32_t off) {
    if (a->nnumlabs >= a->capnumlabs) {
        int nc = a->capnumlabs ? a->capnumlabs * 2 : 16;
        ia33_numlab_t *nl = (ia33_numlab_t *)realloc(a->numlabs, (size_t)nc * sizeof(*nl));
        if (!nl) { ia33_err(a, "out of memory"); return; }
        a->numlabs = nl;
        a->capnumlabs = nc;
    }
    a->numlabs[a->nnumlabs].num = num;
    a->numlabs[a->nnumlabs].off = off;
    a->nnumlabs++;
}

static bool ia33_numlab_find(const ia33_t *a, int num, int dir, uint32_t ref_off, uint32_t *off) {
    if (dir) {
        for (int i = 0; i < a->nnumlabs; i++) {
            if (a->numlabs[i].num == num && a->numlabs[i].off > ref_off) {
                *off = a->numlabs[i].off;
                return true;
            }
        }
    } else {
        for (int i = a->nnumlabs - 1; i >= 0; i--) {
            if (a->numlabs[i].num == num && a->numlabs[i].off <= ref_off) {
                *off = a->numlabs[i].off;
                return true;
            }
        }
    }
    return false;
}

// ---- 式 ----
typedef struct {
    bool has_sym;
    char sym[96];
    int64_t val; // 定数またはシンボルへの加算値
} ia33_val_t;

static ia33_val_t ia33_v_const(int64_t v) {
    ia33_val_t r;
    memset(&r, 0, sizeof r);
    r.val = v;
    return r;
}

static ia33_val_t ia33_v_sym(const char *s, int64_t add) {
    ia33_val_t r;
    memset(&r, 0, sizeof r);
    r.has_sym = true;
    snprintf(r.sym, sizeof r.sym, "%s", s);
    r.val = add;
    return r;
}

typedef struct {
    ia33_t *a;
    const char *p;
} ia33_ep_t;

static void ia33_ep_skip(ia33_ep_t *e) {
    while (*e->p == ' ' || *e->p == '\t' || *e->p == '\r') e->p++;
}

static ia33_val_t ia33_ep_or(ia33_ep_t *e);

static int ia33_ep_escape(ia33_ep_t *e) {
    if (*e->p != '\\') return (unsigned char)*e->p++;
    e->p++;
    char c = *e->p;
    if (!c) return 0;
    e->p++;
    switch (c) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '0': return '\0';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case 'x': {
        int v = 0, n = 0;
        while (n < 2 && isxdigit((unsigned char)*e->p)) {
            char h = *e->p++;
            v = v * 16 + (isdigit((unsigned char)h) ? h - '0' :
                          (tolower((unsigned char)h) - 'a' + 10));
            n++;
        }
        return v;
    }
    default:
        if (c >= '0' && c <= '7') {
            int v = c - '0', n = 1;
            while (n < 3 && *e->p >= '0' && *e->p <= '7') {
                v = v * 8 + (*e->p++ - '0');
                n++;
            }
            return v;
        }
        return (unsigned char)c;
    }
}

static int ia33_id_start(int ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_' || ch == '.' || ch == '$';
}
static int ia33_id_char(int ch) {
    return ia33_id_start(ch) || (ch >= '0' && ch <= '9');
}

static ia33_val_t ia33_ep_primary(ia33_ep_t *e) {
    ia33_ep_skip(e);
    const char *p = e->p;
    if (*p == '(') {
        e->p++;
        ia33_val_t v = ia33_ep_or(e);
        ia33_ep_skip(e);
        if (*e->p == ')') e->p++;
        else ia33_err(e->a, "missing ')' in expression");
        return v;
    }
    if (*p == '\'') {
        e->p++;
        int ch = ia33_ep_escape(e);
        if (*e->p == '\'') e->p++;
        else ia33_err(e->a, "unterminated character literal");
        return ia33_v_const(ch);
    }
    if (isdigit((unsigned char)*p)) {
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            p += 2;
            uint64_t v = 0;
            int nd = 0;
            while (*p == '0' || *p == '1') { v = (v << 1) | (uint64_t)(*p++ - '0'); nd++; }
            if (!nd) ia33_err(e->a, "invalid binary number");
            e->p = p;
            return ia33_v_const((int64_t)v);
        }
        const char *q = p;
        uint64_t v = 0;
        if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
            q += 2;
            int nd = 0;
            while (isxdigit((unsigned char)*q)) {
                char h = *q++;
                v = v * 16u + (uint64_t)(isdigit((unsigned char)h) ? h - '0' :
                                         (tolower((unsigned char)h) - 'a' + 10));
                nd++;
            }
            if (!nd) ia33_err(e->a, "invalid hex number");
            e->p = q;
            return ia33_v_const((int64_t)v);
        }
        while (isdigit((unsigned char)*q)) {
            v = v * 10u + (uint64_t)(*q - '0');
            q++;
        }
        e->p = q;
        return ia33_v_const((int64_t)v);
    }
    if (ia33_id_start((unsigned char)*p)) {
        const char *q = p;
        while (ia33_id_char((unsigned char)*q)) q++;
        size_t len = (size_t)(q - p);
        if (len >= sizeof ((ia33_val_t *)0)->sym) len = sizeof ((ia33_val_t *)0)->sym - 1;
        char name[96];
        memcpy(name, p, len);
        name[len] = '\0';
        e->p = q;
        int64_t cv = 0;
        if (ia33_equ_find(e->a, name, &cv)) return ia33_v_const(cv);
        return ia33_v_sym(name, 0);
    }
    ia33_err(e->a, "invalid expression near '%s'", p);
    return ia33_v_const(0);
}

static ia33_val_t ia33_ep_unary(ia33_ep_t *e) {
    ia33_ep_skip(e);
    if (*e->p == '+') {
        e->p++;
        return ia33_ep_unary(e);
    }
    if (*e->p == '-') {
        e->p++;
        ia33_val_t v = ia33_ep_unary(e);
        if (v.has_sym) { ia33_err(e->a, "cannot negate a symbol"); return ia33_v_const(0); }
        return ia33_v_const(-v.val);
    }
    if (*e->p == '~') {
        e->p++;
        ia33_val_t v = ia33_ep_unary(e);
        if (v.has_sym) { ia33_err(e->a, "cannot apply '~' to a symbol"); return ia33_v_const(0); }
        return ia33_v_const(~v.val);
    }
    if (*e->p == '!') {
        e->p++;
        ia33_val_t v = ia33_ep_unary(e);
        if (v.has_sym) { ia33_err(e->a, "cannot apply '!' to a symbol"); return ia33_v_const(0); }
        return ia33_v_const(!v.val);
    }
    return ia33_ep_primary(e);
}

static ia33_val_t ia33_ep_mul(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_unary(e);
    for (;;) {
        ia33_ep_skip(e);
        if (*e->p != '*' && *e->p != '/' && *e->p != '%') break;
        char op = *e->p++;
        ia33_val_t b = ia33_ep_unary(e);
        if (a.has_sym || b.has_sym) { ia33_err(e->a, "symbolic multiplication is not supported"); return ia33_v_const(0); }
        if (op == '*') a.val *= b.val;
        else if (b.val == 0) { ia33_err(e->a, "division by zero in expression"); return ia33_v_const(0); }
        else if (op == '/') a.val /= b.val;
        else a.val %= b.val;
    }
    return a;
}

static ia33_val_t ia33_ep_add(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_mul(e);
    for (;;) {
        ia33_ep_skip(e);
        if (*e->p != '+' && *e->p != '-') break;
        char op = *e->p++;
        ia33_val_t b = ia33_ep_mul(e);
        if (a.has_sym && b.has_sym) {
            ia33_err(e->a, "expression with two symbols is not supported");
            return ia33_v_const(0);
        }
        if (b.has_sym) {
            if (op != '+') {
                ia33_err(e->a, "subtracting a symbol is not supported");
                return ia33_v_const(0);
            }
            snprintf(a.sym, sizeof a.sym, "%s", b.sym);
            a.has_sym = true;
            a.val = a.val + b.val;
            continue;
        }
        if (op == '+') a.val += b.val;
        else a.val -= b.val;
    }
    return a;
}

static ia33_val_t ia33_ep_shift(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_add(e);
    for (;;) {
        ia33_ep_skip(e);
        if (e->p[0] != '<' || e->p[1] != '<') {
            if (e->p[0] != '>' || e->p[1] != '>') break;
        }
        int left = (e->p[0] == '<');
        e->p += 2;
        ia33_val_t b = ia33_ep_add(e);
        if (a.has_sym || b.has_sym) { ia33_err(e->a, "symbol in shift expression"); return ia33_v_const(0); }
        if (b.val < 0 || b.val > 63) { ia33_err(e->a, "invalid shift count %lld", (long long)b.val); return ia33_v_const(0); }
        if (left) a.val = (int64_t)((uint64_t)a.val << (unsigned)b.val);
        else a.val = (int64_t)((uint64_t)a.val >> (unsigned)b.val);
    }
    return a;
}

static ia33_val_t ia33_ep_and(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_shift(e);
    for (;;) {
        ia33_ep_skip(e);
        if (*e->p != '&' || e->p[1] == '&') break;
        e->p++;
        ia33_val_t b = ia33_ep_shift(e);
        if (a.has_sym || b.has_sym) { ia33_err(e->a, "symbol in '&' expression"); return ia33_v_const(0); }
        a.val &= b.val;
    }
    return a;
}

static ia33_val_t ia33_ep_xor(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_and(e);
    for (;;) {
        ia33_ep_skip(e);
        if (*e->p != '^') break;
        e->p++;
        ia33_val_t b = ia33_ep_and(e);
        if (a.has_sym || b.has_sym) { ia33_err(e->a, "symbol in '^' expression"); return ia33_v_const(0); }
        a.val ^= b.val;
    }
    return a;
}

static ia33_val_t ia33_ep_or(ia33_ep_t *e) {
    ia33_val_t a = ia33_ep_xor(e);
    for (;;) {
        ia33_ep_skip(e);
        if (*e->p != '|' || e->p[1] == '|') break;
        e->p++;
        ia33_val_t b = ia33_ep_xor(e);
        if (a.has_sym || b.has_sym) { ia33_err(e->a, "symbol in '|' expression"); return ia33_v_const(0); }
        a.val |= b.val;
    }
    return a;
}

static bool ia33_eval(ia33_t *a, const char *s, ia33_val_t *out) {
    ia33_ep_t e;
    e.a = a;
    e.p = s;
    ia33_val_t v = ia33_ep_or(&e);
    ia33_ep_skip(&e);
    if (!a->err && *e.p) {
        ia33_err(a, "unexpected '%s' in expression", e.p);
    }
    if (out) *out = v;
    return !a->err;
}

static bool ia33_eval_abs(ia33_t *a, const char *s, int64_t *out) {
    ia33_val_t v;
    if (!ia33_eval(a, s, &v)) return false;
    if (v.has_sym) {
        ia33_err(a, "symbol '%s' is not allowed in a constant", v.sym);
        return false;
    }
    *out = v.val;
    return true;
}

static bool ia33_parse_imm(ia33_t *a, const char *s, int64_t *out) {
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '#') p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == ':') {
        ia33_err(a, ":lower16: / :upper16: is not supported in inline assembly; use ldr rN, =symbol");
        return false;
    }
    if (!*p) { ia33_err(a, "missing immediate value"); return false; }
    return ia33_eval_abs(a, p, out);
}

static bool ia33_is_numref(const char *s, int *num, int *dir) {
    while (*s && isspace((unsigned char)*s)) s++;
    const char *p = s;
    if (!isdigit((unsigned char)*p)) return false;
    long v = 0;
    while (isdigit((unsigned char)*p)) {
        v = v * 10 + (*p - '0');
        if (v > 100000) return false;
        p++;
    }
    if ((*p == 'f' || *p == 'F' || *p == 'b' || *p == 'B') && p[1] == '\0') {
        *num = (int)v;
        *dir = (*p == 'f' || *p == 'F') ? 1 : 0;
        return true;
    }
    return false;
}

static void ia33_fix_add(ia33_t *a, int kind, uint32_t off, uint32_t ref_off,
                         const char *expr, int cond, int reg) {
    if (a->nfixes >= a->capfixes) {
        int nc = a->capfixes ? a->capfixes * 2 : 32;
        ia33_fix_t *nf = (ia33_fix_t *)realloc(a->fixes, (size_t)nc * sizeof(*nf));
        if (!nf) { ia33_err(a, "out of memory"); return; }
        a->fixes = nf;
        a->capfixes = nc;
    }
    ia33_fix_t *f = &a->fixes[a->nfixes++];
    memset(f, 0, sizeof *f);
    f->kind = kind;
    f->off = off;
    f->ref_off = ref_off;
    f->cond = cond;
    f->reg = reg;
    f->num = -1;
    f->line = a->line;
    char tmp[160];
    snprintf(tmp, sizeof tmp, "%s", expr ? expr : "");
    char *t = ia33_trim(tmp);
    if (ia33_is_numref(t, &f->num, &f->dir)) return;
    ia33_val_t v;
    if (!ia33_eval(a, t, &v)) return;
    if (v.has_sym) snprintf(f->sym, sizeof f->sym, "%s", v.sym);
    f->add = (int32_t)v.val;
}

// ---- オペランド分割・レジスタ ----
static int ia33_split_ops(char *s, char **out, int max_ops) {
    int n = 0;
    char *p = s;
    while (*p && n < max_ops) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *start = p;
        int brk = 0, brc = 0, par = 0;
        bool in_str = false;
        while (*p) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == '"') in_str = false;
                p++;
                continue;
            }
            if (*p == '"') { in_str = true; p++; continue; }
            if (*p == '[') brk++;
            else if (*p == ']') brk--;
            else if (*p == '{') brc++;
            else if (*p == '}') brc--;
            else if (*p == '(') par++;
            else if (*p == ')') par--;
            else if (*p == ',' && brk == 0 && brc == 0 && par == 0) {
                *p++ = '\0';
                break;
            }
            p++;
        }
        out[n++] = ia33_trim(start);
    }
    return n;
}

static int ia33_parse_reg(const char *s) {
    if (!s || !*s) return -1;
    if (strcasecmp(s, "sp") == 0) return 13;
    if (strcasecmp(s, "lr") == 0) return 14;
    if (strcasecmp(s, "pc") == 0) return 15;
    if (strcasecmp(s, "ip") == 0) return 12;
    if (strcasecmp(s, "fp") == 0) return 11;
    if (strcasecmp(s, "sl") == 0) return 10;
    if ((s[0] == 'r' || s[0] == 'R') && isdigit((unsigned char)s[1])) {
        char *end = NULL;
        long v = strtol(s + 1, &end, 10);
        if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    }
    return -1;
}

static int ia33_parse_sreg(const char *s) {
    if (!s || (s[0] != 's' && s[0] != 'S') || !isdigit((unsigned char)s[1])) return -1;
    char *end = NULL;
    long v = strtol(s + 1, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 31) return (int)v;
    return -1;
}

static int ia33_parse_creg(const char *s) {
    if (!s) return -1;
    if ((s[0] == 'c' || s[0] == 'C') && (s[1] == 'r' || s[1] == 'R')) s += 2;
    else if (s[0] == 'c' || s[0] == 'C') s += 1;
    else return -1;
    if (!isdigit((unsigned char)*s)) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    return -1;
}

static int ia33_parse_cp(const char *s) {
    if (!s) return -1;
    if (s[0] == 'p' || s[0] == 'P') s++;
    if (!isdigit((unsigned char)*s)) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    return -1;
}

static int ia33_parse_cond(const char *s) {
    if (ia33_ci_eq(s, "eq")) return 0x0;
    if (ia33_ci_eq(s, "ne")) return 0x1;
    if (ia33_ci_eq(s, "cs") || ia33_ci_eq(s, "hs")) return 0x2;
    if (ia33_ci_eq(s, "cc") || ia33_ci_eq(s, "lo")) return 0x3;
    if (ia33_ci_eq(s, "mi")) return 0x4;
    if (ia33_ci_eq(s, "pl")) return 0x5;
    if (ia33_ci_eq(s, "vs")) return 0x6;
    if (ia33_ci_eq(s, "vc")) return 0x7;
    if (ia33_ci_eq(s, "hi")) return 0x8;
    if (ia33_ci_eq(s, "ls")) return 0x9;
    if (ia33_ci_eq(s, "ge")) return 0xA;
    if (ia33_ci_eq(s, "lt")) return 0xB;
    if (ia33_ci_eq(s, "gt")) return 0xC;
    if (ia33_ci_eq(s, "le")) return 0xD;
    return -1;
}

static bool ia33_parse_reglist(ia33_t *a, const char *s, uint16_t *out_mask) {
    if (!s || *s != '{') return false;
    const char *e = strchr(s, '}');
    if (!e) { ia33_err(a, "missing '}' in register list"); return false; }
    size_t l = (size_t)(e - (s + 1));
    char *inner = (char *)malloc(l + 1);
    if (!inner) { ia33_err(a, "out of memory"); return false; }
    memcpy(inner, s + 1, l);
    inner[l] = '\0';
    char *toks[32];
    int n = ia33_split_ops(inner, toks, 32);
    uint16_t mask = 0;
    bool ok = (n > 0);
    for (int i = 0; i < n && ok; i++) {
        char *dash = strchr(toks[i], '-');
        if (dash) {
            *dash = '\0';
            int r1 = ia33_parse_reg(ia33_trim(toks[i]));
            int r2 = ia33_parse_reg(ia33_trim(dash + 1));
            if (r1 < 0 || r2 < 0 || r1 > r2) { ok = false; break; }
            for (int r = r1; r <= r2; r++) mask |= (uint16_t)(1u << r);
        } else {
            int r = ia33_parse_reg(ia33_trim(toks[i]));
            if (r < 0) { ok = false; break; }
            mask |= (uint16_t)(1u << r);
        }
    }
    char *tail = ia33_trim((char *)e + 1);
    if (*tail) ok = false;
    free(inner);
    if (!ok) {
        ia33_err(a, "invalid register list '%s'", s);
        return false;
    }
    *out_mask = mask;
    return true;
}

// ---- 未定義のエンコーダヘルパ ----
static bool ia33_encode_mod_imm(uint32_t val, uint32_t *out_i, uint32_t *out_imm3, uint32_t *out_imm8) {
    if (val <= 0xFFu) {
        *out_i = 0; *out_imm3 = 0; *out_imm8 = val;
        return true;
    }
    uint32_t lo = val & 0xFFu;
    if (val == ((lo << 16) | lo)) {
        *out_i = 0; *out_imm3 = 1; *out_imm8 = lo;
        return true;
    }
    uint32_t hi = (val >> 8) & 0xFFu;
    if (val == ((hi << 24) | (hi << 8))) {
        *out_i = 0; *out_imm3 = 2; *out_imm8 = hi;
        return true;
    }
    if (val == ((lo << 24) | (lo << 16) | (lo << 8) | lo)) {
        *out_i = 0; *out_imm3 = 3; *out_imm8 = lo;
        return true;
    }
    for (int rot = 8; rot < 32; rot++) {
        uint32_t r = (val << rot) | (val >> (32 - rot));
        if ((r & 0xFFFFFF00u) == 0 && (r & 0x80u) != 0) {
            uint32_t enc = ((uint32_t)rot << 7) | (r & 0x7Fu);
            *out_i = (enc >> 11) & 1u;
            *out_imm3 = (enc >> 8) & 7u;
            *out_imm8 = enc & 0xFFu;
            return true;
        }
    }
    return false;
}

static void ia33_patch_adr_w(buf_t *b, uint32_t inst_off, int32_t diff, int rd) {
    bool sub = diff < 0;
    uint32_t mag = sub ? (uint32_t)(-diff) : (uint32_t)diff;
    uint16_t i = (uint16_t)((mag >> 11) & 1u);
    uint16_t imm3 = (uint16_t)((mag >> 8) & 7u);
    uint16_t imm8 = (uint16_t)(mag & 0xFFu);
    patch16(b, inst_off, (uint16_t)((sub ? 0xF2AFu : 0xF20Fu) | (i << 10)));
    patch16(b, inst_off + 2u, (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

static void ia33_emit_cdp(buf_t *b, bool is2, int cp, int opc1, int crd, int crn, int crm, int opc2) {
    uint16_t hw1 = (uint16_t)((is2 ? 0xFE00u : 0xEE00u) | (((uint16_t)opc1 & 0xFu) << 4) | ((uint16_t)crn & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)crd & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc2 & 7u) << 5) | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

static void ia33_emit_mrc_mcr(buf_t *b, bool is_mrc, bool is2, int cp, int opc1,
                              int rt, int crn, int crm, int opc2) {
    uint16_t base = is_mrc ? (is2 ? 0xFE10u : 0xEE10u) : (is2 ? 0xFE00u : 0xEE00u);
    uint16_t hw1 = (uint16_t)(base | (((uint16_t)opc1 & 7u) << 5) | ((uint16_t)crn & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)rt & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc2 & 7u) << 5) | 0x10u | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

static void ia33_emit_mrrc_mcrr(buf_t *b, bool is_mrrc, bool is2, int cp, int opc1,
                                int rt, int rt2, int crm) {
    uint16_t base = is_mrrc ? (is2 ? 0xFC50u : 0xEC50u) : (is2 ? 0xFC40u : 0xEC40u);
    uint16_t hw1 = (uint16_t)(base | ((uint16_t)rt2 & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)rt & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc1 & 0xFu) << 4) | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

static int ia33_sysreg(const char *s) {
    if (ia33_ci_eq(s, "apsr") || ia33_ci_eq(s, "apsr_nzcvq")) return 0;
    if (ia33_ci_eq(s, "iapsr")) return 1;
    if (ia33_ci_eq(s, "eapsr")) return 2;
    if (ia33_ci_eq(s, "xpsr") || ia33_ci_eq(s, "psr")) return 3;
    if (ia33_ci_eq(s, "ipsr")) return 5;
    if (ia33_ci_eq(s, "epsr")) return 6;
    if (ia33_ci_eq(s, "iepsr")) return 7;
    if (ia33_ci_eq(s, "msp")) return 8;
    if (ia33_ci_eq(s, "psp")) return 9;
    if (ia33_ci_eq(s, "primask")) return 16;
    if (ia33_ci_eq(s, "basepri")) return 17;
    if (ia33_ci_eq(s, "basepri_max")) return 18;
    if (ia33_ci_eq(s, "faultmask")) return 19;
    if (ia33_ci_eq(s, "control")) return 20;
    return -1;
}

static int ia33_barrier_opt(const char *s) {
    if (ia33_ci_eq(s, "sy")) return 0xF;
    if (ia33_ci_eq(s, "ish")) return 0xB;
    if (ia33_ci_eq(s, "ishst")) return 0xA;
    if (ia33_ci_eq(s, "nsh")) return 0x7;
    if (ia33_ci_eq(s, "nshst")) return 0x6;
    if (ia33_ci_eq(s, "osh")) return 0x3;
    if (ia33_ci_eq(s, "oshst")) return 0x2;
    return -1;
}

// ---- データディレクティブ ----
static void ia33_emit_str(ia33_t *a, const char *s, bool nul) {
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '"') { ia33_err(a, "string directive needs a quoted string"); return; }
    p++;
    while (*p && *p != '"') {
        uint8_t ch;
        if (*p == '\\') {
            ia33_ep_t e;
            e.a = a;
            e.p = p + 1;
            ch = (uint8_t)ia33_ep_escape(&e);
            p = e.p;
        } else {
            ch = (uint8_t)*p++;
        }
        ia33_emit8(a, ch);
    }
    if (*p != '"') { ia33_err(a, "unterminated string in directive"); return; }
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p) ia33_err(a, "unexpected '%s' after string", p);
    if (nul) ia33_emit8(a, 0);
}

static void ia33_handle_directive(ia33_t *a, const char *mnem, char *rest) {
    char *ops[64];
    int nops = ia33_split_ops(rest, ops, 64);
    if (ia33_ci_eq(mnem, ".byte")) {
        for (int i = 0; i < nops && !a->err; i++) {
            int64_t v = 0;
            if (!ia33_parse_imm(a, ops[i], &v)) return;
            if (v < -128 || v > 255) { ia33_err(a, ".byte value %lld is out of range", (long long)v); return; }
            ia33_emit8(a, (uint8_t)v);
        }
        return;
    }
    if (ia33_ci_eq(mnem, ".hword") || ia33_ci_eq(mnem, ".short") || ia33_ci_eq(mnem, ".2byte")) {
        for (int i = 0; i < nops && !a->err; i++) {
            int64_t v = 0;
            if (!ia33_parse_imm(a, ops[i], &v)) return;
            if (v < -32768 || v > 65535) { ia33_err(a, ".hword value %lld is out of range", (long long)v); return; }
            emit16(&a->z, (uint16_t)v);
        }
        return;
    }
    if (ia33_ci_eq(mnem, ".word") || ia33_ci_eq(mnem, ".long") || ia33_ci_eq(mnem, ".4byte")) {
        for (int i = 0; i < nops && !a->err; i++) {
            char tmp[160];
            snprintf(tmp, sizeof tmp, "%s", ops[i]);
            char *t = ia33_trim(tmp);
            int num = -1, dir = 0;
            if (ia33_is_numref(t, &num, &dir)) {
                uint32_t off = a->z.len;
                emit32_le(&a->z, 0);
                ia33_fix_add(a, IA33_FIX_WORD, off, off, t, 0, 0);
                continue;
            }
            ia33_val_t v;
            if (!ia33_eval(a, t, &v)) return;
            if (v.has_sym) {
                uint32_t off = a->z.len;
                emit32_le(&a->z, 0);
                ia33_fix_add(a, IA33_FIX_WORD, off, off, t, 0, 0);
            } else {
                emit32_le(&a->z, (uint32_t)v.val);
            }
        }
        return;
    }
    if (ia33_ci_eq(mnem, ".quad")) {
        for (int i = 0; i < nops && !a->err; i++) {
            int64_t v = 0;
            if (!ia33_parse_imm(a, ops[i], &v)) return;
            emit32_le(&a->z, (uint32_t)((uint64_t)v & 0xFFFFFFFFu));
            emit32_le(&a->z, (uint32_t)((uint64_t)v >> 32));
        }
        return;
    }
    if (ia33_ci_eq(mnem, ".ascii")) {
        for (int i = 0; i < nops && !a->err; i++) ia33_emit_str(a, ops[i], false);
        return;
    }
    if (ia33_ci_eq(mnem, ".asciz") || ia33_ci_eq(mnem, ".string")) {
        for (int i = 0; i < nops && !a->err; i++) ia33_emit_str(a, ops[i], true);
        return;
    }
    if (ia33_ci_eq(mnem, ".space") || ia33_ci_eq(mnem, ".zero")) {
        int64_t cnt = 0, fill = 0;
        if (nops < 1 || !ia33_parse_imm(a, ops[0], &cnt)) { ia33_err(a, "invalid .space/.zero"); return; }
        if (nops >= 2 && !ia33_parse_imm(a, ops[1], &fill)) return;
        if (cnt < 0 || cnt > 0x100000) { ia33_err(a, "invalid .space size %lld", (long long)cnt); return; }
        for (int64_t i = 0; i < cnt; i++) ia33_emit8(a, (uint8_t)fill);
        return;
    }
    if (ia33_ci_eq(mnem, ".fill")) {
        int64_t rep = 0, size = 1, val = 0;
        if (nops < 1 || !ia33_parse_imm(a, ops[0], &rep)) { ia33_err(a, "invalid .fill"); return; }
        if (nops >= 2 && !ia33_parse_imm(a, ops[1], &size)) return;
        if (nops >= 3 && !ia33_parse_imm(a, ops[2], &val)) return;
        if (rep < 0 || size < 0 || rep * size > 0x100000) { ia33_err(a, "invalid .fill size"); return; }
        for (int64_t i = 0; i < rep; i++)
            for (int64_t k = 0; k < size; k++)
                ia33_emit8(a, (uint8_t)val);
        return;
    }
    if (ia33_ci_eq(mnem, ".align") || ia33_ci_eq(mnem, ".p2align")) {
        int64_t p2 = 2;
        if (nops >= 1 && !ia33_parse_imm(a, ops[0], &p2)) return;
        if (p2 < 0 || p2 > 12) { ia33_err(a, "invalid .align exponent %lld", (long long)p2); return; }
        ia33_align_abs(a, 1u << (unsigned)p2);
        return;
    }
    if (ia33_ci_eq(mnem, ".balign")) {
        int64_t al = 4;
        if (nops >= 1 && !ia33_parse_imm(a, ops[0], &al)) return;
        if (al < 1 || al > 4096) { ia33_err(a, "invalid .balign %lld", (long long)al); return; }
        ia33_align_abs(a, (uint32_t)al);
        return;
    }
    if (ia33_ci_eq(mnem, ".equ") || ia33_ci_eq(mnem, ".set")) {
        char *name = NULL;
        char *expr = NULL;
        if (nops >= 2) {
            name = ops[0];
            expr = ops[1];
        } else if (nops == 1) {
            char *sp = ops[0];
            while (*sp && !isspace((unsigned char)*sp) && *sp != ',') sp++;
            if (*sp) {
                *sp++ = '\0';
                name = ia33_trim(ops[0]);
                expr = ia33_trim(sp);
            }
        }
        if (!name || !*name || !expr || !*expr) { ia33_err(a, "invalid .equ/.set"); return; }
        int64_t v = 0;
        if (!ia33_parse_imm(a, expr, &v)) return;
        ia33_equ_set(a, name, v);
        return;
    }
    if (ia33_ci_eq(mnem, ".text") || ia33_ci_eq(mnem, ".global") || ia33_ci_eq(mnem, ".globl") ||
        ia33_ci_eq(mnem, ".thumb") || ia33_ci_eq(mnem, ".thumb_func") ||
        ia33_ci_eq(mnem, ".syntax") || ia33_ci_eq(mnem, ".cpu") ||
        ia33_ci_eq(mnem, ".arch") || ia33_ci_eq(mnem, ".fpu") ||
        ia33_ci_eq(mnem, ".type") || ia33_ci_eq(mnem, ".size") ||
        ia33_ci_eq(mnem, ".ltorg") || ia33_ci_eq(mnem, ".pool") ||
        ia33_ci_eq(mnem, ".end")) {
        return;
    }
    ia33_err(a, "unsupported directive '%s' in inline assembly", mnem);
}

// ---- 命令とオペランド ----
static bool ia33_parse_mem_imm(ia33_t *a, const char *s, int32_t *out) {
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '#') p++;
    while (*p && isspace((unsigned char)*p)) p++;
    int64_t v = 0;
    if (!ia33_eval_abs(a, p, &v)) return false;
    if (v < -2147483647LL || v > 2147483647LL) {
        ia33_err(a, "offset %lld is out of range", (long long)v);
        return false;
    }
    *out = (int32_t)v;
    return true;
}

static void ia33_emit_ldr_str(ia33_t *a, const char *mn, char **ops, int nops) {
    int rt = ia33_parse_reg(ops[0]);
    if (rt < 0) { ia33_err(a, "invalid register '%s'", ops[0]); return; }

    uint16_t op_base = 0;
    if (ia33_ci_eq(mn, "ldr")) op_base = 0xF850u;
    else if (ia33_ci_eq(mn, "str")) op_base = 0xF840u;
    else if (ia33_ci_eq(mn, "ldrb")) op_base = 0xF810u;
    else if (ia33_ci_eq(mn, "strb")) op_base = 0xF800u;
    else if (ia33_ci_eq(mn, "ldrh")) op_base = 0xF830u;
    else if (ia33_ci_eq(mn, "strh")) op_base = 0xF820u;
    else if (ia33_ci_eq(mn, "ldrsb")) op_base = 0xF910u;
    else if (ia33_ci_eq(mn, "ldrsh")) op_base = 0xF930u;

    // ldr rt, =expr
    if (ia33_ci_eq(mn, "ldr") && nops == 2 && ops[1][0] == '=') {
        const char *expr = ops[1] + 1;
        ia33_val_t v;
        if (!ia33_eval(a, expr, &v)) return;
        if (!v.has_sym) {
            t_mov_imm32(&a->z, rt, (uint32_t)v.val);
            return;
        }
        // その場にリテラルを置く (LDR.W literal + B.W skip + .word)
        ia33_align4_abs(a);
        emit32_inst(&a->z, 0xF8DFu, (uint16_t)(((uint16_t)rt << 12) | 4u));
        uint32_t b_off = a->z.len;
        emit32_inst(&a->z, 0xF000u, 0x9000u);
        uint32_t lit_off = a->z.len;
        emit32_le(&a->z, 0u);
        uint32_t skip = a->z.len;
        patch_bw(&a->z, b_off, skip, false);
        ia33_fix_add(a, IA33_FIX_WORD, lit_off, lit_off, expr, 0, 0);
        return;
    }

    if (nops < 2 || nops > 3 || ops[1][0] != '[') {
        ia33_err(a, "invalid memory operand for %s", mn);
        return;
    }

    // 閉じ括弧を探す
    const char *lb = ops[1];
    const char *rb = strchr(lb, ']');
    if (!rb) { ia33_err(a, "missing ']' in memory operand"); return; }
    char tail[8];
    size_t tl = strlen(rb + 1);
    if (tl >= sizeof tail) { ia33_err(a, "invalid memory operand"); return; }
    memcpy(tail, rb + 1, tl + 1);
    char *tailt = ia33_trim(tail);
    bool pre_wb = false;
    bool post = false;
    if (*tailt == '!') {
        if (tailt[1]) { ia33_err(a, "invalid memory operand suffix"); return; }
        pre_wb = true;
    } else if (*tailt) {
        ia33_err(a, "invalid memory operand suffix");
        return;
    }
    if (nops == 3) {
        if (pre_wb) { ia33_err(a, "post-index operand cannot use '!'"); return; }
        post = true;
    }

    size_t ilen = (size_t)(rb - (lb + 1));
    char inner[128];
    if (ilen >= sizeof inner) { ia33_err(a, "memory operand is too long"); return; }
    memcpy(inner, lb + 1, ilen);
    inner[ilen] = '\0';
    char *iops[4];
    int ni = ia33_split_ops(inner, iops, 4);
    if (ni < 1) { ia33_err(a, "empty memory operand"); return; }
    int rn = ia33_parse_reg(iops[0]);
    if (rn < 0) { ia33_err(a, "invalid base register '%s'", iops[0]); return; }

    if (post) {
        // [rn], #imm
        int32_t imm = 0;
        if (ni != 1 || !ia33_parse_mem_imm(a, ops[2], &imm)) {
            ia33_err(a, "post-index memory operand needs an immediate");
            return;
        }
        if (imm < -255 || imm > 255) {
            ia33_err(a, "post-index offset %d is out of range", (int)imm);
            return;
        }
        uint32_t mag = (uint32_t)(imm < 0 ? -imm : imm);
        uint16_t hw2 = (uint16_t)(((uint16_t)rt << 12) | (imm >= 0 ? 0x0B00u : 0x0900u) | mag);
        emit32_inst(&a->z, (uint16_t)(op_base | (uint16_t)rn), hw2);
        return;
    }

    int rm = -1;
    int32_t imm = 0;
    int lsl_n = 0;
    if (ni == 1) {
        imm = 0;
    } else if (ni == 2) {
        rm = ia33_parse_reg(iops[1]);
        if (rm < 0) {
            if (!ia33_parse_mem_imm(a, iops[1], &imm)) { ia33_err(a, "invalid offset '%s'", iops[1]); return; }
        }
    } else if (ni == 3) {
        rm = ia33_parse_reg(iops[1]);
        if (rm < 0) { ia33_err(a, "invalid index register '%s'", iops[1]); return; }
        // lsl #0..3 のみ対応
        char *sh = iops[2];
        if (strncasecmp(sh, "lsl", 3) != 0) { ia33_err(a, "only lsl #0..3 is supported in memory shift"); return; }
        int64_t n = 0;
        if (!ia33_parse_imm(a, sh + 3, &n)) { ia33_err(a, "invalid shift operand '%s'", sh); return; }
        if (n < 0 || n > 3) { ia33_err(a, "memory shift %lld is out of range", (long long)n); return; }
        lsl_n = (int)n;
    } else {
        ia33_err(a, "too many memory operands");
        return;
    }

    if (pre_wb && rm >= 0) {
        ia33_err(a, "register-offset memory operand cannot use '!'");
        return;
    }

    if (rm >= 0) {
        uint16_t hw2 = (uint16_t)(((uint16_t)rt << 12) | ((uint16_t)lsl_n << 4) | (uint16_t)rm);
        emit32_inst(&a->z, (uint16_t)(op_base | (uint16_t)rn), hw2);
        return;
    }

    if (!pre_wb) {
        if (imm >= 0 && imm <= 4095) {
            emit32_inst(&a->z, (uint16_t)(op_base | 0x0080u | (uint16_t)rn),
                        (uint16_t)(((uint16_t)rt << 12) | ((uint16_t)imm & 0xFFFu)));
            return;
        }
        if (imm < 0 && imm >= -255) {
            emit32_inst(&a->z, (uint16_t)(op_base | (uint16_t)rn),
                        (uint16_t)(((uint16_t)rt << 12) | 0x0C00u | ((uint16_t)(-imm) & 0xFFu)));
            return;
        }
        ia33_err(a, "offset %d is out of range for %s", (int)imm, mn);
        return;
    }
    if (imm < -255 || imm > 255) {
        ia33_err(a, "pre-index offset %d is out of range", (int)imm);
        return;
    }
    uint32_t mag = (uint32_t)(imm < 0 ? -imm : imm);
    uint16_t hw2 = (uint16_t)(((uint16_t)rt << 12) |
                              (imm >= 0 ? 0x0F00u : 0x0D00u) | mag);
    emit32_inst(&a->z, (uint16_t)(op_base | (uint16_t)rn), hw2);
}

// ---- 1 行のアセンブル ----
static void ia33_assemble_line(ia33_t *a, char *raw, int line_no);

static bool ia33_looks_like_stmt(const char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return false;
    if (*s == '.') return true;
    const char *p = s;
    while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '.')) p++;
    if (*p == ':' && p > s) return true;
    char w[32];
    size_t n = (size_t)(p - s);
    if (n == 0 || n >= sizeof w) return false;
    memcpy(w, s, n);
    w[n] = '\0';
    // .w / .n の幅修飾子は外して照合する
    if (n > 2 && w[n - 2] == '.' &&
        (w[n - 1] == 'w' || w[n - 1] == 'W' || w[n - 1] == 'n' || w[n - 1] == 'N'))
        w[n - 2] = '\0';
    static const char *const mns[] = {
        "mov","movs","movw","movt","mvn","mvns","neg","negs",
        "add","adds","adc","adcs","sub","subs","sbc","sbcs","rsb","rsbs",
        "and","ands","orr","orrs","eor","eors","bic","bics",
        "cmp","cmn","tst","teq","lsl","lsls","lsr","lsrs","asr","asrs","ror","rors",
        "mul","muls","mla","mls","umull","umlal","smull","smlal","sdiv","udiv",
        "sxtb","sxth","uxtb","uxth","rev","rev16","rbit","clz",
        "ldr","ldrb","ldrh","ldrsb","ldrsh","str","strb","strh",
        "ldmia","stmia","ldmdb","stmdb","ldm","stm","push","pop",
        "adr","b","bl","bx","blx","cbz","cbnz",
        "beq","bne","bcs","bhs","bcc","blo","bmi","bpl","bvs","bvc",
        "bhi","bls","bge","blt","bgt","ble",
        "mrs","msr","cpsid","cpsie","svc","bkpt","udf",
        "nop","wfi","wfe","sev","sevl","yield","dsb","dmb","isb","clrex",
        "vmov","vadd.f32","vsub.f32","vmul.f32","vdiv.f32",
        "vneg.f32","vabs.f32","vsqrt.f32","vcmp.f32","vmrs","vmsr",
        "cdp","cdp2","mrc","mrc2","mcr","mcr2","mrrc","mrrc2","mcrr","mcrr2",
        NULL
    };
    for (int i = 0; mns[i]; i++)
        if (ia33_ci_eq(w, mns[i])) return true;
    return false;
}

static void ia33_strip_comment(char *s) {
    bool inq = false;
    char q = 0;
    for (char *p = s; *p; p++) {
        if (inq) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) inq = false;
            continue;
        }
        if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
        if (*p == '@' || (p[0] == '/' && p[1] == '/')) { *p = '\0'; return; }
        if (*p == ';') {
            char *after = p + 1;
            char probe[128];
            snprintf(probe, sizeof probe, "%s", after);
            if (ia33_looks_like_stmt(probe)) { *p = '\0'; return; }
            // 文区切りとして扱わずコメントにするのは、後ろが命令でないとき
            *p = '\0';
            return;
        }
    }
}

// ';' を文区切りとして扱うために、行を ';' ごとに前半と後半へ分ける
static void ia33_assemble_text(ia33_t *a, const char *text, int base_line) {
    char *copy = (char *)malloc(strlen(text) + 1);
    if (!copy) { ia33_err(a, "out of memory"); return; }
    strcpy(copy, text);
    char *ln = copy;
    int lno = base_line;
    while (*ln && !a->err) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = '\0';
        char *cur = ln;
        while (*cur && !a->err) {
            // 文字列の外にある ';' で、後ろが命令らしいときは文を区切る
            bool inq = false;
            char q = 0;
            char *semi = NULL;
            for (char *p = cur; *p; p++) {
                if (inq) {
                    if (*p == '\\' && p[1]) { p++; continue; }
                    if (*p == q) inq = false;
                    continue;
                }
                if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
                if (*p == '@' || (p[0] == '/' && p[1] == '/')) break;
                if (*p == ';') {
                    char *after = p + 1;
                    if (ia33_looks_like_stmt(after)) { semi = p; break; }
                    semi = NULL;
                    break;
                }
            }
            char *seg = cur;
            char *next = NULL;
            if (semi) {
                *semi = '\0';
                next = semi + 1;
            }
            char *linebuf = (char *)malloc(strlen(seg) + 1);
            if (!linebuf) { ia33_err(a, "out of memory"); break; }
            strcpy(linebuf, seg);
            a->line = lno;
            ia33_assemble_line(a, linebuf, lno);
            free(linebuf);
            if (!next) break;
            cur = next;
            lno++;
        }
        if (!nl) break;
        ln = nl + 1;
        lno++;
        a->line = lno;
    }
    free(copy);
}

static void ia33_assemble_line(ia33_t *a, char *line, int line_no) {
    a->line = line_no;
    if (a->err) return;
    ia33_strip_comment(line);
    char *s = ia33_trim(line);
    if (!*s) return;

    // ラベル (名前: / 数値:)
    for (;;) {
        char *colon = strchr(s, ':');
        if (!colon) break;
        bool valid = (colon > s);
        for (char *q = s; q < colon; q++) {
            if (isspace((unsigned char)*q) || *q == '"' || *q == '\'' || *q == ',') { valid = false; break; }
        }
        if (!valid) break;
        // :: のようなものは除く
        if (colon[1] == ':') break;
        *colon = '\0';
        char *name = ia33_trim(s);
        bool all_digits = (*name != '\0');
        for (char *q = name; *q; q++) {
            if (!isdigit((unsigned char)*q)) { all_digits = false; break; }
        }
        if (all_digits) {
            ia33_numlab_add(a, atoi(name), a->z.len);
        } else {
            bool ok = false;
            for (char *q = name; *q; q++) {
                if (!(isalnum((unsigned char)*q) || *q == '_' || *q == '.' || *q == '$')) { ok = false; break; }
                ok = true;
            }
            if (!ok) { ia33_err(a, "invalid label name '%s'", name); return; }
            ia33_label_define(a, name, a->z.len);
        }
        s = ia33_trim(colon + 1);
        if (!*s) return;
    }

    char mnem[64];
    char *sp = s;
    while (*sp && !isspace((unsigned char)*sp)) sp++;
    size_t ml = (size_t)(sp - s);
    if (ml >= sizeof mnem) ml = sizeof mnem - 1;
    memcpy(mnem, s, ml);
    mnem[ml] = '\0';
    char *rest = ia33_trim(sp);

    if (mnem[0] == '.') {
        ia33_handle_directive(a, mnem, rest);
        return;
    }

    // .w / .n の幅修飾子を外す
    char base_m[64];
    size_t bl = strlen(mnem);
    memcpy(base_m, mnem, bl + 1);
    if (bl > 2 && base_m[bl - 2] == '.' &&
        (base_m[bl - 1] == 'w' || base_m[bl - 1] == 'W' ||
         base_m[bl - 1] == 'n' || base_m[bl - 1] == 'N')) {
        base_m[bl - 2] = '\0';
    }

    char *ops[8];
    int nops = ia33_split_ops(rest, ops, 8);

    // ---- コプロセッサ命令 ----
    if (ia33_ci_eq(base_m, "cdp") || ia33_ci_eq(base_m, "cdp2")) {
        bool is2 = (base_m[strlen(base_m) - 1] == '2');
        int cp, crd, crn, crm;
        int64_t opc1 = 0, opc2 = 0;
        if (nops == 6 && (cp = ia33_parse_cp(ops[0])) >= 0 && ia33_parse_imm(a, ops[1], &opc1) &&
            (crd = ia33_parse_creg(ops[2])) >= 0 && (crn = ia33_parse_creg(ops[3])) >= 0 &&
            (crm = ia33_parse_creg(ops[4])) >= 0 && ia33_parse_imm(a, ops[5], &opc2)) {
            ia33_emit_cdp(&a->z, is2, cp, (int)opc1, crd, crn, crm, (int)opc2);
        } else if (!a->err) {
            ia33_err(a, "invalid %s operands", mnem);
        }
        return;
    }
    if (ia33_ci_eq(base_m, "mrc") || ia33_ci_eq(base_m, "mrc2") ||
        ia33_ci_eq(base_m, "mcr") || ia33_ci_eq(base_m, "mcr2")) {
        bool is_mrc = (tolower((unsigned char)base_m[1]) == 'r');
        bool is2 = (base_m[3] == '2');
        int cp, rt, crn, crm;
        int64_t opc1 = 0, opc2 = 0;
        if ((nops == 5 || nops == 6) && (cp = ia33_parse_cp(ops[0])) >= 0 &&
            ia33_parse_imm(a, ops[1], &opc1) && (rt = ia33_parse_reg(ops[2])) >= 0 &&
            (crn = ia33_parse_creg(ops[3])) >= 0 && (crm = ia33_parse_creg(ops[4])) >= 0 &&
            (nops == 5 || ia33_parse_imm(a, ops[5], &opc2))) {
            ia33_emit_mrc_mcr(&a->z, is_mrc, is2, cp, (int)opc1, rt, crn, crm, (int)opc2);
        } else if (!a->err) {
            ia33_err(a, "invalid %s operands", mnem);
        }
        return;
    }
    if (ia33_ci_eq(base_m, "mrrc") || ia33_ci_eq(base_m, "mrrc2") ||
        ia33_ci_eq(base_m, "mcrr") || ia33_ci_eq(base_m, "mcrr2")) {
        bool is_mrrc = (tolower((unsigned char)base_m[1]) == 'r');
        bool is2 = (base_m[4] == '2');
        int cp, rt, rt2, crm;
        int64_t opc1 = 0;
        if (nops == 5 && (cp = ia33_parse_cp(ops[0])) >= 0 && ia33_parse_imm(a, ops[1], &opc1) &&
            (rt = ia33_parse_reg(ops[2])) >= 0 && (rt2 = ia33_parse_reg(ops[3])) >= 0 &&
            (crm = ia33_parse_creg(ops[4])) >= 0) {
            ia33_emit_mrrc_mcrr(&a->z, is_mrrc, is2, cp, (int)opc1, rt, rt2, crm);
        } else if (!a->err) {
            ia33_err(a, "invalid %s operands", mnem);
        }
        return;
    }

    // ---- FPv5-SP FPU 命令 ----
    if (ia33_ci_eq(base_m, "vmov") && nops == 2) {
        int s0 = ia33_parse_sreg(ops[0]), r1 = ia33_parse_reg(ops[1]);
        int r0 = ia33_parse_reg(ops[0]), s1 = ia33_parse_sreg(ops[1]);
        if (s0 >= 0 && r1 >= 0) {
            uint16_t vn = (uint16_t)(s0 >> 1), nbit = (uint16_t)(s0 & 1);
            emit32_inst(&a->z, (uint16_t)(0xEE00u | vn),
                        (uint16_t)(((uint16_t)r1 << 12) | 0x0A10u | (nbit << 7)));
            return;
        }
        if (r0 >= 0 && s1 >= 0) {
            uint16_t vn = (uint16_t)(s1 >> 1), nbit = (uint16_t)(s1 & 1);
            emit32_inst(&a->z, (uint16_t)(0xEE10u | vn),
                        (uint16_t)(((uint16_t)r0 << 12) | 0x0A10u | (nbit << 7)));
            return;
        }
    }
    if ((ia33_ci_eq(base_m, "vadd.f32") || ia33_ci_eq(base_m, "vsub.f32") ||
         ia33_ci_eq(base_m, "vmul.f32") || ia33_ci_eq(base_m, "vdiv.f32")) && nops == 3) {
        int sd = ia33_parse_sreg(ops[0]), sn = ia33_parse_sreg(ops[1]), sm = ia33_parse_sreg(ops[2]);
        if (sd >= 0 && sn >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t N = (uint16_t)(sn & 1), Vn = (uint16_t)(sn >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            uint16_t op1 = 0xEE30u, op2 = 0x0A00u;
            if (ia33_ci_eq(base_m, "vsub.f32")) { op1 = 0xEE30u; op2 = 0x0A40u; }
            else if (ia33_ci_eq(base_m, "vmul.f32")) { op1 = 0xEE20u; op2 = 0x0A00u; }
            else if (ia33_ci_eq(base_m, "vdiv.f32")) { op1 = 0xEE80u; op2 = 0x0A00u; }
            emit32_inst(&a->z, (uint16_t)(op1 | (D << 6) | Vn),
                        (uint16_t)((Vd << 12) | op2 | (N << 7) | (M << 5) | Vm));
            return;
        }
    }
    if ((ia33_ci_eq(base_m, "vneg.f32") || ia33_ci_eq(base_m, "vabs.f32") ||
         ia33_ci_eq(base_m, "vsqrt.f32")) && nops == 2) {
        int sd = ia33_parse_sreg(ops[0]), sm = ia33_parse_sreg(ops[1]);
        if (sd >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            uint16_t hw1 = 0xEEB1u, hw2 = 0x0A40u;
            if (ia33_ci_eq(base_m, "vabs.f32")) { hw1 = 0xEEB0u; hw2 = 0x0AC0u; }
            else if (ia33_ci_eq(base_m, "vsqrt.f32")) { hw1 = 0xEEB1u; hw2 = 0x0AC0u; }
            emit32_inst(&a->z, (uint16_t)(hw1 | (D << 6)),
                        (uint16_t)((Vd << 12) | hw2 | (M << 5) | Vm));
            return;
        }
    }
    if (ia33_ci_eq(base_m, "vcmp.f32") && nops == 2) {
        int sd = ia33_parse_sreg(ops[0]), sm = ia33_parse_sreg(ops[1]);
        if (sd >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            emit32_inst(&a->z, (uint16_t)(0xEEB4u | (D << 6)),
                        (uint16_t)((Vd << 12) | 0x0A40u | (M << 5) | Vm));
            return;
        }
    }
    if (ia33_ci_eq(base_m, "vmrs") && nops == 2 && ia33_ci_eq(ops[1], "fpscr")) {
        int rt = ia33_ci_eq(ops[0], "apsr_nzcv") ? 15 : ia33_parse_reg(ops[0]);
        if (rt >= 0) {
            emit32_inst(&a->z, 0xEEF1u, (uint16_t)(((uint16_t)rt << 12) | 0x0A10u));
            return;
        }
    }
    if (ia33_ci_eq(base_m, "vmsr") && nops == 2 && ia33_ci_eq(ops[0], "fpscr")) {
        int rt = ia33_parse_reg(ops[1]);
        if (rt >= 0) {
            emit32_inst(&a->z, 0xEEE1u, (uint16_t)(((uint16_t)rt << 12) | 0x0A10u));
            return;
        }
    }

    // ---- システム・ヒント命令 ----
    if (ia33_ci_eq(base_m, "nop")) { emit16(&a->z, 0xBF00u); return; }
    if (ia33_ci_eq(base_m, "yield")) { emit16(&a->z, 0xBF10u); return; }
    if (ia33_ci_eq(base_m, "wfe")) { emit16(&a->z, 0xBF20u); return; }
    if (ia33_ci_eq(base_m, "wfi")) { emit16(&a->z, 0xBF30u); return; }
    if (ia33_ci_eq(base_m, "sev")) { emit16(&a->z, 0xBF40u); return; }
    if (ia33_ci_eq(base_m, "sevl")) { emit16(&a->z, 0xBF50u); return; }
    if (ia33_ci_eq(base_m, "clrex")) { emit32_inst(&a->z, 0xF3BFu, 0x8F2Fu); return; }
    if (ia33_ci_eq(base_m, "dsb") || ia33_ci_eq(base_m, "dmb") || ia33_ci_eq(base_m, "isb")) {
        int opt = 0xF;
        if (nops >= 1) {
            if (ops[0][0] == '#') {
                int64_t v = 0;
                if (!ia33_parse_imm(a, ops[0], &v)) return;
                if (v < 0 || v > 15) { ia33_err(a, "barrier option out of range"); return; }
                opt = (int)v;
            } else {
                opt = ia33_barrier_opt(ops[0]);
                if (opt < 0) { ia33_err(a, "unknown barrier option '%s'", ops[0]); return; }
            }
        }
        uint16_t base = ia33_ci_eq(base_m, "dsb") ? 0x8F40u :
                        (ia33_ci_eq(base_m, "dmb") ? 0x8F50u : 0x8F60u);
        emit32_inst(&a->z, 0xF3BFu, (uint16_t)(base | (uint16_t)opt));
        return;
    }
    if (ia33_ci_eq(base_m, "mrs") && nops == 2) {
        int rd = ia33_parse_reg(ops[0]);
        int sysm = ia33_sysreg(ops[1]);
        if (rd < 0 || sysm < 0) { ia33_err(a, "invalid mrs operands"); return; }
        emit32_inst(&a->z, 0xF3EFu, (uint16_t)(0x8000u | ((uint16_t)rd << 8) | (uint16_t)sysm));
        return;
    }
    if (ia33_ci_eq(base_m, "msr") && nops == 2) {
        int sysm = ia33_sysreg(ops[0]);
        int rn = ia33_parse_reg(ops[1]);
        if (rn < 0 || sysm < 0) { ia33_err(a, "invalid msr operands"); return; }
        emit32_inst(&a->z, (uint16_t)(0xF380u | (uint16_t)rn),
                    (uint16_t)(0x8800u | (uint16_t)sysm));
        return;
    }
    if ((ia33_ci_eq(base_m, "cpsid") || ia33_ci_eq(base_m, "cpsie")) && nops == 1) {
        bool dis = ia33_ci_eq(base_m, "cpsid");
        int bits = 0;
        for (const char *p = ops[0]; *p; p++) {
            if (*p == 'i' || *p == 'I') bits |= 2;
            else if (*p == 'f' || *p == 'F') bits |= 1;
            else { ia33_err(a, "invalid cps operand '%s'", ops[0]); return; }
        }
        if (!bits) { ia33_err(a, "cps needs i or f"); return; }
        emit16(&a->z, (uint16_t)(0xB660u | (dis ? 0x10u : 0u) | (uint16_t)bits));
        return;
    }
    if (ia33_ci_eq(base_m, "svc") || ia33_ci_eq(base_m, "bkpt") || ia33_ci_eq(base_m, "udf")) {
        int64_t imm = 0;
        if (nops != 1 || !ia33_parse_imm(a, ops[0], &imm)) {
            if (!a->err) ia33_err(a, "%s needs an 8-bit immediate", mnem);
            return;
        }
        if (imm < 0 || imm > 255) { ia33_err(a, "%s immediate %lld is out of range", mnem, (long long)imm); return; }
        uint16_t base = ia33_ci_eq(base_m, "svc") ? 0xDF00u :
                        (ia33_ci_eq(base_m, "bkpt") ? 0xBE00u : 0xDE00u);
        emit16(&a->z, (uint16_t)(base | (uint16_t)imm));
        return;
    }

    // ---- 分岐 ----
    if (ia33_ci_eq(base_m, "bx") && nops == 1) {
        int rm = ia33_parse_reg(ops[0]);
        if (rm < 0) { ia33_err(a, "invalid bx operand"); return; }
        emit16(&a->z, (uint16_t)(0x4700u | ((uint16_t)rm << 3)));
        return;
    }
    if (ia33_ci_eq(base_m, "blx") && nops == 1) {
        int rm = ia33_parse_reg(ops[0]);
        if (rm < 0) { ia33_err(a, "invalid blx operand"); return; }
        emit16(&a->z, (uint16_t)(0x4780u | ((uint16_t)rm << 3)));
        return;
    }
    if (ia33_ci_eq(base_m, "b") || ia33_ci_eq(base_m, "bl")) {
        if (nops != 1) { ia33_err(a, "%s needs one target", base_m); return; }
        uint32_t off = a->z.len;
        bool is_bl = ia33_ci_eq(base_m, "bl");
        emit32_inst(&a->z, 0xF000u, is_bl ? 0xD000u : 0x9000u);
        ia33_fix_add(a, is_bl ? IA33_FIX_BL : IA33_FIX_B, off, off, ops[0], 0, 0);
        return;
    }
    if (bl >= 1 && (base_m[0] == 'b' || base_m[0] == 'B') && strlen(base_m) == 3) {
        int cond = ia33_parse_cond(base_m + 1);
        if (cond >= 0) {
            if (nops != 1) { ia33_err(a, "%s needs one target", base_m); return; }
            uint32_t off = a->z.len;
            emit32_inst(&a->z, 0xF000u, 0x8000u);
            ia33_fix_add(a, IA33_FIX_BCOND, off, off, ops[0], cond, 0);
            return;
        }
    }
    if ((ia33_ci_eq(base_m, "cbz") || ia33_ci_eq(base_m, "cbnz")) && nops == 2) {
        int rn = ia33_parse_reg(ops[0]);
        if (rn < 0) { ia33_err(a, "invalid %s register", base_m); return; }
        // 前方だけの 16-bit CBZ ではなく、逆条件で B.W を飛び越す 6 バイト形にする
        bool cbnz = ia33_ci_eq(base_m, "cbnz");
        uint16_t inv_op = cbnz ? 0u : 1u; // cbz -> cbnz, cbnz -> cbz
        emit16(&a->z, (uint16_t)(0xB108u | (inv_op << 11) | (uint16_t)rn));
        uint32_t off = a->z.len;
        emit32_inst(&a->z, 0xF000u, 0x9000u);
        ia33_fix_add(a, IA33_FIX_B, off, off, ops[1], 0, 0);
        return;
    }

    // ---- 複数レジスタ転送 ----
    if ((ia33_ci_eq(base_m, "push") || ia33_ci_eq(base_m, "pop")) && nops == 1) {
        uint16_t mask = 0;
        if (!ia33_parse_reglist(a, ops[0], &mask)) return;
        bool is_pop = ia33_ci_eq(base_m, "pop");
        bool can16 = is_pop ? ((mask & 0x7F00u) == 0) : ((mask & 0xBF00u) == 0);
        if (can16) {
            uint16_t extra = is_pop ? (uint16_t)((mask >> 15) & 1u) : (uint16_t)((mask >> 14) & 1u);
            emit16(&a->z, (uint16_t)((is_pop ? 0xBC00u : 0xB400u) | (extra << 8) | (mask & 0xFFu)));
        } else {
            emit32_inst(&a->z, is_pop ? 0xE8BDu : 0xE92Du, mask);
        }
        return;
    }
    if ((ia33_ci_eq(base_m, "ldmia") || ia33_ci_eq(base_m, "stmia") ||
         ia33_ci_eq(base_m, "ldm") || ia33_ci_eq(base_m, "stm") ||
         ia33_ci_eq(base_m, "ldmdb") || ia33_ci_eq(base_m, "stmdb")) && nops == 2) {
        bool is_ld = (tolower((unsigned char)base_m[0]) == 'l');
        bool db = (strlen(base_m) >= 5 && tolower((unsigned char)base_m[3]) == 'd');
        char rbuf[16];
        snprintf(rbuf, sizeof rbuf, "%s", ops[0]);
        char *rt = ia33_trim(rbuf);
        bool wb = false;
        size_t rl = strlen(rt);
        if (rl > 0 && rt[rl - 1] == '!') { wb = true; rt[rl - 1] = '\0'; rt = ia33_trim(rt); }
        int rn = ia33_parse_reg(rt);
        uint16_t mask = 0;
        if (rn < 0 || !ia33_parse_reglist(a, ops[1], &mask)) return;
        uint16_t base = is_ld ? (db ? 0xE910u : 0xE890u) : (db ? 0xE900u : 0xE880u);
        emit32_inst(&a->z, (uint16_t)(base | (wb ? 0x20u : 0u) | (uint16_t)rn), mask);
        return;
    }

    // ---- ADR ----
    if (ia33_ci_eq(base_m, "adr") && nops == 2) {
        int rd = ia33_parse_reg(ops[0]);
        if (rd < 0) { ia33_err(a, "invalid adr register"); return; }
        uint32_t off = a->z.len;
        emit32_inst(&a->z, 0xF20Fu, (uint16_t)((uint16_t)rd << 8));
        ia33_fix_add(a, IA33_FIX_ADR, off, off, ops[1], 0, rd);
        return;
    }

    // ---- LDR / STR ----
    if ((ia33_ci_eq(base_m, "ldr") || ia33_ci_eq(base_m, "ldrb") ||
         ia33_ci_eq(base_m, "ldrh") || ia33_ci_eq(base_m, "ldrsb") ||
         ia33_ci_eq(base_m, "ldrsh") || ia33_ci_eq(base_m, "str") ||
         ia33_ci_eq(base_m, "strb") || ia33_ci_eq(base_m, "strh")) &&
        (nops == 2 || nops == 3)) {
        ia33_emit_ldr_str(a, base_m, ops, nops);
        return;
    }

    // ---- MOV / MOVW / MOVT / MVN / NEG ----
    if (ia33_ci_eq(base_m, "movw") && nops == 2) {
        int rd = ia33_parse_reg(ops[0]);
        int64_t v = 0;
        if (rd >= 0 && ia33_parse_imm(a, ops[1], &v)) {
            if (v < 0 || v > 65535) { ia33_err(a, "movw immediate out of range"); return; }
            t_movw(&a->z, rd, (uint16_t)v);
            return;
        }
        if (!a->err) ia33_err(a, "invalid movw operands");
        return;
    }
    if (ia33_ci_eq(base_m, "movt") && nops == 2) {
        int rd = ia33_parse_reg(ops[0]);
        int64_t v = 0;
        if (rd >= 0 && ia33_parse_imm(a, ops[1], &v)) {
            if (v < 0 || v > 65535) { ia33_err(a, "movt immediate out of range"); return; }
            t_movt(&a->z, rd, (uint16_t)v);
            return;
        }
        if (!a->err) ia33_err(a, "invalid movt operands");
        return;
    }
    if ((ia33_ci_eq(base_m, "mov") || ia33_ci_eq(base_m, "movs")) && nops == 2) {
        bool sets = ia33_ci_eq(base_m, "movs");
        int rd = ia33_parse_reg(ops[0]);
        int rm = ia33_parse_reg(ops[1]);
        int64_t v = 0;
        if (rd >= 0 && rm >= 0) {
            if (!sets) {
                emit16(&a->z, (uint16_t)(0x4600u | ((rd & 8) << 4) | (rm << 3) | (rd & 7)));
            } else {
                emit32_inst(&a->z, 0xEA5Fu, (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
            }
            return;
        }
        if (rd >= 0 && ia33_parse_imm(a, ops[1], &v)) {
            uint32_t uv = (uint32_t)v;
            uint32_t i, i3, i8;
            if (sets) {
                if (v >= 0 && v <= 255 && rd < 8) {
                    emit16(&a->z, (uint16_t)(0x2000u | ((uint16_t)rd << 8) | (uint16_t)v));
                } else if (ia33_encode_mod_imm(uv, &i, &i3, &i8)) {
                    emit32_inst(&a->z, (uint16_t)(0xF05Fu | (i << 10)),
                                (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
                } else {
                    ia33_err(a, "movs immediate 0x%X cannot be encoded", uv);
                }
                return;
            }
            if (v >= 0 && v <= 0xFFFF) {
                t_movw(&a->z, rd, (uint16_t)v);
            } else if (ia33_encode_mod_imm(uv, &i, &i3, &i8)) {
                emit32_inst(&a->z, (uint16_t)(0xF04Fu | (i << 10)),
                            (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
            } else {
                t_mov_imm32(&a->z, rd, uv);
            }
            return;
        }
        if (!a->err) ia33_err(a, "invalid mov operands");
        return;
    }
    if ((ia33_ci_eq(base_m, "mvn") || ia33_ci_eq(base_m, "mvns")) && nops == 2) {
        bool sets = ia33_ci_eq(base_m, "mvns");
        int rd = ia33_parse_reg(ops[0]), rm = ia33_parse_reg(ops[1]);
        int64_t v = 0;
        if (rd >= 0 && rm >= 0) {
            emit32_inst(&a->z, (uint16_t)(0xEA6Fu | (sets ? 0x0010u : 0u)),
                        (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
            return;
        }
        if (rd >= 0 && ia33_parse_imm(a, ops[1], &v)) {
            uint32_t i, i3, i8;
            if (ia33_encode_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                emit32_inst(&a->z, (uint16_t)(0xF06Fu | (sets ? 0x0010u : 0u) | (i << 10)),
                            (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
                return;
            }
            if (!sets) {
                t_mov_imm32(&a->z, rd, ~(uint32_t)v);
                return;
            }
        }
        if (!a->err) ia33_err(a, "invalid mvn operands");
        return;
    }
    if ((ia33_ci_eq(base_m, "neg") || ia33_ci_eq(base_m, "negs")) && nops == 2) {
        int rd = ia33_parse_reg(ops[0]), rn = ia33_parse_reg(ops[1]);
        bool sets = ia33_ci_eq(base_m, "negs");
        if (rd < 0 || rn < 0) { ia33_err(a, "invalid neg operands"); return; }
        emit32_inst(&a->z, (uint16_t)(0xF1C0u | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                    (uint16_t)((uint16_t)rd << 8));
        return;
    }

    // ---- 拡張・反転・先行ゼロ ----
    if ((ia33_ci_eq(base_m, "sxtb") || ia33_ci_eq(base_m, "sxth") ||
         ia33_ci_eq(base_m, "uxtb") || ia33_ci_eq(base_m, "uxth")) && nops == 2) {
        int rd = ia33_parse_reg(ops[0]), rm = ia33_parse_reg(ops[1]);
        if (rd < 0 || rm < 0) { ia33_err(a, "invalid %s operands", base_m); return; }
        uint16_t op = 0xFA4Fu;
        if (ia33_ci_eq(base_m, "sxth")) op = 0xFA0Fu;
        else if (ia33_ci_eq(base_m, "uxtb")) op = 0xFA5Fu;
        else if (ia33_ci_eq(base_m, "uxth")) op = 0xFA1Fu;
        emit32_inst(&a->z, (uint16_t)(op | (uint16_t)rm),
                    (uint16_t)(0xF080u | ((uint16_t)rd << 8) | (uint16_t)rm));
        return;
    }
    if (ia33_ci_eq(base_m, "clz") && nops == 2) {
        int rd = ia33_parse_reg(ops[0]), rm = ia33_parse_reg(ops[1]);
        if (rd < 0 || rm < 0) { ia33_err(a, "invalid clz operands"); return; }
        emit32_inst(&a->z, (uint16_t)(0xFAB0u | (uint16_t)rm),
                    (uint16_t)(0xF080u | ((uint16_t)rd << 8) | (uint16_t)rm));
        return;
    }
    if ((ia33_ci_eq(base_m, "rev") || ia33_ci_eq(base_m, "rev16") || ia33_ci_eq(base_m, "rbit")) && nops == 2) {
        int rd = ia33_parse_reg(ops[0]), rm = ia33_parse_reg(ops[1]);
        if (rd < 0 || rm < 0) { ia33_err(a, "invalid %s operands", base_m); return; }
        uint16_t sub = ia33_ci_eq(base_m, "rev") ? 0x80u :
                       (ia33_ci_eq(base_m, "rev16") ? 0x90u : 0xA0u);
        emit32_inst(&a->z, (uint16_t)(0xFA90u | (uint16_t)rm),
                    (uint16_t)(0xF000u | ((uint16_t)rd << 8) | sub | (uint16_t)rm));
        return;
    }

    // ---- 乗算・除算 ----
    if ((ia33_ci_eq(base_m, "mul") || ia33_ci_eq(base_m, "muls")) && (nops == 2 || nops == 3)) {
        int rd = ia33_parse_reg(ops[0]);
        int rn = (nops == 3) ? ia33_parse_reg(ops[1]) : rd;
        int rm = ia33_parse_reg(ops[nops - 1]);
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            emit32_inst(&a->z, (uint16_t)(0xFB00u | (uint16_t)rn),
                        (uint16_t)(0xF000u | ((uint16_t)rd << 8) | (uint16_t)rm));
            return;
        }
        ia33_err(a, "invalid %s operands", base_m);
        return;
    }
    if ((ia33_ci_eq(base_m, "mla") || ia33_ci_eq(base_m, "mls")) && nops == 4) {
        int rd = ia33_parse_reg(ops[0]), rn = ia33_parse_reg(ops[1]);
        int rm = ia33_parse_reg(ops[2]), ra = ia33_parse_reg(ops[3]);
        if (rd >= 0 && rn >= 0 && rm >= 0 && ra >= 0) {
            uint16_t sub = ia33_ci_eq(base_m, "mls") ? 0x0010u : 0x0000u;
            emit32_inst(&a->z, (uint16_t)(0xFB00u | (uint16_t)rn),
                        (uint16_t)(((uint16_t)ra << 12) | ((uint16_t)rd << 8) | sub | (uint16_t)rm));
            return;
        }
        ia33_err(a, "invalid %s operands", base_m);
        return;
    }
    if ((ia33_ci_eq(base_m, "umull") || ia33_ci_eq(base_m, "umlal") ||
         ia33_ci_eq(base_m, "smull") || ia33_ci_eq(base_m, "smlal")) && nops == 4) {
        int rdlo = ia33_parse_reg(ops[0]), rdhi = ia33_parse_reg(ops[1]);
        int rn = ia33_parse_reg(ops[2]), rm = ia33_parse_reg(ops[3]);
        if (rdlo >= 0 && rdhi >= 0 && rn >= 0 && rm >= 0) {
            uint16_t op = 0xFBA0u;
            if (ia33_ci_eq(base_m, "umlal")) op = 0xFBE0u;
            else if (ia33_ci_eq(base_m, "smull")) op = 0xFB80u;
            else if (ia33_ci_eq(base_m, "smlal")) op = 0xFBC0u;
            emit32_inst(&a->z, (uint16_t)(op | (uint16_t)rn),
                        (uint16_t)(((uint16_t)rdlo << 12) | ((uint16_t)rdhi << 8) | (uint16_t)rm));
            return;
        }
        ia33_err(a, "invalid %s operands", base_m);
        return;
    }
    if ((ia33_ci_eq(base_m, "sdiv") || ia33_ci_eq(base_m, "udiv")) && nops == 3) {
        int rd = ia33_parse_reg(ops[0]), rn = ia33_parse_reg(ops[1]), rm = ia33_parse_reg(ops[2]);
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            uint16_t op = ia33_ci_eq(base_m, "udiv") ? 0xFBB0u : 0xFB90u;
            emit32_inst(&a->z, (uint16_t)(op | (uint16_t)rn),
                        (uint16_t)(0xF0F0u | ((uint16_t)rd << 8) | (uint16_t)rm));
            return;
        }
        ia33_err(a, "invalid %s operands", base_m);
        return;
    }

    // ---- シフト ----
    if ((ia33_ci_eq(base_m, "lsl") || ia33_ci_eq(base_m, "lsls") ||
         ia33_ci_eq(base_m, "lsr") || ia33_ci_eq(base_m, "lsrs") ||
         ia33_ci_eq(base_m, "asr") || ia33_ci_eq(base_m, "asrs") ||
         ia33_ci_eq(base_m, "ror") || ia33_ci_eq(base_m, "rors")) &&
        (nops == 2 || nops == 3)) {
        bool sets = (tolower((unsigned char)base_m[3]) == 's');
        int rd = ia33_parse_reg(ops[0]);
        int rn = (nops == 3) ? ia33_parse_reg(ops[1]) : rd;
        int rm = ia33_parse_reg(ops[nops - 1]);
        int64_t sh = 0;
        uint16_t stype = 0;
        if (tolower((unsigned char)base_m[0]) == 'l' && tolower((unsigned char)base_m[2]) == 'r') stype = 1;
        else if (tolower((unsigned char)base_m[0]) == 'a') stype = 2;
        else if (tolower((unsigned char)base_m[0]) == 'r') stype = 3;
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            emit32_inst(&a->z, (uint16_t)(0xFA00u | (stype << 5) | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                        (uint16_t)(0xF000u | ((uint16_t)rd << 8) | (uint16_t)rm));
            return;
        }
        if (rd >= 0 && rn >= 0 && ia33_parse_imm(a, ops[nops - 1], &sh) && sh >= 0 && sh <= 31) {
            uint16_t i3 = (uint16_t)((sh >> 2) & 7u);
            uint16_t i2 = (uint16_t)(sh & 3u);
            emit32_inst(&a->z, (uint16_t)(0xEA4Fu | (sets ? 0x0010u : 0u)),
                        (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | (i2 << 6) |
                                   (stype << 4) | (uint16_t)rn));
            return;
        }
        if (!a->err) ia33_err(a, "invalid %s operands", base_m);
        return;
    }

    // ---- 比較 ----
    if ((ia33_ci_eq(base_m, "cmp") || ia33_ci_eq(base_m, "cmn") ||
         ia33_ci_eq(base_m, "tst") || ia33_ci_eq(base_m, "teq")) && nops == 2) {
        int rn = ia33_parse_reg(ops[0]);
        int rm = ia33_parse_reg(ops[1]);
        int64_t v = 0;
        uint16_t op_r = 0xEBB0u, op_i = 0xF1B0u;
        if (ia33_ci_eq(base_m, "cmn")) { op_r = 0xEB10u; op_i = 0xF110u; }
        else if (ia33_ci_eq(base_m, "tst")) { op_r = 0xEA10u; op_i = 0xF010u; }
        else if (ia33_ci_eq(base_m, "teq")) { op_r = 0xEA90u; op_i = 0xF090u; }
        if (rn >= 0 && rm >= 0) {
            emit32_inst(&a->z, (uint16_t)(op_r | (uint16_t)rn),
                        (uint16_t)(0x0F00u | (uint16_t)rm));
            return;
        }
        if (rn >= 0 && ia33_parse_imm(a, ops[1], &v)) {
            uint32_t i, i3, i8;
            if (ia33_encode_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                emit32_inst(&a->z, (uint16_t)(op_i | (i << 10) | (uint16_t)rn),
                            (uint16_t)((i3 << 12) | 0x0F00u | i8));
                return;
            }
            ia33_err(a, "immediate 0x%llX cannot be encoded in %s", (unsigned long long)v, base_m);
            return;
        }
        if (!a->err) ia33_err(a, "invalid %s operands", base_m);
        return;
    }

    // ---- 算術・論理 ----
    {
        uint16_t op_r = 0, op_i = 0;
        bool sets = false;
        const char *m = base_m;
        size_t ml2 = strlen(m);
        if (ml2 == 4 && (m[3] == 's' || m[3] == 'S')) sets = true;
        if (strncasecmp(m, "add", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEB00u; op_i = 0xF100u; }
        else if (strncasecmp(m, "sub", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEBA0u; op_i = 0xF1A0u; }
        else if (strncasecmp(m, "adc", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEB40u; op_i = 0xF140u; }
        else if (strncasecmp(m, "sbc", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEB60u; op_i = 0xF160u; }
        else if (strncasecmp(m, "rsb", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEBC0u; op_i = 0xF1C0u; }
        else if (strncasecmp(m, "and", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA00u; op_i = 0xF000u; }
        else if (strncasecmp(m, "orr", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA40u; op_i = 0xF040u; }
        else if (strncasecmp(m, "eor", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA80u; op_i = 0xF080u; }
        else if (strncasecmp(m, "bic", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA20u; op_i = 0xF020u; }
        if (op_r != 0 && (nops == 2 || nops == 3)) {
            int rd = ia33_parse_reg(ops[0]);
            int rn = (nops == 3) ? ia33_parse_reg(ops[1]) : rd;
            int rm = ia33_parse_reg(ops[nops - 1]);
            int64_t v = 0;
            if (rd >= 0 && rn >= 0 && rm >= 0) {
                emit32_inst(&a->z, (uint16_t)(op_r | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                            (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
                return;
            }
            if (rd >= 0 && rn >= 0 && ia33_parse_imm(a, ops[nops - 1], &v)) {
                uint32_t i, i3, i8;
                if (ia33_encode_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                    emit32_inst(&a->z, (uint16_t)(op_i | (sets ? 0x0010u : 0u) | (i << 10) | (uint16_t)rn),
                                (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
                    return;
                }
                if (!sets && op_i == 0xF100u && v >= 0 && v < 4096) {
                    t_addw(&a->z, rd, rn, (uint32_t)v);
                    return;
                }
                if (!sets && op_i == 0xF1A0u && v >= 0 && v < 4096) {
                    t_subw(&a->z, rd, rn, (uint32_t)v);
                    return;
                }
                if (!a->err) ia33_err(a, "immediate 0x%llX cannot be encoded in %s",
                                     (unsigned long long)v, m);
                return;
            }
            if (!a->err) ia33_err(a, "invalid %s operands", m);
            return;
        }
    }

    ia33_err(a, "unsupported instruction or operands: '%s %s'", mnem, rest);
}

// ---- インラインアセンブラ本体 ----
static bool ia33_finish_fixups(ia33_t *a) {
    for (int i = 0; i < a->nfixes && !a->err; i++) {
        ia33_fix_t *f = &a->fixes[i];
        a->line = f->line;
        bool local = false;
        uint32_t label_off = 0;
        if (f->num >= 0) {
            if (!ia33_numlab_find(a, f->num, f->dir, f->ref_off, &label_off)) {
                ia33_err(a, "undefined local label %d%c", f->num, f->dir ? 'f' : 'b');
                break;
            }
            local = true;
        } else if (f->sym[0]) {
            if (ia33_label_find(a, f->sym, &label_off)) local = true;
        } else {
            // 定数 (絶対番地)
            local = true;
            if (f->kind == IA33_FIX_WORD) {
                patch32_le(&a->z, f->off, (uint32_t)f->add);
                continue;
            }
        }

        if (f->kind == IA33_FIX_WORD) {
            uint32_t global_off = a->base + f->off;
            if (local) {
                uint32_t abs_val = a->base + label_off + (uint32_t)f->add;
                add_local_abs_fixup(a->t, global_off, abs_val);
            } else {
                add_abs_fixup(a->t, global_off, f->sym, f->add);
            }
            continue;
        }
        if (!local) {
            if (f->kind == IA33_FIX_ADR) {
                ia33_err(a, "adr to external symbol '%s' is not supported; use ldr rN, =%s", f->sym, f->sym);
                break;
            }
            int branch = (f->kind == IA33_FIX_BL) ? 1 : (f->kind == IA33_FIX_B ? 2 : 3);
            add_branch_fixup(a->t, a->base + f->off, f->sym, f->add, branch, f->cond);
            continue;
        }
        // ローカルラベル・定数番地
        if (f->num >= 0 || f->sym[0]) {
            // label_off は一時バッファ内のオフセット。加算値を足す。
            int64_t toff = (int64_t)label_off + f->add;
            if (toff < 0 || toff > 0x7FFFFFFF) {
                ia33_err(a, "branch target is out of range");
                break;
            }
            label_off = (uint32_t)toff;
        }
        if (f->kind == IA33_FIX_ADR) {
            uint32_t pc = (a->base + f->off + 4u) & ~3u;
            int64_t tgt_abs;
            if (f->num >= 0 || f->sym[0]) tgt_abs = (int64_t)a->base + (int64_t)label_off;
            else tgt_abs = (int64_t)f->add;
            int64_t diff = tgt_abs - (int64_t)pc;
            if (diff < -4095 || diff > 4095) {
                ia33_err(a, "adr target is out of range (%lld)", (long long)diff);
                break;
            }
            ia33_patch_adr_w(&a->z, f->off, (int32_t)diff, f->reg);
            continue;
        }
        uint32_t target_abs;
        if (f->num >= 0 || f->sym[0]) target_abs = a->base + label_off;
        else target_abs = (uint32_t)f->add;
        uint32_t inst_abs = a->base + f->off;
        int64_t diff = (int64_t)target_abs - (int64_t)(inst_abs + 4u);
        if (diff & 1) {
            ia33_err(a, "branch target is not halfword aligned");
            break;
        }
        if (f->kind == IA33_FIX_BCOND) {
            if (diff < -1048576 || diff > 1048574) {
                ia33_err(a, "conditional branch target is out of range (%lld)", (long long)diff);
                break;
            }
            // patch_bcond_w はバッファ内オフセットで計算するため、差分を保つ相対位置で呼ぶ
            uint32_t tgt_rel = (uint32_t)((int64_t)f->off + 4u + diff);
            patch_bcond_w(&a->z, f->off, tgt_rel, f->cond);
        } else {
            if (diff < -16777216 || diff > 16777214) {
                ia33_err(a, "branch target is out of range (%lld)", (long long)diff);
                break;
            }
            uint32_t tgt_rel = (uint32_t)((int64_t)f->off + 4u + diff);
            patch_bw(&a->z, f->off, tgt_rel, f->kind == IA33_FIX_BL);
        }
    }
    return !a->err;
}

static void emit_inline_asm_m33(m33_ctx_t *t, const char *text, int line_no) {
    if (!text || !*text || t->diag->has_error) return;
    ia33_t a;
    memset(&a, 0, sizeof a);
    a.t = t;
    a.base = t->img.len;
    a.line = line_no;

    ia33_assemble_text(&a, text, line_no);
    if (!a.err && !t->diag->has_error) ia33_finish_fixups(&a);
    if (!a.err && !t->diag->has_error && a.z.len > 0) {
        buf_reserve(&t->img, a.z.len);
        if (t->img.cap < t->img.len + a.z.len) {
            ia33_err(&a, "out of memory");
        } else {
            memcpy(t->img.data + t->img.len, a.z.data, a.z.len);
            t->img.len += a.z.len;
        }
    }

    free(a.z.data);
    free(a.equs);
    free(a.labels);
    free(a.numlabs);
    free(a.fixes);
}
