// sgcc_inline_x86.inc — x86 (8086/186/286 16-bit) の C ソース内インラインアセンブラ
// 2026-12-16 (MIT License)
// target_x86.c から include する。asm("...") / __asm__("...") を
// 8086 の基本命令（転送・演算・分岐・スタック・文字列命令・I/O）について解釈し、
// 現在の c->code へ直接書き出す。外部シンボルは target_x86 の fixup へ回す。
#include <ctype.h>

typedef struct {
    char name[64];
    uint32_t off;
    bool is_equ;
    int64_t val;
    bool defined;
} iax_sym_t;

typedef struct {
    char name[64];
    uint32_t off;
} iax_lbl_t;

enum { IAX_REF_ABS16 = 0, IAX_REF_REL16 = 1, IAX_REF_REL8 = 2 };
typedef struct {
    uint32_t off;
    uint32_t base;
    int kind;
    char sym[140];
    int32_t add;
    int line;
} iax_ref_t;

typedef struct {
    x86_ctx_t *c;
    iax_sym_t *syms;
    int nsyms, capsym;
    iax_lbl_t *labels;
    int nlabels, caplbl;
    iax_ref_t *refs;
    int nrefs, capref;
} iax_t;

typedef struct {
    bool has_sym;
    char sym[140];
    int64_t val;
} iax_expr_t;

static bool iax_id_start(int ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_' || ch == '.' || ch == '@' || ch == '?';
}
static bool iax_id_char(int ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
           ch == '_' || ch == '.' || ch == '@' || ch == '?' || ch == '$';
}
static const char *iax_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    return p;
}
static char *iax_trim(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
    return s;
}
static bool iax_ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static void iax_err(iax_t *x, int line, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void iax_err(iax_t *x, int line, const char *fmt, ...) {
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    x86_error(x->c, NULL, "x86 inline asm: %s", msg);
    (void)line;
}

static iax_sym_t *iax_sym_find(iax_t *x, const char *name) {
    for (int i = 0; i < x->nsyms; i++)
        if (strcmp(x->syms[i].name, name) == 0) return &x->syms[i];
    return NULL;
}
static iax_sym_t *iax_sym_add(iax_t *x, const char *name) {
    iax_sym_t *s = iax_sym_find(x, name);
    if (s) return s;
    if (x->nsyms >= x->capsym) {
        int nc = x->capsym ? x->capsym * 2 : 16;
        iax_sym_t *ns = (iax_sym_t *)realloc(x->syms, (size_t)nc * sizeof(*ns));
        if (!ns) return NULL;
        x->syms = ns; x->capsym = nc;
    }
    s = &x->syms[x->nsyms++];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%.63s", name);
    return s;
}
static bool iax_label_define(iax_t *x, const char *name, uint32_t off, int line) {
    for (int i = 0; i < x->nlabels; i++)
        if (strcmp(x->labels[i].name, name) == 0) {
            iax_err(x, line, "label '%s' is already defined", name);
            return false;
        }
    if (x->nlabels >= x->caplbl) {
        int nc = x->caplbl ? x->caplbl * 2 : 16;
        iax_lbl_t *nl = (iax_lbl_t *)realloc(x->labels, (size_t)nc * sizeof(*nl));
        if (!nl) return false;
        x->labels = nl; x->caplbl = nc;
    }
    snprintf(x->labels[x->nlabels].name, sizeof x->labels[0].name, "%.63s", name);
    x->labels[x->nlabels].off = off;
    x->nlabels++;
    return true;
}
static bool iax_label_find(iax_t *x, const char *name, uint32_t *off) {
    for (int i = 0; i < x->nlabels; i++)
        if (strcmp(x->labels[i].name, name) == 0) { *off = x->labels[i].off; return true; }
    return false;
}
static void iax_ref_add(iax_t *x, uint32_t off, uint32_t base, int kind,
                        const char *sym, int32_t add, int line) {
    if (x->nrefs >= x->capref) {
        int nc = x->capref ? x->capref * 2 : 16;
        iax_ref_t *nr = (iax_ref_t *)realloc(x->refs, (size_t)nc * sizeof(*nr));
        if (!nr) return;
        x->refs = nr; x->capref = nc;
    }
    iax_ref_t *r = &x->refs[x->nrefs++];
    r->off = off; r->base = base; r->kind = kind;
    snprintf(r->sym, sizeof r->sym, "%.139s", sym);
    r->add = add; r->line = line;
}

// ---- 式 ----
static iax_expr_t iax_expr_const(int64_t v) {
    iax_expr_t e;
    memset(&e, 0, sizeof e);
    e.val = v;
    return e;
}
static iax_expr_t iax_expr_sym(const char *s, int64_t add) {
    iax_expr_t e;
    memset(&e, 0, sizeof e);
    e.has_sym = true;
    snprintf(e.sym, sizeof e.sym, "%s", s);
    e.val = add;
    return e;
}
typedef struct { iax_t *x; const char *p; int line; } iax_ep_t;
static void iax_ep_skip(iax_ep_t *e) { e->p = iax_skip_ws(e->p); }
static iax_expr_t iax_ep_or(iax_ep_t *e);

static int iax_escape(iax_ep_t *e) {
    if (*e->p != '\\') return (unsigned char)*e->p++;
    e->p++;
    char ch = *e->p++;
    switch (ch) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '0': return '\0';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    default: return (unsigned char)ch;
    }
}
static iax_expr_t iax_ep_primary(iax_ep_t *e) {
    iax_ep_skip(e);
    const char *p = e->p;
    if (*p == '(') {
        e->p++;
        iax_expr_t v = iax_ep_or(e);
        iax_ep_skip(e);
        if (*e->p == ')') e->p++;
        return v;
    }
    if (*p == '\'') {
        e->p++;
        int ch = iax_escape(e);
        if (*e->p == '\'') e->p++;
        return iax_expr_const(ch);
    }
    if (*p == '*') {
        e->p++;
        return iax_expr_const((int64_t)X86_COM_BASE + (int64_t)e->x->c->code.len);
    }
    if (*p == '$') {
        const char *q = p + 1;
        if (isxdigit((unsigned char)*q)) {
            uint64_t v = 0;
            while (isxdigit((unsigned char)*q)) {
                char h = *q++;
                int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
            e->p = q;
            return iax_expr_const((int64_t)v);
        }
        e->p++;
        return iax_expr_const((int64_t)X86_COM_BASE + (int64_t)e->x->c->code.len);
    }
    if (*p == '%' && (p[1] == '0' || p[1] == '1')) {
        const char *q = p + 1;
        uint64_t v = 0;
        while (*q == '0' || *q == '1') v = v * 2u + (uint64_t)(*q++ - '0');
        e->p = q;
        return iax_expr_const((int64_t)v);
    }
    if (isdigit((unsigned char)*p)) {
        const char *st = p;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            uint64_t v = 0;
            while (isxdigit((unsigned char)*p)) {
                char h = *p++;
                int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
            e->p = p;
            return iax_expr_const((int64_t)v);
        }
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            p += 2;
            uint64_t v = 0;
            while (*p == '0' || *p == '1') v = v * 2u + (uint64_t)(*p++ - '0');
            e->p = p;
            return iax_expr_const((int64_t)v);
        }
        const char *q = p;
        while (isalnum((unsigned char)*q)) q++;
        size_t n = (size_t)(q - p);
        if (n > 1 && (p[n - 1] == 'h' || p[n - 1] == 'H')) {
            uint64_t v = 0;
            for (size_t i = 0; i + 1 < n; i++) {
                char h = p[i];
                if (!isxdigit((unsigned char)h)) break;
                int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
            e->p = q;
            return iax_expr_const((int64_t)v);
        }
        uint64_t v = 0;
        while (p < q && isdigit((unsigned char)*p)) v = v * 10u + (uint64_t)(*p++ - '0');
        e->p = p;
        (void)st;
        return iax_expr_const((int64_t)v);
    }
    if (iax_id_start((unsigned char)*p)) {
        const char *st = p;
        while (iax_id_char((unsigned char)*p)) p++;
        int len = (int)(p - st);
        if (len > 127) len = 127;
        char nm[128];
        memcpy(nm, st, (size_t)len);
        nm[len] = '\0';
        e->p = p;
        iax_sym_t *s = iax_sym_find(e->x, nm);
        if (s && s->is_equ) return iax_expr_const(s->val);
        return iax_expr_sym(nm, 0);
    }
    if (*p) e->p++;
    return iax_expr_const(0);
}
static iax_expr_t iax_ep_unary(iax_ep_t *e) {
    iax_ep_skip(e);
    if (*e->p == '+') { e->p++; return iax_ep_unary(e); }
    if (*e->p == '-') {
        e->p++;
        iax_expr_t v = iax_ep_unary(e);
        if (!v.has_sym) v.val = -v.val;
        return v;
    }
    if (*e->p == '~') {
        e->p++;
        iax_expr_t v = iax_ep_unary(e);
        if (!v.has_sym) v.val = ~v.val;
        return v;
    }
    return iax_ep_primary(e);
}
static iax_expr_t iax_ep_mul(iax_ep_t *e) {
    iax_expr_t a = iax_ep_unary(e);
    for (;;) {
        iax_ep_skip(e);
        char op = *e->p;
        if (op != '*' && op != '/' && op != '%') break;
        e->p++;
        iax_expr_t b = iax_ep_unary(e);
        if (!a.has_sym && !b.has_sym) {
            if ((op == '/' || op == '%') && b.val == 0) a = iax_expr_const(0);
            else if (op == '*') a.val *= b.val;
            else if (op == '/') a.val /= b.val;
            else a.val %= b.val;
        } else a = iax_expr_const(0);
    }
    return a;
}
static iax_expr_t iax_ep_add(iax_ep_t *e) {
    iax_expr_t a = iax_ep_mul(e);
    for (;;) {
        iax_ep_skip(e);
        char op = *e->p;
        if (op != '+' && op != '-') break;
        e->p++;
        iax_expr_t b = iax_ep_mul(e);
        if (!a.has_sym && !b.has_sym) a.val = (op == '+') ? a.val + b.val : a.val - b.val;
        else if (op == '+' && !a.has_sym && b.has_sym) { b.val += a.val; a = b; }
        else if (op == '+' && a.has_sym && !b.has_sym) a.val += b.val;
        else if (op == '-' && a.has_sym && !b.has_sym) a.val -= b.val;
        else if (op == '-' && a.has_sym && b.has_sym && strcmp(a.sym, b.sym) == 0) a = iax_expr_const(a.val - b.val);
        else a = iax_expr_const(0);
    }
    return a;
}
static iax_expr_t iax_ep_shift(iax_ep_t *e) {
    iax_expr_t a = iax_ep_add(e);
    for (;;) {
        iax_ep_skip(e);
        int op = 0;
        if (e->p[0] == '<' && e->p[1] == '<') op = 1;
        else if (e->p[0] == '>' && e->p[1] == '>') op = 2;
        else break;
        e->p += 2;
        iax_expr_t b = iax_ep_add(e);
        if (!a.has_sym && !b.has_sym) {
            unsigned sh = (unsigned)(b.val & 63);
            a.val = op == 1 ? (int64_t)((uint64_t)a.val << sh) : (int64_t)((uint64_t)a.val >> sh);
        } else a = iax_expr_const(0);
    }
    return a;
}
static iax_expr_t iax_ep_and(iax_ep_t *e) {
    iax_expr_t a = iax_ep_shift(e);
    for (;;) {
        iax_ep_skip(e);
        if (e->p[0] != '&' || e->p[1] == '&') break;
        e->p++;
        iax_expr_t b = iax_ep_shift(e);
        if (!a.has_sym && !b.has_sym) a.val &= b.val; else a = iax_expr_const(0);
    }
    return a;
}
static iax_expr_t iax_ep_xor(iax_ep_t *e) {
    iax_expr_t a = iax_ep_and(e);
    for (;;) {
        iax_ep_skip(e);
        if (*e->p != '^') break;
        e->p++;
        iax_expr_t b = iax_ep_and(e);
        if (!a.has_sym && !b.has_sym) a.val ^= b.val; else a = iax_expr_const(0);
    }
    return a;
}
static iax_expr_t iax_ep_or(iax_ep_t *e) {
    iax_expr_t a = iax_ep_xor(e);
    for (;;) {
        iax_ep_skip(e);
        if (e->p[0] != '|' || e->p[1] == '|') break;
        e->p++;
        iax_expr_t b = iax_ep_xor(e);
        if (!a.has_sym && !b.has_sym) a.val |= b.val; else a = iax_expr_const(0);
    }
    return a;
}
static bool iax_parse_expr(iax_t *x, const char *s, int line, iax_expr_t *out) {
    iax_ep_t e;
    e.x = x; e.p = s; e.line = line;
    iax_expr_t v = iax_ep_or(&e);
    e.p = iax_skip_ws(e.p);
    if (*e.p) {
        iax_err(x, line, "unexpected text '%s' in expression", e.p);
        return false;
    }
    *out = v;
    return true;
}
static bool iax_eval_const(iax_t *x, const char *s, int line, int64_t *out) {
    iax_expr_t e;
    if (!iax_parse_expr(x, s, line, &e)) return false;
    if (e.has_sym) { iax_err(x, line, "constant expression required"); return false; }
    *out = e.val;
    return true;
}

// ---- オペランド ----
enum { IAO_NONE = 0, IAO_REG8, IAO_REG16, IAO_SREG, IAO_IMM, IAO_MEM };
typedef struct {
    int kind;
    int reg;
    int seg; // 0=なし, 1=es,2=cs,3=ss,4=ds (prefix)
    iax_expr_t expr; // IMM または MEM の変位
    int base_reg;    // 16-bit reg (0..7) or -1
    int index_reg;   // si=6, di=7 or -1
    bool has_mem;
    int size_hint;   // byte ptr / word ptr: 1 or 2
} iax_op_t;

typedef struct { const char *n; int r; } iax_reg_t;
static const iax_reg_t iax_r16[] = {
    {"ax",0},{"cx",1},{"dx",2},{"bx",3},{"sp",4},{"bp",5},{"si",6},{"di",7}
};
static const iax_reg_t iax_r8[] = {
    {"al",0},{"cl",1},{"dl",2},{"bl",3},{"ah",4},{"ch",5},{"dh",6},{"bh",7}
};
static const iax_reg_t iax_sr[] = {
    {"es",0},{"cs",1},{"ss",2},{"ds",3}
};
static int iax_find_reg(const char *s, const iax_reg_t *tab, int n) {
    for (int i = 0; i < n; i++) if (iax_ci_eq(s, tab[i].n)) return tab[i].r;
    return -1;
}

static int iax_find_top_comma(const char *s) {
    int depth = 0; bool inq = false; char q = 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (inq) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) inq = false;
            continue;
        }
        if (ch == '"' || ch == '\'') { inq = true; q = ch; continue; }
        if (ch == '[' || ch == '(') depth++;
        else if ((ch == ']' || ch == ')') && depth > 0) depth--;
        else if (ch == ',' && depth == 0) return i;
    }
    return -1;
}
static bool iax_split_operands(iax_t *x, const char *rest, int line, char *out[3], int *n) {
    *n = 0;
    const char *p = iax_skip_ws(rest);
    if (!*p) return true;
    char buf[512];
    if (strlen(p) >= sizeof buf) { iax_err(x, line, "operands are too long"); return false; }
    strcpy(buf, p);
    char *s = iax_trim(buf);
    while (*s) {
        if (*n >= 3) { iax_err(x, line, "too many operands"); return false; }
        int c = iax_find_top_comma(s);
        char *part = s;
        if (c >= 0) { s[c] = '\0'; s = s + c + 1; }
        else s = s + strlen(s);
        out[*n] = (char *)malloc(strlen(part) + 1);
        if (!out[*n]) return false;
        strcpy(out[*n], iax_trim(part));
        (*n)++;
    }
    return true;
}

static bool iax_parse_mem(iax_t *x, const char *inside, int line, iax_op_t *op) {
    // [bx+si+disp] / [disp] / [bp-4] など。レジスタ項と変位式に分ける。
    char tmp[512];
    if (strlen(inside) >= sizeof tmp) { iax_err(x, line, "memory operand is too long"); return false; }
    strcpy(tmp, inside);
    char *s = iax_trim(tmp);
    op->base_reg = -1;
    op->index_reg = -1;
    op->expr = iax_expr_const(0);
    bool have_const = false;
    char expr_buf[512];
    expr_buf[0] = '\0';
    // + / - で項に分ける（括弧の外）
    char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        int sign = 1;
        if (*p == '+') { p++; while (*p == ' ' || *p == '\t') p++; }
        else if (*p == '-') { sign = -1; p++; while (*p == ' ' || *p == '\t') p++; }
        const char *st = p;
        int depth = 0;
        while (*p) {
            if (*p == '(') depth++;
            else if (*p == ')' && depth > 0) depth--;
            else if (depth == 0 && (*p == '+' || *p == '-') && p > st) break;
            p++;
        }
        size_t len = (size_t)(p - st);
        while (len > 0 && (st[len - 1] == ' ' || st[len - 1] == '\t')) len--;
        char term[128];
        if (len >= sizeof term) { iax_err(x, line, "memory term is too long"); return false; }
        memcpy(term, st, len); term[len] = '\0';
        // 先頭の + / - を除いたレジスタ名か
        int r16 = iax_find_reg(term, iax_r16, 8);
        if (r16 >= 0) {
            if (sign < 0) { iax_err(x, line, "negative register in memory operand"); return false; }
            if (r16 == 6 || r16 == 7) {
                if (op->index_reg >= 0) { iax_err(x, line, "too many index registers"); return false; }
                op->index_reg = r16;
            } else if (r16 == 3 || r16 == 5 || r16 == 4) {
                if (op->base_reg >= 0) { iax_err(x, line, "too many base registers"); return false; }
                op->base_reg = r16;
            } else {
                iax_err(x, line, "register '%s' cannot be used in 16-bit memory operand", term);
                return false;
            }
        } else {
            // 変位式に足す
            if (expr_buf[0] && sign > 0) strncat(expr_buf, "+", sizeof expr_buf - strlen(expr_buf) - 1);
            if (sign < 0) strncat(expr_buf, "-", sizeof expr_buf - strlen(expr_buf) - 1);
            strncat(expr_buf, term, sizeof expr_buf - strlen(expr_buf) - 1);
            have_const = true;
        }
    }
    op->has_mem = true;
    if (have_const && expr_buf[0]) {
        if (!iax_parse_expr(x, expr_buf, line, &op->expr)) return false;
    } else {
        op->expr = iax_expr_const(0);
    }
    // 正規化: siを index、bx/bp を base
    if (op->base_reg < 0 && op->index_reg >= 0) {
        // [si] は base=si, indexなしとして扱う（rm=4）、[di] は rm=5
        /* handled in encoder */
    }
    return true;
}

static bool iax_parse_operand(iax_t *x, const char *s, int line, iax_op_t *op) {
    memset(op, 0, sizeof *op);
    s = iax_skip_ws(s);
    if (!*s) { op->kind = IAO_NONE; return true; }
    char buf[512];
    if (strlen(s) >= sizeof buf) { iax_err(x, line, "operand is too long"); return false; }
    strcpy(buf, s);
    char *p = iax_trim(buf);
    // セグメント上書き es:[...]
    if ((p[0] == 'e' || p[0] == 'E') && (p[1] == 's' || p[1] == 'S') && p[2] == ':') {
        op->seg = 1; p += 3; p = iax_trim(p);
    } else if ((p[0] == 'c' || p[0] == 'C') && (p[1] == 's' || p[1] == 'S') && p[2] == ':') {
        op->seg = 2; p += 3; p = iax_trim(p);
    } else if ((p[0] == 's' || p[0] == 'S') && (p[1] == 's' || p[1] == 'S') && p[2] == ':') {
        op->seg = 3; p += 3; p = iax_trim(p);
    } else if ((p[0] == 'd' || p[0] == 'D') && (p[1] == 's' || p[1] == 'S') && p[2] == ':') {
        op->seg = 4; p += 3; p = iax_trim(p);
    }
    // byte/word ptr（または byte/word [..]）を飛ばして幅のヒントにする
    for (;;) {
        char w[16]; int n = 0;
        const char *q = p;
        while (*q && isalpha((unsigned char)*q) && n < 15) w[n++] = *q++;
        w[n] = '\0';
        const char *r = iax_skip_ws(q);
        bool isb = iax_ci_eq(w, "byte");
        bool isw = iax_ci_eq(w, "word");
        if (!isb && !isw) break;
        if ((r[0] == 'p' || r[0] == 'P') && (r[1] == 't' || r[1] == 'T') &&
            (r[2] == 'r' || r[2] == 'R') && (r[3] == '\0' || isspace((unsigned char)r[3]))) {
            const char *t = iax_skip_ws(r + 3);
            if (*t) { p = (char *)t; op->size_hint = isb ? 1 : 2; continue; }
        } else if (*r == '[') {
            p = (char *)r; op->size_hint = isb ? 1 : 2; break;
        }
        break;
    }
    int r16 = iax_find_reg(p, iax_r16, 8);
    if (r16 >= 0) { op->kind = IAO_REG16; op->reg = r16; return true; }
    int r8 = iax_find_reg(p, iax_r8, 8);
    if (r8 >= 0) { op->kind = IAO_REG8; op->reg = r8; return true; }
    int sr = iax_find_reg(p, iax_sr, 4);
    if (sr >= 0) { op->kind = IAO_SREG; op->reg = sr; return true; }
    if (*p == '[') {
        const char *end = strrchr(p, ']');
        if (!end || end[1] != '\0') { iax_err(x, line, "bad memory operand"); return false; }
        int len = (int)(end - p - 1);
        char inside[512];
        if (len < 0 || len >= (int)sizeof inside) { iax_err(x, line, "memory operand is too long"); return false; }
        memcpy(inside, p + 1, (size_t)len); inside[len] = '\0';
        op->kind = IAO_MEM;
        return iax_parse_mem(x, inside, line, op);
    }
    if (*p == '#') p++;
    op->kind = IAO_IMM;
    return iax_parse_expr(x, p, line, &op->expr);
}

// ---- 書き出し ----
static void iax_emit_seg(iax_t *x, int seg) {
    if (seg == 1) xb8(&x->c->code, 0x26);
    else if (seg == 2) xb8(&x->c->code, 0x2E);
    else if (seg == 3) xb8(&x->c->code, 0x36);
    else if (seg == 4) xb8(&x->c->code, 0x3E);
}
static void iax_emit_imm8(iax_t *x, iax_expr_t *e, int line) {
    if (!e->has_sym) {
        if (e->val < -128 || e->val > 255) iax_err(x, line, "8-bit value is out of range");
        xb8(&x->c->code, (uint8_t)e->val);
        return;
    }
    iax_err(x, line, "symbol cannot be used as an 8-bit immediate");
    xb8(&x->c->code, 0);
}
static void iax_emit_imm16(iax_t *x, iax_expr_t *e, int line, bool rel) {
    uint32_t off = x->c->code.len;
    xb16(&x->c->code, 0);
    if (!e->has_sym) {
        if (rel) {
            int32_t d = (int32_t)e->val - (int32_t)(off + 2u);
            xb_patch16(&x->c->code, off, (uint16_t)d);
        } else {
            if (e->val < -32768 || e->val > 65535)
                iax_err(x, line, "16-bit value is out of range");
            xb_patch16(&x->c->code, off, (uint16_t)e->val);
        }
        return;
    }
    iax_ref_add(x, off, off, IAX_REF_ABS16, e->sym, (int32_t)e->val, line);
    (void)rel;
}
static void iax_emit_rel16(iax_t *x, iax_expr_t *e, int line, uint32_t ins_off) {
    xb16(&x->c->code, 0);
    if (!e->has_sym) {
        int32_t d = (int32_t)e->val - (int32_t)(ins_off + 3u);
        xb_patch16(&x->c->code, ins_off + 1u, (uint16_t)d);
        return;
    }
    iax_ref_add(x, ins_off, ins_off + 3u, IAX_REF_REL16, e->sym, (int32_t)e->val, line);
}
static void iax_emit_rel8(iax_t *x, iax_expr_t *e, int line, uint32_t operand_off) {
    if (e->has_sym) {
        iax_ref_add(x, operand_off, operand_off + 1u, IAX_REF_REL8, e->sym, (int32_t)e->val, line);
        xb8(&x->c->code, 0);
        return;
    }
    int32_t d = (int32_t)e->val - (int32_t)(operand_off + 1u);
    if (d < -128 || d > 127) iax_err(x, line, "short branch target is out of range");
    xb8(&x->c->code, (uint8_t)d);
}

// r/m オペランドの modrm + 変位を書く。regfield は /r のレジスタ番号
static void iax_emit_rm(iax_t *x, int regfield, const iax_op_t *rm, int line) {
    if (rm->kind == IAO_REG16 || rm->kind == IAO_REG8 || rm->kind == IAO_SREG) {
        xb8(&x->c->code, (uint8_t)(0xC0u | ((uint8_t)regfield << 3) | (uint8_t)rm->reg));
        return;
    }
    if (rm->kind != IAO_MEM) {
        iax_err(x, line, "expected register or memory operand");
        return;
    }
    int base = rm->base_reg, idx = rm->index_reg;
    // [si]/[di] は base 扱い
    if (base < 0 && idx >= 0) { base = idx; idx = -1; }
    int mod = 0, rmcode = 0;
    bool has_disp = true;
    if (base < 0) {
        // 直接番地
        if (rm->expr.has_sym || rm->expr.val != 0) {
            xb8(&x->c->code, (uint8_t)((0u << 6) | ((uint8_t)regfield << 3) | 6u));
            iax_emit_imm16(x, (iax_expr_t *)&rm->expr, line, false);
        } else {
            xb8(&x->c->code, (uint8_t)(((uint8_t)regfield << 3) | 6u));
            xb16(&x->c->code, 0);
        }
        return;
    }
    // ペアの決定
    if (base == 3 || base == 5) { // bx or bp
        if (idx == 6) rmcode = (base == 3) ? 0 : 2;      // bx+si / bp+si
        else if (idx == 7) rmcode = (base == 3) ? 1 : 3;  // bx+di / bp+di
        else if (idx < 0) rmcode = (base == 3) ? 7 : 6;   // bx / bp
        else { iax_err(x, line, "invalid base/index registers in memory operand"); return; }
    } else if (base == 6 || base == 7) { // si/di without bx/bp
        if (idx >= 0) { iax_err(x, line, "invalid base/index registers in memory operand"); return; }
        rmcode = (base == 6) ? 4 : 5;
    } else if (base == 4) { // sp not valid
        iax_err(x, line, "SP cannot be used as a 16-bit memory register");
        return;
    } else {
        iax_err(x, line, "invalid memory base register");
        return;
    }
    // 変位の大きさ
    if (!rm->expr.has_sym) {
        int64_t v = rm->expr.val;
        if (v == 0 && rmcode != 6) { mod = 0; has_disp = false; }
        else if (v >= -128 && v <= 127) { mod = 1; }
        else if (v >= -32768 && v <= 65535) { mod = 2; }
        else { iax_err(x, line, "displacement is out of range"); mod = 2; }
    } else {
        mod = 2;
    }
    if (rmcode == 6 && mod == 0) { mod = 1; } // [bp] は disp8=0 にする
    xb8(&x->c->code, (uint8_t)(((uint8_t)mod << 6) | ((uint8_t)regfield << 3) | (uint8_t)rmcode));
    if (!has_disp) return;
    if (mod == 1) {
        int64_t v = rm->expr.val;
        if (v < -128 || v > 127) { iax_err(x, line, "displacement is out of range"); v = 0; }
        xb8(&x->c->code, (uint8_t)v);
    } else {
        if (!rm->expr.has_sym) {
            int64_t v = rm->expr.val;
            if (v < -32768 || v > 65535) iax_err(x, line, "displacement is out of range");
            xb16(&x->c->code, (uint16_t)v);
        } else {
            iax_emit_imm16(x, (iax_expr_t *)&rm->expr, line, false);
        }
    }
}

static int iax_alu_op(const char *m) {
    static const char *const ops[] = {
        "add","or","adc","sbb","and","sub","xor","cmp"
    };
    for (int i = 0; i < 8; i++) if (iax_ci_eq(m, ops[i])) return i;
    return -1;
}
static int iax_cc_code(const char *m) {
    static const struct { const char *n; int c; } t[] = {
        {"jo",0},{"jno",1},{"jb",2},{"jc",2},{"jnae",2},{"jae",3},{"jnb",3},{"jnc",3},
        {"je",4},{"jz",4},{"jne",5},{"jnz",5},{"jbe",6},{"jna",6},{"ja",7},{"jnbe",7},
        {"js",8},{"jns",9},{"jp",10},{"jpe",10},{"jnp",11},{"jpo",11},
        {"jl",12},{"jnge",12},{"jge",13},{"jnl",13},{"jle",14},{"jng",14},
        {"jg",15},{"jnle",15}
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (iax_ci_eq(m, t[i].n)) return t[i].c;
    return -1;
}
static int iax_shift_code(const char *m) {
    static const char *const s[] = {"rol","ror","rcl","rcr","shl","sal","shr","sar"};
    static const int v[] = {0,1,2,3,4,4,5,7};
    for (unsigned i = 0; i < sizeof s / sizeof s[0]; i++)
        if (iax_ci_eq(m, s[i])) return v[i];
    return -1;
}
static bool iax_word_is_directive(const char *w) {
    static const char *const d[] = {
        "byte","db","word","dw","ascii","asciiz","asciz","string","fill","space",
        "skip","zero","resb","align","balign","p2align","equ","set",NULL
    };
    for (int i = 0; d[i]; i++) if (iax_ci_eq(w, d[i])) return true;
    return false;
}
static bool iax_word_is_mnem(const char *w) {
    static const char *const m[] = {
        "nop","hlt","cli","sti","cld","std","clc","stc","cmc","cbw","cwd","pushf",
        "popf","lahf","sahf","ret","retf","iret","into","daa","das","aaa","aas",
        "mov","add","or","adc","sbb","and","sub","xor","cmp","test","inc","dec",
        "not","neg","mul","imul","div","idiv","push","pop","lea","xchg","jmp",
        "call","loop","loope","loopne","jcxz","int","in","out","movsb","movsw",
        "stosb","stosw","lodsb","lodsw","scasb","scasw","cmpsb","cmpsw","shl",
        "sal","shr","sar","rol","ror","rcl","rcr","rep","repe","repz","repne",
        "repnz","wait","xlat",NULL
    };
    for (int i = 0; m[i]; i++) if (iax_ci_eq(w, m[i])) return true;
    if (iax_cc_code(w) >= 0) return true;
    return false;
}
static bool iax_looks_like_line(const char *s) {
    s = iax_skip_ws(s);
    if (!*s) return false;
    if (*s == '.') return true;
    if (!iax_id_start((unsigned char)*s)) return false;
    char w[32]; int n = 0;
    const char *p = s;
    while (iax_id_char((unsigned char)*p) && n < 31) w[n++] = *p++;
    w[n] = '\0';
    const char *q = iax_skip_ws(p);
    if (*q == ':') return true;
    if (*q == '=' && q[1] != '=') return true;
    if ((iax_ci_eq(w, "byte") || iax_word_is_mnem(w)) && !iax_ci_eq(w, "set") && !iax_ci_eq(w, "equ"))
        return true;
    return false;
}

static bool iax_emit_insn(iax_t *x, const char *mnem, const char *rest, int line) {
    char *parts[3] = {0,0,0}; int np = 0;
    if (!iax_split_operands(x, rest, line, parts, &np)) return false;
    iax_op_t op[2];
    memset(op, 0, sizeof op);
    bool ok = true;
    for (int i = 0; i < np; i++)
        if (!iax_parse_operand(x, parts[i], line, &op[i])) ok = false;
    for (int i = 0; i < 3; i++) free(parts[i]);
    if (!ok) return false;
    int segpfx = 0;
    for (int i = 0; i < np; i++) if (op[i].seg) { segpfx = op[i].seg; break; }
    if (segpfx) iax_emit_seg(x, segpfx);
    // プレフィックス: rep/repe/repz/repne/repnz、lock
    if (iax_ci_eq(mnem, "rep") || iax_ci_eq(mnem, "repe") || iax_ci_eq(mnem, "repz") ||
        iax_ci_eq(mnem, "repne") || iax_ci_eq(mnem, "repnz")) {
        // 後ろに残る命令を再帰処理する（rest 全体が命令）
        xb8(&x->c->code, (iax_ci_eq(mnem, "repne") || iax_ci_eq(mnem, "repnz")) ? 0xF2 : 0xF3);
        char b[256]; if (strlen(rest) >= sizeof b) { iax_err(x, line, "line is too long"); return false; }
        strcpy(b, rest); char *s = iax_trim(b);
        char *p = s;
        while (*p && !isspace((unsigned char)*p)) p++;
        char save = *p; *p = '\0';
        char *rr = save ? iax_trim(p + 1) : p;
        bool r = iax_emit_insn(x, s, rr, line);
        *p = save;
        return r;
    }
    if (iax_ci_eq(mnem, "lock")) {
        xb8(&x->c->code, 0xF0);
        char b[256]; if (strlen(rest) >= sizeof b) { iax_err(x, line, "line is too long"); return false; }
        strcpy(b, rest); char *s = iax_trim(b);
        char *p = s;
        while (*p && !isspace((unsigned char)*p)) p++;
        char save = *p; *p = '\0';
        char *rr = save ? iax_trim(p + 1) : p;
        bool r = iax_emit_insn(x, s, rr, line);
        *p = save;
        return r;
    }
    struct { const char *n; uint8_t op; } imp[] = {
        {"nop",0x90},{"hlt",0xF4},{"cli",0xFA},{"sti",0xFB},{"cld",0xFC},{"std",0xFD},
        {"clc",0xF8},{"stc",0xF9},{"cmc",0xF5},{"cbw",0x98},{"cwd",0x99},{"pushf",0x9C},
        {"popf",0x9D},{"lahf",0x9F},{"sahf",0x9E},{"iret",0xCF},{"into",0xCE},{"daa",0x27},
        {"das",0x2F},{"aaa",0x37},{"aas",0x3F},{"wait",0x9B},{"xlat",0xD7},
        {"movsb",0xA4},{"movsw",0xA5},{"stosb",0xAA},{"stosw",0xAB},{"lodsb",0xAC},
        {"lodsw",0xAD},{"scasb",0xAE},{"scasw",0xAF},{"cmpsb",0xA6},{"cmpsw",0xA7}
    };
    for (unsigned i = 0; i < sizeof imp / sizeof imp[0]; i++) {
        if (!iax_ci_eq(mnem, imp[i].n)) continue;
        if (np != 0) { iax_err(x, line, "'%s' takes no operands", mnem); return false; }
        xb8(&x->c->code, imp[i].op);
        return true;
    }
    if (iax_ci_eq(mnem, "ret") || iax_ci_eq(mnem, "retf")) {
        bool far = iax_ci_eq(mnem, "retf");
        if (np == 0) { xb8(&x->c->code, far ? 0xCB : 0xC3); return true; }
        if (np == 1 && op[0].kind == IAO_IMM && !op[0].expr.has_sym) {
            xb8(&x->c->code, far ? 0xCA : 0xC2);
            xb16(&x->c->code, (uint16_t)op[0].expr.val);
            return true;
        }
        iax_err(x, line, "bad operands for %s", mnem);
        return false;
    }
    if (iax_ci_eq(mnem, "aam") || iax_ci_eq(mnem, "aad")) {
        xb8(&x->c->code, iax_ci_eq(mnem, "aam") ? 0xD4 : 0xD5);
        if (np == 0) xb8(&x->c->code, 0x0A);
        else if (np == 1 && op[0].kind == IAO_IMM && !op[0].expr.has_sym)
            xb8(&x->c->code, (uint8_t)op[0].expr.val);
        else { iax_err(x, line, "bad operand for %s", mnem); return false; }
        return true;
    }
    if (iax_ci_eq(mnem, "int")) {
        if (np != 1 || op[0].kind != IAO_IMM || op[0].expr.has_sym) {
            iax_err(x, line, "INT needs an 8-bit constant"); return false;
        }
        xb8(&x->c->code, 0xCD);
        xb8(&x->c->code, (uint8_t)op[0].expr.val);
        return true;
    }
    if (iax_ci_eq(mnem, "mov")) {
        if (np != 2) { iax_err(x, line, "MOV needs two operands"); return false; }
        iax_op_t *d = &op[0], *s = &op[1];
        if (d->kind == IAO_SREG) {
            if (s->kind == IAO_REG16 || s->kind == IAO_MEM) {
                xb8(&x->c->code, 0x8E);
                iax_emit_rm(x, d->reg, s, line);
                return true;
            }
            iax_err(x, line, "bad operands for MOV"); return false;
        }
        if (s->kind == IAO_SREG) {
            if (d->kind == IAO_REG16 || d->kind == IAO_MEM) {
                xb8(&x->c->code, 0x8C);
                iax_emit_rm(x, s->reg, d, line);
                return true;
            }
            iax_err(x, line, "bad operands for MOV"); return false;
        }
        if (d->kind == IAO_REG8 || d->kind == IAO_REG16) {
            int is16 = (d->kind == IAO_REG16);
            if (s->kind == IAO_IMM) {
                if (is16) {
                    xb8(&x->c->code, (uint8_t)(0xB8u + (uint8_t)d->reg));
                    iax_emit_imm16(x, &s->expr, line, false);
                } else {
                    xb8(&x->c->code, (uint8_t)(0xB0u + (uint8_t)d->reg));
                    iax_emit_imm8(x, &s->expr, line);
                }
                return true;
            }
            if ((is16 && s->kind == IAO_REG16) || (!is16 && s->kind == IAO_REG8)) {
                xb8(&x->c->code, is16 ? 0x89 : 0x88);
                iax_emit_rm(x, d->reg, s, line);
                return true;
            }
            if (s->kind == IAO_MEM) {
                xb8(&x->c->code, is16 ? 0x8B : 0x8A);
                iax_emit_rm(x, d->reg, s, line);
                return true;
            }
            iax_err(x, line, "bad operands for MOV"); return false;
        }
        if (d->kind == IAO_MEM) {
            if (s->kind == IAO_REG16 || s->kind == IAO_REG8) {
                int is16 = (s->kind == IAO_REG16);
                xb8(&x->c->code, is16 ? 0x89 : 0x88);
                iax_emit_rm(x, s->reg, d, line);
                return true;
            }
            if (s->kind == IAO_IMM) {
                bool is16 = (d->size_hint != 1);
                xb8(&x->c->code, is16 ? 0xC7 : 0xC6);
                iax_emit_rm(x, 0, d, line);
                if (is16) iax_emit_imm16(x, &s->expr, line, false);
                else iax_emit_imm8(x, &s->expr, line);
                return true;
            }
        }
        iax_err(x, line, "bad operands for MOV"); return false;
    }
    int alu = iax_alu_op(mnem);
    if (alu >= 0) {
        if (np == 2) {
            iax_op_t *d = &op[0], *s = &op[1];
            if (d->kind == IAO_MEM || d->kind == IAO_REG8 || d->kind == IAO_REG16) {
                int w = (d->kind == IAO_REG8) ? 0 : 1;
                if (s->kind == IAO_IMM) {
                    if (d->kind == IAO_REG8 || d->kind == IAO_REG16) {
                        if (d->kind == IAO_REG16 && d->reg == 0) {
                            xb8(&x->c->code, (uint8_t)(0x05 + alu * 8));
                            iax_emit_imm16(x, &s->expr, line, false);
                            return true;
                        }
                        if (d->kind == IAO_REG8 && d->reg == 0) {
                            xb8(&x->c->code, (uint8_t)(0x04 + alu * 8));
                            iax_emit_imm8(x, &s->expr, line);
                            return true;
                        }
                    }
                    xb8(&x->c->code, w ? 0x81 : 0x80);
                    iax_emit_rm(x, alu, d, line);
                    if (w) iax_emit_imm16(x, &s->expr, line, false);
                    else iax_emit_imm8(x, &s->expr, line);
                    return true;
                }
                if (d->kind == IAO_REG8 && s->kind == IAO_REG8) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 0));
                    iax_emit_rm(x, s->reg, d, line); return true;
                }
                if (d->kind == IAO_REG16 && s->kind == IAO_REG16) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 1));
                    iax_emit_rm(x, s->reg, d, line); return true;
                }
                if (d->kind == IAO_REG16 && s->kind == IAO_MEM) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 3));
                    iax_emit_rm(x, d->reg, s, line); return true;
                }
                if (d->kind == IAO_REG8 && s->kind == IAO_MEM) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 2));
                    iax_emit_rm(x, d->reg, s, line); return true;
                }
                if (d->kind == IAO_MEM && s->kind == IAO_REG16) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 1));
                    iax_emit_rm(x, s->reg, d, line); return true;
                }
                if (d->kind == IAO_MEM && s->kind == IAO_REG8) {
                    xb8(&x->c->code, (uint8_t)(alu * 8 + 0));
                    iax_emit_rm(x, s->reg, d, line); return true;
                }
            }
        }
        iax_err(x, line, "bad operands for %s", mnem); return false;
    }
    if (iax_ci_eq(mnem, "test")) {
        if (np != 2) { iax_err(x, line, "TEST needs two operands"); return false; }
        iax_op_t *d = &op[0], *s = &op[1];
        if (s->kind == IAO_IMM) {
            int w = (d->kind == IAO_REG8) ? 0 : 1;
            if (d->kind == IAO_REG8 && d->reg == 0) {
                xb8(&x->c->code, 0xA8); iax_emit_imm8(x, &s->expr, line); return true;
            }
            if (d->kind == IAO_REG16 && d->reg == 0) {
                xb8(&x->c->code, 0xA9); iax_emit_imm16(x, &s->expr, line, false); return true;
            }
            xb8(&x->c->code, w ? 0xF7 : 0xF6);
            iax_emit_rm(x, 0, d, line);
            if (w) iax_emit_imm16(x, &s->expr, line, false); else iax_emit_imm8(x, &s->expr, line);
            return true;
        }
        if ((d->kind == IAO_REG8 && s->kind == IAO_REG8) ||
            (d->kind == IAO_MEM && s->kind == IAO_REG8)) {
            xb8(&x->c->code, 0x84); iax_emit_rm(x, s->reg, d, line); return true;
        }
        if ((d->kind == IAO_REG16 && s->kind == IAO_REG16) ||
            (d->kind == IAO_MEM && s->kind == IAO_REG16)) {
            xb8(&x->c->code, 0x85); iax_emit_rm(x, s->reg, d, line); return true;
        }
        iax_err(x, line, "bad operands for TEST"); return false;
    }
    if (iax_ci_eq(mnem, "inc") || iax_ci_eq(mnem, "dec")) {
        if (np != 1) { iax_err(x, line, "%s needs one operand", mnem); return false; }
        int isdec = iax_ci_eq(mnem, "dec");
        if (op[0].kind == IAO_REG16) {
            xb8(&x->c->code, (uint8_t)((isdec ? 0x48 : 0x40) + op[0].reg)); return true;
        }
        if (op[0].kind == IAO_REG8 || op[0].kind == IAO_MEM) {
            int w = (op[0].kind == IAO_MEM) ? 1 : 0;
            xb8(&x->c->code, w ? 0xFF : 0xFE);
            iax_emit_rm(x, isdec ? 1 : 0, &op[0], line); return true;
        }
        iax_err(x, line, "bad operand for %s", mnem); return false;
    }
    if (iax_ci_eq(mnem, "not") || iax_ci_eq(mnem, "neg") || iax_ci_eq(mnem, "mul") ||
        iax_ci_eq(mnem, "imul") || iax_ci_eq(mnem, "div") || iax_ci_eq(mnem, "idiv")) {
        if (np != 1) { iax_err(x, line, "%s needs one operand", mnem); return false; }
        int sub = iax_ci_eq(mnem, "not") ? 2 : iax_ci_eq(mnem, "neg") ? 3 :
                  iax_ci_eq(mnem, "mul") ? 4 : iax_ci_eq(mnem, "imul") ? 5 :
                  iax_ci_eq(mnem, "div") ? 6 : 7;
        int w = (op[0].kind == IAO_REG8) ? 0 : 1;
        xb8(&x->c->code, w ? 0xF7 : 0xF6);
        iax_emit_rm(x, sub, &op[0], line);
        return true;
    }
    if (iax_ci_eq(mnem, "push") || iax_ci_eq(mnem, "pop")) {
        bool push = iax_ci_eq(mnem, "push");
        if (np != 1) { iax_err(x, line, "%s needs one operand", mnem); return false; }
        iax_op_t *o = &op[0];
        if (o->kind == IAO_REG16) {
            xb8(&x->c->code, (uint8_t)((push ? 0x50 : 0x58) + o->reg)); return true;
        }
        if (o->kind == IAO_SREG) {
            static const uint8_t po[4] = {0x06, 0x0E, 0x16, 0x1E};
            static const uint8_t pp[4] = {0x07, 0x00, 0x17, 0x1F};
            if (!push && o->reg == 1) { iax_err(x, line, "POP CS is not valid"); return false; }
            xb8(&x->c->code, push ? po[o->reg] : pp[o->reg]); return true;
        }
        if (o->kind == IAO_MEM) {
            xb8(&x->c->code, push ? 0xFF : 0x8F);
            iax_emit_rm(x, push ? 6 : 0, o, line); return true;
        }
        if (o->kind == IAO_IMM && push) {
            if (x->c->cpu == X86_CPU_8086) {
                iax_err(x, line, "PUSH immediate requires --cpu=186 or 286");
                return false;
            }
            if (!o->expr.has_sym && o->expr.val >= -128 && o->expr.val <= 127) {
                xb8(&x->c->code, 0x6A); xb8(&x->c->code, (uint8_t)o->expr.val);
            } else {
                xb8(&x->c->code, 0x68); iax_emit_imm16(x, &o->expr, line, false);
            }
            return true;
        }
        iax_err(x, line, "bad operand for %s", mnem); return false;
    }
    if (iax_ci_eq(mnem, "lea")) {
        if (np != 2 || op[0].kind != IAO_REG16 || op[1].kind != IAO_MEM) {
            iax_err(x, line, "LEA needs register, memory"); return false;
        }
        xb8(&x->c->code, 0x8D);
        iax_emit_rm(x, op[0].reg, &op[1], line);
        return true;
    }
    if (iax_ci_eq(mnem, "xchg")) {
        if (np != 2) { iax_err(x, line, "XCHG needs two operands"); return false; }
        iax_op_t *a = &op[0], *b = &op[1];
        if (a->kind == IAO_REG16 && b->kind == IAO_REG16) {
            if (a->reg == 0) { xb8(&x->c->code, (uint8_t)(0x90 + b->reg)); return true; }
            if (b->reg == 0) { xb8(&x->c->code, (uint8_t)(0x90 + a->reg)); return true; }
            xb8(&x->c->code, 0x87); iax_emit_rm(x, a->reg, b, line); return true;
        }
        if ((a->kind == IAO_REG8 && b->kind == IAO_REG8) ||
            (a->kind == IAO_MEM && b->kind == IAO_REG8) ||
            (a->kind == IAO_REG8 && b->kind == IAO_MEM)) {
            xb8(&x->c->code, 0x86);
            if (a->kind == IAO_REG8) iax_emit_rm(x, a->reg, b, line);
            else iax_emit_rm(x, b->reg, a, line);
            return true;
        }
        if ((a->kind == IAO_REG16 && b->kind == IAO_MEM) ||
            (a->kind == IAO_MEM && b->kind == IAO_REG16)) {
            xb8(&x->c->code, 0x87);
            if (a->kind == IAO_REG16) iax_emit_rm(x, a->reg, b, line);
            else iax_emit_rm(x, b->reg, a, line);
            return true;
        }
        iax_err(x, line, "bad operands for XCHG"); return false;
    }
    if (iax_ci_eq(mnem, "jmp") || iax_ci_eq(mnem, "call")) {
        bool is_call = iax_ci_eq(mnem, "call");
        if (np != 1) { iax_err(x, line, "%s needs one operand", mnem); return false; }
        iax_op_t *o = &op[0];
        if (o->kind == IAO_IMM) {
            uint32_t io = x->c->code.len;
            xb8(&x->c->code, is_call ? 0xE8 : 0xE9);
            iax_emit_rel16(x, &o->expr, line, io);
            return true;
        }
        if (o->kind == IAO_REG16 || o->kind == IAO_MEM) {
            xb8(&x->c->code, 0xFF);
            iax_emit_rm(x, is_call ? 2 : 4, o, line);
            return true;
        }
        iax_err(x, line, "bad operand for %s", mnem); return false;
    }
    int cc = iax_cc_code(mnem);
    if (cc >= 0) {
        if (np != 1 || op[0].kind != IAO_IMM) {
            iax_err(x, line, "%s needs a label", mnem); return false;
        }
        // 8086 には近い Jcc が無いので、逆の短い分岐 + JMP rel16 にする
        xb8(&x->c->code, (uint8_t)(0x70u + (uint8_t)(cc ^ 1)));
        xb8(&x->c->code, 0x03);
        uint32_t jo = x->c->code.len;
        xb8(&x->c->code, 0xE9);
        iax_emit_rel16(x, &op[0].expr, line, jo);
        return true;
    }
    if (iax_ci_eq(mnem, "loop") || iax_ci_eq(mnem, "loope") || iax_ci_eq(mnem, "loopne") ||
        iax_ci_eq(mnem, "jcxz")) {
        if (np != 1 || op[0].kind != IAO_IMM) { iax_err(x, line, "%s needs a label", mnem); return false; }
        uint8_t opc = iax_ci_eq(mnem, "loop") ? 0xE2 : iax_ci_eq(mnem, "loope") ? 0xE1 :
                      iax_ci_eq(mnem, "loopne") ? 0xE0 : 0xE3;
        xb8(&x->c->code, opc);
        uint32_t po = x->c->code.len;
        iax_emit_rel8(x, &op[0].expr, line, po);
        return true;
    }
    if (iax_ci_eq(mnem, "in") || iax_ci_eq(mnem, "out")) {
        bool is_in = iax_ci_eq(mnem, "in");
        if (np != 2) { iax_err(x, line, "%s needs two operands", mnem); return false; }
        iax_op_t *a = &op[0], *b = &op[1];
        if (is_in && (a->kind == IAO_REG8 || a->kind == IAO_REG16) && a->reg == 0) {
            if (b->kind == IAO_IMM && !b->expr.has_sym) {
                xb8(&x->c->code, a->kind == IAO_REG8 ? 0xE4 : 0xE5);
                xb8(&x->c->code, (uint8_t)b->expr.val); return true;
            }
            if (b->kind == IAO_REG16 && b->reg == 2) {
                xb8(&x->c->code, a->kind == IAO_REG8 ? 0xEC : 0xED); return true;
            }
        }
        if (!is_in && (b->kind == IAO_REG8 || b->kind == IAO_REG16) && b->reg == 0) {
            if (a->kind == IAO_IMM && !a->expr.has_sym) {
                xb8(&x->c->code, b->kind == IAO_REG8 ? 0xE6 : 0xE7);
                xb8(&x->c->code, (uint8_t)a->expr.val); return true;
            }
            if (a->kind == IAO_REG16 && a->reg == 2) {
                xb8(&x->c->code, b->kind == IAO_REG8 ? 0xEE : 0xEF); return true;
            }
        }
        iax_err(x, line, "bad operands for %s", mnem); return false;
    }
    int sh = iax_shift_code(mnem);
    if (sh >= 0) {
        if (np != 2) { iax_err(x, line, "%s needs two operands", mnem); return false; }
        iax_op_t *d = &op[0], *cnt = &op[1];
        int w = (d->kind == IAO_REG8) ? 0 : 1;
        if (cnt->kind == IAO_IMM && cnt->expr.val == 1) {
            xb8(&x->c->code, w ? 0xD1 : 0xD0);
            iax_emit_rm(x, sh, d, line); return true;
        }
        if (cnt->kind == IAO_REG8 && cnt->reg == 1) { // cl
            xb8(&x->c->code, w ? 0xD3 : 0xD2);
            iax_emit_rm(x, sh, d, line); return true;
        }
        if (cnt->kind == IAO_IMM) {
            if (x->c->cpu == X86_CPU_8086) {
                iax_err(x, line, "shift by immediate requires --cpu=186 or 286");
                return false;
            }
            xb8(&x->c->code, w ? 0xC1 : 0xC0);
            iax_emit_rm(x, sh, d, line);
            iax_emit_imm8(x, &cnt->expr, line);
            return true;
        }
        iax_err(x, line, "bad shift count for %s", mnem); return false;
    }
    iax_err(x, line, "unknown instruction '%s'", mnem);
    return false;
}

// ---- ディレクティブ・行処理 ----
static char **iax_split_commas(const char *s, int *nout) {
    *nout = 0;
    char **list = NULL; int cap = 0;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *st = p;
        int depth = 0; bool inq = false; char q = 0;
        while (*p) {
            char ch = *p;
            if (inq) {
                if (ch == '\\' && p[1]) { p += 2; continue; }
                if (ch == q) inq = false;
                p++; continue;
            }
            if (ch == '"' || ch == '\'') { inq = true; q = ch; p++; continue; }
            if (ch == '[' || ch == '(') depth++;
            else if ((ch == ']' || ch == ')') && depth > 0) depth--;
            else if (ch == ',' && depth == 0) break;
            p++;
        }
        size_t len = (size_t)(p - st);
        while (len > 0 && (st[len - 1] == ' ' || st[len - 1] == '\t')) len--;
        char *tok = (char *)malloc(len + 1);
        if (!tok) break;
        memcpy(tok, st, len); tok[len] = '\0';
        if (*nout >= cap) {
            int nc = cap ? cap * 2 : 8;
            char **nl = (char **)realloc(list, (size_t)nc * sizeof(char *));
            if (!nl) { free(tok); break; }
            list = nl; cap = nc;
        }
        list[(*nout)++] = tok;
        if (*p == ',') p++; else break;
    }
    return list;
}
static void iax_free_list(char **l, int n) { for (int i = 0; i < n; i++) free(l[i]); free(l); }
static bool iax_parse_string(const char *s, xbuf_t *out, bool nul) {
    const char *p = iax_skip_ws(s);
    if (*p != '"' && *p != '\'') return false;
    char q = *p++;
    for (;;) {
        if (!*p) return false;
        if (*p == q) { p++; break; }
        if (*p == '\\' && p[1]) {
            p++;
            char ch = *p++;
            switch (ch) {
            case 'n': xb8(out, '\n'); break;
            case 'r': xb8(out, '\r'); break;
            case 't': xb8(out, '\t'); break;
            case '0': xb8(out, '\0'); break;
            case '\\': xb8(out, '\\'); break;
            case '"': xb8(out, '"'); break;
            case '\'': xb8(out, '\''); break;
            default: xb8(out, (uint8_t)ch); break;
            }
        } else xb8(out, (uint8_t)*p++);
    }
    if (nul) xb8(out, 0);
    return true;
}
static bool iax_define_equ(iax_t *x, const char *nm, const char *rhs, int line) {
    int64_t v = 0;
    if (!iax_eval_const(x, rhs, line, &v)) return false;
    iax_sym_t *s = iax_sym_add(x, nm);
    if (!s) return false;
    if (s->defined) { iax_err(x, line, "symbol '%s' is already defined", nm); return false; }
    s->is_equ = true; s->defined = true; s->val = v;
    return true;
}
static bool iax_emit_directive(iax_t *x, const char *name, const char *args, int line) {
    const char *d = name;
    if (*d == '.') d++;
    if (iax_ci_eq(d, "byte") || iax_ci_eq(d, "db")) {
        int n = 0; char **l = iax_split_commas(args, &n);
        bool ok = n > 0;
        for (int i = 0; i < n && ok; i++) {
            const char *s = iax_skip_ws(l[i]);
            if (*s == '"' || *s == '\'') {
                xbuf_t b = {0};
                if (!iax_parse_string(s, &b, false)) { iax_err(x, line, "bad string in .byte"); ok = false; }
                else for (uint32_t k = 0; k < b.len; k++) xb8(&x->c->code, b.data[k]);
                free(b.data);
            } else {
                iax_expr_t e;
                ok = iax_parse_expr(x, s, line, &e);
                if (ok && e.has_sym) { iax_err(x, line, "symbol in .byte is not supported"); ok = false; }
                if (ok) {
                    if (e.val < -128 || e.val > 255) { iax_err(x, line, "8-bit value is out of range"); ok = false; }
                    else xb8(&x->c->code, (uint8_t)e.val);
                }
            }
        }
        iax_free_list(l, n);
        return ok;
    }
    if (iax_ci_eq(d, "word") || iax_ci_eq(d, "dw")) {
        int n = 0; char **l = iax_split_commas(args, &n);
        bool ok = n > 0;
        for (int i = 0; i < n && ok; i++) {
            iax_expr_t e;
            ok = iax_parse_expr(x, l[i], line, &e);
            if (ok) iax_emit_imm16(x, &e, line, false);
        }
        iax_free_list(l, n);
        return ok;
    }
    if (iax_ci_eq(d, "ascii") || iax_ci_eq(d, "asciiz") || iax_ci_eq(d, "asciz") ||
        iax_ci_eq(d, "string")) {
        bool nul = !iax_ci_eq(d, "ascii");
        int n = 0; char **l = iax_split_commas(args, &n);
        bool ok = n > 0;
        for (int i = 0; i < n && ok; i++) {
            xbuf_t b = {0};
            if (!iax_parse_string(l[i], &b, nul)) { iax_err(x, line, "bad string"); ok = false; }
            else for (uint32_t k = 0; k < b.len; k++) xb8(&x->c->code, b.data[k]);
            free(b.data);
        }
        iax_free_list(l, n);
        return ok;
    }
    if (iax_ci_eq(d, "fill") || iax_ci_eq(d, "space") || iax_ci_eq(d, "skip") ||
        iax_ci_eq(d, "zero") || iax_ci_eq(d, "resb")) {
        int n = 0; char **l = iax_split_commas(args, &n);
        int64_t cnt = 0, fill = 0;
        bool ok = n >= 1 && n <= 2 && iax_eval_const(x, l[0], line, &cnt);
        if (ok && n == 2) ok = iax_eval_const(x, l[1], line, &fill);
        if (!ok || cnt < 0 || cnt > 0xFFFF || fill < -128 || fill > 255) {
            iax_err(x, line, "invalid .%s arguments", d); ok = false;
        } else for (int64_t i = 0; i < cnt; i++) xb8(&x->c->code, (uint8_t)fill);
        iax_free_list(l, n);
        return ok;
    }
    if (iax_ci_eq(d, "align") || iax_ci_eq(d, "balign") || iax_ci_eq(d, "p2align")) {
        int64_t av = 0;
        if (!iax_eval_const(x, args, line, &av)) return false;
        if (iax_ci_eq(d, "p2align")) {
            if (av < 0 || av > 16) { iax_err(x, line, "p2align exponent out of range"); return false; }
            av = 1LL << (unsigned)av;
        }
        if (av <= 0 || av > 0x10000 || (av & (av - 1))) { iax_err(x, line, "alignment must be a power of two"); return false; }
        uint32_t pad = (uint32_t)((av - ((int64_t)x->c->code.len % av)) % av);
        for (uint32_t i = 0; i < pad; i++) xb8(&x->c->code, 0x90);
        return true;
    }
    if (iax_ci_eq(d, "equ") || iax_ci_eq(d, "set")) {
        char buf[512];
        if (strlen(args) >= sizeof buf) { iax_err(x, line, ".%s is too long", d); return false; }
        strcpy(buf, args);
        char *s = iax_trim(buf);
        char *eq = strchr(s, '=');
        char *comma = strchr(s, ',');
        char *sep = (eq && (!comma || eq < comma)) ? eq : comma;
        if (!sep) {
            char *sp = s;
            while (*sp && !isspace((unsigned char)*sp)) sp++;
            if (*sp) { *sp++ = '\0'; sep = sp; }
        }
        if (!sep) { iax_err(x, line, ".%s needs NAME, value", d); return false; }
        *sep = '\0';
        char *nm = iax_trim(s);
        char *rhs = iax_trim(sep + 1);
        return iax_define_equ(x, nm, rhs, line);
    }
    if (iax_ci_eq(d, "org")) {
        iax_err(x, line, ".org is not supported in inline assembly");
        return false;
    }
    iax_err(x, line, "unknown directive '.%s'", d);
    return false;
}

static bool iax_emit_line(iax_t *x, char *line, int line_no) {
    bool inq = false; char q = 0;
    for (char *p = line; *p; p++) {
        if (inq) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) inq = false;
            continue;
        }
        if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
        if (*p == '/' && p[1] == '/') { *p = '\0'; break; }
    }
    char *s = iax_trim(line);
    if (!*s) return true;
    for (;;) {
        if (!iax_id_start((unsigned char)*s)) break;
        char *st = s;
        while (iax_id_char((unsigned char)*s)) s++;
        char *q2 = (char *)iax_skip_ws(s);
        if (*q2 != ':') { s = st; break; }
        char nm[64];
        if (s - st >= (int)sizeof nm) { iax_err(x, line_no, "label name is too long"); return false; }
        memcpy(nm, st, (size_t)(s - st)); nm[s - st] = '\0';
        if (!iax_label_define(x, nm, x->c->code.len, line_no)) return false;
        s = iax_trim((char *)q2 + 1);
        if (!*s) return true;
    }
    if (iax_id_start((unsigned char)*s)) {
        char *p = s;
        while (iax_id_char((unsigned char)*p)) p++;
        char *q2 = (char *)iax_skip_ws(p);
        if (*q2 == '=' && q2[1] != '=') {
            *p = '\0';
            return iax_define_equ(x, s, iax_trim(q2 + 1), line_no);
        }
        if (q2 > p) {
            char w[8]; int n = 0;
            const char *r = q2;
            while (*r && isalpha((unsigned char)*r) && n < 7) w[n++] = *r++;
            w[n] = '\0';
            if ((iax_ci_eq(w, "equ") || iax_ci_eq(w, "set")) && (*r == '\0' || isspace((unsigned char)*r))) {
                *p = '\0';
                return iax_define_equ(x, s, iax_trim((char *)r), line_no);
            }
        }
    }
    char *p = s;
    while (*p && !isspace((unsigned char)*p)) p++;
    char save = *p;
    *p = '\0';
    char *mnem = s;
    char *rest = save ? iax_trim(p + 1) : p;
    if (mnem[0] == '.' || iax_word_is_directive(mnem)) {
        bool ok = iax_emit_directive(x, mnem, rest, line_no);
        *p = save;
        return ok;
    }
    bool ok = iax_emit_insn(x, mnem, rest, line_no);
    *p = save;
    return ok;
}

static void emit_inline_asm_x86(x86_ctx_t *c, const char *text, int line_no) {
    if (!text || !*text || c->diag->has_error) return;
    iax_t x;
    memset(&x, 0, sizeof x);
    x.c = c;
    char *copy = (char *)malloc(strlen(text) + 1);
    if (!copy) return;
    strcpy(copy, text);
    char *ln = copy;
    int lno = line_no;
    while (*ln && !c->diag->has_error) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = '\0';
        char *cur = ln;
        while (*cur && !c->diag->has_error) {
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
                char *after = (char *)iax_skip_ws(semi + 1);
                if (*after && iax_looks_like_line(after)) next = after;
            }
            char *linebuf = (char *)malloc(strlen(seg) + 1);
            if (!linebuf) break;
            strcpy(linebuf, seg);
            iax_emit_line(&x, linebuf, lno);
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
    // 参照の解決
    for (int i = 0; i < x.nrefs && !c->diag->has_error; i++) {
        iax_ref_t *r = &x.refs[i];
        uint32_t loff = 0;
        bool local = iax_label_find(&x, r->sym, &loff);
        if (!local) {
            if (r->kind == IAX_REF_ABS16)
                add_fix(c, r->off, X86_FIX_ABS16, false, r->sym, r->add);
            else if (r->kind == IAX_REF_REL16)
                add_fix(c, r->off, X86_FIX_REL16, false, r->sym, r->add);
            else {
                iax_err(&x, r->line, "relative byte branch to external symbol '%s' is not supported", r->sym);
            }
            continue;
        }
        if (r->kind == IAX_REF_ABS16) {
            uint32_t a = (uint32_t)X86_COM_BASE + loff + (uint32_t)r->add;
            xb_patch16(&c->code, r->off, (uint16_t)a);
        } else if (r->kind == IAX_REF_REL16) {
            int32_t d = (int32_t)loff + r->add - (int32_t)r->base;
            xb_patch16(&c->code, r->off + 1u, (uint16_t)d);
        } else if (r->kind == IAX_REF_REL8) {
            int32_t d = (int32_t)loff + r->add - (int32_t)r->base;
            if (d < -128 || d > 127) iax_err(&x, r->line, "short branch target is out of range");
            else c->code.data[r->off] = (uint8_t)d;
        }
    }
    free(x.syms);
    free(x.labels);
    free(x.refs);
}
