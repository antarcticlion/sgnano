// sgcc_parse.c — C99 再帰下降パーサ (Phase 2: struct/union/enum/typedef/switch/goto/cast/init)
// 2026-12-14 (MIT License)
#include "sgcc.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct var_scope {
    struct var_scope *next;
    char *name;
    sgcc_obj_t *var;
    sgcc_type_t *typedef_ty;
    bool is_enum;
    int64_t enum_val;
} var_scope_t;

typedef struct tag_scope {
    struct tag_scope *next;
    char *name;
    sgcc_type_t *ty;
} tag_scope_t;

typedef struct scope {
    struct scope *next;
    var_scope_t *vars;
    tag_scope_t *tags;
} scope_t;

typedef struct {
    sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    sgcc_tok_t *tok;
    scope_t *scope;
    sgcc_obj_t *cur_locals;
    sgcc_node_t *cur_switch;
    int str_id;
    bool in_local_decl;
    bool in_param_decl;
    bool in_function;
    bool capture_params;
    bool soft_rt_source;
    char *pending_section; // TK_ATTR で読んだ節名
    const char *cur_func_name; // __func__（C99 6.4.2.2）
    const char *file; // 知らせに出す名前
} parser_t;

static char *xstrdup_p(const char *s) {
    size_t l = strlen(s);
    char *p = (char *)malloc(l + 1);
    if (p) memcpy(p, s, l + 1);
    return p;
}

static char *dup_tok(const sgcc_tok_t *t) {
    char *s = (char *)malloc((size_t)t->len + 1);
    if (!s) return NULL;
    memcpy(s, t->loc, (size_t)t->len);
    s[t->len] = '\0';
    return s;
}

static void attrs_collect(parser_t *p) {
    while (p->tok && p->tok->kind == TK_ATTR) {
        if (p->tok->str && *p->tok->str) {
            free(p->pending_section);
            p->pending_section = xstrdup_p(p->tok->str);
        }
        p->tok = p->tok->next;
    }
}
static void attrs_apply_obj(parser_t *p, sgcc_obj_t *o) {
    if (!p->pending_section) return;
    if (o && *p->pending_section) {
        free(o->section);
        o->section = xstrdup_p(p->pending_section);
    }
    free(p->pending_section);
    p->pending_section = NULL;
}

static bool consume(parser_t *p, const char *op) {
    if (sgcc_tok_eq(p->tok, op)) {
        p->tok = p->tok->next;
        return true;
    }
    return false;
}

static bool expect(parser_t *p, const char *op) {
    if (sgcc_tok_eq(p->tok, op)) {
        p->tok = p->tok->next;
        return true;
    }
    sgcc_error(p->diag, p->file, p->tok->line, "expected '%s'", op);
    return false;
}

static sgcc_node_t *new_node(parser_t *p, sgcc_node_kind_t k, int line) {
    sgcc_node_t *n = (sgcc_node_t *)calloc(1, sizeof(sgcc_node_t));
    if (!n) return NULL;
    n->kind = k;
    n->line = line;
    n->alloc_next = p->unit->all_nodes;
    p->unit->all_nodes = n;
    return n;
}

static sgcc_node_t *new_bin(parser_t *p, sgcc_node_kind_t k, sgcc_node_t *l, sgcc_node_t *r, int line) {
    sgcc_node_t *n = new_node(p, k, line);
    if (!n) return NULL;
    n->lhs = l;
    n->rhs = r;
    return n;
}

// 式の木を写す（VLA の大きさの式を sizeof などで何度も安全に使うため）
static sgcc_node_t *clone_expr(parser_t *p, const sgcc_node_t *n) {
    if (!n) return NULL;
    sgcc_node_t *m = new_node(p, n->kind, n->line);
    if (!m) return NULL;
    m->ty = n->ty;
    m->ival = n->ival;
    m->fval = n->fval;
    m->var = n->var;
    m->member = n->member;
    m->lhs = clone_expr(p, n->lhs);
    m->rhs = clone_expr(p, n->rhs);
    m->cond = clone_expr(p, n->cond);
    m->then_br = clone_expr(p, n->then_br);
    m->else_br = clone_expr(p, n->else_br);
    if (n->func_name) m->func_name = xstrdup_p(n->func_name);
    sgcc_node_t *head = NULL, *tail = NULL;
    for (const sgcc_node_t *a = n->args; a; a = a->next) {
        sgcc_node_t *c = clone_expr(p, a);
        if (!head) head = c; else tail->next = c;
        tail = c;
    }
    m->args = head;
    return m;
}

// 関数型に仮引数の型を 1 つ足す（2026-12-14、double の引数の渡し方を呼び出し側で決めるため）
static void fty_add_param(sgcc_type_t *fty, sgcc_type_t *pty) {
    if (!fty || !pty) return;
    sgcc_type_t **np = (sgcc_type_t **)realloc(fty->param_tys,
                                               (size_t)(fty->n_params + 1) * sizeof(sgcc_type_t *));
    if (!np) return;
    fty->param_tys = np;
    fty->param_tys[fty->n_params++] = pty;
}

static sgcc_node_t *new_num(parser_t *p, int64_t v, int line) {
    sgcc_node_t *n = new_node(p, ND_NUM, line);
    if (!n) return NULL;
    n->ival = v;
    return n;
}

static void enter_scope(parser_t *p) {
    scope_t *sc = (scope_t *)calloc(1, sizeof(scope_t));
    if (!sc) return;
    sc->next = p->scope;
    p->scope = sc;
}

static void leave_scope(parser_t *p) {
    if (!p->scope) return;
    scope_t *sc = p->scope;
    p->scope = sc->next;
    var_scope_t *vs = sc->vars;
    while (vs) {
        var_scope_t *nxt = vs->next;
        free(vs->name);
        free(vs);
        vs = nxt;
    }
    tag_scope_t *ts = sc->tags;
    while (ts) {
        tag_scope_t *nxt = ts->next;
        free(ts->name);
        free(ts);
        ts = nxt;
    }
    free(sc);
}

static var_scope_t *push_scope(parser_t *p, const char *name) {
    if (!p->scope) return NULL;
    var_scope_t *vs = (var_scope_t *)calloc(1, sizeof(var_scope_t));
    if (!vs) return NULL;
    vs->name = xstrdup_p(name);
    vs->next = p->scope->vars;
    p->scope->vars = vs;
    return vs;
}

static var_scope_t *find_scope(parser_t *p, const sgcc_tok_t *t) {
    for (scope_t *sc = p->scope; sc; sc = sc->next) {
        for (var_scope_t *vs = sc->vars; vs; vs = vs->next) {
            if ((int)strlen(vs->name) == t->len && memcmp(vs->name, t->loc, (size_t)t->len) == 0)
                return vs;
        }
    }
    return NULL;
}

static sgcc_obj_t *find_global(parser_t *p, const sgcc_tok_t *t) {
    for (sgcc_obj_t *g = p->unit->globals; g; g = g->next) {
        if ((int)strlen(g->name) == t->len && memcmp(g->name, t->loc, (size_t)t->len) == 0)
            return g;
    }
    return NULL;
}

static sgcc_type_t *find_tag(parser_t *p, const sgcc_tok_t *t, bool cur_only) {
    for (scope_t *sc = p->scope; sc; sc = sc->next) {
        for (tag_scope_t *ts = sc->tags; ts; ts = ts->next) {
            if ((int)strlen(ts->name) == t->len && memcmp(ts->name, t->loc, (size_t)t->len) == 0)
                return ts->ty;
        }
        if (cur_only) break;
    }
    return NULL;
}

static void push_tag(parser_t *p, const char *name, sgcc_type_t *ty) {
    if (!p->scope) return;
    tag_scope_t *ts = (tag_scope_t *)calloc(1, sizeof(tag_scope_t));
    if (!ts) return;
    ts->name = xstrdup_p(name);
    ts->ty = ty;
    ts->next = p->scope->tags;
    p->scope->tags = ts;
}

static sgcc_obj_t *new_local(parser_t *p, const char *name, sgcc_type_t *ty) {
    sgcc_obj_t *o = (sgcc_obj_t *)calloc(1, sizeof(sgcc_obj_t));
    if (!o) return NULL;
    o->name = xstrdup_p(name);
    o->ty = ty;
    o->is_local = true;
    o->next = p->cur_locals;
    p->cur_locals = o;
    var_scope_t *vs = push_scope(p, name);
    if (vs) vs->var = o;
    return o;
}

static sgcc_obj_t *new_global(parser_t *p, const char *name, sgcc_type_t *ty) {
    if (strcmp(name, "_sgcc_stdout") == 0) p->unit->sys_stdio = true;
    sgcc_obj_t *o = (sgcc_obj_t *)calloc(1, sizeof(sgcc_obj_t));
    if (!o) return NULL;
    o->name = xstrdup_p(name);
    o->ty = ty;
    o->is_local = false;
    o->is_soft_rt = p->soft_rt_source;
    o->next = p->unit->globals;
    p->unit->globals = o;
    return o;
}

static sgcc_obj_t *new_str_literal(parser_t *p, const char *data, int len) {
    char nm[32];
    snprintf(nm, sizeof(nm), ".Lstr_%d", p->str_id++);
    sgcc_type_t *ty = sgcc_ty_array(p->unit, sgcc_ty_char(p->unit, p->unit->target->char_is_unsigned), len);
    sgcc_obj_t *o = new_global(p, nm, ty);
    if (!o) return NULL;
    o->init_data = (uint8_t *)malloc((size_t)len);
    if (o->init_data) memcpy(o->init_data, data, (size_t)len);
    o->init_len = len;
    o->has_init = true;
    return o;
}

// 隣接する文字列リテラルを 1 つに連結して読む（C99 6.4.5）。どれかがワイドなら全体がワイドで、
// 狭い文字列の部分は UTF-8 として 1 文字ずつ要素にする。n は終端を含む要素の数
typedef struct {
    char *b;     // 狭い文字列（wide のときも UTF-8 のまま入れておく）
    uint32_t *w; // ワイド文字列の要素
    int n;
    bool wide;
} str_lit_t;

static uint32_t utf8_dec(const unsigned char **pp, const unsigned char *end) {
    const unsigned char *p = *pp;
    uint32_t c = p[0];
    int n = 0;
    if (c >= 0xF0u && c < 0xF8u) { c &= 0x07u; n = 3; }
    else if (c >= 0xE0u) { c &= 0x0Fu; n = 2; }
    else if (c >= 0xC0u) { c &= 0x1Fu; n = 1; }
    if ((c >= 0x80u && n == 0) || p + n >= end + 1) { *pp += 1; return p[0]; }
    for (int k = 1; k <= n; k++) {
        if ((p[k] & 0xC0u) != 0x80u) { *pp += 1; return p[0]; }
        c = (c << 6) | (p[k] & 0x3Fu);
    }
    *pp += 1 + n;
    return c;
}

static bool read_str_lit(parser_t *p, str_lit_t *o) {
    memset(o, 0, sizeof(*o));
    for (sgcc_tok_t *t = p->tok; t && t->kind == TK_STR; t = t->next) {
        if (t->is_wide) o->wide = true;
    }
    size_t cap = 16, n = 0;
    o->b = (char *)malloc(cap);
    o->w = o->wide ? (uint32_t *)malloc(cap * sizeof(uint32_t)) : NULL;
    if (!o->b || (o->wide && !o->w)) { free(o->b); free(o->w); return false; }
    while (p->tok->kind == TK_STR) {
        const sgcc_tok_t *t = p->tok;
        int cnt = t->str_len - 1;
        const unsigned char *q = (const unsigned char *)t->str;
        const unsigned char *qe = q + cnt;
        for (int i = 0; t->is_wide ? (i < cnt) : (q < qe); i++) {
            if (n + 2 > cap) {
                cap *= 2;
                char *nb = (char *)realloc(o->b, cap);
                if (!nb) return false;
                o->b = nb;
                if (o->wide) {
                    uint32_t *nw = (uint32_t *)realloc(o->w, cap * sizeof(uint32_t));
                    if (!nw) return false;
                    o->w = nw;
                }
            }
            if (!o->wide) {
                o->b[n++] = (char)*q++;
            } else if (t->is_wide) {
                o->w[n++] = t->wstr[i];
            } else {
                o->w[n++] = utf8_dec(&q, qe - 1);
            }
        }
        p->tok = p->tok->next;
    }
    o->b[n] = '\0';
    if (o->wide) o->w[n] = 0;
    o->n = (int)n + 1;
    return true;
}

static void write_scalar_val(parser_t *p, uint8_t *dst, int sz, int64_t v);

// ワイド文字列リテラル（wchar_t = int の配列）
static sgcc_obj_t *new_wstr_literal(parser_t *p, const uint32_t *data, int len) {
    char nm[32];
    snprintf(nm, sizeof(nm), ".Lstr_%d", p->str_id++);
    sgcc_type_t *ety = sgcc_ty_int(p->unit, false);
    sgcc_type_t *ty = sgcc_ty_array(p->unit, ety, len);
    sgcc_obj_t *o = new_global(p, nm, ty);
    if (!o) return NULL;
    o->init_len = len * ety->size;
    o->init_data = (uint8_t *)calloc(1, (size_t)(o->init_len > 0 ? o->init_len : 1));
    if (o->init_data) {
        for (int i = 0; i < len; i++)
            write_scalar_val(p, o->init_data + i * ety->size, ety->size, (int64_t)data[i]);
    }
    o->has_init = true;
    return o;
}

// ---- 前方宣言 ----
static sgcc_node_t *parse_expr(parser_t *p);
static sgcc_node_t *parse_assign(parser_t *p);
static sgcc_node_t *parse_cond(parser_t *p);
static sgcc_node_t *parse_cast(parser_t *p);
static sgcc_node_t *parse_stmt(parser_t *p);
static sgcc_node_t *parse_block(parser_t *p);
static sgcc_type_t *parse_declspec(parser_t *p, bool *is_static, bool *is_extern, bool *is_typedef);
static sgcc_type_t *parse_declarator(parser_t *p, sgcc_type_t *base, char **out_name);
static sgcc_type_t *parse_typename(parser_t *p);
static void emit_local_init(parser_t *p, sgcc_node_t *lhs, sgcc_type_t *ty, sgcc_node_t **tail, int line);
static void parse_ginit_into(parser_t *p, sgcc_obj_t *g, sgcc_type_t *ty, uint8_t *buf, int off);

static bool is_type_start(parser_t *p, const sgcc_tok_t *t) {
    static const char *const k_ts[] = {
        "void", "_Bool", "char", "short", "int", "long", "signed", "unsigned",
        "float", "double", "struct", "union", "enum", "_Complex", "_Imaginary",
        "const", "volatile", "static", "extern", "inline", "register", "typedef", "auto", NULL
    };
    for (int i = 0; k_ts[i]; i++) {
        if (sgcc_tok_eq(t, k_ts[i])) return true;
    }
    if (t->kind == TK_IDENT) {
        var_scope_t *vs = find_scope(p, t);
        if (vs && vs->typedef_ty) return true;
    }
    return false;
}

// ---- 定数式評価 ----
static int64_t eval_const_node(parser_t *p, const sgcc_node_t *n, const char **sym_out);
static sgcc_member_t *find_member(sgcc_type_t *ty, const sgcc_tok_t *t);
static sgcc_node_t *new_add(parser_t *p, sgcc_node_t *l, sgcc_node_t *r, int line);

// 浮動小数点の定数式（大域変数の初期値用、2026-12-14）。整数の部分は eval_const_node に任せる
static double eval_const_fp(parser_t *p, const sgcc_node_t *n) {
    if (!n) return 0.0;
    bool fp = n->ty && sgcc_ty_is_float(n->ty);
    switch (n->kind) {
    case ND_NUM: return fp ? n->fval : (double)n->ival;
    case ND_NEG: return -eval_const_fp(p, n->lhs);
    case ND_CAST: {
        double v = eval_const_fp(p, n->lhs);
        if (n->ty && n->ty->kind == TY_FLOAT) return sgcc_round_f32(v);
        if (n->ty && !sgcc_ty_is_float(n->ty)) return (double)(int64_t)v;
        return v;
    }
    case ND_ADD: return eval_const_fp(p, n->lhs) + eval_const_fp(p, n->rhs);
    case ND_SUB: return eval_const_fp(p, n->lhs) - eval_const_fp(p, n->rhs);
    case ND_MUL: return eval_const_fp(p, n->lhs) * eval_const_fp(p, n->rhs);
    case ND_DIV: {
        if (!fp) return (double)eval_const_node(p, n, NULL);
        return eval_const_fp(p, n->lhs) / eval_const_fp(p, n->rhs);
    }
    case ND_COND:
        return eval_const_fp(p, n->cond) != 0.0 ? eval_const_fp(p, n->then_br)
                                                : eval_const_fp(p, n->else_br);
    default:
        return (double)eval_const_node(p, n, NULL);
    }
}

static int64_t eval_const_node(parser_t *p, const sgcc_node_t *n, const char **sym_out) {
    if (!n) return 0;
    switch (n->kind) {
    case ND_NUM: return n->ival;
    case ND_NEG: return -eval_const_node(p, n->lhs, NULL);
    case ND_BITNOT: return ~eval_const_node(p, n->lhs, NULL);
    case ND_LOGNOT: return !eval_const_node(p, n->lhs, NULL);
    case ND_CAST: {
        int64_t v = eval_const_node(p, n->lhs, sym_out);
        if (n->ty && n->ty->kind == TY_BOOL) return v != 0 ? 1 : 0;
        if (n->ty && n->ty->size == 1) return n->ty->is_unsigned ? (uint8_t)v : (int8_t)v;
        if (n->ty && n->ty->size == 2) return n->ty->is_unsigned ? (uint16_t)v : (int16_t)v;
        return v;
    }
    case ND_ADD: {
        const char *s1 = NULL, *s2 = NULL;
        int64_t l = eval_const_node(p, n->lhs, &s1);
        int64_t r = eval_const_node(p, n->rhs, &s2);
        if (sym_out) *sym_out = s1 ? s1 : s2;
        return l + r;
    }
    case ND_SUB: {
        const char *s1 = NULL;
        int64_t l = eval_const_node(p, n->lhs, &s1);
        int64_t r = eval_const_node(p, n->rhs, NULL);
        if (sym_out) *sym_out = s1;
        return l - r;
    }
    case ND_MUL: return eval_const_node(p, n->lhs, NULL) * eval_const_node(p, n->rhs, NULL);
    case ND_DIV: {
        int64_t r = eval_const_node(p, n->rhs, NULL);
        return r ? eval_const_node(p, n->lhs, NULL) / r : 0;
    }
    case ND_MOD: {
        int64_t r = eval_const_node(p, n->rhs, NULL);
        return r ? eval_const_node(p, n->lhs, NULL) % r : 0;
    }
    case ND_BITAND: return eval_const_node(p, n->lhs, NULL) & eval_const_node(p, n->rhs, NULL);
    case ND_BITOR:  return eval_const_node(p, n->lhs, NULL) | eval_const_node(p, n->rhs, NULL);
    case ND_BITXOR: return eval_const_node(p, n->lhs, NULL) ^ eval_const_node(p, n->rhs, NULL);
    case ND_SHL: {
        int64_t l = eval_const_node(p, n->lhs, NULL);
        int64_t sh = eval_const_node(p, n->rhs, NULL);
        if (n->lhs->ty && n->lhs->ty->size == 8)
            return (int64_t)((uint64_t)l << (sh & 63));
        return (int64_t)((uint32_t)l << (sh & 31));
    }
    case ND_SHR: {
        int64_t l = eval_const_node(p, n->lhs, NULL);
        int64_t sh = eval_const_node(p, n->rhs, NULL);
        if (n->lhs->ty && n->lhs->ty->size == 8) {
            if (n->lhs->ty->is_unsigned) return (int64_t)((uint64_t)l >> (sh & 63));
            return (l >> (sh & 63));
        }
        if (n->lhs->ty && n->lhs->ty->is_unsigned)
            return (int64_t)((uint32_t)l >> (sh & 31));
        return ((int32_t)l >> (sh & 31));
    }
    case ND_EQ:     return eval_const_node(p, n->lhs, NULL) == eval_const_node(p, n->rhs, NULL);
    case ND_NE:     return eval_const_node(p, n->lhs, NULL) != eval_const_node(p, n->rhs, NULL);
    case ND_LT:     return eval_const_node(p, n->lhs, NULL) < eval_const_node(p, n->rhs, NULL);
    case ND_LE:     return eval_const_node(p, n->lhs, NULL) <= eval_const_node(p, n->rhs, NULL);
    case ND_LOGAND: return eval_const_node(p, n->lhs, NULL) && eval_const_node(p, n->rhs, NULL);
    case ND_LOGOR:  return eval_const_node(p, n->lhs, NULL) || eval_const_node(p, n->rhs, NULL);
    case ND_COND:
        return eval_const_node(p, n->cond, NULL)
                   ? eval_const_node(p, n->then_br, sym_out)
                   : eval_const_node(p, n->else_br, sym_out);
    case ND_ADDR:
        if (n->lhs && n->lhs->kind == ND_VAR && n->lhs->var && !n->lhs->var->is_local) {
            if (sym_out) *sym_out = n->lhs->var->name;
            return 0;
        }
        break;
    case ND_VAR:
        if (n->var && !n->var->is_local && (n->var->ty->kind == TY_ARRAY || n->var->is_func)) {
            if (sym_out) *sym_out = n->var->name;
            return 0;
        }
        break;
    default:
        break;
    }
    sgcc_error(p->diag, NULL, n->line, "not a constant expression");
    return 0;
}

static int64_t parse_const_expr(parser_t *p) {
    sgcc_node_t *n = parse_cond(p);
    sgcc_add_type(p->unit, n);
    return eval_const_node(p, n, NULL);
}

// C99 6.7.8 の指示子の並び（.member と [index]）を読む。型とオフセットを進める。
// first_member には最初の .member（構造体の中の指定）を返す（続く位置指定の初期化のため）
static void parse_ginit_desig_chain(parser_t *p, sgcc_type_t **pty, int *poff,
                                    sgcc_member_t **first_member) {
    if (first_member) *first_member = NULL;
    bool first = true;
    for (;;) {
        if (consume(p, ".")) {
            sgcc_type_t *cur = *pty;
            if (!cur || (cur->kind != TY_STRUCT && cur->kind != TY_UNION)) {
                sgcc_error(p->diag, p->file, p->tok->line, "member designator on non-struct type");
                return;
            }
            sgcc_member_t *m = find_member(cur, p->tok);
            if (!m) {
                sgcc_error(p->diag, p->file, p->tok->line, "no such struct/union member");
                return;
            }
            p->tok = p->tok->next;
            if (first && first_member) *first_member = m;
            *poff += m->offset;
            *pty = m->ty;
        } else if (consume(p, "[")) {
            sgcc_type_t *cur = *pty;
            if (!cur || cur->kind != TY_ARRAY) {
                sgcc_error(p->diag, p->file, p->tok->line, "array designator on non-array type");
                return;
            }
            int idx = (int)parse_const_expr(p);
            expect(p, "]");
            *poff += idx * cur->base->size;
            *pty = cur->base;
        } else {
            break;
        }
        first = false;
    }
}

// ローカルの初期化子の指示子の並びから代入先の左辺値を作る
static sgcc_node_t *parse_local_desig_chain(parser_t *p, sgcc_node_t *lv, sgcc_type_t **pty,
                                            int line, sgcc_member_t **first_member) {
    if (first_member) *first_member = NULL;
    bool first = true;
    for (;;) {
        if (consume(p, ".")) {
            sgcc_type_t *cur = *pty;
            if (!cur || (cur->kind != TY_STRUCT && cur->kind != TY_UNION)) {
                sgcc_error(p->diag, p->file, p->tok->line, "member designator on non-struct type");
                return lv;
            }
            sgcc_member_t *m = find_member(cur, p->tok);
            if (!m) {
                sgcc_error(p->diag, p->file, p->tok->line, "no such struct/union member");
                return lv;
            }
            p->tok = p->tok->next;
            if (first && first_member) *first_member = m;
            sgcc_node_t *mn = new_node(p, ND_MEMBER, line);
            mn->lhs = lv;
            mn->member = m;
            lv = mn;
            *pty = m->ty;
        } else if (consume(p, "[")) {
            sgcc_type_t *cur = *pty;
            if (!cur || cur->kind != TY_ARRAY) {
                sgcc_error(p->diag, p->file, p->tok->line, "array designator on non-array type");
                return lv;
            }
            int idx = (int)parse_const_expr(p);
            expect(p, "]");
            sgcc_node_t *el = new_node(p, ND_DEREF, line);
            el->lhs = new_add(p, lv, new_num(p, idx, line), line);
            lv = el;
            *pty = cur->base;
        } else {
            break;
        }
        first = false;
    }
    return lv;
}

// ---- struct / union / enum パース ----
static sgcc_type_t *parse_struct_union(parser_t *p, bool is_union) {
    sgcc_tok_t *tag = NULL;
    if (p->tok->kind == TK_IDENT) {
        tag = p->tok;
        p->tok = p->tok->next;
    }
    if (tag && !sgcc_tok_eq(p->tok, "{")) {
        sgcc_type_t *ex = find_tag(p, tag, false);
        if (ex) return ex;
        sgcc_type_t *ty = sgcc_ty_struct(p->unit, is_union);
        char *tn = dup_tok(tag);
        push_tag(p, tn, ty);
        free(tn);
        return ty;
    }

    sgcc_type_t *ty = NULL;
    if (tag) ty = find_tag(p, tag, true);
    if (!ty) {
        ty = sgcc_ty_struct(p->unit, is_union);
        if (tag) {
            char *tn = dup_tok(tag);
            push_tag(p, tn, ty);
            free(tn);
        }
    }

    expect(p, "{");
    sgcc_member_t head = {0};
    sgcc_member_t *cur = &head;
    int max_align = 1;
    int bitpos = 0; // 構造体の次の空きビット（struct のレイアウト）
    int max_size = 0;

    while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
        sgcc_type_t *base = parse_declspec(p, NULL, NULL, NULL);
        // 宣言子なしの匿名 struct / union (`union { int c; int d; };`) をフラット展開
        if (consume(p, ";")) {
            if (base && (base->kind == TY_STRUCT || base->kind == TY_UNION)) {
                int al = base->align > 0 ? base->align : 1;
                if (al > max_align) max_align = al;
                int moff = 0;
                if (is_union) {
                    moff = 0;
                    if (base->size > max_size) max_size = base->size;
                } else {
                    bitpos = (bitpos + 7) & ~7;
                    int o = (bitpos / 8 + al - 1) & ~(al - 1);
                    moff = o;
                    bitpos = (o + base->size) * 8;
                }
                for (sgcc_member_t *sub = base->members; sub; sub = sub->next) {
                    sgcc_member_t *cm = (sgcc_member_t *)calloc(1, sizeof(sgcc_member_t));
                    if (!cm) break;
                    cm->name = xstrdup_p(sub->name);
                    cm->ty = sub->ty;
                    cm->offset = moff + sub->offset;
                    cm->bit_width = sub->bit_width;
                    cm->bit_offset = sub->bit_offset;
                    cm->anon_flat = true;
                    cur->next = cm;
                    cur = cm;
                }
            }
            continue;
        }
        int idx = 0;
        while (!consume(p, ";") && p->tok->kind != TK_EOF && !p->diag->has_error) {
            if (idx++ > 0) expect(p, ",");
            char *mname = NULL;
            sgcc_type_t *mty = parse_declarator(p, base, &mname);
            bool has_bf = false;
            int bit_width = 0;
            if (consume(p, ":")) {
                has_bf = true;
                bit_width = (int)parse_const_expr(p);
                if (bit_width < 0 || bit_width > mty->size * 8) {
                    sgcc_error(p->diag, p->file, p->tok->line, "invalid bit-field width");
                    bit_width = 0;
                }
                if (bit_width == 0 && mname) {
                    sgcc_error(p->diag, p->file, p->tok->line, "zero-width bit-field must be unnamed");
                }
            }
            if (has_bf && bit_width == 0) {
                free(mname);
                int al = mty->align > 0 ? mty->align : 1;
                if (al > max_align) max_align = al;
                if (!is_union) {
                    int unit = al * 8;
                    bitpos = (bitpos + unit - 1) & ~(unit - 1);
                }
                continue;
            }
            sgcc_member_t *m = (sgcc_member_t *)calloc(1, sizeof(sgcc_member_t));
            if (!m) { free(mname); break; }
            m->name = mname ? mname : xstrdup_p("");
            m->ty = mty;
            int al = mty->align > 0 ? mty->align : 1;
            if (al > max_align) max_align = al;
            int moff = 0;
            if (is_union) {
                moff = 0;
                if (mty->size > max_size) max_size = mty->size;
                if (has_bf) {
                    m->bit_width = bit_width;
                    m->bit_offset = 0;
                }
            } else if (has_bf) {
                int unit = al * 8;
                if ((bitpos % unit) + bit_width > unit)
                    bitpos = ((bitpos + unit - 1) / unit) * unit;
                moff = bitpos / 8;
                m->bit_offset = bitpos % 8;
                m->bit_width = bit_width;
                bitpos += bit_width;
            } else {
                bitpos = (bitpos + 7) & ~7;
                int o = (bitpos / 8 + al - 1) & ~(al - 1);
                moff = o;
                bitpos = (o + mty->size) * 8;
            }
            // 匿名 struct / union は内部メンバをフラット展開して親からも直接参照可能にする
            if (!mname && (mty->kind == TY_STRUCT || mty->kind == TY_UNION)) {
                free(m);
                for (sgcc_member_t *sub = mty->members; sub; sub = sub->next) {
                    sgcc_member_t *cm = (sgcc_member_t *)calloc(1, sizeof(sgcc_member_t));
                    if (!cm) break;
                    cm->name = xstrdup_p(sub->name);
                    cm->ty = sub->ty;
                    cm->offset = moff + sub->offset;
                    cm->bit_width = sub->bit_width;
                    cm->bit_offset = sub->bit_offset;
                    cm->anon_flat = true;
                    cur->next = cm;
                    cur = cm;
                }
            } else {
                m->offset = moff;
                cur->next = m;
                cur = m;
            }
        }
    }
    ty->members = head.next;
    ty->align = max_align;
    int raw_sz = is_union ? max_size : ((bitpos + 7) / 8);
    ty->size = (raw_sz + max_align - 1) & ~(max_align - 1);
    ty->is_incomplete = false;
    return ty;
}

static sgcc_type_t *parse_enum(parser_t *p) {
    sgcc_tok_t *tag = NULL;
    if (p->tok->kind == TK_IDENT) {
        tag = p->tok;
        p->tok = p->tok->next;
    }
    if (!sgcc_tok_eq(p->tok, "{")) {
        if (tag) {
            sgcc_type_t *ex = find_tag(p, tag, false);
            if (ex) return ex;
            sgcc_type_t *ty = sgcc_ty_int(p->unit, false);
            char *tn = dup_tok(tag);
            push_tag(p, tn, ty);
            free(tn);
            return ty;
        }
        return sgcc_ty_int(p->unit, false);
    }
    bool any_neg = false;
    bool any = false;
    int64_t maxv = 0;
    int64_t val = 0;
    consume(p, "{");
    while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
        if (p->tok->kind != TK_IDENT) {
            sgcc_error(p->diag, p->file, p->tok->line, "expected enum constant");
            break;
        }
        char *ename = dup_tok(p->tok);
        p->tok = p->tok->next;
        if (consume(p, "=")) val = parse_const_expr(p);
        if (val < 0) any_neg = true;
        if (!any || val > maxv) maxv = val;
        any = true;
        var_scope_t *vs = push_scope(p, ename);
        if (vs) {
            vs->is_enum = true;
            vs->enum_val = val;
        }
        free(ename);
        val++;
        if (!consume(p, ",")) {
            expect(p, "}");
            break;
        }
    }
    // 負の列挙子が無ければ符号なし（GCC と同じ扱い。ビットフィールドの符号を合わせる）
    sgcc_type_t *ety = sgcc_ty_int(p->unit, !any_neg && any && maxv >= 0);
    if (tag) {
        char *tn = dup_tok(tag);
        push_tag(p, tn, ety);
        free(tn);
    }
    return ety;
}

static sgcc_type_t *parse_declspec(parser_t *p, bool *is_static, bool *is_extern, bool *is_typedef) {
    enum {
        T_VOID = 1 << 0, T_BOOL = 1 << 1, T_CHAR = 1 << 2,
        T_SHORT = 1 << 3, T_INT = 1 << 4, T_LONG = 1 << 5,
        T_SIGNED = 1 << 6, T_UNSIGNED = 1 << 7, T_LLONG = 1 << 8,
        T_FLOAT = 1 << 9, T_DOUBLE = 1 << 10, T_COMPLEX = 1 << 11
    };
    int mask = 0;
    int long_cnt = 0;
    sgcc_type_t *user_ty = NULL;
    if (is_static) *is_static = false;
    if (is_extern) *is_extern = false;
    if (is_typedef) *is_typedef = false;

    while (is_type_start(p, p->tok) || (p->tok && p->tok->kind == TK_ATTR)) {
        if (p->tok && p->tok->kind == TK_ATTR) { attrs_collect(p); continue; }
        if (consume(p, "static"))   { if (is_static) *is_static = true; continue; }
        if (consume(p, "extern"))   { if (is_extern) *is_extern = true; continue; }
        if (consume(p, "typedef"))  { if (is_typedef) *is_typedef = true; continue; }
        if (consume(p, "const") || consume(p, "volatile") || consume(p, "inline") ||
            consume(p, "register") || consume(p, "auto")) continue;
        if (consume(p, "struct"))   { user_ty = parse_struct_union(p, false); continue; }
        if (consume(p, "union"))    { user_ty = parse_struct_union(p, true); continue; }
        if (consume(p, "enum"))     { user_ty = parse_enum(p); continue; }
        if (consume(p, "void"))     { mask |= T_VOID; continue; }
        if (consume(p, "_Bool"))    { mask |= T_BOOL; continue; }
        if (consume(p, "char"))     { mask |= T_CHAR; continue; }
        if (consume(p, "short"))    { mask |= T_SHORT; continue; }
        if (consume(p, "int"))      { mask |= T_INT; continue; }
        if (consume(p, "long"))     { long_cnt++; mask |= (long_cnt >= 2 ? T_LLONG : T_LONG); continue; }
        if (consume(p, "float"))    { mask |= T_FLOAT; continue; }
        if (consume(p, "double"))   { mask |= T_DOUBLE; continue; }
        if (consume(p, "signed"))   { mask |= T_SIGNED; continue; }
        if (consume(p, "unsigned")) { mask |= T_UNSIGNED; continue; }
        if (consume(p, "_Complex")) { mask |= T_COMPLEX; continue; }
        if (consume(p, "_Imaginary")) {
            sgcc_error(p->diag, p->file, p->tok->line, "_Imaginary is not supported");
            continue;
        }
        if (p->tok->kind == TK_IDENT && !user_ty && mask == 0) {
            var_scope_t *vs = find_scope(p, p->tok);
            if (vs && vs->typedef_ty) {
                user_ty = vs->typedef_ty;
                p->tok = p->tok->next;
                continue;
            }
        }
        break;
    }

    if (user_ty) return user_ty;
    bool is_u = (mask & T_UNSIGNED) != 0;
    if (mask & T_COMPLEX) {
        sgcc_type_t *elem = (mask & T_FLOAT) ? sgcc_ty_float(p->unit)
                                             : sgcc_ty_double(p->unit);
        return sgcc_ty_complex(p->unit, elem);
    }
    if (mask & T_VOID)   return sgcc_ty_void(p->unit);
    if (mask & T_BOOL)   return sgcc_ty_bool(p->unit);
    if (mask & T_FLOAT)  return sgcc_ty_float(p->unit);
    if (mask & T_DOUBLE) return sgcc_ty_double(p->unit);
    if (mask & T_CHAR) {
        bool cu = (mask & T_SIGNED) ? false : ((mask & T_UNSIGNED) ? true : p->unit->target->char_is_unsigned);
        return sgcc_ty_char(p->unit, cu);
    }
    if (mask & T_SHORT) return sgcc_ty_short(p->unit, is_u);
    if (mask & T_LLONG) return sgcc_ty_llong(p->unit, is_u);
    if (mask & T_LONG)  return sgcc_ty_long(p->unit, is_u);
    return sgcc_ty_int(p->unit, is_u);
}

// 配列・関数サフィックスを再帰的に適用（多次元配列は右から左）
static sgcc_type_t *parse_type_suffix(parser_t *p, sgcc_type_t *base) {
    if (consume(p, "[")) {
        while (consume(p, "const") || consume(p, "volatile") ||
               consume(p, "restrict") || consume(p, "static")) {}
        int len = -1;
        sgcc_node_t *vla_len = NULL;
        int arr_line = p->tok->line;
        if (consume(p, "*")) {
            len = -1;
        } else if (!sgcc_tok_eq(p->tok, "]")) {
            if (p->in_local_decl || p->in_param_decl || p->capture_params) {
                sgcc_node_t *en = parse_cond(p);
                sgcc_add_type(p->unit, en);
                sgcc_diag_t tmp_d = {0};
                sgcc_diag_t *orig_d = p->diag;
                p->diag = &tmp_d;
                int64_t cv = eval_const_node(p, en, NULL);
                p->diag = orig_d;
                if (tmp_d.has_error) {
                    len = -2; // VLA
                    vla_len = en;
                } else {
                    len = (int)cv;
                }
            } else {
                len = (int)parse_const_expr(p);
            }
        }
        expect(p, "]");
        base = parse_type_suffix(p, base);
        if (len == -2) {
            sgcc_type_t *at = sgcc_ty_array(p->unit, base, 0);
            at->is_vla = true;
            sgcc_node_t *bsz = NULL;
            if (base && base->kind == TY_ARRAY && base->is_vla && base->vla_size_expr)
                bsz = clone_expr(p, base->vla_size_expr);
            else
                bsz = new_num(p, base ? base->size : 1, arr_line);
            at->vla_size_expr = new_bin(p, ND_MUL, vla_len, bsz, arr_line);
            sgcc_add_type(p->unit, at->vla_size_expr);
            return at;
        }
        if (len < 0) {
            sgcc_type_t *at = sgcc_ty_array(p->unit, base, 0);
            at->is_incomplete = true;
            return at;
        }
        return sgcc_ty_array(p->unit, base, len);
    }
    if (consume(p, "(")) {
        // 関数型サフィックス（関数ポインタ / 関数ポインタ返却関数用）
        bool do_cap = p->capture_params;
        if (do_cap) p->capture_params = false;
        bool prev_param = p->in_param_decl;
        p->in_param_decl = true;
        sgcc_type_t *fty = sgcc_ty_func(p->unit, base);
        if (!consume(p, ")")) {
            fty->has_proto = true;
            if (sgcc_tok_eq(p->tok, "void") && sgcc_tok_eq(p->tok->next, ")")) {
                p->tok = p->tok->next->next;
            } else {
                int pi = 0;
                while (!p->diag->has_error && p->tok->kind != TK_EOF) {
                    if (consume(p, "...")) { fty->is_variadic = true; expect(p, ")"); break; }
                    sgcc_type_t *pb = parse_declspec(p, NULL, NULL, NULL);
                    char *pname = NULL;
                    sgcc_type_t *pty = parse_declarator(p, pb, &pname);
                    if (pty && pty->kind == TY_ARRAY) fty_add_param(fty, sgcc_ty_ptr(p->unit, pty->base));
                    else if (pty && pty->kind == TY_FUNC) fty_add_param(fty, sgcc_ty_ptr(p->unit, pty));
                    else fty_add_param(fty, pty);
                    if (do_cap) {
                        if (pty->kind == TY_ARRAY) pty = sgcc_ty_ptr(p->unit, pty->base);
                        if (!pname) {
                            char tmp[16];
                            snprintf(tmp, sizeof(tmp), "__p%d", ++pi);
                            pname = xstrdup_p(tmp);
                        }
                        (void)new_local(p, pname, pty);
                    }
                    free(pname);
                    if (consume(p, ")")) break;
                    expect(p, ",");
                }
            }
        }
        p->in_param_decl = prev_param;
        return fty;
    }
    return base;
}

static sgcc_type_t *parse_declarator(parser_t *p, sgcc_type_t *base, char **out_name) {
    while (consume(p, "*")) {
        base = sgcc_ty_ptr(p->unit, base);
        while (consume(p, "const") || consume(p, "volatile") || consume(p, "restrict")) {}
    }
    if (out_name) *out_name = NULL;

    // 括弧付き宣言子: int (*fp)(int, int)
    if (consume(p, "(")) {
        sgcc_tok_t *start = p->tok;
        // 仮スキップして外側サフィックスを先にパース
        int depth = 1;
        while (p->tok->kind != TK_EOF && depth > 0) {
            if (sgcc_tok_eq(p->tok, "(")) depth++;
            else if (sgcc_tok_eq(p->tok, ")")) depth--;
            p->tok = p->tok->next;
        }
        sgcc_type_t *outer = parse_type_suffix(p, base);
        sgcc_tok_t *after = p->tok;
        p->tok = start;
        sgcc_type_t *res = parse_declarator(p, outer, out_name);
        p->tok = after;
        return res;
    }

    if (p->tok->kind == TK_IDENT) {
        if (out_name) *out_name = dup_tok(p->tok);
        p->tok = p->tok->next;
    }
    return parse_type_suffix(p, base);
}

static sgcc_type_t *parse_typename(parser_t *p) {
    sgcc_type_t *base = parse_declspec(p, NULL, NULL, NULL);
    char *dummy = NULL;
    sgcc_type_t *ty = parse_declarator(p, base, &dummy);
    free(dummy);
    return ty;
}

// 添字 r に、指す先 bt の大きさを掛ける。ポインタより広い添字（long long、16 ビットの
// ターゲットの long）は先にポインタの幅へ落とす（広いまま掛けて足すと、生成器が足し算を
// 64 ビットの値として扱い、違う番地を作っていた）
static sgcc_node_t *scale_index(parser_t *p, const sgcc_type_t *bt, sgcc_node_t *r, int line) {
    const int psz = (p->unit->target ? p->unit->target->ptr_size : 4);
    if (r->ty->size > psz) {
        sgcc_node_t *c = new_node(p, ND_CAST, line);
        c->lhs = r;
        c->ty = sgcc_ty_int(p->unit, r->ty->is_unsigned);
        r = c;
    }
    if (bt && (bt->kind == TY_ARRAY) && bt->is_vla && bt->vla_size_expr) {
        return new_bin(p, ND_MUL, r, clone_expr(p, bt->vla_size_expr), line);
    }
    const int sz = (bt ? bt->size : 1);
    return ((sz > 1) ? new_bin(p, ND_MUL, r, new_num(p, sz, line), line) : r);
}

// ポインタ加減算の自動スケーリング
static sgcc_node_t *new_add(parser_t *p, sgcc_node_t *l, sgcc_node_t *r, int line) {
    sgcc_add_type(p->unit, l);
    sgcc_add_type(p->unit, r);
    if (sgcc_ty_is_int(l->ty) && sgcc_ty_is_int(r->ty)) {
        return new_bin(p, ND_ADD, l, r, line);
    }
    if (sgcc_ty_is_int(l->ty) && sgcc_ty_is_ptr_like(r->ty)) {
        sgcc_node_t *tmp = l; l = r; r = tmp;
    }
    if (sgcc_ty_is_ptr_like(l->ty) && sgcc_ty_is_int(r->ty)) {
        r = scale_index(p, l->ty->base, r, line);
        return new_bin(p, ND_ADD, l, r, line);
    }
    return new_bin(p, ND_ADD, l, r, line);
}

static sgcc_node_t *new_sub(parser_t *p, sgcc_node_t *l, sgcc_node_t *r, int line) {
    sgcc_add_type(p->unit, l);
    sgcc_add_type(p->unit, r);
    if (sgcc_ty_is_int(l->ty) && sgcc_ty_is_int(r->ty)) {
        return new_bin(p, ND_SUB, l, r, line);
    }
    if (sgcc_ty_is_ptr_like(l->ty) && sgcc_ty_is_int(r->ty)) {
        r = scale_index(p, l->ty->base, r, line);
        return new_bin(p, ND_SUB, l, r, line);
    }
    if (sgcc_ty_is_ptr_like(l->ty) && sgcc_ty_is_ptr_like(r->ty)) {
        sgcc_type_t *bt = l->ty->base;
        int sz = bt ? bt->size : 1;
        sgcc_node_t *d = new_bin(p, ND_SUB, l, r, line);
        d->ty = sgcc_ty_int(p->unit, false);
        if (bt && (bt->kind == TY_ARRAY) && bt->is_vla && bt->vla_size_expr) {
            sgcc_node_t *vs = new_node(p, ND_CAST, line);
            vs->lhs = clone_expr(p, bt->vla_size_expr);
            vs->ty = sgcc_ty_int(p->unit, false); // 差は符号つきで割る
            return new_bin(p, ND_DIV, d, vs, line);
        }
        if (sz > 1) d = new_bin(p, ND_DIV, d, new_num(p, sz, line), line);
        return d;
    }
    return new_bin(p, ND_SUB, l, r, line);
}

static sgcc_member_t *find_member(sgcc_type_t *ty, const sgcc_tok_t *t) {
    if (!ty || (ty->kind != TY_STRUCT && ty->kind != TY_UNION)) return NULL;
    for (sgcc_member_t *m = ty->members; m; m = m->next) {
        if ((int)strlen(m->name) == t->len && memcmp(m->name, t->loc, (size_t)t->len) == 0)
            return m;
    }
    return NULL;
}

// 位置指定の初期化で次に進むメンバー。匿名ユニオン展開の重なりだけを飛ばし、
// ビットフィールドは同じバイトを共有していても 1 つずつ進める
static sgcc_member_t *member_next_for_init(sgcc_member_t *m) {
    if (!m) return NULL;
    if (!m->anon_flat) return m->next;
    // 匿名 union の重なるメンバーは、位置指定の初期化では 1 つだけ使う
    int off = m->offset;
    m = m->next;
    while (m && m->anon_flat && m->bit_width == 0 && m->offset == off) m = m->next;
    return m;
}

// ---- 複合代入・++/-- を左辺の評価 1 回に下ろす（C99 6.5.16.2 / 6.5.2.4 / 6.5.3.1）----
static sgcc_node_t *new_var_node(parser_t *p, sgcc_obj_t *v, int line) {
    sgcc_node_t *n = new_node(p, ND_VAR, line);
    n->var = v;
    n->ty = v ? v->ty : NULL;
    return n;
}

static sgcc_node_t *new_temp_var(parser_t *p, sgcc_type_t *ty, int line) {
    char nm[32];
    snprintf(nm, sizeof(nm), ".Ltmp_%d", p->str_id++);
    sgcc_obj_t *v = new_local(p, nm, ty);
    return new_var_node(p, v, line);
}

static sgcc_node_t *new_deref_of(parser_t *p, sgcc_node_t *ptr, int line) {
    sgcc_node_t *d = new_node(p, ND_DEREF, line);
    d->lhs = ptr;
    if (ptr->ty && ptr->ty->kind == TY_PTR) d->ty = ptr->ty->base;
    return d;
}

static void stmt_list_add(sgcc_node_t *head, sgcc_node_t **tail, sgcc_node_t *s) {
    (void)head;
    s->next = NULL;
    (*tail)->next = s;
    *tail = s;
}

// ビットフィールドは & が取れないので、lower_bitfield_update で扱う
static bool is_bitfield_lvalue(const sgcc_node_t *n) {
    return n && n->kind == ND_MEMBER && n->member && n->member->bit_width > 0;
}

// 左辺値の式に副作用（呼び出し・代入・文式）があるか。無ければ左辺を 2 回読んでもよい
static bool expr_has_side_effect(const sgcc_node_t *n) {
    if (!n) return false;
    if (n->kind == ND_CALL || n->kind == ND_ASSIGN || n->kind == ND_STMT_EXPR) return true;
    if (expr_has_side_effect(n->lhs) || expr_has_side_effect(n->rhs) ||
        expr_has_side_effect(n->cond) || expr_has_side_effect(n->then_br) ||
        expr_has_side_effect(n->else_br)) return true;
    for (const sgcc_node_t *a = n->args; a; a = a->next)
        if (expr_has_side_effect(a)) return true;
    for (const sgcc_node_t *b = n->body; b; b = b->next)
        if (expr_has_side_effect(b)) return true;
    return false;
}

// ビットフィールドの複合代入・++ / --。左辺の構造体に副作用があれば番地を 1 回だけ求め、
// 後置の値は古い値を控えて返す（新しい値から引き直すと、幅であふれたとき誤る）
static sgcc_node_t *lower_bitfield_update(parser_t *p, sgcc_node_t *lhs,
                                          sgcc_node_kind_t op, sgcc_node_t *rhs,
                                          bool postfix, int line) {
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    if (expr_has_side_effect(lhs->lhs)) {
        sgcc_node_t *pv = new_temp_var(p, sgcc_ty_ptr(p->unit, lhs->lhs->ty), line);
        sgcc_node_t *addr = new_node(p, ND_ADDR, line);
        addr->lhs = lhs->lhs;
        sgcc_add_type(p->unit, addr);
        sgcc_node_t *st = new_node(p, ND_EXPR_STMT, line);
        st->lhs = new_bin(p, ND_ASSIGN, pv, addr, line);
        stmt_list_add(&head, &tail, st);
        sgcc_node_t *m = new_node(p, ND_MEMBER, line);
        m->member = lhs->member;
        m->lhs = new_deref_of(p, new_var_node(p, pv->var, line), line);
        m->ty = lhs->ty;
        lhs = m;
    }
    sgcc_node_t *cur = lhs;
    sgcc_node_t *oldv = NULL;
    if (postfix) {
        oldv = new_temp_var(p, lhs->ty, line);
        sgcc_node_t *st = new_node(p, ND_EXPR_STMT, line);
        st->lhs = new_bin(p, ND_ASSIGN, oldv, lhs, line);
        stmt_list_add(&head, &tail, st);
        cur = new_var_node(p, oldv->var, line);
    }
    sgcc_node_t *val;
    if (op == ND_ADD) val = new_add(p, cur, rhs, line);
    else if (op == ND_SUB) val = new_sub(p, cur, rhs, line);
    else val = new_bin(p, op, cur, rhs, line);
    sgcc_node_t *asg = new_bin(p, ND_ASSIGN, lhs, val, line);
    if ((head.next == NULL) && (!postfix)) return asg;
    sgcc_node_t *st = new_node(p, ND_EXPR_STMT, line);
    st->lhs = asg;
    stmt_list_add(&head, &tail, st);
    if (postfix) {
        st = new_node(p, ND_EXPR_STMT, line);
        st->lhs = new_var_node(p, oldv->var, line);
        stmt_list_add(&head, &tail, st);
    }
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    return se;
}

static bool simple_incdec_ok(const sgcc_type_t *t) {
    if (!t) return false;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY) return true;
    if (t->kind == TY_INT || t->kind == TY_LONG || t->kind == TY_LLONG || t->kind == TY_ENUM)
        return true;
    return false;
}

static sgcc_node_t *lower_incdec(parser_t *p, sgcc_node_t *lhs, bool inc, bool postfix, int line) {
    sgcc_add_type(p->unit, lhs);
    if (is_bitfield_lvalue(lhs)) {
        return lower_bitfield_update(p, lhs, (inc ? ND_ADD : ND_SUB),
                                     new_num(p, 1, line), postfix, line);
    }
    if (simple_incdec_ok(lhs->ty) && !expr_has_side_effect(lhs)) {
        // 副作用の無い int 以上・ポインタは、一時変数を作らずに直接の式へ下ろす
        sgcc_node_t *asg = new_bin(p, ND_ASSIGN, lhs,
                                   inc ? new_add(p, lhs, new_num(p, 1, line), line)
                                       : new_sub(p, lhs, new_num(p, 1, line), line), line);
        if (!postfix) return asg;
        return inc ? new_sub(p, asg, new_num(p, 1, line), line)
                   : new_add(p, asg, new_num(p, 1, line), line);
    }
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_type_t *lty = lhs->ty;
    sgcc_node_t *pv = new_temp_var(p, sgcc_ty_ptr(p->unit, lty), line);
    // pv = &lhs
    sgcc_node_t *addr = new_node(p, ND_ADDR, line);
    addr->lhs = lhs;
    sgcc_add_type(p->unit, addr);
    sgcc_node_t *st1 = new_node(p, ND_EXPR_STMT, line);
    st1->lhs = new_bin(p, ND_ASSIGN, pv, addr, line);
    stmt_list_add(&head, &tail, st1);
    if (postfix) {
        // old = *pv; *pv = old + 1; old
        sgcc_node_t *oldv = new_temp_var(p, lty, line);
        sgcc_node_t *d0 = new_deref_of(p, new_var_node(p, pv->var, line), line);
        sgcc_node_t *st2 = new_node(p, ND_EXPR_STMT, line);
        st2->lhs = new_bin(p, ND_ASSIGN, oldv, d0, line);
        stmt_list_add(&head, &tail, st2);
        sgcc_node_t *oldcopy = new_var_node(p, oldv->var, line);
        sgcc_node_t *incop = inc ? new_add(p, oldcopy, new_num(p, 1, line), line)
                                 : new_sub(p, oldcopy, new_num(p, 1, line), line);
        sgcc_node_t *st3 = new_node(p, ND_EXPR_STMT, line);
        st3->lhs = new_bin(p, ND_ASSIGN, new_deref_of(p, new_var_node(p, pv->var, line), line), incop, line);
        stmt_list_add(&head, &tail, st3);
        sgcc_node_t *final = new_var_node(p, oldv->var, line);
        sgcc_node_t *st4 = new_node(p, ND_EXPR_STMT, line);
        st4->lhs = final;
        stmt_list_add(&head, &tail, st4);
    } else {
        // *pv = *pv +/- 1; *pv
        sgcc_node_t *d1 = new_deref_of(p, new_var_node(p, pv->var, line), line);
        sgcc_node_t *d2 = new_deref_of(p, new_var_node(p, pv->var, line), line);
        sgcc_node_t *rhs = inc ? new_add(p, d1, new_num(p, 1, line), line)
                               : new_sub(p, d1, new_num(p, 1, line), line);
        sgcc_node_t *st2 = new_node(p, ND_EXPR_STMT, line);
        st2->lhs = new_bin(p, ND_ASSIGN, d2, rhs, line);
        stmt_list_add(&head, &tail, st2);
        sgcc_node_t *st3 = new_node(p, ND_EXPR_STMT, line);
        st3->lhs = new_deref_of(p, new_var_node(p, pv->var, line), line);
        stmt_list_add(&head, &tail, st3);
    }
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    return se;
}

// ---- _Complex（C99 6.2.5 / 6.5）----
// 複素数は実部・虚部の 2 つの実数（double または float）を並べた置き場で表し、
// 式の値はその置き場の番地を r0 で返す（構造体と同じ扱い）。
static bool is_cplx(const sgcc_type_t *t) { return t && t->kind == TY_COMPLEX; }

static sgcc_node_t *scalar_const_node(parser_t *p, sgcc_type_t *ty, double v, int line) {
    sgcc_node_t *n = new_node(p, ND_NUM, line);
    n->ty = ty;
    if (ty && ty->kind == TY_FLOAT) n->fval = sgcc_round_f32(v);
    else if (ty && ty->kind == TY_DOUBLE) n->fval = v;
    else n->ival = (int64_t)v;
    return n;
}

static sgcc_node_t *cast_scalar_node(parser_t *p, sgcc_node_t *e, sgcc_type_t *to, int line) {
    if (!e || !to) return e;
    sgcc_add_type(p->unit, e);
    if (e->ty && to->kind != TY_COMPLEX && e->ty->kind == to->kind &&
        e->ty->is_unsigned == to->is_unsigned)
        return e;
    sgcc_node_t *c = new_node(p, ND_CAST, line);
    c->ty = to;
    c->lhs = e;
    return c;
}

static sgcc_node_t *cpart_node(parser_t *p, sgcc_node_t *cexpr, int idx,
                               sgcc_type_t *elem, int line) {
    sgcc_node_t *n = new_node(p, ND_CPART, line);
    n->lhs = cexpr;
    n->ival = idx;
    n->ty = elem;
    return n;
}

static sgcc_node_t *complex_temp_var(parser_t *p, sgcc_type_t *cty, int line) {
    return new_temp_var(p, cty, line);
}

static void append_expr_stmt(parser_t *p, sgcc_node_t *head, sgcc_node_t **tail,
                             sgcc_node_t *expr, int line) {
    sgcc_node_t *s = new_node(p, ND_EXPR_STMT, line);
    s->lhs = expr;
    stmt_list_add(head, tail, s);
}

// オペランドを 1 回だけ評価して実部・虚部（elem 型）の式を作る
static void extract_complex_parts(parser_t *p, sgcc_node_t *e, sgcc_type_t *elem,
                                  sgcc_node_t **re_out, sgcc_node_t **im_out,
                                  sgcc_node_t *head, sgcc_node_t **tail, int line) {
    sgcc_add_type(p->unit, e);
    if (is_cplx(e->ty)) {
        sgcc_type_t *oty = e->ty;
        sgcc_node_t *ot = complex_temp_var(p, oty, line);
        append_expr_stmt(p, head, tail, new_bin(p, ND_ASSIGN,
                                                new_var_node(p, ot->var, line), e, line), line);
        sgcc_node_t *re = cpart_node(p, new_var_node(p, ot->var, line), 0, oty->base, line);
        sgcc_node_t *im = cpart_node(p, new_var_node(p, ot->var, line), 1, oty->base, line);
        *re_out = cast_scalar_node(p, re, elem, line);
        *im_out = cast_scalar_node(p, im, elem, line);
    } else {
        sgcc_node_t *ot = new_temp_var(p, e->ty, line);
        append_expr_stmt(p, head, tail, new_bin(p, ND_ASSIGN,
                                                new_var_node(p, ot->var, line), e, line), line);
        *re_out = cast_scalar_node(p, new_var_node(p, ot->var, line), elem, line);
        *im_out = scalar_const_node(p, elem, 0.0, line);
    }
}

static sgcc_node_t *make_complex_from_parts(parser_t *p, sgcc_type_t *elem,
                                            sgcc_node_t *re, sgcc_node_t *im, int line) {
    sgcc_type_t *cty = sgcc_ty_complex(p->unit, elem);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *res = complex_temp_var(p, cty, line);
    sgcc_node_t *lre = cpart_node(p, new_var_node(p, res->var, line), 0, elem, line);
    sgcc_node_t *lim = cpart_node(p, new_var_node(p, res->var, line), 1, elem, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lre, re, line), line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lim, im, line), line);
    append_expr_stmt(p, &head, &tail, new_var_node(p, res->var, line), line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = cty;
    return se;
}

static sgcc_type_t *complex_result_elem(parser_t *p, const sgcc_type_t *a, const sgcc_type_t *b) {
    const sgcc_type_t *ra = (a && a->kind == TY_COMPLEX) ? a->base : a;
    const sgcc_type_t *rb = (b && b->kind == TY_COMPLEX) ? b->base : b;
    bool is_d = (ra && ra->kind == TY_DOUBLE) || (rb && rb->kind == TY_DOUBLE);
    return is_d ? sgcc_ty_double(p->unit) : sgcc_ty_float(p->unit);
}

static sgcc_node_t *lower_complex_bin(parser_t *p, sgcc_node_kind_t op,
                                      sgcc_node_t *lhs, sgcc_node_t *rhs, int line) {
    sgcc_add_type(p->unit, lhs);
    sgcc_add_type(p->unit, rhs);
    sgcc_type_t *elem = complex_result_elem(p, lhs->ty, rhs->ty);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *ar, *ai, *br, *bi;
    extract_complex_parts(p, lhs, elem, &ar, &ai, &head, &tail, line);
    extract_complex_parts(p, rhs, elem, &br, &bi, &head, &tail, line);
    sgcc_node_t *re = NULL, *im = NULL;
    switch (op) {
    case ND_ADD:
        re = new_bin(p, ND_ADD, ar, br, line);
        im = new_bin(p, ND_ADD, ai, bi, line);
        break;
    case ND_SUB:
        re = new_bin(p, ND_SUB, ar, br, line);
        im = new_bin(p, ND_SUB, ai, bi, line);
        break;
    case ND_MUL:
        re = new_bin(p, ND_SUB, new_bin(p, ND_MUL, ar, br, line),
                     new_bin(p, ND_MUL, ai, bi, line), line);
        im = new_bin(p, ND_ADD, new_bin(p, ND_MUL, ar, bi, line),
                     new_bin(p, ND_MUL, ai, br, line), line);
        break;
    case ND_DIV: {
        // denom = br*br + bi*bi（1 回だけ計算して局所に持つ）
        sgcc_node_t *den = new_temp_var(p, elem, line);
        append_expr_stmt(p, &head, &tail,
                         new_bin(p, ND_ASSIGN, new_var_node(p, den->var, line),
                                 new_bin(p, ND_ADD, new_bin(p, ND_MUL, br, br, line),
                                         new_bin(p, ND_MUL, bi, bi, line), line), line), line);
        sgcc_node_t *d1 = new_var_node(p, den->var, line);
        sgcc_node_t *d2 = new_var_node(p, den->var, line);
        re = new_bin(p, ND_DIV, new_bin(p, ND_ADD, new_bin(p, ND_MUL, ar, br, line),
                                        new_bin(p, ND_MUL, ai, bi, line), line), d1, line);
        im = new_bin(p, ND_DIV, new_bin(p, ND_SUB, new_bin(p, ND_MUL, ai, br, line),
                                        new_bin(p, ND_MUL, ar, bi, line), line), d2, line);
        break;
    }
    default:
        sgcc_error(p->diag, NULL, line, "invalid complex operator");
        re = scalar_const_node(p, elem, 0.0, line);
        im = scalar_const_node(p, elem, 0.0, line);
        break;
    }
    sgcc_type_t *cty = sgcc_ty_complex(p->unit, elem);
    sgcc_node_t *res = complex_temp_var(p, cty, line);
    sgcc_node_t *lre = cpart_node(p, new_var_node(p, res->var, line), 0, elem, line);
    sgcc_node_t *lim = cpart_node(p, new_var_node(p, res->var, line), 1, elem, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lre, re, line), line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lim, im, line), line);
    append_expr_stmt(p, &head, &tail, new_var_node(p, res->var, line), line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = cty;
    return se;
}

static sgcc_node_t *lower_complex_neg(parser_t *p, sgcc_node_t *e, int line) {
    sgcc_add_type(p->unit, e);
    sgcc_type_t *elem = e->ty->base;
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *ar, *ai;
    extract_complex_parts(p, e, elem, &ar, &ai, &head, &tail, line);
    sgcc_node_t *re = new_node(p, ND_NEG, line);
    re->lhs = ar;
    sgcc_node_t *im = new_node(p, ND_NEG, line);
    im->lhs = ai;
    sgcc_type_t *cty = sgcc_ty_complex(p->unit, elem);
    sgcc_node_t *res = complex_temp_var(p, cty, line);
    sgcc_node_t *lre = cpart_node(p, new_var_node(p, res->var, line), 0, elem, line);
    sgcc_node_t *lim = cpart_node(p, new_var_node(p, res->var, line), 1, elem, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lre, re, line), line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lim, im, line), line);
    append_expr_stmt(p, &head, &tail, new_var_node(p, res->var, line), line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = cty;
    return se;
}

static sgcc_node_t *lower_complex_eq(parser_t *p, sgcc_node_t *lhs, sgcc_node_t *rhs,
                                     bool ne, int line) {
    sgcc_add_type(p->unit, lhs);
    sgcc_add_type(p->unit, rhs);
    sgcc_type_t *elem = complex_result_elem(p, lhs->ty, rhs->ty);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *ar, *ai, *br, *bi;
    extract_complex_parts(p, lhs, elem, &ar, &ai, &head, &tail, line);
    extract_complex_parts(p, rhs, elem, &br, &bi, &head, &tail, line);
    sgcc_node_t *eq = new_bin(p, ND_LOGAND, new_bin(p, ND_EQ, ar, br, line),
                              new_bin(p, ND_EQ, ai, bi, line), line);
    if (ne) {
        sgcc_node_t *lnot = new_node(p, ND_LOGNOT, line);
        lnot->lhs = eq;
        eq = lnot;
    }
    append_expr_stmt(p, &head, &tail, eq, line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = sgcc_ty_int(p->unit, false);
    return se;
}

static sgcc_node_t *lower_complex_from_real(parser_t *p, sgcc_node_t *e,
                                            sgcc_type_t *target_cty, int line) {
    sgcc_add_type(p->unit, e);
    sgcc_type_t *elem = target_cty->base;
    return make_complex_from_parts(p, elem, cast_scalar_node(p, e, elem, line),
                                   scalar_const_node(p, elem, 0.0, line), line);
}

static sgcc_node_t *lower_complex_convert(parser_t *p, sgcc_node_t *e,
                                          sgcc_type_t *target_cty, int line) {
    sgcc_add_type(p->unit, e);
    if (!is_cplx(e->ty)) return lower_complex_from_real(p, e, target_cty, line);
    if (e->ty->base && target_cty->base && e->ty->base->kind == target_cty->base->kind)
        return e;
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *re, *im;
    extract_complex_parts(p, e, target_cty->base, &re, &im, &head, &tail, line);
    sgcc_node_t *res = complex_temp_var(p, target_cty, line);
    sgcc_node_t *lre = cpart_node(p, new_var_node(p, res->var, line), 0, target_cty->base, line);
    sgcc_node_t *lim = cpart_node(p, new_var_node(p, res->var, line), 1, target_cty->base, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lre, re, line), line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, lim, im, line), line);
    append_expr_stmt(p, &head, &tail, new_var_node(p, res->var, line), line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = target_cty;
    return se;
}

static sgcc_node_t *make_assign_node(parser_t *p, sgcc_node_t *lhs, sgcc_node_t *rhs, int line) {
    sgcc_add_type(p->unit, lhs);
    sgcc_add_type(p->unit, rhs);
    if (lhs->ty && is_cplx(lhs->ty)) {
        if (!rhs->ty || !is_cplx(rhs->ty))
            rhs = lower_complex_from_real(p, rhs, lhs->ty, line);
        else
            rhs = lower_complex_convert(p, rhs, lhs->ty, line);
    } else if (rhs->ty && is_cplx(rhs->ty)) {
        // 複素数から実数への代入は実部を取る（C99 6.3.1.7）
        rhs = cpart_node(p, rhs, 0, rhs->ty->base, line);
    }
    return new_bin(p, ND_ASSIGN, lhs, rhs, line);
}

static sgcc_node_t *lower_compound(parser_t *p, sgcc_node_t *lhs, sgcc_node_kind_t op,
                                   sgcc_node_t *rhs, int line) {
    sgcc_add_type(p->unit, lhs);
    if (is_bitfield_lvalue(lhs)) {
        return lower_bitfield_update(p, lhs, op, rhs, false, line);
    }
    sgcc_type_t *lty = lhs->ty;
    if (!is_cplx(lty) && !expr_has_side_effect(lhs)) {
        // 左辺に副作用が無ければ、左辺を 2 回読む直接の式でよい
        sgcc_node_t *rhsop;
        if (op == ND_ADD) rhsop = new_add(p, lhs, rhs, line);
        else if (op == ND_SUB) rhsop = new_sub(p, lhs, rhs, line);
        else rhsop = new_bin(p, op, lhs, rhs, line);
        return new_bin(p, ND_ASSIGN, lhs, rhsop, line);
    }
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *pv = new_temp_var(p, sgcc_ty_ptr(p->unit, lty), line);
    sgcc_node_t *addr = new_node(p, ND_ADDR, line);
    addr->lhs = lhs;
    sgcc_add_type(p->unit, addr);
    sgcc_node_t *st1 = new_node(p, ND_EXPR_STMT, line);
    st1->lhs = new_bin(p, ND_ASSIGN, pv, addr, line);
    stmt_list_add(&head, &tail, st1);
    sgcc_node_t *d1 = new_deref_of(p, new_var_node(p, pv->var, line), line);
    sgcc_node_t *d2 = new_deref_of(p, new_var_node(p, pv->var, line), line);
    sgcc_node_t *rhsop;
    if (is_cplx(lty)) {
        rhsop = lower_complex_bin(p, op, d1, rhs, line);
    } else if (op == ND_ADD) {
        rhsop = new_add(p, d1, rhs, line);
    } else if (op == ND_SUB) {
        rhsop = new_sub(p, d1, rhs, line);
    } else {
        rhsop = new_bin(p, op, d1, rhs, line);
    }
    sgcc_node_t *st2 = new_node(p, ND_EXPR_STMT, line);
    st2->lhs = new_bin(p, ND_ASSIGN, d2, rhsop, line);
    stmt_list_add(&head, &tail, st2);
    sgcc_node_t *st3 = new_node(p, ND_EXPR_STMT, line);
    st3->lhs = new_deref_of(p, new_var_node(p, pv->var, line), line);
    stmt_list_add(&head, &tail, st3);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    return se;
}

static sgcc_node_t *parse_call_args(parser_t *p, sgcc_node_t *callee, const char *direct_name,
                                    sgcc_obj_t *direct_obj, int line) {
    sgcc_node_t *call = new_node(p, ND_CALL, line);
    call->lhs = callee;
    call->var = direct_obj;
    if (direct_name) call->func_name = xstrdup_p(direct_name);
    sgcc_node_t head = {0};
    sgcc_node_t *cur = &head;
    while (!consume(p, ")")) {
        if (cur != &head) expect(p, ",");
        if (p->diag->has_error || p->tok->kind == TK_EOF) break;
        cur->next = parse_assign(p);
        cur = cur->next;
    }
    call->args = head.next;
    return call;
}

static bool ty_compat_generic(const sgcc_type_t *a, const sgcc_type_t *b) {
    if (!a || !b) return false;
    if (a->kind == TY_ARRAY && b->kind == TY_PTR) return ty_compat_generic(a->base, b->base);
    if (a->kind == TY_PTR && b->kind == TY_PTR) return ty_compat_generic(a->base, b->base);
    if (a->kind != b->kind) return false;
    if (a->kind == TY_STRUCT || a->kind == TY_UNION) return a == b;
    if (a->kind == TY_ARRAY) return a->array_len == b->array_len && ty_compat_generic(a->base, b->base);
    if (a->kind == TY_COMPLEX) return ty_compat_generic(a->base, b->base);
    return a->is_unsigned == b->is_unsigned;
}

// 整数定数の型（C99 6.4.4.1 の表）: 接尾辞と 10 進かどうかで候補を並べ、値が入る最初の型
static sgcc_type_t *int_const_type(parser_t *p, const sgcc_tok_t *t) {
    const sgcc_target_t *tg = p->unit->target;
    int isz = (tg && tg->int_size > 0) ? tg->int_size : 4;
    int lsz = (tg && tg->long_size > 0) ? tg->long_size : 4;
    uint64_t uv = (uint64_t)t->ival;
    // 候補: 0=int 1=unsigned 2=long 3=unsigned long 4=long long 5=unsigned long long
    static const int k_dec[] = {0, 2, 4, -1}, k_nd[] = {0, 1, 2, 3, 4, 5, -1};
    static const int k_u[] = {1, 3, 5, -1};
    static const int k_l_dec[] = {2, 4, -1}, k_l_nd[] = {2, 3, 4, 5, -1};
    static const int k_ul[] = {3, 5, -1}, k_ll_dec[] = {4, -1}, k_ll_nd[] = {4, 5, -1};
    static const int k_ull[] = {5, -1};
    const int *cand;
    if (t->is_llong) cand = t->is_unsigned ? k_ull : (t->is_dec ? k_ll_dec : k_ll_nd);
    else if (t->is_long) cand = t->is_unsigned ? k_ul : (t->is_dec ? k_l_dec : k_l_nd);
    else if (t->is_unsigned) cand = k_u;
    else cand = t->is_dec ? k_dec : k_nd;
    for (int i = 0; cand[i] >= 0; i++) {
        int k = cand[i];
        int sz = (k < 2) ? isz : ((k < 4) ? lsz : 8);
        bool un = (k & 1) != 0;
        uint64_t max = (sz >= 8) ? (un ? UINT64_MAX : (uint64_t)INT64_MAX)
                                 : (un ? ((1ull << (sz * 8)) - 1u) : ((1ull << (sz * 8 - 1)) - 1u));
        if (uv <= max) {
            if (k < 2) return sgcc_ty_int(p->unit, un);
            if (k < 4) return sgcc_ty_long(p->unit, un);
            return sgcc_ty_llong(p->unit, un);
        }
    }
    return sgcc_ty_llong(p->unit, true); // どれにも入らない 10 進は unsigned long long（GCC と同じ）
}

// 可変長引数の取り出し（va_arg）。値は型に合わせて流れから読み、ap を進める。
// 構造体・共用体・複素数は呼ぶ側が番地を 1 語で渡すので、その番地から値を複写する
static sgcc_node_t *parse_builtin_va_arg(parser_t *p, int line) {
    p->tok = p->tok->next; // __builtin_va_arg
    expect(p, "(");
    sgcc_node_t *ap = parse_assign(p);
    expect(p, ",");
    sgcc_type_t *ty = parse_typename(p);
    expect(p, ")");
    if (!p->in_function) {
        sgcc_error(p->diag, NULL, line, "va_arg is only supported inside functions");
        return new_num(p, 0, line);
    }
    sgcc_add_type(p->unit, ap);
    sgcc_type_t *char_ptr = sgcc_ty_ptr(p->unit, sgcc_ty_char(p->unit, false));
    sgcc_type_t *uint_ty = sgcc_ty_int(p->unit, true);
    /* M33 は AAPCS の並び（8 バイト整列・4 バイト語）。それ以外の CPU は
     * メモリ型（構造体・共用体・long long・float・double・複素数）を番地 1 語で渡し、
     * スカラはその型の幅で積む（sgcc_soft.c の約束）。 */
    const char *tname = p->unit->target ? p->unit->target->name : "";
    bool mem_abi = strcmp(tname, "m33-sgx") != 0;
    bool aggr;
    unsigned int align, step;
    if (mem_abi) {
        aggr = ty->kind == TY_STRUCT || ty->kind == TY_UNION ||
               ty->kind == TY_LLONG || ty->kind == TY_FLOAT ||
               ty->kind == TY_DOUBLE || ty->kind == TY_COMPLEX;
        align = 1u;
        step = aggr ? (unsigned int)(p->unit->target ? p->unit->target->ptr_size : 2)
                    : (unsigned int)(ty->size > 0 ? ty->size : 2);
    } else {
        aggr = ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_COMPLEX;
        align = aggr ? 4u : ((ty->size > 4) ? 8u : 4u);
        step = aggr ? 4u : (unsigned int)((ty->size + 3) & ~3);
    }
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    sgcc_node_t *pv = new_temp_var(p, char_ptr, line);
    // p = (char *)ap
    sgcc_node_t *ap_cast = cast_scalar_node(p, ap, char_ptr, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, new_var_node(p, pv->var, line), ap_cast, line), line);
    if (align > 4) {
        // p = (char *)((((unsigned int)p + align - 1) & ~(align - 1)))
        sgcc_node_t *u = cast_scalar_node(p, new_var_node(p, pv->var, line), uint_ty, line);
        sgcc_node_t *addc = new_bin(p, ND_ADD, u, scalar_const_node(p, uint_ty, (double)(align - 1), line), line);
        uint32_t m = ~(align - 1u);
        sgcc_node_t *msk = scalar_const_node(p, uint_ty, (double)m, line);
        msk->ival = (int64_t)m;
        sgcc_node_t *andd = new_bin(p, ND_BITAND, addc, msk, line);
        sgcc_node_t *pc = cast_scalar_node(p, andd, char_ptr, line);
        append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, new_var_node(p, pv->var, line), pc, line), line);
    }
    sgcc_node_t *val = new_temp_var(p, ty, line);
    if (aggr) {
        sgcc_type_t *void_ptr = sgcc_ty_ptr(p->unit, sgcc_ty_void(p->unit));
        sgcc_type_t *void_ptr_ptr = sgcc_ty_ptr(p->unit, void_ptr);
        sgcc_node_t *pp = cast_scalar_node(p, new_var_node(p, pv->var, line), void_ptr_ptr, line);
        sgcc_node_t *dp = new_deref_of(p, pp, line);
        dp->ty = void_ptr;
        sgcc_node_t *srcp = cast_scalar_node(p, dp, sgcc_ty_ptr(p->unit, ty), line);
        sgcc_add_type(p->unit, srcp);
        sgcc_node_t *dval = new_deref_of(p, srcp, line);
        dval->ty = ty;
        append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, new_var_node(p, val->var, line), dval, line), line);
    } else {
        sgcc_node_t *tp = cast_scalar_node(p, new_var_node(p, pv->var, line), sgcc_ty_ptr(p->unit, ty), line);
        sgcc_add_type(p->unit, tp);
        sgcc_node_t *dv = new_deref_of(p, tp, line);
        dv->ty = ty;
        append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, new_var_node(p, val->var, line), dv, line), line);
    }
    // ap を進める: ap = (char *)(p + step)
    sgcc_node_t *adv = new_bin(p, ND_ADD, new_var_node(p, pv->var, line),
                               new_num(p, (int64_t)step, line), line);
    sgcc_node_t *advc = cast_scalar_node(p, adv, char_ptr, line);
    append_expr_stmt(p, &head, &tail, new_bin(p, ND_ASSIGN, ap, advc, line), line);
    append_expr_stmt(p, &head, &tail, new_var_node(p, val->var, line), line);
    sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = ty;
    return se;
}

static sgcc_node_t *parse_primary(parser_t *p) {
    int line = p->tok->line;
    if (sgcc_tok_eq(p->tok, "__builtin_offsetof") &&
        sgcc_tok_eq(p->tok->next, "(")) {
        p->tok = p->tok->next;
        expect(p, "(");
        sgcc_type_t *ty = parse_typename(p);
        expect(p, ",");
        sgcc_type_t *cur = ty;
        int64_t off = 0;
        bool got = false;
        while (!p->diag->has_error) {
            if (p->tok->kind == TK_IDENT) {
                if (!cur || (cur->kind != TY_STRUCT && cur->kind != TY_UNION)) {
                    sgcc_error(p->diag, p->file, p->tok->line,
                               "__builtin_offsetof: not a struct/union member");
                    break;
                }
                sgcc_member_t *m = find_member(cur, p->tok);
                if (!m) {
                    sgcc_error(p->diag, p->file, p->tok->line,
                               "__builtin_offsetof: no such member");
                    break;
                }
                p->tok = p->tok->next;
                off += m->offset;
                cur = m->ty;
                got = true;
                if (consume(p, ".")) continue;
            } else if (consume(p, "[")) {
                sgcc_node_t *idx = parse_expr(p);
                expect(p, "]");
                if (!cur || cur->kind != TY_ARRAY || !cur->base) {
                    sgcc_error(p->diag, NULL, line,
                               "__builtin_offsetof: subscript on non-array");
                    break;
                }
                off += eval_const_node(p, idx, NULL) * cur->base->size;
                cur = cur->base;
                got = true;
            } else {
                break;
            }
            if (!sgcc_tok_eq(p->tok, ".") && !sgcc_tok_eq(p->tok, "["))
                break;
        }
        if (!got)
            sgcc_error(p->diag, NULL, line, "__builtin_offsetof: no member");
        expect(p, ")");
        sgcc_node_t *n = new_num(p, off, line);
        n->ty = sgcc_ty_int(p->unit, true);
        return n;
    }
    if (sgcc_tok_eq(p->tok, "__builtin_va_arg") && sgcc_tok_eq(p->tok->next, "("))
        return parse_builtin_va_arg(p, line);
    // C11 _Generic(controlling-expr, type: expr, ..., default: expr)
    if (consume(p, "_Generic")) {
        expect(p, "(");
        sgcc_node_t *ctrl = parse_assign(p);
        sgcc_add_type(p->unit, ctrl);
        sgcc_type_t *cty = ctrl ? ctrl->ty : NULL;
        sgcc_node_t *matched = NULL;
        sgcc_node_t *def_expr = NULL;
        while (consume(p, ",") && p->tok->kind != TK_EOF && !p->diag->has_error) {
            if (consume(p, "default")) {
                expect(p, ":");
                def_expr = parse_assign(p);
            } else {
                sgcc_type_t *aty = parse_typename(p);
                expect(p, ":");
                sgcc_node_t *ae = parse_assign(p);
                if (!matched && ty_compat_generic(cty, aty)) matched = ae;
            }
        }
        expect(p, ")");
        return matched ? matched : (def_expr ? def_expr : new_num(p, 0, line));
    }
    if (sgcc_tok_eq(p->tok, "(") && sgcc_tok_eq(p->tok->next, "{")) {
        // GCC 文式 ({ ... })
        p->tok = p->tok->next->next;
        sgcc_node_t *blk = parse_block(p);
        expect(p, ")");
        blk->kind = ND_STMT_EXPR;
        return blk;
    }
    if (consume(p, "(")) {
        sgcc_node_t *n = parse_expr(p);
        expect(p, ")");
        return n;
    }
    if (p->tok->kind == TK_NUM) {
        if (p->tok->is_float && p->tok->is_imag) {
            if (!p->in_function) {
                sgcc_error(p->diag, p->file, p->tok->line,
                           "imaginary constant is only supported inside functions");
                p->tok = p->tok->next;
                return new_num(p, 0, line);
            }
            sgcc_type_t *elem = p->tok->is_f32 ? sgcc_ty_float(p->unit) : sgcc_ty_double(p->unit);
            double imv = p->tok->fval;
            p->tok = p->tok->next;
            return make_complex_from_parts(p, elem, scalar_const_node(p, elem, 0.0, line),
                                           scalar_const_node(p, elem, imv, line), line);
        }
        sgcc_node_t *n = new_num(p, (p->tok->is_float ? (int64_t)p->tok->fval : p->tok->ival), line);
        if (p->tok->is_float) {
            n->fval = p->tok->fval;
            n->ty = p->tok->is_f32 ? sgcc_ty_float(p->unit) : sgcc_ty_double(p->unit);
        } else {
            // 文字定数は int（ワイドは wchar_t = int）。値は字句解析で決めてある
            if (p->tok->is_wide || p->tok->loc[0] == '\'') n->ty = sgcc_ty_int(p->unit, false);
            else n->ty = int_const_type(p, p->tok);
        }
        p->tok = p->tok->next;
        return n;
    }
    if (p->tok->kind == TK_STR) {
        str_lit_t sl;
        if (!read_str_lit(p, &sl)) return NULL;
        sgcc_obj_t *so = sl.wide ? new_wstr_literal(p, sl.w, sl.n) : new_str_literal(p, sl.b, sl.n);
        free(sl.b);
        free(sl.w);
        sgcc_node_t *n = new_node(p, ND_VAR, line);
        n->var = so;
        return n;
    }
    if (p->tok->kind == TK_IDENT) {
        sgcc_tok_t *id = p->tok;
        p->tok = p->tok->next;
        // __func__（C99 6.4.2.2）: 関数名の文字列リテラルと同じ静的な char 配列
        if (id->len == 8 && memcmp(id->loc, "__func__", 8) == 0) {
            const char *fname = p->cur_func_name ? p->cur_func_name : "";
            sgcc_obj_t *so = new_str_literal(p, fname, (int)strlen(fname) + 1);
            sgcc_node_t *n = new_node(p, ND_VAR, line);
            n->var = so;
            return n;
        }
        var_scope_t *vs = find_scope(p, id);
        if (vs && vs->is_enum) {
            return new_num(p, vs->enum_val, line);
        }
        sgcc_obj_t *v = (vs && vs->var) ? vs->var : find_global(p, id);
        if (consume(p, "(")) {
            if (v && !v->is_func) {
                // 関数ポインタ変数経由の呼び出し
                sgcc_node_t *fn_var = new_node(p, ND_VAR, line);
                fn_var->var = v;
                return parse_call_args(p, fn_var, NULL, NULL, line);
            }
            char *nm = dup_tok(id);
            sgcc_node_t *c = parse_call_args(p, NULL, nm, v, line);
            free(nm);
            return c;
        }
        if (!v) {
            sgcc_error(p->diag, p->file, id->line, "undeclared identifier '%.*s'", id->len, id->loc);
            return new_num(p, 0, line);
        }
        sgcc_node_t *n = new_node(p, ND_VAR, line);
        n->var = v;
        return n;
    }
    sgcc_error(p->diag, p->file, p->tok->line, "expected expression");
    return new_num(p, 0, line);
}

static sgcc_node_t *parse_postfix(parser_t *p) {
    sgcc_node_t *n = parse_primary(p);
    for (;;) {
        int line = p->tok->line;
        if (consume(p, "(")) {
            n = parse_call_args(p, n, NULL, NULL, line);
            continue;
        }
        if (consume(p, "[")) {
            sgcc_node_t *idx = parse_expr(p);
            expect(p, "]");
            sgcc_node_t *addr = new_add(p, n, idx, line);
            n = new_node(p, ND_DEREF, line);
            n->lhs = addr;
            continue;
        }
        if (consume(p, ".")) {
            sgcc_add_type(p->unit, n);
            sgcc_member_t *m = find_member(n->ty, p->tok);
            if (!m) {
                sgcc_error(p->diag, p->file, p->tok->line, "no such struct/union member");
                return n;
            }
            p->tok = p->tok->next;
            sgcc_node_t *mn = new_node(p, ND_MEMBER, line);
            mn->lhs = n;
            mn->member = m;
            n = mn;
            continue;
        }
        if (consume(p, "->")) {
            sgcc_node_t *dr = new_node(p, ND_DEREF, line);
            dr->lhs = n;
            sgcc_add_type(p->unit, dr);
            sgcc_member_t *m = find_member(dr->ty, p->tok);
            if (!m) {
                sgcc_error(p->diag, p->file, p->tok->line, "no such struct/union member");
                return dr;
            }
            p->tok = p->tok->next;
            sgcc_node_t *mn = new_node(p, ND_MEMBER, line);
            mn->lhs = dr;
            mn->member = m;
            n = mn;
            continue;
        }
        if (consume(p, "++")) {
            n = lower_incdec(p, n, true, true, line);
            continue;
        }
        if (consume(p, "--")) {
            n = lower_incdec(p, n, false, true, line);
            continue;
        }
        break;
    }
    return n;
}

static sgcc_node_t *parse_unary(parser_t *p) {
    int line = p->tok->line;
    if (consume(p, "+")) return parse_cast(p);
    if (consume(p, "-")) {
        sgcc_node_t *operand = parse_cast(p);
        sgcc_add_type(p->unit, operand);
        if (is_cplx(operand->ty)) return lower_complex_neg(p, operand, line);
        sgcc_node_t *n = new_node(p, ND_NEG, line);
        n->lhs = operand;
        return n;
    }
    if (consume(p, "~")) {
        sgcc_node_t *n = new_node(p, ND_BITNOT, line);
        n->lhs = parse_cast(p);
        return n;
    }
    if (consume(p, "!")) {
        sgcc_node_t *n = new_node(p, ND_LOGNOT, line);
        n->lhs = parse_cast(p);
        return n;
    }
    if (consume(p, "&")) {
        sgcc_node_t *n = new_node(p, ND_ADDR, line);
        n->lhs = parse_cast(p);
        return n;
    }
    if (consume(p, "*")) {
        sgcc_node_t *n = new_node(p, ND_DEREF, line);
        n->lhs = parse_cast(p);
        return n;
    }
    if (consume(p, "++")) {
        sgcc_node_t *lhs = parse_unary(p);
        return lower_incdec(p, lhs, true, false, line);
    }
    if (consume(p, "--")) {
        sgcc_node_t *lhs = parse_unary(p);
        return lower_incdec(p, lhs, false, false, line);
    }
    if (sgcc_tok_eq(p->tok, "__real__") || sgcc_tok_eq(p->tok, "__imag__")) {
        bool imag = sgcc_tok_eq(p->tok, "__imag__");
        p->tok = p->tok->next;
        sgcc_node_t *ce = parse_cast(p);
        return cpart_node(p, ce, imag ? 1 : 0, NULL, line);
    }
    if (consume(p, "sizeof")) {
        sgcc_node_t *n;
        if (sgcc_tok_eq(p->tok, "(") && is_type_start(p, p->tok->next)) {
            p->tok = p->tok->next;
            sgcc_type_t *ty = parse_typename(p);
            expect(p, ")");
            n = new_num(p, ty->size, line);
        } else {
            sgcc_node_t *e = parse_unary(p);
            sgcc_add_type(p->unit, e);
            if (e->kind == ND_VAR && e->var && e->var->vla_size_expr) {
                // 局所 VLA の sizeof は宣言時に取った大きさ（C99 6.5.3.4）
                sgcc_node_t *sz = clone_expr(p, e->var->vla_size_expr);
                sgcc_add_type(p->unit, sz);
                return sz;
            }
            if (e->ty && e->ty->kind == TY_ARRAY && e->ty->is_vla) {
                // VLA の sizeof は実行時の大きさ（C99 6.5.3.4）
                if (e->ty->vla_size_expr) {
                    sgcc_node_t *sz = clone_expr(p, e->ty->vla_size_expr);
                    sgcc_add_type(p->unit, sz);
                    return sz;
                }
            }
            n = new_num(p, e->ty->size, line);
        }
        // sizeof の結果は size_t = unsigned int（C99 6.5.3.4）
        n->ty = sgcc_ty_int(p->unit, true);
        return n;
    }
    return parse_postfix(p);
}

static sgcc_node_t *parse_cast(parser_t *p) {
    if (sgcc_tok_eq(p->tok, "(") && is_type_start(p, p->tok->next)) {
        int line = p->tok->line;
        p->tok = p->tok->next;
        sgcc_type_t *ty = parse_typename(p);
        expect(p, ")");
        // C99 複合リテラル: (type){ ... }
        if (sgcc_tok_eq(p->tok, "{")) {
            char nm[32];
            snprintf(nm, sizeof(nm), ".Lcl_%d", p->str_id++);
            if (!p->scope || !p->scope->next) {
                // ファイルスコープ（グローバル初期化子内）
                sgcc_obj_t *g = new_global(p, nm, ty);
                g->has_init = true;
                if (!ty->is_incomplete) {
                    g->init_len = ty->size;
                    g->init_data = (uint8_t *)calloc(1, (size_t)(ty->size > 0 ? ty->size : 4));
                }
                parse_ginit_into(p, g, ty, g->init_data, 0);
                sgcc_node_t *vn = new_node(p, ND_VAR, line);
                vn->var = g;
                return vn;
            }
            // 関数内複合リテラル
            sgcc_obj_t *v = new_local(p, nm, ty);
            sgcc_node_t *vn = new_node(p, ND_VAR, line);
            vn->var = v;
            sgcc_node_t head = {0};
            sgcc_node_t *tail = &head;
            emit_local_init(p, vn, ty, &tail, line);
            sgcc_node_t *res_stmt = new_node(p, ND_EXPR_STMT, line);
            res_stmt->lhs = vn;
            tail->next = res_stmt;
            sgcc_node_t *se = new_node(p, ND_STMT_EXPR, line);
            se->body = head.next;
            return se;
        }
        sgcc_node_t *op = parse_cast(p);
        sgcc_add_type(p->unit, op);
        // C99 6.3.1.7: 実数・複素数間のキャストも下ろす（複素数は 2 語の置き場）
        if (op && op->ty && ty) {
            if (ty->kind == TY_COMPLEX) {
                if (op->ty->kind == TY_COMPLEX)
                    return lower_complex_convert(p, op, ty, line);
                return lower_complex_from_real(p, op, ty, line);
            }
            if (op->ty->kind == TY_COMPLEX) {
                sgcc_node_t *re = cpart_node(p, op, 0, op->ty->base, line);
                if (ty->kind == op->ty->base->kind &&
                    ty->is_unsigned == op->ty->base->is_unsigned)
                    return re;
                sgcc_node_t *c = new_node(p, ND_CAST, line);
                c->ty = ty;
                c->lhs = re;
                return c;
            }
        }
        sgcc_node_t *n = new_node(p, ND_CAST, line);
        n->ty = ty;
        n->lhs = op;
        return n;
    }
    return parse_unary(p);
}

static sgcc_node_t *parse_mul(parser_t *p) {
    sgcc_node_t *n = parse_cast(p);
    for (;;) {
        int line = p->tok->line;
        if (sgcc_tok_eq(p->tok, "*") || sgcc_tok_eq(p->tok, "/")) {
            bool is_div = sgcc_tok_eq(p->tok, "/");
            p->tok = p->tok->next;
            sgcc_node_t *r = parse_cast(p);
            sgcc_add_type(p->unit, n);
            sgcc_add_type(p->unit, r);
            if (is_cplx(n->ty) || is_cplx(r->ty)) {
                n = lower_complex_bin(p, is_div ? ND_DIV : ND_MUL, n, r, line);
            } else {
                n = new_bin(p, is_div ? ND_DIV : ND_MUL, n, r, line);
            }
        } else if (consume(p, "%")) {
            sgcc_node_t *r = parse_cast(p);
            sgcc_add_type(p->unit, n);
            sgcc_add_type(p->unit, r);
            if (is_cplx(n->ty) || is_cplx(r->ty))
                sgcc_error(p->diag, p->file, line, "invalid operands to %%");
            n = new_bin(p, ND_MOD, n, r, line);
        } else break;
    }
    return n;
}

static sgcc_node_t *parse_add(parser_t *p) {
    sgcc_node_t *n = parse_mul(p);
    for (;;) {
        int line = p->tok->line;
        if (sgcc_tok_eq(p->tok, "+") || sgcc_tok_eq(p->tok, "-")) {
            bool is_sub = sgcc_tok_eq(p->tok, "-");
            p->tok = p->tok->next;
            sgcc_node_t *r = parse_mul(p);
            sgcc_add_type(p->unit, n);
            sgcc_add_type(p->unit, r);
            if (is_cplx(n->ty) || is_cplx(r->ty)) {
                n = lower_complex_bin(p, is_sub ? ND_SUB : ND_ADD, n, r, line);
            } else {
                n = is_sub ? new_sub(p, n, r, line) : new_add(p, n, r, line);
            }
        } else break;
    }
    return n;
}

static sgcc_node_t *parse_shift(parser_t *p) {
    sgcc_node_t *n = parse_add(p);
    for (;;) {
        int line = p->tok->line;
        if (consume(p, "<<"))      n = new_bin(p, ND_SHL, n, parse_add(p), line);
        else if (consume(p, ">>")) n = new_bin(p, ND_SHR, n, parse_add(p), line);
        else break;
    }
    return n;
}

static sgcc_node_t *parse_rel(parser_t *p) {
    sgcc_node_t *n = parse_shift(p);
    for (;;) {
        int line = p->tok->line;
        if (consume(p, "<"))       n = new_bin(p, ND_LT, n, parse_shift(p), line);
        else if (consume(p, "<=")) n = new_bin(p, ND_LE, n, parse_shift(p), line);
        else if (consume(p, ">"))  n = new_bin(p, ND_LT, parse_shift(p), n, line);
        else if (consume(p, ">=")) n = new_bin(p, ND_LE, parse_shift(p), n, line);
        else break;
    }
    return n;
}

static sgcc_node_t *parse_eq(parser_t *p) {
    sgcc_node_t *n = parse_rel(p);
    for (;;) {
        int line = p->tok->line;
        if (sgcc_tok_eq(p->tok, "==") || sgcc_tok_eq(p->tok, "!=")) {
            bool is_ne = sgcc_tok_eq(p->tok, "!=");
            p->tok = p->tok->next;
            sgcc_node_t *r = parse_rel(p);
            sgcc_add_type(p->unit, n);
            sgcc_add_type(p->unit, r);
            if (is_cplx(n->ty) || is_cplx(r->ty))
                n = lower_complex_eq(p, n, r, is_ne, line);
            else
                n = new_bin(p, is_ne ? ND_NE : ND_EQ, n, r, line);
        } else break;
    }
    return n;
}

static sgcc_node_t *parse_bitand(parser_t *p) {
    sgcc_node_t *n = parse_eq(p);
    while (consume(p, "&")) n = new_bin(p, ND_BITAND, n, parse_eq(p), p->tok->line);
    return n;
}

static sgcc_node_t *parse_bitxor(parser_t *p) {
    sgcc_node_t *n = parse_bitand(p);
    while (consume(p, "^")) n = new_bin(p, ND_BITXOR, n, parse_bitand(p), p->tok->line);
    return n;
}

static sgcc_node_t *parse_bitor(parser_t *p) {
    sgcc_node_t *n = parse_bitxor(p);
    while (consume(p, "|")) n = new_bin(p, ND_BITOR, n, parse_bitxor(p), p->tok->line);
    return n;
}

static sgcc_node_t *parse_logand(parser_t *p) {
    sgcc_node_t *n = parse_bitor(p);
    while (consume(p, "&&")) n = new_bin(p, ND_LOGAND, n, parse_bitor(p), p->tok->line);
    return n;
}

static sgcc_node_t *parse_logor(parser_t *p) {
    sgcc_node_t *n = parse_logand(p);
    while (consume(p, "||")) n = new_bin(p, ND_LOGOR, n, parse_logand(p), p->tok->line);
    return n;
}

static sgcc_node_t *parse_cond(parser_t *p) {
    sgcc_node_t *n = parse_logor(p);
    if (consume(p, "?")) {
        sgcc_node_t *c = new_node(p, ND_COND, p->tok->line);
        c->cond = n;
        c->then_br = parse_expr(p);
        expect(p, ":");
        c->else_br = parse_cond(p);
        return c;
    }
    return n;
}

static sgcc_node_t *parse_assign(parser_t *p) {
    sgcc_node_t *n = parse_cond(p);
    int line = p->tok->line;
    if (consume(p, "="))   return make_assign_node(p, n, parse_assign(p), line);
    if (consume(p, "+="))  return lower_compound(p, n, ND_ADD, parse_assign(p), line);
    if (consume(p, "-="))  return lower_compound(p, n, ND_SUB, parse_assign(p), line);
    if (consume(p, "*="))  return lower_compound(p, n, ND_MUL, parse_assign(p), line);
    if (consume(p, "/="))  return lower_compound(p, n, ND_DIV, parse_assign(p), line);
    if (consume(p, "%="))  return lower_compound(p, n, ND_MOD, parse_assign(p), line);
    if (consume(p, "&="))  return lower_compound(p, n, ND_BITAND, parse_assign(p), line);
    if (consume(p, "|="))  return lower_compound(p, n, ND_BITOR, parse_assign(p), line);
    if (consume(p, "^="))  return lower_compound(p, n, ND_BITXOR, parse_assign(p), line);
    if (consume(p, "<<=")) return lower_compound(p, n, ND_SHL, parse_assign(p), line);
    if (consume(p, ">>=")) return lower_compound(p, n, ND_SHR, parse_assign(p), line);
    return n;
}

static sgcc_node_t *parse_expr(parser_t *p) {
    sgcc_node_t *n = parse_assign(p);
    while (consume(p, ",")) {
        n = new_bin(p, ND_COMMA, n, parse_assign(p), p->tok->line);
    }
    return n;
}

// ---- ローカル初期化子生成 ----
static void emit_local_zero(parser_t *p, sgcc_node_t *lhs, sgcc_type_t *ty,
                            sgcc_node_t **tail, int line) {
    if (!ty) return;
    if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION ||
        ty->kind == TY_COMPLEX) {
        if (ty->is_incomplete || ty->size <= 0) return;
        // memset(addr, 0, size) で全体を 0 にする（控えのパディングも 0 になる）
        sgcc_node_t *addr = new_node(p, ND_ADDR, line);
        addr->lhs = lhs;
        addr->ty = sgcc_ty_ptr(p->unit, sgcc_ty_void(p->unit));
        sgcc_node_t *z = new_node(p, ND_NUM, line);
        z->ty = sgcc_ty_int(p->unit, false);
        z->ival = 0;
        sgcc_node_t *sz = new_node(p, ND_NUM, line);
        sz->ty = sgcc_ty_int(p->unit, true);
        sz->ival = ty->size;
        sgcc_node_t *call = new_node(p, ND_CALL, line);
        call->func_name = xstrdup_p("memset");
        addr->next = z;
        z->next = sz;
        call->args = addr;
        call->ty = sgcc_ty_void(p->unit);
        sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
        es->lhs = call;
        (*tail)->next = es;
        *tail = es;
        return;
    }
    sgcc_node_t *z = new_node(p, ND_NUM, line);
    z->ty = ty;
    if (ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE) z->fval = 0.0;
    else z->ival = 0;
    sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
    es->lhs = new_bin(p, ND_ASSIGN, lhs, z, line);
    (*tail)->next = es;
    *tail = es;
}

static void emit_local_init(parser_t *p, sgcc_node_t *lhs, sgcc_type_t *ty,
                            sgcc_node_t **tail, int line) {
    if (ty->kind == TY_ARRAY && (ty->base->kind == TY_CHAR || ty->base->kind == TY_INT) &&
        p->tok->kind == TK_STR) {
        str_lit_t sl;
        if (!read_str_lit(p, &sl)) return;
        int slen = sl.n;
        if (ty->is_incomplete) {
            ty->array_len = slen;
            ty->size = slen * ty->base->size;
            ty->is_incomplete = false;
        }
        for (int i = 0; i < ty->array_len; i++) {
            int64_t v = 0;
            if (i < slen) v = sl.wide ? (int64_t)sl.w[i] : (int64_t)(unsigned char)sl.b[i];
            sgcc_node_t *el = new_node(p, ND_DEREF, line);
            el->lhs = new_add(p, lhs, new_num(p, i, line), line);
            sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
            es->lhs = new_bin(p, ND_ASSIGN, el, new_num(p, v, line), line);
            (*tail)->next = es; *tail = es;
        }
        free(sl.b);
        free(sl.w);
        return;
    }
    if (ty->kind == TY_ARRAY) {
        emit_local_zero(p, lhs, ty, tail, line);
        if (consume(p, "{")) {
            int cur_idx = 0, max_idx = 0, cnt = 0;
            while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
                if (cnt++ > 0) {
                    if (!consume(p, ",")) { expect(p, "}"); break; }
                    if (consume(p, "}")) break;
                }
                if (consume(p, "[")) {
                    cur_idx = (int)parse_const_expr(p);
                    int hi_idx = -1;
                    if (consume(p, "...")) hi_idx = (int)parse_const_expr(p);
                    expect(p, "]");
                    sgcc_tok_t *after_idx = p->tok;
                    int end_idx = (hi_idx >= cur_idx) ? hi_idx : cur_idx;
                    for (int k = cur_idx; k <= end_idx; k++) {
                        p->tok = after_idx;
                        sgcc_node_t *el = new_node(p, ND_DEREF, line);
                        el->lhs = new_add(p, lhs, new_num(p, k, line), line);
                        sgcc_type_t *cty = ty->base;
                        sgcc_member_t *top = NULL;
                        if (sgcc_tok_eq(p->tok, ".") || sgcc_tok_eq(p->tok, "[")) {
                            el = parse_local_desig_chain(p, el, &cty, line, &top);
                        }
                        expect(p, "=");
                        emit_local_init(p, el, cty, tail, line);
                    }
                    cur_idx = end_idx + 1;
                } else {
                    sgcc_node_t *el = new_node(p, ND_DEREF, line);
                    el->lhs = new_add(p, lhs, new_num(p, cur_idx, line), line);
                    sgcc_type_t *cty = ty->base;
                    sgcc_member_t *top = NULL;
                    if (sgcc_tok_eq(p->tok, ".") || sgcc_tok_eq(p->tok, "[")) {
                        el = parse_local_desig_chain(p, el, &cty, line, &top);
                        expect(p, "=");
                    }
                    emit_local_init(p, el, cty, tail, line);
                    cur_idx++;
                }
                if (cur_idx > max_idx) max_idx = cur_idx;
            }
            if (ty->is_incomplete) {
                ty->array_len = max_idx;
                ty->size = max_idx * ty->base->size;
                ty->is_incomplete = false;
            }
            return;
        }
        // ブレース省略のフラット配列初期化
        for (int i = 0; i < ty->array_len && p->tok->kind != TK_EOF && !sgcc_tok_eq(p->tok, "}") && !p->diag->has_error; i++) {
            if (i > 0 && !consume(p, ",")) break;
            if (sgcc_tok_eq(p->tok, "}")) break;
            sgcc_node_t *el = new_node(p, ND_DEREF, line);
            el->lhs = new_add(p, lhs, new_num(p, i, line), line);
            emit_local_init(p, el, ty->base, tail, line);
        }
        return;
    }
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        emit_local_zero(p, lhs, ty, tail, line);
        if (consume(p, "{")) {
            sgcc_member_t *m = ty->members;
            int idx = 0;
            while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
                if (idx++ > 0) {
                    if (!consume(p, ",")) { expect(p, "}"); break; }
                    if (consume(p, "}")) break;
                }
                if (sgcc_tok_eq(p->tok, ".") || sgcc_tok_eq(p->tok, "[")) {
                    // 連鎖した指示子（.a.j、.tag[1] など）
                    sgcc_node_t *target = lhs;
                    sgcc_type_t *cty = ty;
                    sgcc_member_t *top = NULL;
                    target = parse_local_desig_chain(p, target, &cty, line, &top);
                    expect(p, "=");
                    emit_local_init(p, target, cty, tail, line);
                    if (top) m = member_next_for_init(top);
                    continue;
                }
                if (m) {
                    sgcc_node_t *mn = new_node(p, ND_MEMBER, line);
                    mn->lhs = lhs;
                    mn->member = m;
                    emit_local_init(p, mn, m->ty, tail, line);
                    if (ty->kind == TY_UNION) {
                        if (m && m->anon_flat) m = member_next_for_init(m);
                        else m = NULL;
                    } else {
                        m = member_next_for_init(m);
                    }
                } else {
                    (void)parse_assign(p);
                }
            }
            return;
        }
        // ブレースなし: 単一の構造体式ならそのまま代入、スカラなら先頭メンバからフラット展開
        sgcc_tok_t *save = p->tok;
        sgcc_node_t *try_rhs = parse_assign(p);
        sgcc_add_type(p->unit, try_rhs);
        if (try_rhs && try_rhs->ty && (try_rhs->ty->kind == TY_STRUCT || try_rhs->ty->kind == TY_UNION)) {
            sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
            es->lhs = new_bin(p, ND_ASSIGN, lhs, try_rhs, line);
            (*tail)->next = es; *tail = es;
            return;
        }
        p->tok = save;
        int mi = 0;
        for (sgcc_member_t *m = ty->members; m && p->tok->kind != TK_EOF && !sgcc_tok_eq(p->tok, "}") && !p->diag->has_error; ) {
            if (mi++ > 0 && !consume(p, ",")) break;
            if (sgcc_tok_eq(p->tok, "}")) break;
            sgcc_node_t *mn = new_node(p, ND_MEMBER, line);
            mn->lhs = lhs;
            mn->member = m;
            emit_local_init(p, mn, m->ty, tail, line);
            if (ty->kind == TY_UNION && !(m && m->anon_flat)) break;
            m = member_next_for_init(m);
        }
        return;
    }
    bool wrapped = consume(p, "{");
    sgcc_node_t *rhs = parse_assign(p);
    if (wrapped) expect(p, "}");
    sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
    es->lhs = make_assign_node(p, lhs, rhs, line);
    (*tail)->next = es; *tail = es;
}

static sgcc_node_t *parse_local_decl(parser_t *p) {
    int line = p->tok->line;
    bool is_static = false, is_extern = false, is_typedef = false;
    sgcc_type_t *base = parse_declspec(p, &is_static, &is_extern, &is_typedef);
    if (consume(p, ";")) return new_node(p, ND_BLOCK, line);

    sgcc_node_t head = {0};
    sgcc_node_t *cur = &head;
    int idx = 0;
    bool prev_local = p->in_local_decl;
    p->in_local_decl = true;
    while (!consume(p, ";") && p->tok->kind != TK_EOF && !p->diag->has_error) {
        if (idx++ > 0) expect(p, ",");
        char *name = NULL;
        sgcc_type_t *ty = parse_declarator(p, base, &name);
        if (!name) {
            sgcc_error(p->diag, p->file, p->tok->line, "expected variable name");
            break;
        }
        if (is_typedef) {
            var_scope_t *vs = push_scope(p, name);
            if (vs) vs->typedef_ty = ty;
            free(name);
            continue;
        }
        if (ty->kind == TY_FUNC || is_extern) {
            // ブロック内の関数プロトタイプ宣言 / extern 宣言はローカル変数を作らない
            sgcc_obj_t *ex = NULL;
            for (sgcc_obj_t *g = p->unit->globals; g; g = g->next) {
                if (strcmp(g->name, name) == 0) { ex = g; break; }
            }
            if (!ex) {
                ex = new_global(p, name, ty);
                ex->is_func = (ty->kind == TY_FUNC);
                ex->is_extern = true;
            }
            var_scope_t *vs = push_scope(p, name);
            if (vs) vs->var = ex;
            free(name);
            continue;
        }
        if (ty->kind == TY_ARRAY && ty->is_vla) {
            // C99 VLA（6.7.5.2）: 宣言のときに大きさを 1 回だけ評価して隠した局所に持ち、
            // その場でスタックを確保する（M33 の __sgcc_alloca）。変数自体は先頭へのポインタ
            char szn[32];
            snprintf(szn, sizeof(szn), ".Lvsz_%d", p->str_id++);
            sgcc_type_t *st = sgcc_ty_int(p->unit, true);
            sgcc_obj_t *szv = new_local(p, szn, st);
            sgcc_node_t *size_expr = clone_expr(p, ty->vla_size_expr);
            sgcc_add_type(p->unit, size_expr);
            sgcc_node_t *es1 = new_node(p, ND_EXPR_STMT, line);
            es1->lhs = new_bin(p, ND_ASSIGN, new_var_node(p, szv, line), size_expr, line);
            cur->next = es1;
            cur = es1;
            sgcc_type_t *vty = sgcc_ty_ptr(p->unit, ty->base);
            sgcc_obj_t *v = new_local(p, name, vty);
            v->vla_size_expr = new_var_node(p, szv, line);
            v->vla_size_expr->ty = st;
            free(name);
            sgcc_node_t *call = new_node(p, ND_CALL, line);
            call->func_name = xstrdup_p("__sgcc_alloca");
            call->args = new_var_node(p, szv, line);
            call->args->ty = st;
            call->ty = sgcc_ty_ptr(p->unit, sgcc_ty_void(p->unit));
            sgcc_node_t *es2 = new_node(p, ND_EXPR_STMT, line);
            es2->lhs = new_bin(p, ND_ASSIGN, new_var_node(p, v, line), call, line);
            cur->next = es2;
            cur = es2;
            if (consume(p, "=")) {
                sgcc_error(p->diag, p->file, p->tok->line,
                           "variable length array cannot be initialized");
                (void)parse_assign(p);
            }
            continue;
        }
        if (is_static) {
            // ブロック内の static 変数（C99 6.2.4）: 名前の見えないグローバルに置き、
            // 初期化子は定数で静的に持つ。スコープにはその別名を結びつける
            char nm[32];
            snprintf(nm, sizeof(nm), ".Lstatic_%d", p->str_id++);
            sgcc_obj_t *g = new_global(p, nm, ty);
            g->is_static = true;
            var_scope_t *vs = push_scope(p, name);
            if (vs) vs->var = g;
            free(name);
            if (consume(p, "=")) {
                g->has_init = true;
                if (!ty->is_incomplete) {
                    g->init_len = ty->size;
                    g->init_data = (uint8_t *)calloc(1, (size_t)(ty->size > 0 ? ty->size : 4));
                }
                parse_ginit_into(p, g, ty, g->init_data, 0);
            }
            continue;
        }
        sgcc_obj_t *v = new_local(p, name, ty);
        free(name);
        if (consume(p, "=")) {
            sgcc_node_t *lhs = new_node(p, ND_VAR, line);
            lhs->var = v;
            emit_local_init(p, lhs, ty, &cur, line);
        }
    }
    p->in_local_decl = prev_local;
    sgcc_node_t *blk = new_node(p, ND_BLOCK, line);
    blk->body = head.next;
    return blk;
}

// asm / __asm__ / __asm [volatile] ("...") の文かどうか。
// 変数名としての asm と紛れないよう、修飾語のあと '(' が来るものだけを扱う。
static bool tok_ident_is(const sgcc_tok_t *t, const char *s) {
    if (!t || (t->kind != TK_IDENT && t->kind != TK_KW)) return false;
    size_t n = strlen(s);
    return t->len == (int)n && memcmp(t->loc, s, n) == 0;
}
static bool parse_asm_here(parser_t *p) {
    const sgcc_tok_t *t = p->tok;
    if (!tok_ident_is(t, "asm") && !tok_ident_is(t, "__asm__") &&
        !tok_ident_is(t, "__asm"))
        return false;
    t = t->next;
    while (tok_ident_is(t, "volatile") || tok_ident_is(t, "__volatile__") ||
           tok_ident_is(t, "__volatile") || tok_ident_is(t, "goto") ||
           tok_ident_is(t, "inline"))
        t = t->next;
    return t && t->kind == TK_PUNCT && t->len == 1 && t->loc[0] == '(';
}

static sgcc_node_t *parse_asm_stmt(parser_t *p, int line) {
    p->tok = p->tok->next; // asm / __asm__ / __asm
    while (tok_ident_is(p->tok, "volatile") || tok_ident_is(p->tok, "__volatile__") ||
           tok_ident_is(p->tok, "__volatile") || tok_ident_is(p->tok, "goto") ||
           tok_ident_is(p->tok, "inline"))
        p->tok = p->tok->next;
    expect(p, "(");
    size_t cap = 64, len = 0;
    char *text = (char *)malloc(cap);
    if (!text) {
        sgcc_error(p->diag, NULL, line, "out of memory");
        return new_node(p, ND_BLOCK, line);
    }
    text[0] = '\0';
    if (p->tok->kind != TK_STR) {
        sgcc_error(p->diag, p->file, p->tok->line,
                   "inline assembly needs a string literal");
    }
    while (p->tok->kind == TK_STR) {
        const sgcc_tok_t *t = p->tok;
        if (t->is_wide) {
            sgcc_error(p->diag, p->file, t->line,
                       "wide string is not supported in inline assembly");
            p->tok = p->tok->next;
            continue;
        }
        int n = t->str_len - 1;
        if (n < 0) n = 0;
        if (len + (size_t)n + 1u > cap) {
            while (len + (size_t)n + 1u > cap) cap *= 2;
            char *nt = (char *)realloc(text, cap);
            if (!nt) {
                free(text);
                sgcc_error(p->diag, NULL, line, "out of memory");
                return new_node(p, ND_BLOCK, line);
            }
            text = nt;
        }
        if (n > 0) memcpy(text + len, t->str, (size_t)n);
        len += (size_t)n;
        text[len] = '\0';
        p->tok = p->tok->next;
    }
    // 拡張オペランド付きの asm はまだ扱わない（誤って無視しないよう明示エラー）
    if (p->tok && p->tok->kind == TK_PUNCT && p->tok->len == 1 &&
        p->tok->loc[0] == ':') {
        sgcc_error(p->diag, p->file, p->tok->line,
                   "inline assembly operands (: ...) are not supported yet");
        while (p->tok && p->tok->kind != TK_EOF &&
               !(p->tok->kind == TK_PUNCT && p->tok->len == 1 &&
                 p->tok->loc[0] == ')'))
            p->tok = p->tok->next;
    }
    expect(p, ")");
    expect(p, ";");
    sgcc_node_t *n = new_node(p, ND_ASM, line);
    n->asm_text = text;
    return n;
}

static sgcc_node_t *parse_stmt(parser_t *p) {
    int line = p->tok->line;
    if (consume(p, "{")) return parse_block(p);
    if (consume(p, ";")) return new_node(p, ND_BLOCK, line);
    if (parse_asm_here(p)) return parse_asm_stmt(p, line);

    // ラベル: ident : stmt
    if (p->tok->kind == TK_IDENT && sgcc_tok_eq(p->tok->next, ":")) {
        sgcc_node_t *n = new_node(p, ND_LABEL, line);
        n->label_name = dup_tok(p->tok);
        p->tok = p->tok->next->next;
        n->lhs = parse_stmt(p);
        return n;
    }

    if (consume(p, "goto")) {
        sgcc_node_t *n = new_node(p, ND_GOTO, line);
        if (p->tok->kind == TK_IDENT) {
            n->label_name = dup_tok(p->tok);
            p->tok = p->tok->next;
        }
        expect(p, ";");
        return n;
    }

    if (consume(p, "return")) {
        sgcc_node_t *n = new_node(p, ND_RETURN, line);
        if (!consume(p, ";")) {
            n->lhs = parse_expr(p);
            expect(p, ";");
        }
        return n;
    }
    if (consume(p, "break"))    { expect(p, ";"); return new_node(p, ND_BREAK, line); }
    if (consume(p, "continue")) { expect(p, ";"); return new_node(p, ND_CONTINUE, line); }

    if (consume(p, "switch")) {
        sgcc_node_t *n = new_node(p, ND_SWITCH, line);
        expect(p, "(");
        n->cond = parse_expr(p);
        expect(p, ")");
        sgcc_node_t *prev_sw = p->cur_switch;
        p->cur_switch = n;
        n->then_br = parse_stmt(p);
        p->cur_switch = prev_sw;
        return n;
    }
    if (consume(p, "case")) {
        if (!p->cur_switch) {
            sgcc_error(p->diag, p->file, line, "case outside switch");
            return new_node(p, ND_BLOCK, line);
        }
        int64_t val = parse_const_expr(p);
        expect(p, ":");
        sgcc_node_t *n = new_node(p, ND_CASE, line);
        n->ival = val;
        n->case_next = p->cur_switch->case_next;
        p->cur_switch->case_next = n;
        n->lhs = parse_stmt(p);
        return n;
    }
    if (consume(p, "default")) {
        if (!p->cur_switch) {
            sgcc_error(p->diag, p->file, line, "default outside switch");
            return new_node(p, ND_BLOCK, line);
        }
        expect(p, ":");
        sgcc_node_t *n = new_node(p, ND_DEFAULT, line);
        p->cur_switch->default_case = n;
        n->lhs = parse_stmt(p);
        return n;
    }

    if (consume(p, "if")) {
        sgcc_node_t *n = new_node(p, ND_IF, line);
        expect(p, "(");
        n->cond = parse_expr(p);
        expect(p, ")");
        n->then_br = parse_stmt(p);
        if (consume(p, "else")) n->else_br = parse_stmt(p);
        return n;
    }
    if (consume(p, "while")) {
        sgcc_node_t *n = new_node(p, ND_WHILE, line);
        expect(p, "(");
        n->cond = parse_expr(p);
        expect(p, ")");
        n->then_br = parse_stmt(p);
        return n;
    }
    if (consume(p, "do")) {
        sgcc_node_t *n = new_node(p, ND_DO, line);
        n->then_br = parse_stmt(p);
        expect(p, "while");
        expect(p, "(");
        n->cond = parse_expr(p);
        expect(p, ")");
        expect(p, ";");
        return n;
    }
    if (consume(p, "for")) {
        enter_scope(p);
        sgcc_node_t *n = new_node(p, ND_FOR, line);
        expect(p, "(");
        if (is_type_start(p, p->tok)) {
            n->init = parse_local_decl(p);
        } else if (!consume(p, ";")) {
            sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
            es->lhs = parse_expr(p);
            n->init = es;
            expect(p, ";");
        }
        if (!consume(p, ";")) {
            n->cond = parse_expr(p);
            expect(p, ";");
        }
        if (!consume(p, ")")) {
            n->inc = parse_expr(p);
            expect(p, ")");
        }
        n->then_br = parse_stmt(p);
        leave_scope(p);
        return n;
    }

    sgcc_node_t *es = new_node(p, ND_EXPR_STMT, line);
    es->lhs = parse_expr(p);
    expect(p, ";");
    return es;
}

static sgcc_node_t *parse_block(parser_t *p) {
    int line = p->tok->line;
    enter_scope(p);
    sgcc_node_t head = {0};
    sgcc_node_t *cur = &head;
    while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
        if (is_type_start(p, p->tok)) {
            cur->next = parse_local_decl(p);
        } else {
            cur->next = parse_stmt(p);
        }
        cur = cur->next;
    }
    leave_scope(p);
    sgcc_node_t *blk = new_node(p, ND_BLOCK, line);
    blk->body = head.next;
    return blk;
}

// ---- グローバル初期化子 ----
static void add_greloc(sgcc_obj_t *g, int off, const char *sym, int64_t addend) {
    sgcc_greloc_t *r = (sgcc_greloc_t *)calloc(1, sizeof(sgcc_greloc_t));
    if (!r) return;
    r->offset = off;
    r->sym_name = xstrdup_p(sym);
    r->addend = addend;
    r->next = g->init_relocs;
    g->init_relocs = r;
}

// 同じ位置を後から初期化したら、前の再配置は捨てる（指示子の上書き）
static void clear_greloc(sgcc_obj_t *g, int off) {
    sgcc_greloc_t **pp = &g->init_relocs;
    while (*pp) {
        sgcc_greloc_t *r = *pp;
        if (r->offset == off) {
            *pp = r->next;
            free(r->sym_name);
            free(r);
            continue;
        }
        pp = &r->next;
    }
}

// ターゲットのエンディアンに合わせてスカラを書く（68000 はビッグエンディアン）
static void write_scalar_val(parser_t *p, uint8_t *dst, int sz, int64_t v) {
    bool le = !p->unit->target || p->unit->target->is_little_endian;
    for (int i = 0; i < sz && i < 8; i++) {
        uint8_t b = (uint8_t)((v >> (i * 8)) & 0xFF);
        dst[le ? i : (sz - 1 - i)] = b;
    }
}

// 大域初期化子のビットフィールド 1 つ（buf へビットを詰める）
static void parse_ginit_bitfield(parser_t *p, sgcc_obj_t *g, const sgcc_member_t *m,
                                 uint8_t *buf, int off) {
    bool wrapped = consume(p, "{");
    sgcc_node_t *e = parse_cond(p);
    if (wrapped) expect(p, "}");
    sgcc_add_type(p->unit, e);
    const char *sym = NULL;
    int64_t val = eval_const_node(p, e, &sym);
    if (sym) {
        sgcc_error(p->diag, NULL, e->line, "non-constant bit-field initializer");
        return;
    }
    int w = m->bit_width;
    uint64_t mask = (w >= 32) ? 0xFFFFFFFFull : ((1ull << w) - 1ull);
    uint64_t bits = (uint64_t)val & mask;
    if (!buf) return;
    uint64_t placed = bits << m->bit_offset;
    uint64_t fmask = mask << m->bit_offset;
    for (int k = 0; k < 4; k++) {
        int bytepos = off + m->offset + k;
        if (bytepos < 0 || bytepos + 1 > g->init_len) continue;
        uint8_t cur = buf[bytepos];
        uint8_t fb = (uint8_t)(placed >> (k * 8));
        uint8_t fm = (uint8_t)(fmask >> (k * 8));
        buf[bytepos] = (uint8_t)((cur & ~fm) | (fb & fm));
    }
}

static void parse_ginit_into(parser_t *p, sgcc_obj_t *g, sgcc_type_t *ty, uint8_t *buf, int off) {
    // グローバル初期化子内の括弧付き複合リテラル `((T){ ... })` を剥がす
    int extra_parens = 0;
    if (sgcc_tok_eq(p->tok, "(") && ty->kind != TY_PTR && ty->kind != TY_FUNC) {
        sgcc_tok_t *save = p->tok;
        int np = 0;
        while (sgcc_tok_eq(p->tok, "(") && !is_type_start(p, p->tok->next)) {
            p->tok = p->tok->next;
            np++;
        }
        if (sgcc_tok_eq(p->tok, "(") && is_type_start(p, p->tok->next)) {
            p->tok = p->tok->next;
            (void)parse_typename(p);
            if (consume(p, ")") && sgcc_tok_eq(p->tok, "{")) {
                extra_parens = np;
            } else {
                p->tok = save;
            }
        } else {
            p->tok = save;
        }
    }
    if (ty->kind == TY_ARRAY && (ty->base->kind == TY_CHAR || ty->base->kind == TY_INT) &&
        p->tok->kind == TK_STR) {
        str_lit_t sl;
        if (!read_str_lit(p, &sl)) return;
        int slen = sl.n;
        int esz = ty->base->size;
        if (ty->is_incomplete && off == 0) {
            ty->array_len = slen;
            ty->size = slen * esz;
            ty->is_incomplete = false;
            g->init_data = (uint8_t *)calloc(1, (size_t)(ty->size > 0 ? ty->size : 1));
            g->init_len = ty->size;
            buf = g->init_data;
        }
        int cnt = slen < ty->array_len ? slen : ty->array_len;
        if (buf) {
            for (int k = 0; k < cnt && off + (k + 1) * esz <= g->init_len; k++) {
                int64_t v = sl.wide ? (int64_t)sl.w[k] : (int64_t)(unsigned char)sl.b[k];
                write_scalar_val(p, buf + off + k * esz, esz, v);
            }
        }
        free(sl.b);
        free(sl.w);
        while (extra_parens-- > 0) expect(p, ")");
        return;
    }
    if (ty->kind == TY_ARRAY) {
        if (consume(p, "{")) {
            int cur_idx = 0, max_idx = 0, cnt = 0;
            bool dyn = (ty->is_incomplete && off == 0);
            int cap = dyn ? 16 : ty->array_len;
            if (dyn) {
                g->init_data = (uint8_t *)calloc((size_t)cap, (size_t)ty->base->size);
                g->init_len = cap * ty->base->size;
                buf = g->init_data;
            }
            while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
                if (cnt++ > 0) {
                    if (!consume(p, ",")) { expect(p, "}"); break; }
                    if (consume(p, "}")) break;
                }
                int hi_idx = -1;
                bool has_idx = consume(p, "[");
                if (has_idx) {
                    cur_idx = (int)parse_const_expr(p);
                    if (consume(p, "...")) hi_idx = (int)parse_const_expr(p);
                    expect(p, "]");
                }
                sgcc_tok_t *after_idx = p->tok;
                int end_idx = (hi_idx >= cur_idx) ? hi_idx : cur_idx;
                if (dyn && end_idx >= cap) {
                    int old_cap = cap;
                    while (cap <= end_idx) cap *= 2;
                    uint8_t *nb = (uint8_t *)realloc(g->init_data, (size_t)cap * (size_t)ty->base->size);
                    if (!nb) break;
                    memset(nb + (size_t)old_cap * (size_t)ty->base->size, 0,
                           (size_t)(cap - old_cap) * (size_t)ty->base->size);
                    g->init_data = nb;
                    g->init_len = cap * ty->base->size;
                    buf = nb;
                }
                for (int k = cur_idx; k <= end_idx; k++) {
                    p->tok = after_idx;
                    sgcc_type_t *dty = ty->base;
                    int doff = 0;
                    if (has_idx) {
                        sgcc_member_t *fm = NULL;
                        if (sgcc_tok_eq(p->tok, ".") || sgcc_tok_eq(p->tok, "["))
                            parse_ginit_desig_chain(p, &dty, &doff, &fm);
                        expect(p, "=");
                    }
                    if (!dyn && (ty->is_incomplete || k >= ty->array_len)) {
                        // フレキシブル配列メンバや超過要素は値を読み飛ばす
                        parse_ginit_into(p, g, dty, NULL, 0);
                    } else {
                        parse_ginit_into(p, g, dty, buf, off + k * ty->base->size + doff);
                    }
                }
                cur_idx = end_idx + 1;
                if (cur_idx > max_idx) max_idx = cur_idx;
            }
            if (dyn) {
                ty->array_len = max_idx;
                ty->size = max_idx * ty->base->size;
                ty->is_incomplete = false;
                g->init_len = ty->size;
            }
            while (extra_parens-- > 0) expect(p, ")");
            return;
        }
        // ブレース省略のフラット配列初期化
        for (int i = 0; i < ty->array_len && p->tok->kind != TK_EOF && !sgcc_tok_eq(p->tok, "}") && !p->diag->has_error; i++) {
            if (i > 0 && !consume(p, ",")) break;
            if (sgcc_tok_eq(p->tok, "}")) break;
            parse_ginit_into(p, g, ty->base, buf, off + i * ty->base->size);
        }
        while (extra_parens-- > 0) expect(p, ")");
        return;
    }
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        if (consume(p, "{")) {
            sgcc_member_t *m = ty->members;
            int idx = 0;
            while (!consume(p, "}") && p->tok->kind != TK_EOF && !p->diag->has_error) {
                if (idx++ > 0) {
                    if (!consume(p, ",")) { expect(p, "}"); break; }
                    if (consume(p, "}")) break;
                }
                if (sgcc_tok_eq(p->tok, ".") || sgcc_tok_eq(p->tok, "[")) {
                    int moff = 0;
                    sgcc_type_t *cty = ty;
                    sgcc_member_t *top = NULL;
                    parse_ginit_desig_chain(p, &cty, &moff, &top);
                    expect(p, "=");
                    parse_ginit_into(p, g, cty, buf, off + moff);
                    if (top) m = member_next_for_init(top);
                    continue;
                }
                if (m && m->bit_width > 0) {
                    parse_ginit_bitfield(p, g, m, buf, off);
                    m = member_next_for_init(m);
                    continue;
                }
                if (m) {
                    // 匿名 struct 展開後のスカラ先頭メンバへ `{ ... }`（例: `union UV = {{6,5}}`, `{{.b=7,.a=8}}`）
                    if (m->ty->kind != TY_STRUCT && m->ty->kind != TY_UNION && m->ty->kind != TY_ARRAY &&
                        sgcc_tok_eq(p->tok, "{")) {
                        sgcc_tok_t *save_b = p->tok;
                        p->tok = p->tok->next;
                        bool anon_brace = sgcc_tok_eq(p->tok, ".");
                        if (!anon_brace) {
                            (void)parse_cond(p);
                            if (sgcc_tok_eq(p->tok, ",")) anon_brace = true;
                        }
                        p->tok = save_b;
                        if (anon_brace) {
                            parse_ginit_into(p, g, ty, buf, off);
                            m = NULL;
                            continue;
                        }
                    }
                    parse_ginit_into(p, g, m->ty, buf, off + m->offset);
                    if (ty->kind == TY_UNION) {
                        if (m && m->anon_flat) m = member_next_for_init(m);
                        else m = NULL;
                    } else {
                        m = member_next_for_init(m);
                    }
                } else {
                    (void)parse_cond(p);
                }
            }
            while (extra_parens-- > 0) expect(p, ")");
            return;
        }
        // ブレース省略のフラット構造体/共用体初期化（共用体は先頭メンバーだけ）
        int mi = 0;
        for (sgcc_member_t *m = ty->members; m && p->tok->kind != TK_EOF && !sgcc_tok_eq(p->tok, "}") && !p->diag->has_error; ) {
            if (mi++ > 0 && !consume(p, ",")) break;
            if (sgcc_tok_eq(p->tok, "}")) break;
            if (m->bit_width > 0) parse_ginit_bitfield(p, g, m, buf, off);
            else parse_ginit_into(p, g, m->ty, buf, off + m->offset);
            if (ty->kind == TY_UNION && !(m && m->anon_flat)) break;
            m = member_next_for_init(m);
        }
        while (extra_parens-- > 0) expect(p, ")");
        return;
    }
    // スカラ型に対する `{ expr }` 形式の初期化子にも対応
    bool wrapped = consume(p, "{");
    sgcc_node_t *e = parse_cond(p);
    if (wrapped) expect(p, "}");
    sgcc_add_type(p->unit, e);
    if (sgcc_ty_is_float(ty)) {
        double dv = eval_const_fp(p, e);
        if (ty->kind == TY_DOUBLE) {
            uint64_t bits = 0;
            memcpy(&bits, &dv, 8);
            if (buf && off + 8 <= g->init_len) write_scalar_val(p, buf + off, 8, (int64_t)bits);
        } else {
            uint32_t bits = sgcc_f64_to_f32_bits(dv);
            if (buf && off + 4 <= g->init_len) write_scalar_val(p, buf + off, 4, (int64_t)bits);
        }
        while (extra_parens-- > 0) expect(p, ")");
        return;
    }
    const char *sym = NULL;
    int64_t val = eval_const_node(p, e, &sym);
    clear_greloc(g, off);
    if (sym) {
        int relsz = ty->size > 0 ? ty->size : 4;
        if (buf && off + relsz <= g->init_len) add_greloc(g, off, sym, val);
    } else if (buf && off + ty->size <= g->init_len) {
        write_scalar_val(p, buf + off, ty->size, val);
    }
    while (extra_parens-- > 0) expect(p, ")");
}

// C99 5.1.2.2.3: main が終わりに達したときは 0 を返したのと同じ
static void append_main_return_zero(parser_t *p, sgcc_obj_t *fn) {
    if (!fn || !fn->name || strcmp(fn->name, "main") != 0) return;
    if (!fn->body || fn->body->kind != ND_BLOCK) return;
    if (fn->ty && fn->ty->ret_ty && fn->ty->ret_ty->kind == TY_VOID) return;
    int line = p->tok ? p->tok->line : 0;
    sgcc_node_t *ret = new_node(p, ND_RETURN, line);
    ret->lhs = new_num(p, 0, line);
    ret->lhs->ty = sgcc_ty_int(p->unit, false);
    if (!fn->body->body) {
        fn->body->body = ret;
    } else {
        sgcc_node_t *t = fn->body->body;
        while (t->next) t = t->next;
        t->next = ret;
    }
}

static void free_locals(sgcc_obj_t *l) {
    while (l != NULL) {
        sgcc_obj_t *n = l->next;
        free(l->name);
        free(l);
        l = n;
    }
}

static void parse_toplevel(parser_t *p) {
    free(p->pending_section); p->pending_section = NULL;
    attrs_collect(p);
    bool is_static = false, is_extern = false, is_typedef = false;
    sgcc_type_t *base = parse_declspec(p, &is_static, &is_extern, &is_typedef);
    attrs_collect(p);
    if (consume(p, ";")) {
        free(p->pending_section); p->pending_section = NULL;
        return; // struct Foo { ... }; / enum { ... }; のみ
    }

    // typedef の場合は複数宣言子に対応
    if (is_typedef) {
        int idx = 0;
        while (!consume(p, ";") && p->tok->kind != TK_EOF && !p->diag->has_error) {
            if (idx++ > 0) expect(p, ",");
            char *name = NULL;
            sgcc_type_t *ty = parse_declarator(p, base, &name);
            attrs_collect(p);
            if (p->pending_section) { free(p->pending_section); p->pending_section = NULL; }
            if (name) {
                var_scope_t *vs = push_scope(p, name);
                if (vs) vs->typedef_ty = ty;
                free(name);
            }
        }
        return;
    }

    char *name = NULL;
    // 関数定義かどうかを判定するため、まずポインタ + 名前だけ確認
    sgcc_type_t *ty = base;
    while (consume(p, "*")) {
        ty = sgcc_ty_ptr(p->unit, ty);
        while (consume(p, "const") || consume(p, "volatile") || consume(p, "restrict")) {}
        attrs_collect(p);
    }

    // 括弧付き宣言子（関数ポインタのグローバル変数 / 関数ポインタを返す関数定義）
    if (sgcc_tok_eq(p->tok, "(")) {
        enter_scope(p);
        p->cur_locals = NULL;
        // 外側宣言子パース後に内側パラメータだけ拾う
        sgcc_tok_t *open_tok = p->tok;
        p->tok = p->tok->next;
        int depth = 1;
        while (p->tok->kind != TK_EOF && depth > 0) {
            if (sgcc_tok_eq(p->tok, "(")) depth++;
            else if (sgcc_tok_eq(p->tok, ")")) depth--;
            p->tok = p->tok->next;
        }
        sgcc_type_t *outer = parse_type_suffix(p, ty);
        sgcc_tok_t *after = p->tok;
        p->tok = open_tok->next;
        p->capture_params = true;
        ty = parse_declarator(p, outer, &name);
        p->capture_params = false;
        p->tok = after;
        attrs_collect(p);

        if (!name) {
            leave_scope(p);
            sgcc_obj_t *l = p->cur_locals;
            while (l) { sgcc_obj_t *n = l->next; free(l->name); free(l); l = n; }
            p->cur_locals = NULL;
            sgcc_error(p->diag, p->file, p->tok->line, "expected top-level identifier");
            return;
        }
        if (ty->kind == TY_FUNC && sgcc_tok_eq(p->tok, "{")) {
            sgcc_obj_t *fn = NULL;
            for (sgcc_obj_t *g = p->unit->globals; g; g = g->next) {
                if (strcmp(g->name, name) == 0) { fn = g; break; }
            }
            if (!fn) {
                fn = new_global(p, name, ty);
                fn->is_func = true;
                fn->is_static = is_static;
                fn->is_extern = is_extern;
            }
            if (p->soft_rt_source) fn->is_soft_rt = true;
            attrs_apply_obj(p, fn);
            free(name);
            sgcc_obj_t *params_tail = p->cur_locals;
            expect(p, "{");
            fn->is_defined = true;
            const char *prev_fn_name = p->cur_func_name;
            bool prev_in_fn = p->in_function;
            p->cur_func_name = fn->name;
            p->in_function = true;
            fn->body = parse_block(p);
            p->in_function = prev_in_fn;
            p->cur_func_name = prev_fn_name;
            append_main_return_zero(p, fn);
            free_locals(fn->locals); // ヘッダの定義を置き換えるとき
            fn->locals = p->cur_locals;
            fn->params = params_tail;
            sgcc_add_type(p->unit, fn->body);
            leave_scope(p);
            p->cur_locals = NULL;
            return;
        }
        leave_scope(p);
        sgcc_obj_t *l = p->cur_locals;
        while (l) { sgcc_obj_t *n = l->next; free(l->name); free(l); l = n; }
        p->cur_locals = NULL;

        sgcc_obj_t *g = new_global(p, name, ty);
        free(name);
        g->is_func = (ty->kind == TY_FUNC);
        g->is_static = is_static;
        g->is_extern = is_extern;
        attrs_apply_obj(p, g);
        if (consume(p, "=")) {
            g->has_init = true;
            g->init_len = ty->size;
            g->init_data = (uint8_t *)calloc(1, (size_t)(ty->size > 0 ? ty->size : 4));
            parse_ginit_into(p, g, ty, g->init_data, 0);
        }
        expect(p, ";");
        return;
    }

    if (p->tok->kind != TK_IDENT) {
        sgcc_error(p->diag, p->file, p->tok->line, "expected top-level identifier");
        return;
    }
    name = dup_tok(p->tok);
    p->tok = p->tok->next;
    attrs_collect(p);

    // 関数宣言 / 定義
    if (consume(p, "(")) {
        sgcc_type_t *fty = sgcc_ty_func(p->unit, ty);
        sgcc_obj_t *fn = NULL;
        for (sgcc_obj_t *g = p->unit->globals; g; g = g->next) {
            if (strcmp(g->name, name) == 0) { fn = g; break; }
        }
        if (!fn) {
            fn = new_global(p, name, fty);
            fn->is_func = true;
            fn->is_static = is_static;
            fn->is_extern = is_extern;
        }
        if (p->soft_rt_source) {
            fn->is_func = true;
            if (p->tok->kind != TK_EOF) fn->is_soft_rt = true;
        }
        attrs_apply_obj(p, fn);
        free(name);

        enter_scope(p);
        p->cur_locals = NULL;
        // 仮引数の型を関数型に記録する（先に宣言があればその型を使い、まだ記録が無ければ足す）
        sgcc_type_t *rec_fty = (fn->ty && fn->ty->kind == TY_FUNC && !fn->ty->has_proto) ? fn->ty : NULL;
        sgcc_obj_t *pobjs[16];
        int pobj_n = 0;
        bool old_style = false;
        bool prev_in_param = p->in_param_decl;
        p->in_param_decl = true;
        if (!consume(p, ")")) {
            if (sgcc_tok_eq(p->tok, "void") && sgcc_tok_eq(p->tok->next, ")")) {
                p->tok = p->tok->next->next;
            } else {
                // K&R 形式の識別子だけの仮引数並び（C99 6.9.1）か判定する
                var_scope_t *vs0 = (p->tok->kind == TK_IDENT) ? find_scope(p, p->tok) : NULL;
                bool maybe_old = (p->tok->kind == TK_IDENT) && !(vs0 && vs0->typedef_ty) &&
                                 (sgcc_tok_eq(p->tok->next, ",") || sgcc_tok_eq(p->tok->next, ")"));
                if (maybe_old) {
                    old_style = true;
                    while (!p->diag->has_error && p->tok->kind != TK_EOF) {
                        if (p->tok->kind != TK_IDENT) {
                            sgcc_error(p->diag, p->file, p->tok->line, "expected parameter name");
                            break;
                        }
                        char *pname = dup_tok(p->tok);
                        p->tok = p->tok->next;
                        sgcc_type_t *ity = sgcc_ty_int(p->unit, false);
                        sgcc_obj_t *po = new_local(p, pname, ity);
                        free(pname);
                        if (pobj_n < 16) pobjs[pobj_n++] = po;
                        if (rec_fty) fty_add_param(rec_fty, ity);
                        if (consume(p, ")")) break;
                        expect(p, ",");
                    }
                } else {
                    if (rec_fty) rec_fty->has_proto = true;
                    int pi = 0;
                    while (!p->diag->has_error && p->tok->kind != TK_EOF) {
                        if (pi++ > 0) expect(p, ",");
                        if (consume(p, "...")) {
                            if (rec_fty) rec_fty->is_variadic = true;
                            expect(p, ")");
                            break;
                        }
                        sgcc_type_t *pb = parse_declspec(p, NULL, NULL, NULL);
                        char *pname = NULL;
                        sgcc_type_t *pty = parse_declarator(p, pb, &pname);
                        if (pty->kind == TY_ARRAY) pty = sgcc_ty_ptr(p->unit, pty->base);
                        if (pty->kind == TY_FUNC) pty = sgcc_ty_ptr(p->unit, pty);
                        if (rec_fty) fty_add_param(rec_fty, pty);
                        if (!pname) {
                            char tmp[16];
                            snprintf(tmp, sizeof(tmp), "__p%d", pi);
                            pname = xstrdup_p(tmp);
                        }
                        sgcc_obj_t *po = new_local(p, pname, pty);
                        if (pobj_n < 16) pobjs[pobj_n++] = po;
                        free(pname);
                        if (consume(p, ")")) break;
                    }
                }
            }
        }
        p->in_param_decl = prev_in_param;
        if (old_style) {
            // K&R の仮引数宣言（`int a; char *b;`）を読み、仮引数の型を直す
            while (!p->diag->has_error && p->tok->kind != TK_EOF &&
                   !sgcc_tok_eq(p->tok, "{") && !sgcc_tok_eq(p->tok, ";")) {
                sgcc_type_t *pb = parse_declspec(p, NULL, NULL, NULL);
                int gi = 0;
                while (!p->diag->has_error && p->tok->kind != TK_EOF && !sgcc_tok_eq(p->tok, ";")) {
                    if (gi++ > 0) expect(p, ",");
                    char *pn = NULL;
                    sgcc_type_t *pt = parse_declarator(p, pb, &pn);
                    if (pt->kind == TY_ARRAY) pt = sgcc_ty_ptr(p->unit, pt->base);
                    if (pt->kind == TY_FUNC) pt = sgcc_ty_ptr(p->unit, pt);
                    int found = -1;
                    for (int i = 0; pn && i < pobj_n; i++)
                        if (strcmp(pobjs[i]->name, pn) == 0) { found = i; break; }
                    if (found >= 0) {
                        pobjs[found]->ty = pt;
                        if (rec_fty && found < rec_fty->n_params) rec_fty->param_tys[found] = pt;
                    } else if (pn) {
                        sgcc_error(p->diag, p->file, p->tok->line,
                                   "parameter '%s' not in K&R identifier list", pn);
                    }
                    free(pn);
                    if (consume(p, ";")) break;
                }
            }
        }

        attrs_collect(p);
        attrs_apply_obj(p, fn);
        if (consume(p, ";")) {
            leave_scope(p);
            sgcc_obj_t *l = p->cur_locals;
            while (l) { sgcc_obj_t *n = l->next; free(l->name); free(l); l = n; }
            p->cur_locals = NULL;
            return;
        }
        if (consume(p, ",")) {
            leave_scope(p);
            sgcc_obj_t *l = p->cur_locals;
            while (l) { sgcc_obj_t *n = l->next; free(l->name); free(l); l = n; }
            p->cur_locals = NULL;
            // 残りのカンマ区切り宣言子（関数プロトタイプ / グローバル変数）を処理
            while (!p->diag->has_error && p->tok->kind != TK_EOF) {
                char *n2 = NULL;
                sgcc_type_t *t2 = parse_declarator(p, base, &n2);
                attrs_collect(p);
                if (!n2) break;
                sgcc_obj_t *g2 = new_global(p, n2, t2);
                free(n2);
                g2->is_func = (t2->kind == TY_FUNC);
                g2->is_static = is_static;
                g2->is_extern = is_extern;
                attrs_apply_obj(p, g2);
                if (consume(p, "=")) {
                    g2->has_init = true;
                    if (!t2->is_incomplete) {
                        g2->init_len = t2->size;
                        g2->init_data = (uint8_t *)calloc(1, (size_t)(t2->size > 0 ? t2->size : 4));
                    }
                    parse_ginit_into(p, g2, t2, g2->init_data, 0);
                }
                if (consume(p, ";")) break;
                expect(p, ",");
            }
            return;
        }

        sgcc_obj_t *params_tail = p->cur_locals;
        expect(p, "{");
        fn->is_defined = true;
        const char *prev_fn_name = p->cur_func_name;
        bool prev_in_fn = p->in_function;
        p->cur_func_name = fn->name;
        p->in_function = true;
        fn->body = parse_block(p);
        p->in_function = prev_in_fn;
        p->cur_func_name = prev_fn_name;
        append_main_return_zero(p, fn);
        free_locals(fn->locals); // ヘッダの定義を置き換えるとき
        fn->locals = p->cur_locals;
        fn->params = params_tail;
        sgcc_add_type(p->unit, fn->body);
        leave_scope(p);
        p->cur_locals = NULL;
        return;
    }

    // グローバル変数（複数宣言子対応）
    attrs_collect(p);
    ty = parse_type_suffix(p, ty);
    attrs_collect(p);
    for (int idx = 0; !p->diag->has_error; idx++) {
        if (idx > 0) {
            name = NULL;
            ty = parse_declarator(p, base, &name);
            attrs_collect(p);
            if (!name) break;
        }
        sgcc_obj_t *g = new_global(p, name, ty);
        free(name);
        g->is_static = is_static;
        g->is_extern = is_extern;
        attrs_apply_obj(p, g);
        if (consume(p, "=")) {
            g->has_init = true;
            if (!ty->is_incomplete) {
                g->init_len = ty->size;
                g->init_data = (uint8_t *)calloc(1, (size_t)(ty->size > 0 ? ty->size : 4));
            }
            parse_ginit_into(p, g, ty, g->init_data, 0);
        }
        if (consume(p, ";")) break;
        expect(p, ",");
    }
}

sgcc_unit_t *sgcc_parse(sgcc_tok_t *tok, const char *file, const sgcc_target_t *tgt,
                        sgcc_diag_t *diag) {
    sgcc_unit_t *u = (sgcc_unit_t *)calloc(1, sizeof(sgcc_unit_t));
    if (!u) return NULL;
    u->target = tgt;

    parser_t p = {0};
    p.unit = u;
    p.diag = diag;
    p.tok = tok;
    p.file = file;
    enter_scope(&p); // ファイルスコープ（typedef / enum / struct タグ用）

    while (p.tok && p.tok->kind != TK_EOF && !diag->has_error) {
        parse_toplevel(&p);
    }

    free(p.pending_section);
    while (p.scope) leave_scope(&p);
    u->str_id = p.str_id;

    if (diag->has_error) {
        sgcc_free_unit(u);
        return NULL;
    }
    return u;
}

// 実行時ソース（ソフト浮動小数点など）を、すでに読んだユニットへ足す（sgcc_soft.c から呼ぶ）
// own は src を free してよいとき（プリプロセスが済んだら返す）
static bool parse_add_source_impl(sgcc_unit_t *u, const char *src, char *own, const char *filename,
                                  const sgcc_names_t *need, const sgcc_opts_t *opts,
                                  sgcc_diag_t *diag, bool soft_rt_source) {
    if (!u || !src) return false;
    char *pp = sgcc_preprocess_string(src, filename, opts, u->target, diag);
    free(own);
    if (!pp) return false;
    sgcc_tok_t *tok = ((need != NULL) ? sgcc_tokenize_needed(pp, filename, need, u, diag)
                                      : sgcc_tokenize(pp, filename, diag));
    if (!tok) {
        free(pp);
        return false;
    }
    parser_t p = {0};
    p.unit = u;
    p.diag = diag;
    p.tok = tok;
    p.file = filename;
    p.str_id = u->str_id;
    p.soft_rt_source = soft_rt_source;
    enter_scope(&p);
    while (p.tok && p.tok->kind != TK_EOF && !diag->has_error) parse_toplevel(&p);
    free(p.pending_section);
    while (p.scope) leave_scope(&p);
    u->str_id = p.str_id;
    sgcc_free_tokens(tok);
    free(pp);
    return !diag->has_error;
}

bool sgcc_parse_add_source(sgcc_unit_t *u, char *src, const char *filename,
                           const sgcc_names_t *need, const sgcc_opts_t *opts,
                           sgcc_diag_t *diag) {
    return parse_add_source_impl(u, src, src, filename, need, opts, diag, true);
}

bool sgcc_parse_add_program_source(sgcc_unit_t *u, const char *src, const char *filename,
                                   const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    return parse_add_source_impl(u, src, NULL, filename, NULL, opts, diag, false);
}

#include "sgcc_args_rt.inc"

void sgcc_args_prepare(sgcc_unit_t *u, const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    if (!u || !u->target || !u->target->name) return;
    if (strcmp(u->target->name, "m33-sgx") == 0) return;
    sgcc_obj_t *main_fn = NULL;
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0) {
            main_fn = g;
            break;
        }
    }
    if (!main_fn || !main_fn->ty || main_fn->ty->kind != TY_FUNC) return;
    // 仮引数の並びは逆順（末尾が先頭）。int と char ** の 2 つなら順序は問わない
    sgcc_obj_t *p0 = main_fn->params;
    sgcc_obj_t *p1 = p0 ? p0->next : NULL;
    if (!p0 || !p1 || p1->next) return;
    if (!p0->ty || !p1->ty) return;
    sgcc_type_t *ta = p0->ty;
    sgcc_type_t *tb = p1->ty;
    bool ok1 = (ta->kind == TY_INT &&
                (tb->kind == TY_PTR || tb->kind == TY_ARRAY));
    bool ok2 = (tb->kind == TY_INT &&
                (ta->kind == TY_PTR || ta->kind == TY_ARRAY));
    if (!ok1 && !ok2) return;
    if (!sgcc_parse_add_program_source(u, sgcc_args_rt_src, "<sgcc-args>", opts, diag))
        return;
    u->args_wrapper = true;
}

#include "sgcc_libc_rt.inc"

// ---- M33 以外の小さな libc（malloc とファイル入出力）を、使うときだけ足す ----
// 2026-12-18（E-1）。それまで malloc などは 0 を返す仮の関数に結んでいた。バックエンドと同じ
// 辿り方（main と static でない関数から呼び出しを辿る）で、使われているかを決める。
// 自分で定義した名前があれば、その組（ヒープ・ファイル）は足さない。
typedef struct {
    const sgcc_unit_t *u;
    const char **names;
    int n, cap;
    unsigned want; // bit0 = ヒープ、bit1 = ファイル
    bool in_internal; // いま辿っている関数が内蔵ヘッダの道具（lc_internal）
} lc_reach_t;

static const sgcc_obj_t *lc_defined(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u->globals; g; g = g->next)
        if (g->is_func && g->is_defined && strcmp(g->name, name) == 0) return g;
    return NULL;
}

// どの組を要るとするか。ファイルの組は、ファイルを開く入口（fopen・remove など）が
// 辿れたときだけ。printf も stdout の fflush を通して __sgx_write_file まで辿れて
// しまうが、コンソールでは呼ばれない（足すと 6502 の printf だけのプログラムが 64KB を越えた）
static unsigned lc_group(const char *name) {
    static const char *const heap[] = {"malloc", "calloc", "realloc", "free"};
    static const char *const file[] = {"fopen", "freopen", "tmpfile", "remove", "rename"};
    for (unsigned i = 0; i < 4u; i++)
        if (strcmp(name, heap[i]) == 0) return 1u;
    for (unsigned i = 0; i < 5u; i++)
        if (strcmp(name, file[i]) == 0) return 2u;
    return 0u;
}

// ヒープを「ついでに」使う内蔵ヘッダの関数。printf は 256 バイトを越える整形のときだけ
// malloc で受け場を取る。これを数えると printf を使うだけで 6502 の浮動小数点の printf が
// 64KB を越えた（ヒープの部品 約 1KB）。ヒープを使わないプログラムでは今までどおり、その長い
// 1 回の printf が失敗する（-1）
static bool lc_internal(const char *name) {
    static const char *const names[] = {"vfprintf", "vfscanf", "vscanf", "scanf",
                                        "fscanf", "sscanf", "vsscanf"};
    if (strncmp(name, "_sgcc_", 6) == 0) return true;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(name, names[i]) == 0) return true;
    return false;
}

static void lc_mark(lc_reach_t *r, const char *name) {
    if (!name || !*name) return;
    unsigned g = lc_group(name);
    // 内蔵の <stdio.h> の中の道具（lc_internal）から届いたヒープは数えない。ファイルを使うなら
    // ファイルの組がヒープも連れてくる（下の sgcc_libc_prepare）
    if (g == 1u && r->in_internal) g = 0u;
    r->want |= g;
    if (!lc_defined(r->u, name)) return;
    for (int i = 0; i < r->n; i++)
        if (strcmp(r->names[i], name) == 0) return;
    if (r->n >= r->cap) {
        int nc = r->cap ? r->cap * 2 : 64;
        const char **na = (const char **)realloc(r->names, (size_t)nc * sizeof(char *));
        if (!na) return;
        r->names = na;
        r->cap = nc;
    }
    r->names[r->n++] = name;
}

static void lc_walk(lc_reach_t *r, const sgcc_node_t *n) {
    for (; n; n = n->next) {
        if (n->kind == ND_CALL && n->func_name) lc_mark(r, n->func_name);
        if (n->kind == ND_VAR && n->var && n->var->is_func) lc_mark(r, n->var->name);
        const sgcc_node_t *kids[] = {n->lhs, n->rhs, n->cond, n->then_br, n->else_br,
                                     n->init, n->inc, n->body, n->args};
        for (unsigned i = 0; i < sizeof kids / sizeof kids[0]; i++) lc_walk(r, kids[i]);
    }
}

// libc の口。前の 4 つがヒープの組、後ろの 4 つがファイルの組
#define LC_NAMES 8
static const char *const lc_names[LC_NAMES] = {
    "malloc", "calloc", "realloc", "free",
    "__sgx_read_file", "__sgx_write_file", "remove", "rename"};

static int lc_index(const char *name, size_t len) {
    for (int k = 0; (name != NULL) && (k < LC_NAMES); k++) {
        if ((strlen(lc_names[k]) == len) && (memcmp(lc_names[k], name, len) == 0)) return k;
    }
    return -1;
}

// CP/M の 3 つは FCB、ほかは番号で開く口（2026-12-19）
static const char *lc_file_src(const char *tn) {
    const bool num = ((strcmp(tn, "x86") == 0) ||
                      ((strncmp(tn, "68000", 5) == 0) && (strcmp(tn, "68000-cpm") != 0)));
    return (num ? sgcc_libc_file2_src : sgcc_libc_file_src);
}

void sgcc_libc_prepare(sgcc_unit_t *u, const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    if (!u || !u->target || !u->target->name) return;
    const char *const tn = u->target->name;
    const bool is68 = (strncmp(tn, "68000", 5) == 0);
    if ((strcmp(tn, "z80") != 0) && (strcmp(tn, "6502") != 0) && (strcmp(tn, "x86") != 0) && !is68)
        return;
    const char *const file_src = lc_file_src(tn);
    // オブジェクト（-c）には足さず、要る組だけを覚える（リンクのときに 1 回だけ足す。
    // それまでは main の無いオブジェクトの malloc・ファイルがいつも失敗した。2026-12-19）
    const bool to_obj = ((opts != NULL) && opts->emit_object);
    if (!to_obj && !lc_defined(u, "main")) return;
    lc_reach_t r;
    memset(&r, 0, sizeof r);
    r.u = u;
    lc_mark(&r, u->args_wrapper ? "__sgcc_start_main" : "main");
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && !g->is_static) lc_mark(&r, g->name);
        if (!g->is_func)
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next)
                lc_mark(&r, gr->sym_name);
    }
    for (int i = 0; i < r.n; i++) {
        const sgcc_obj_t *fn = lc_defined(u, r.names[i]);
        r.in_internal = lc_internal(r.names[i]);
        if (fn) lc_walk(&r, fn->body);
    }
    free(r.names);
    if (r.want & 2u) r.want |= 1u; // fopen は malloc で受け場を取る
    for (unsigned i = 0; i < 4u; i++) {
        if (lc_defined(u, lc_names[i])) r.want &= ~1u;
        if (lc_defined(u, lc_names[4u + i])) r.want &= ~2u;
    }
    if (to_obj) {
        u->libc_want = r.want;
        return;
    }
    if (r.want & 1u)
        sgcc_parse_add_program_source(u, sgcc_libc_heap_src, "<sgcc-libc-heap>", opts, diag);
    if (r.want & 2u)
        sgcc_parse_add_program_source(u, file_src, "<sgcc-libc-file>", opts, diag);
}

const char *sgcc_libc_ref(const sgcc_unit_t *u, const char *sym) {
    static const char *const opt[LC_NAMES] = {
        "malloc?", "calloc?", "realloc?", "free?",
        "__sgx_read_file?", "__sgx_write_file?", "remove?", "rename?"};
    const int k = lc_index(sym, (sym != NULL) ? strlen(sym) : 0u);
    if ((k < 0) || (lc_defined(u, sym) != NULL)) return NULL;
    return (((u->libc_want & ((k < 4) ? 1u : 2u)) != 0u) ? lc_names[k] : opt[k]);
}

bool sgcc_libc_build(sgcc_unit_t *u, const char *const *names, int n,
                     bool (*user_def)(const void *ctx, const char *name), const void *ctx,
                     const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    unsigned want = 0;
    bool ref[LC_NAMES] = {false};
    for (int i = 0; i < n; i++) {
        size_t len = strlen(names[i]);
        const bool weak = ((len > 0u) && (names[i][len - 1u] == '?'));
        if (weak) len--;
        const int k = lc_index(names[i], len);
        if ((k < 0) || user_def(ctx, lc_names[k])) continue;
        ref[k] = true;
        if (!weak) want |= ((k < 4) ? 1u : 2u);
    }
    for (int k = 0; k < LC_NAMES; k++) { // 自分で書いた組には足さない
        if (user_def(ctx, lc_names[k])) want &= ~((k < 4) ? 1u : 2u);
    }
    bool ok = true;
    if ((want & 1u) != 0u) {
        ok = sgcc_parse_add_program_source(u, sgcc_libc_heap_src, "<sgcc-libc-heap>", opts, diag);
    }
    if (ok && ((want & 2u) != 0u)) {
        ok = sgcc_parse_add_program_source(u, lc_file_src(u->target->name), "<sgcc-libc-file>",
                                           opts, diag);
    }
    // 誰も要るとしていない組は、いつも失敗する版
    static const char *const stub[LC_NAMES] = {
        "void *malloc(unsigned n) { return (void *)0; }",
        "void *calloc(unsigned m, unsigned n) { return (void *)0; }",
        "void *realloc(void *p, unsigned n) { return (void *)0; }",
        "void free(void *p) { }",
        "int __sgx_read_file(const char *p, void *d, unsigned m, unsigned *g) { return -1; }",
        "int __sgx_write_file(const char *p, const void *s, unsigned n) { return -1; }",
        "int remove(const char *p) { return -1; }",
        "int rename(const char *a, const char *b) { return -1; }"};
    for (int k = 0; ok && (k < LC_NAMES); k++) {
        if (!ref[k] || ((want & ((k < 4) ? 1u : 2u)) != 0u)) continue;
        ok = sgcc_parse_add_program_source(u, stub[k], "<sgcc-libc-stub>", opts, diag);
    }
    return ok;
}

static void free_node(sgcc_node_t *n) {
    free(n->func_name);
    free(n->label_name);
    free(n->asm_text);
    free(n);
}

// 節から出ているつなぎを全部たどる（余分に残すのは構わない）
static void mark_nodes(sgcc_node_t *n) {
    for (; (n != NULL) && (!n->used); n = n->next) {
        n->used = true;
        mark_nodes(n->lhs);
        mark_nodes(n->rhs);
        mark_nodes(n->cond);
        mark_nodes(n->then_br);
        mark_nodes(n->else_br);
        mark_nodes(n->init);
        mark_nodes(n->inc);
        mark_nodes(n->body);
        mark_nodes(n->args);
        mark_nodes(n->default_case);
        // case の並びは長いので、入れ子にせずに進む。本体の側からも辿れる
        for (sgcc_node_t *k = n->case_next; (k != NULL) && (!k->used); k = k->case_next) {
            sgcc_node_t *const rest = k->case_next;
            k->case_next = NULL;
            mark_nodes(k);
            k->case_next = rest;
        }
    }
}

void sgcc_gc_nodes(sgcc_unit_t *u) {
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        mark_nodes(g->body);
        mark_nodes(g->vla_size_expr);
        if (!g->is_func) continue;
        for (sgcc_obj_t *l = g->locals; l != NULL; l = l->next) mark_nodes(l->vla_size_expr);
    }
    for (sgcc_type_t *t = u->all_types; t != NULL; t = t->next) mark_nodes(t->vla_size_expr);
    sgcc_node_t **pp = &u->all_nodes;
    while (*pp != NULL) {
        sgcc_node_t *const n = *pp;
        if (n->used) {
            n->used = false;
            pp = &n->alloc_next;
        } else {
            *pp = n->alloc_next;
            free_node(n);
        }
    }
}

void sgcc_fn_emitted(const sgcc_unit_t *cu, sgcc_obj_t *fn) {
    sgcc_unit_t *const u = (sgcc_unit_t *)cu;
    fn->body = NULL;
    u->n_emitted++;
    if ((u->n_emitted % 16) == 0) sgcc_gc_nodes(u);
}

void sgcc_free_unit(sgcc_unit_t *u) {
    if (!u) return;
    sgcc_obj_t *g = u->globals;
    while (g) {
        sgcc_obj_t *nxt = g->next;
        free(g->name);
        free(g->section);
        free(g->init_data);
        sgcc_greloc_t *r = g->init_relocs;
        while (r) { sgcc_greloc_t *rn = r->next; free(r->sym_name); free(r); r = rn; }
        if (g->is_func) {
            sgcc_obj_t *l = g->locals;
            while (l) { sgcc_obj_t *ln = l->next; free(l->name); free(l); l = ln; }
        }
        free(g);
        g = nxt;
    }
    sgcc_node_t *n = u->all_nodes;
    while (n) {
        sgcc_node_t *nxt = n->alloc_next;
        free_node(n);
        n = nxt;
    }
    sgcc_type_t *t = u->all_types;
    while (t) {
        sgcc_type_t *nxt = t->next;
        sgcc_member_t *m = t->members;
        while (m) { sgcc_member_t *mn = m->next; free(m->name); free(m); m = mn; }
        free(t->param_tys);
        free(t);
        t = nxt;
    }
    free(u);
}
