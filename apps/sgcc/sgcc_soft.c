// sgcc_soft.c — M33 以外の CPU 向け、ソフトウェア浮動小数点・64 ビット整数・複素数の AST 下ろし
// 2026-12-16 (MIT License)
//
// 方針:
//   - TY_FLOAT / TY_DOUBLE / TY_LLONG / TY_COMPLEX の「値」は、バックエンドでは置き場の番地
//     （構造体と同じ扱い）で運ぶ。代入はバイト写し。
//   - 四則演算・比較・キャスト・真偽値は __sgcc_* の実行時関数呼び出しへ下ろす。
//   - メモリ型の仮引数は呼び側が番地を 1 語渡し、呼ばれ側は局所へ複写する。
//     戻り値は隠し引数（先頭）で受け取る。呼び出しごとに戻り値用の局所を 1 つ作る。
//   - 実行時ソースは sgcc 自身で解析し、同じ変換を通す（u64 の計算は __sgcc_ll_* になる）。
#include "sgcc.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "sgcc_soft_rt.inc"
#include "sgcc_soft_lib.inc"
#include "sgcc_soft_stdio.inc"

typedef struct {
    sgcc_unit_t *u;
    sgcc_diag_t *diag;
    const sgcc_target_t *tgt;
    sgcc_obj_t *cur_fn;
    const sgcc_type_t *cur_ret;
    sgcc_obj_t *sret_var;
    int id;
} soft_ctx_t;

static bool soft_is_mem(const sgcc_type_t *t) {
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE ||
                 t->kind == TY_LLONG || t->kind == TY_COMPLEX);
}
/* 値渡しの構造体・共用体も、M33 以外では隠しポインタ（番地渡し）へ下ろす。 */
static bool soft_is_byval_mem(const sgcc_type_t *t) {
    return soft_is_mem(t) ||
           (t && (t->kind == TY_STRUCT || t->kind == TY_UNION));
}
static bool soft_ty_has_struct_sig(const sgcc_type_t *t) {
    if (!t || t->kind != TY_FUNC) return false;
    if (t->ret_ty && (t->ret_ty->kind == TY_STRUCT ||
                      t->ret_ty->kind == TY_UNION)) return true;
    if (t->param_tys) {
        for (int i = 0; i < t->n_params; i++) {
            const sgcc_type_t *pt = t->param_tys[i];
            if (pt && (pt->kind == TY_STRUCT || pt->kind == TY_UNION))
                return true;
        }
    }
    return false;
}
static bool soft_is_fp(const sgcc_type_t *t) {
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}
static bool soft_is_ll(const sgcc_type_t *t) { return t && t->kind == TY_LLONG; }

static bool soft_same_type(const sgcc_type_t *a, const sgcc_type_t *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    if (a->is_unsigned != b->is_unsigned) return false;
    if (a->size != b->size) return false;
    if (a->kind == TY_COMPLEX)
        return soft_same_type(a->base, b->base);
    return true;
}

static char *soft_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static sgcc_node_t *soft_node(soft_ctx_t *c, sgcc_node_kind_t k, int line) {
    sgcc_node_t *n = (sgcc_node_t *)calloc(1, sizeof(*n));
    if (!n) return NULL;
    n->kind = k;
    n->line = line;
    n->alloc_next = c->u->all_nodes;
    c->u->all_nodes = n;
    return n;
}
static sgcc_node_t *soft_num_ty(soft_ctx_t *c, sgcc_type_t *ty, int64_t v, int line) {
    sgcc_node_t *n = soft_node(c, ND_NUM, line);
    n->ty = ty;
    n->ival = v;
    return n;
}
static sgcc_node_t *soft_var_node(soft_ctx_t *c, sgcc_obj_t *v, int line) {
    sgcc_node_t *n = soft_node(c, ND_VAR, line);
    n->var = v;
    n->ty = v ? v->ty : NULL;
    return n;
}
static sgcc_node_t *soft_expr_stmt_node(soft_ctx_t *c, sgcc_node_t *e, int line) {
    sgcc_node_t *s = soft_node(c, ND_EXPR_STMT, line);
    s->lhs = e;
    return s;
}
static void soft_list_add(sgcc_node_t **tail, sgcc_node_t *n) {
    if (!n) return;
    n->next = NULL;
    (*tail)->next = n;
    *tail = n;
}
static sgcc_node_t *soft_addr_node(soft_ctx_t *c, sgcc_node_t *lhs, int line) {
    sgcc_node_t *n = soft_node(c, ND_ADDR, line);
    n->lhs = lhs;
    n->ty = sgcc_ty_ptr(c->u, lhs->ty);
    return n;
}
static sgcc_node_t *soft_deref_node(soft_ctx_t *c, sgcc_node_t *ptr, int line) {
    sgcc_node_t *n = soft_node(c, ND_DEREF, line);
    n->lhs = ptr;
    n->ty = (ptr->ty && ptr->ty->base) ? ptr->ty->base : sgcc_ty_int(c->u, false);
    return n;
}
static sgcc_node_t *soft_cast_node(soft_ctx_t *c, sgcc_node_t *lhs, sgcc_type_t *to, int line) {
    sgcc_node_t *n = soft_node(c, ND_CAST, line);
    n->lhs = lhs;
    n->ty = to;
    return n;
}
/* メモリ型の式は「番地」を値として持つので、ポインタ引数へは型だけ付け替える */
static sgcc_node_t *soft_addr_cast(soft_ctx_t *c, sgcc_node_t *mem_expr, int line) {
    return soft_cast_node(c, mem_expr, sgcc_ty_ptr(c->u, sgcc_ty_void(c->u)), line);
}
static sgcc_node_t *soft_call_node(soft_ctx_t *c, const char *name,
                                   sgcc_node_t *args, sgcc_type_t *ret, int line) {
    sgcc_node_t *n = soft_node(c, ND_CALL, line);
    n->func_name = soft_strdup(name);
    n->args = args;
    n->ty = ret;
    return n;
}
static sgcc_node_t *soft_args2(soft_ctx_t *c, sgcc_node_t *a, sgcc_node_t *b) {
    a->next = b;
    b->next = NULL;
    (void)c;
    return a;
}
static sgcc_node_t *soft_args3(sgcc_node_t *a, sgcc_node_t *b, sgcc_node_t *d) {
    a->next = b;
    b->next = d;
    d->next = NULL;
    return a;
}

static sgcc_obj_t *soft_new_local(soft_ctx_t *c, sgcc_type_t *ty, const char *tag, int line) {
    (void)line;
    sgcc_obj_t *o = (sgcc_obj_t *)calloc(1, sizeof(*o));
    if (!o) return NULL;
    char nm[64];
    snprintf(nm, sizeof nm, ".Lsoft_%s_%d", tag ? tag : "t", c->id++);
    o->name = soft_strdup(nm);
    o->ty = ty;
    o->is_local = true;
    o->next = c->cur_fn ? c->cur_fn->locals : NULL;
    if (c->cur_fn) c->cur_fn->locals = o;
    return o;
}
static sgcc_node_t *soft_new_tmp(soft_ctx_t *c, sgcc_type_t *ty, int line) {
    sgcc_obj_t *o = soft_new_local(c, ty, "t", line);
    return soft_var_node(c, o, line);
}

static void soft_write_be(soft_ctx_t *c, uint8_t *dst, int sz, uint64_t bits) {
    bool le = !c->tgt || c->tgt->is_little_endian;
    for (int i = 0; i < sz && i < 8; i++) {
        uint8_t b = (uint8_t)(bits >> (8 * i));
        dst[le ? i : (sz - 1 - i)] = b;
    }
}
static sgcc_node_t *soft_const_obj_expr(soft_ctx_t *c, sgcc_type_t *ty, uint64_t bits, int line) {
    sgcc_obj_t *g = (sgcc_obj_t *)calloc(1, sizeof(*g));
    if (!g) return soft_num_ty(c, ty, 0, line);
    char nm[64];
    snprintf(nm, sizeof nm, ".Lsoft_c_%d", c->id++);
    g->name = soft_strdup(nm);
    g->ty = ty;
    g->is_local = false;
    g->is_static = true;
    g->has_init = true;
    g->init_len = ty->size > 0 ? ty->size : 1;
    g->init_data = (uint8_t *)calloc(1, (size_t)g->init_len);
    if (g->init_data) {
        if (ty->kind == TY_FLOAT) soft_write_be(c, g->init_data, 4, bits & 0xFFFFFFFFu);
        else if (ty->kind == TY_DOUBLE) soft_write_be(c, g->init_data, 8, bits);
        else if (ty->kind == TY_LLONG) soft_write_be(c, g->init_data, 8, bits);
        else soft_write_be(c, g->init_data, ty->size, bits);
    }
    g->next = c->u->globals;
    c->u->globals = g;
    return soft_var_node(c, g, line);
}
static sgcc_node_t *soft_float_const(soft_ctx_t *c, sgcc_type_t *ty, double v, int line) {
    if (ty && ty->kind == TY_FLOAT) {
        uint32_t b = sgcc_f64_to_f32_bits(v);
        return soft_const_obj_expr(c, ty, (uint64_t)b, line);
    }
    uint64_t b = 0;
    memcpy(&b, &v, 8);
    return soft_const_obj_expr(c, ty, b, line);
}

/* ---- 変換 ---- */
static sgcc_node_t *soft_expr(soft_ctx_t *c, sgcc_node_t *n);
static sgcc_node_t *soft_stmt(soft_ctx_t *c, sgcc_node_t *n);
static sgcc_node_t *soft_cond(soft_ctx_t *c, sgcc_node_t *e, int line);
static sgcc_node_t *soft_convert_to(soft_ctx_t *c, sgcc_node_t *e, sgcc_type_t *to, int line);

static const char *soft_cmp_helper(const sgcc_type_t *t) {
    return (t->kind == TY_FLOAT) ? "__sgcc_f32_cmp" : "__sgcc_f64_cmp";
}
static const char *soft_neq_helper(const sgcc_type_t *t) {
    if (!t) return NULL;
    if (t->kind == TY_FLOAT) return "__sgcc_f32_neq0";
    if (t->kind == TY_DOUBLE) return "__sgcc_f64_neq0";
    if (t->kind == TY_LLONG) return "__sgcc_ll_ne0";
    return NULL;
}

/* *out = helper(a, b) 形式（結果は out の局所の番地を返す文式） */
static sgcc_node_t *soft_out_call2(soft_ctx_t *c, const char *helper,
                                   sgcc_node_t *a, sgcc_node_t *b,
                                   sgcc_type_t *out_ty, int line) {
    sgcc_node_t *tmp = soft_new_tmp(c, out_ty, line);
    sgcc_obj_t *tv = tmp->var;
    sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, tv, line), line);
    sgcc_node_t *call = soft_call_node(c, helper, soft_args3(outp, a, b),
                                       sgcc_ty_void(c->u), line);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
    soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
    sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = out_ty;
    return se;
}
/* *out = helper(src) 形式（src は番地として渡す） */
static sgcc_node_t *soft_out_call1_ptr(soft_ctx_t *c, const char *helper,
                                       sgcc_node_t *src, sgcc_type_t *out_ty, int line) {
    sgcc_node_t *tmp = soft_new_tmp(c, out_ty, line);
    sgcc_obj_t *tv = tmp->var;
    sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, tv, line), line);
    sgcc_node_t *inp = soft_addr_cast(c, src, line);
    sgcc_node_t *call = soft_call_node(c, helper, soft_args2(c, outp, inp),
                                       sgcc_ty_void(c->u), line);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
    soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
    sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = out_ty;
    return se;
}
/* *out = helper(src) 形式（src はポインタ型の式として既に作ってある） */

/* long helper(scalar_arg) 形式（整数→浮動小数点の整数側など） */
static sgcc_node_t *soft_out_call_scalar2(soft_ctx_t *c, const char *helper,
                                          sgcc_node_t *outp, sgcc_node_t *scalar,
                                          int line) {
    sgcc_node_t *call = soft_call_node(c, helper, soft_args2(c, outp, scalar),
                                       sgcc_ty_void(c->u), line);
    return call;
}

static sgcc_node_t *soft_conv_to_double(soft_ctx_t *c, sgcc_node_t *e, int line) {
    sgcc_type_t *dty = sgcc_ty_double(c->u);
    if (!e || !e->ty) return e;
    if (e->ty->kind == TY_DOUBLE) return e;
    if (e->ty->kind == TY_FLOAT)
        return soft_out_call1_ptr(c, "__sgcc_f32_to_f64", e, dty, line);
    if (soft_is_ll(e->ty)) {
        const char *h = e->ty->is_unsigned ? "__sgcc_u64_to_f64" : "__sgcc_s64_to_f64";
        return soft_out_call1_ptr(c, h, e, dty, line);
    }
    if (sgcc_ty_is_int(e->ty)) {
        sgcc_type_t *lty = sgcc_ty_long(c->u, e->ty->is_unsigned || e->ty->kind == TY_BOOL);
        sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
        sgcc_node_t *tmp = soft_new_tmp(c, dty, line);
        sgcc_obj_t *tv = tmp->var;
        sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, tv, line), line);
        const char *h = (lty->is_unsigned) ? "__sgcc_u32_to_f64" : "__sgcc_s32_to_f64";
        sgcc_node_t *call = soft_out_call_scalar2(c, h, outp, lv, line);
        sgcc_node_t head = {0};
        sgcc_node_t *tail = &head;
        soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
        soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
        sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
        se->body = head.next;
        se->ty = dty;
        return se;
    }
    return e;
}

static sgcc_node_t *soft_conv_from_f64_to_int(soft_ctx_t *c, sgcc_node_t *e, sgcc_type_t *to, int line) {
    if (to->kind == TY_BOOL) {
        sgcc_node_t *tr = soft_call_node(c, "__sgcc_f64_neq0",
            soft_addr_cast(c, e, line), sgcc_ty_int(c->u, false), line);
        return soft_cast_node(c, tr, to, line);
    }
    if (to->kind == TY_LLONG) {
        const char *h = to->is_unsigned ? "__sgcc_f64_to_u64" : "__sgcc_f64_to_s64";
        return soft_out_call1_ptr(c, h, e, to, line);
    }
    sgcc_type_t *lty = sgcc_ty_long(c->u, to->is_unsigned || to->kind == TY_BOOL);
    const char *h = lty->is_unsigned ? "__sgcc_f64_to_u32" : "__sgcc_f64_to_s32";
    sgcc_node_t *call = soft_call_node(c, h, soft_addr_cast(c, e, line), lty, line);
    return soft_cast_node(c, call, to, line);
}

static sgcc_node_t *soft_conv_int_to_ll(soft_ctx_t *c, sgcc_node_t *e, sgcc_type_t *to, int line) {
    sgcc_type_t *lty = sgcc_ty_long(c->u, e->ty->is_unsigned || e->ty->kind == TY_BOOL);
    sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
    sgcc_node_t *tmp = soft_new_tmp(c, to, line);
    sgcc_obj_t *tv = tmp->var;
    sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, tv, line), line);
    const char *h = lty->is_unsigned ? "__sgcc_ll_from_u32" : "__sgcc_ll_from_s32";
    sgcc_node_t *call = soft_out_call_scalar2(c, h, outp, lv, line);
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
    soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
    sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = to;
    return se;
}

static sgcc_node_t *soft_conv_complex_to(soft_ctx_t *c, sgcc_node_t *e,
                                         sgcc_type_t *to, int line) {
    if (to->kind == TY_COMPLEX) {
        sgcc_type_t *ety = to->base;
        sgcc_node_t *re_in, *im_in;
        if (e->ty->kind == TY_COMPLEX) {
            sgcc_node_t *r = soft_node(c, ND_CPART, line);
            r->lhs = e; r->ival = 0; r->ty = e->ty->base;
            sgcc_node_t *im = soft_node(c, ND_CPART, line);
            im->lhs = e; im->ival = 1; im->ty = e->ty->base;
            re_in = soft_convert_to(c, r, ety, line);
            im_in = soft_convert_to(c, im, ety, line);
        } else {
            re_in = soft_convert_to(c, e, ety, line);
            im_in = soft_float_const(c, ety, 0.0, line);
        }
        sgcc_node_t *tmp = soft_new_tmp(c, to, line);
        sgcc_obj_t *tv = tmp->var;
        sgcc_node_t *lre = soft_node(c, ND_CPART, line);
        lre->lhs = soft_var_node(c, tv, line); lre->ival = 0; lre->ty = ety;
        sgcc_node_t *lim = soft_node(c, ND_CPART, line);
        lim->lhs = soft_var_node(c, tv, line); lim->ival = 1; lim->ty = ety;
        sgcc_node_t *asre = soft_node(c, ND_ASSIGN, line);
        asre->lhs = lre; asre->rhs = re_in; asre->ty = ety;
        sgcc_node_t *asim = soft_node(c, ND_ASSIGN, line);
        asim->lhs = lim; asim->rhs = im_in; asim->ty = ety;
        sgcc_node_t head = {0};
        sgcc_node_t *tail = &head;
        soft_list_add(&tail, soft_expr_stmt_node(c, asre, line));
        soft_list_add(&tail, soft_expr_stmt_node(c, asim, line));
        soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
        sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
        se->body = head.next;
        se->ty = to;
        return se;
    }
    /* 複素数から実数へは実部 */
    sgcc_node_t *r = soft_node(c, ND_CPART, line);
    r->lhs = e; r->ival = 0; r->ty = e->ty->base;
    return soft_convert_to(c, r, to, line);
}

static sgcc_node_t *soft_convert_to(soft_ctx_t *c, sgcc_node_t *e, sgcc_type_t *to, int line) {
    if (!e || !to) return e;
    const sgcc_type_t *from = e->ty;
    if (!from) return e;
    if (to->kind == TY_VOID) {
        if (soft_is_mem(from)) return e; /* 値は使わない。番地のまま捨てる */
        return soft_cast_node(c, e, to, line);
    }
    if (soft_same_type(from, to)) return e;
    /* メモリ型 -> ポインタ（内部の番地渡し）は変換しない */
    if (soft_is_mem(from) && to->kind == TY_PTR)
        return soft_cast_node(c, e, to, line);
    if (from->kind == TY_COMPLEX || to->kind == TY_COMPLEX)
        return soft_conv_complex_to(c, e, to, line);

    if (soft_is_fp(from) && soft_is_fp(to)) {
        if (from->kind == to->kind) return e;
        if (from->kind == TY_FLOAT)
            return soft_out_call1_ptr(c, "__sgcc_f32_to_f64", e, to, line);
        return soft_out_call1_ptr(c, "__sgcc_f64_to_f32", e, to, line);
    }
    if (soft_is_fp(from)) {
        if (to->kind == TY_BOOL) {
            const char *h = (from->kind == TY_FLOAT) ? "__sgcc_f32_neq0" : "__sgcc_f64_neq0";
            sgcc_node_t *tr = soft_call_node(c, h, soft_addr_cast(c, e, line),
                                             sgcc_ty_int(c->u, false), line);
            return soft_cast_node(c, tr, to, line);
        }
        sgcc_node_t *ed = (from->kind == TY_FLOAT)
            ? soft_out_call1_ptr(c, "__sgcc_f32_to_f64", e, sgcc_ty_double(c->u), line) : e;
        return soft_conv_from_f64_to_int(c, ed, to, line);
    }
    if (soft_is_ll(from)) {
        if (to->kind == TY_BOOL) {
            sgcc_node_t *tr = soft_call_node(c, "__sgcc_ll_ne0", soft_addr_cast(c, e, line),
                                             sgcc_ty_int(c->u, false), line);
            return soft_cast_node(c, tr, to, line);
        }
        if (soft_is_fp(to)) {
            if (to->kind == TY_DOUBLE) {
                const char *h = from->is_unsigned ? "__sgcc_u64_to_f64" : "__sgcc_s64_to_f64";
                return soft_out_call1_ptr(c, h, e, to, line);
            }
            sgcc_node_t *d = soft_conv_to_double(c, e, line);
            return soft_out_call1_ptr(c, "__sgcc_f64_to_f32", d, to, line);
        }
        if (to->kind == TY_LLONG) {
            /* 同じ 64 ビット幅の符号変換はビット列のまま */
            return soft_cast_node(c, e, to, line);
        }
        if (sgcc_ty_is_int(to)) {
            sgcc_type_t *lty = sgcc_ty_long(c->u, to->is_unsigned || to->kind == TY_BOOL);
            const char *h = lty->is_unsigned ? "__sgcc_ll_to_u32" : "__sgcc_ll_to_s32";
            sgcc_node_t *call = soft_call_node(c, h, soft_addr_cast(c, e, line), lty, line);
            return soft_cast_node(c, call, to, line);
        }
        return soft_cast_node(c, e, to, line);
    }
    if (sgcc_ty_is_int(from)) {
        if (soft_is_fp(to)) {
            sgcc_node_t *d = soft_conv_to_double(c, e, line);
            if (to->kind == TY_FLOAT)
                return soft_out_call1_ptr(c, "__sgcc_f64_to_f32", d, to, line);
            return d;
        }
        if (to->kind == TY_LLONG)
            return soft_conv_int_to_ll(c, e, to, line);
        if (to->kind == TY_BOOL || to->kind == TY_PTR || to->kind == TY_INT ||
            to->kind == TY_LONG || to->kind == TY_CHAR || to->kind == TY_SHORT ||
            to->kind == TY_ENUM)
            return soft_cast_node(c, e, to, line);
    }
    if (from->kind == TY_PTR && to->kind == TY_PTR)
        return soft_cast_node(c, e, to, line);
    return soft_cast_node(c, e, to, line);
}

/* ---- 真偽値 ---- */
static sgcc_node_t *soft_truth_call(soft_ctx_t *c, sgcc_node_t *e, int line) {
    if (!e || !e->ty) return e;
    if (e->ty->kind == TY_COMPLEX) {
        /* 実部か虚部が 0 でない */
        sgcc_node_t *tmp = soft_new_tmp(c, e->ty, line);
        sgcc_obj_t *tv = tmp->var;
        sgcc_node_t *asg = soft_node(c, ND_ASSIGN, line);
        asg->lhs = soft_var_node(c, tv, line);
        asg->rhs = e;
        asg->ty = e->ty;
        sgcc_node_t *st1 = soft_expr_stmt_node(c, asg, line);
        sgcc_node_t *r = soft_node(c, ND_CPART, line);
        r->lhs = soft_var_node(c, tv, line); r->ival = 0; r->ty = e->ty->base;
        sgcc_node_t *im = soft_node(c, ND_CPART, line);
        im->lhs = soft_var_node(c, tv, line); im->ival = 1; im->ty = e->ty->base;
        sgcc_node_t *tr = soft_truth_call(c, r, line);
        sgcc_node_t *ti = soft_truth_call(c, im, line);
        sgcc_node_t *orv = soft_node(c, ND_LOGOR, line);
        orv->lhs = tr; orv->rhs = ti; orv->ty = sgcc_ty_int(c->u, false);
        /* 文式にまとめる */
        sgcc_node_t *es = soft_expr_stmt_node(c, orv, line);
        st1->next = es;
        sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
        se->body = st1;
        se->ty = sgcc_ty_int(c->u, false);
        return se;
    }
    const char *h = soft_neq_helper(e->ty);
    if (!h) return e;
    return soft_call_node(c, h, soft_addr_cast(c, e, line),
                          sgcc_ty_int(c->u, false), line);
}
static sgcc_node_t *soft_cond(soft_ctx_t *c, sgcc_node_t *e, int line) {
    e = soft_expr(c, e);
    if (!e || !e->ty) return e;
    if (soft_is_mem(e->ty)) return soft_truth_call(c, e, line);
    return e;
}

/* ---- 算術 ---- */
static sgcc_type_t *soft_fp_common(soft_ctx_t *c, const sgcc_type_t *a, const sgcc_type_t *b) {
    if ((a && a->kind == TY_DOUBLE) || (b && b->kind == TY_DOUBLE))
        return sgcc_ty_double(c->u);
    return sgcc_ty_float(c->u);
}
static sgcc_type_t *soft_ll_common(soft_ctx_t *c, const sgcc_type_t *a, const sgcc_type_t *b) {
    bool ua = a && (a->is_unsigned || a->kind == TY_PTR);
    bool ub = b && (b->is_unsigned || b->kind == TY_PTR);
    if (a && b && a->size == 8 && b->size == 8) return sgcc_ty_llong(c->u, ua || ub);
    if (a && a->size == 8) return sgcc_ty_llong(c->u, ua);
    return sgcc_ty_llong(c->u, ub);
}
static const char *soft_fp_helper(const sgcc_type_t *t, const char *op) {
    static char buf[2][32];
    static int idx = 0;
    int k = idx & 1; idx++;
    snprintf(buf[k], sizeof buf[k], "__sgcc_%s_%s", (t->kind == TY_FLOAT) ? "f32" : "f64", op);
    return buf[k];
}
static const char *soft_ll_helper(const char *name) {
    static char buf[2][32];
    static int idx = 0;
    int k = idx & 1; idx++;
    snprintf(buf[k], sizeof buf[k], "__sgcc_ll_%s", name);
    return buf[k];
}


/* 文式の最後に左辺の番地を返す形を作る（代入先へ直接結果を書く） */
static sgcc_node_t *soft_finish_out(soft_ctx_t *c, sgcc_node_t *call,
                                    sgcc_obj_t *lhs_var, int line) {
    sgcc_node_t head = {0};
    sgcc_node_t *tail = &head;
    soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
    soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, lhs_var, line), line));
    sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
    se->body = head.next;
    se->ty = lhs_var->ty;
    return se;
}
/* 代入先がメモリ型の変数のとき、演算・変換の結果を直接その変数へ書く。
 * できる場合だけ文式を返し、できない場合は NULL を返す（呼び側が従来の道へ）。 */
static sgcc_node_t *soft_lower_into(soft_ctx_t *c, sgcc_node_t *rhs,
                                    sgcc_obj_t *lhs_var, sgcc_type_t *target,
                                    int line) {
    if (!rhs || !target || !soft_is_mem(target)) return NULL;
    if (!rhs->ty) sgcc_add_type(c->u, rhs);
    sgcc_type_t *rty = rhs->ty;
    if (!rty) return NULL;
    sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, lhs_var, line), line);

    /* 演算子: 浮動小数点と 64 ビット整数の四則・ビット演算 */
    if (rhs->kind == ND_ADD || rhs->kind == ND_SUB || rhs->kind == ND_MUL ||
        rhs->kind == ND_DIV || rhs->kind == ND_MOD || rhs->kind == ND_BITAND ||
        rhs->kind == ND_BITOR || rhs->kind == ND_BITXOR) {
        bool fp = soft_is_fp(rty);
        bool ll = soft_is_ll(rty);
        if (!fp && !ll) return NULL;
        if (!soft_same_type(rty, target)) return NULL;
        sgcc_node_t *l = soft_expr(c, rhs->lhs);
        sgcc_node_t *r = soft_expr(c, rhs->rhs);
        const sgcc_type_t *cty = target;
        l = soft_convert_to(c, l, (sgcc_type_t *)cty, line);
        r = soft_convert_to(c, r, (sgcc_type_t *)cty, line);
        const char *hn;
        if (fp) {
            const char *op = rhs->kind == ND_ADD ? "add" : rhs->kind == ND_SUB ? "sub" :
                             rhs->kind == ND_MUL ? "mul" : "div";
            hn = soft_fp_helper(cty, op);
        } else {
            switch (rhs->kind) {
            case ND_ADD: hn = soft_ll_helper("add"); break;
            case ND_SUB: hn = soft_ll_helper("sub"); break;
            case ND_MUL: hn = soft_ll_helper("mul"); break;
            case ND_DIV: hn = soft_ll_helper(cty->is_unsigned ? "divu" : "div"); break;
            case ND_MOD: hn = soft_ll_helper(cty->is_unsigned ? "modu" : "mod"); break;
            case ND_BITAND: hn = soft_ll_helper("and"); break;
            case ND_BITOR: hn = soft_ll_helper("or"); break;
            default: hn = soft_ll_helper("xor"); break;
            }
        }
        sgcc_node_t *a = soft_addr_cast(c, l, line);
        sgcc_node_t *b = soft_addr_cast(c, r, line);
        sgcc_node_t *call = soft_call_node(c, hn, soft_args3(outp, a, b),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    if (rhs->kind == ND_NEG && (soft_is_fp(rty) || soft_is_ll(rty))) {
        if (!soft_same_type(rty, target)) return NULL;
        sgcc_node_t *e = soft_expr(c, rhs->lhs);
        e = soft_convert_to(c, e, target, line);
        const char *hn = soft_is_fp(rty) ? soft_fp_helper(rty, "neg") : soft_ll_helper("neg");
        sgcc_node_t *a = soft_addr_cast(c, e, line);
        sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    /* キャストを含む変換: 直接 out へ */
    if (rhs->kind == ND_CAST) {
        if (!soft_same_type(rty, target)) return NULL;
        sgcc_node_t *in = rhs->lhs;
        if (!in) return NULL;
        if (!in->ty) sgcc_add_type(c->u, in);
        sgcc_type_t *ity = in->ty;
        if (!ity) return NULL;
        sgcc_node_t *e = soft_expr(c, in);
        /* float<->double */
        if (soft_is_fp(ity) && soft_is_fp(target) && ity->kind != target->kind) {
            const char *hn = ity->kind == TY_FLOAT ? "__sgcc_f32_to_f64" : "__sgcc_f64_to_f32";
            sgcc_node_t *a = soft_addr_cast(c, e, line);
            sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                               sgcc_ty_void(c->u), line);
            return soft_finish_out(c, call, lhs_var, line);
        }
        if (soft_is_fp(ity) && soft_is_ll(target)) {
            if (ity->kind == TY_FLOAT) return NULL; /* 中間の double が要る */
            const char *hn = target->is_unsigned ? "__sgcc_f64_to_u64" : "__sgcc_f64_to_s64";
            sgcc_node_t *a = soft_addr_cast(c, e, line);
            sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                               sgcc_ty_void(c->u), line);
            return soft_finish_out(c, call, lhs_var, line);
        }
        if (soft_is_ll(ity) && soft_is_fp(target)) {
            if (target->kind == TY_FLOAT) return NULL;
            const char *hn = ity->is_unsigned ? "__sgcc_u64_to_f64" : "__sgcc_s64_to_f64";
            sgcc_node_t *a = soft_addr_cast(c, e, line);
            sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                               sgcc_ty_void(c->u), line);
            return soft_finish_out(c, call, lhs_var, line);
        }
        if (sgcc_ty_is_int(ity) && !soft_is_ll(ity) && soft_is_ll(target)) {
            sgcc_type_t *lty = sgcc_ty_long(c->u, ity->is_unsigned || ity->kind == TY_BOOL);
            sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
            const char *hn = lty->is_unsigned ? "__sgcc_ll_from_u32" : "__sgcc_ll_from_s32";
            sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, lv),
                                               sgcc_ty_void(c->u), line);
            return soft_finish_out(c, call, lhs_var, line);
        }
        if (sgcc_ty_is_int(ity) && !soft_is_ll(ity) && soft_is_fp(target)) {
            if (target->kind == TY_FLOAT) return NULL;
            sgcc_type_t *lty = sgcc_ty_long(c->u, ity->is_unsigned || ity->kind == TY_BOOL);
            sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
            const char *hn = lty->is_unsigned ? "__sgcc_u32_to_f64" : "__sgcc_s32_to_f64";
            sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, lv),
                                               sgcc_ty_void(c->u), line);
            return soft_finish_out(c, call, lhs_var, line);
        }
        return NULL;
    }
    /* 暗黙の変換: スカラ整数 → long long / double、float↔double、long long→double */
    if (sgcc_ty_is_int(rty) && !soft_is_ll(rty) && soft_is_ll(target)) {
        sgcc_node_t *e = soft_expr(c, rhs);
        sgcc_type_t *lty = sgcc_ty_long(c->u, rty->is_unsigned || rty->kind == TY_BOOL);
        sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
        const char *hn = lty->is_unsigned ? "__sgcc_ll_from_u32" : "__sgcc_ll_from_s32";
        sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, lv),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    if (sgcc_ty_is_int(rty) && !soft_is_ll(rty) && target->kind == TY_DOUBLE) {
        sgcc_node_t *e = soft_expr(c, rhs);
        sgcc_type_t *lty = sgcc_ty_long(c->u, rty->is_unsigned || rty->kind == TY_BOOL);
        sgcc_node_t *lv = soft_cast_node(c, e, lty, line);
        const char *hn = lty->is_unsigned ? "__sgcc_u32_to_f64" : "__sgcc_s32_to_f64";
        sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, lv),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    if (soft_is_ll(rty) && target->kind == TY_DOUBLE) {
        sgcc_node_t *e = soft_expr(c, rhs);
        const char *hn = rty->is_unsigned ? "__sgcc_u64_to_f64" : "__sgcc_s64_to_f64";
        sgcc_node_t *a = soft_addr_cast(c, e, line);
        sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    if (soft_is_fp(rty) && soft_is_fp(target) && rty->kind != target->kind) {
        sgcc_node_t *e = soft_expr(c, rhs);
        const char *hn = rty->kind == TY_FLOAT ? "__sgcc_f32_to_f64" : "__sgcc_f64_to_f32";
        sgcc_node_t *a = soft_addr_cast(c, e, line);
        sgcc_node_t *call = soft_call_node(c, hn, soft_args2(c, outp, a),
                                           sgcc_ty_void(c->u), line);
        return soft_finish_out(c, call, lhs_var, line);
    }
    return NULL;
}

static sgcc_node_t *soft_binary(soft_ctx_t *c, sgcc_node_t *n) {
    sgcc_node_kind_t k = n->kind;
    sgcc_node_t *lhs = soft_expr(c, n->lhs);
    sgcc_node_t *rhs = soft_expr(c, n->rhs);
    const sgcc_type_t *lty = lhs ? lhs->ty : NULL;
    const sgcc_type_t *rty = rhs ? rhs->ty : NULL;
    int line = n->line;

    bool fp = soft_is_fp(lty) || soft_is_fp(rty);
    bool ll = soft_is_ll(lty) || soft_is_ll(rty);
    bool cmp = (k == ND_EQ || k == ND_NE || k == ND_LT || k == ND_LE);

    if (fp) {
        sgcc_type_t *cty = soft_fp_common(c, lty, rty);
        lhs = soft_convert_to(c, lhs, cty, line);
        rhs = soft_convert_to(c, rhs, cty, line);
        if (cmp) {
            int kind = (k == ND_EQ) ? 0 : (k == ND_NE) ? 1 : (k == ND_LT) ? 2 : 3;
            sgcc_node_t *a1 = soft_addr_cast(c, lhs, line);
            sgcc_node_t *b1 = soft_addr_cast(c, rhs, line);
            sgcc_node_t *kv = soft_num_ty(c, sgcc_ty_long(c->u, true), kind, line);
            sgcc_node_t *call = soft_call_node(c, soft_cmp_helper(cty),
                                               soft_args3(a1, b1, kv),
                                               sgcc_ty_int(c->u, false), line);
            return call;
        }
        const char *op = (k == ND_ADD) ? "add" : (k == ND_SUB) ? "sub" :
                         (k == ND_MUL) ? "mul" : (k == ND_DIV) ? "div" : NULL;
        if (!op) return n;
        sgcc_node_t *a1 = soft_addr_cast(c, lhs, line);
        sgcc_node_t *b1 = soft_addr_cast(c, rhs, line);
        return soft_out_call2(c, soft_fp_helper(cty, op), a1, b1, cty, line);
    }
    if (ll && ((k == ND_SHL) || (k == ND_SHR)) && (!soft_is_ll(lty))) {
        // シフトの型は左の項だけで決まる（C99 6.5.7）。数だけ long long なら int にする
        n->lhs = lhs;
        n->rhs = soft_convert_to(c, rhs, sgcc_ty_int(c->u, false), line);
        return n;
    }
    if (ll) {
        sgcc_type_t *cty = soft_ll_common(c, lty, rty);
        if (k == ND_SHL || k == ND_SHR) {
            sgcc_type_t *res_ty = soft_ll_common(c, lty, lty);
            lhs = soft_convert_to(c, lhs, res_ty, line);
            sgcc_node_t *cnt = soft_convert_to(c, rhs, sgcc_ty_long(c->u, true), line);
            const char *hn = (k == ND_SHL) ? "shl" :
                             (res_ty->is_unsigned ? "shr" : "sar");
            sgcc_node_t *a1 = soft_addr_cast(c, lhs, line);
            sgcc_node_t *tmp = soft_new_tmp(c, res_ty, line);
            sgcc_obj_t *tv = tmp->var;
            sgcc_node_t *outp = soft_addr_node(c, soft_var_node(c, tv, line), line);
            sgcc_node_t *call = soft_call_node(c, soft_ll_helper(hn),
                                               soft_args3(outp, a1, cnt),
                                               sgcc_ty_void(c->u), line);
            sgcc_node_t head = {0}; sgcc_node_t *tail = &head;
            soft_list_add(&tail, soft_expr_stmt_node(c, call, line));
            soft_list_add(&tail, soft_expr_stmt_node(c, soft_var_node(c, tv, line), line));
            sgcc_node_t *se = soft_node(c, ND_STMT_EXPR, line);
            se->body = head.next; se->ty = res_ty;
            return se;
        }
        lhs = soft_convert_to(c, lhs, cty, line);
        rhs = soft_convert_to(c, rhs, cty, line);
        if (cmp) {
            const char *hn;
            if (k == ND_EQ) hn = "eq";
            else if (k == ND_NE) hn = "ne";
            else if (k == ND_LT) hn = cty->is_unsigned ? "ltu" : "lts";
            else hn = cty->is_unsigned ? "leu" : "les";
            sgcc_node_t *a1 = soft_addr_cast(c, lhs, line);
            sgcc_node_t *b1 = soft_addr_cast(c, rhs, line);
            return soft_call_node(c, soft_ll_helper(hn), soft_args2(c, a1, b1),
                                  sgcc_ty_int(c->u, false), line);
        }
        const char *hn = NULL;
        switch (k) {
        case ND_ADD: hn = "add"; break;
        case ND_SUB: hn = "sub"; break;
        case ND_MUL: hn = "mul"; break;
        case ND_DIV: hn = cty->is_unsigned ? "divu" : "div"; break;
        case ND_MOD: hn = cty->is_unsigned ? "modu" : "mod"; break;
        case ND_BITAND: hn = "and"; break;
        case ND_BITOR: hn = "or"; break;
        case ND_BITXOR: hn = "xor"; break;
        default: break;
        }
        if (!hn) return n;
        sgcc_node_t *a1 = soft_addr_cast(c, lhs, line);
        sgcc_node_t *b1 = soft_addr_cast(c, rhs, line);
        return soft_out_call2(c, soft_ll_helper(hn), a1, b1, cty, line);
    }
    n->lhs = lhs;
    n->rhs = rhs;
    return n;
}

/* ---- 式の変換 ---- */
static sgcc_node_t *soft_expr(soft_ctx_t *c, sgcc_node_t *n) {
    if (!n) return NULL;
    if (!n->ty) sgcc_add_type(c->u, n);
    switch (n->kind) {
    case ND_NUM:
        if (soft_is_mem(n->ty)) {
            if (n->ty->kind == TY_FLOAT || n->ty->kind == TY_DOUBLE) {
                if (n->ty->kind == TY_FLOAT)
                    return soft_const_obj_expr(c, n->ty,
                        (uint64_t)sgcc_f64_to_f32_bits(n->fval), n->line);
                return soft_float_const(c, n->ty, n->fval, n->line);
            }
            if (n->ty->kind == TY_LLONG)
                return soft_const_obj_expr(c, n->ty, (uint64_t)n->ival, n->line);
        }
        return n;
    case ND_VAR:
        return n;
    case ND_STR:
        return n;
    case ND_CPART:
        n->lhs = soft_expr(c, n->lhs);
        return n;
    case ND_MEMBER:
        n->lhs = soft_expr(c, n->lhs);
        return n;
    case ND_DEREF:
        n->lhs = soft_expr(c, n->lhs);
        if (!n->ty) sgcc_add_type(c->u, n);
        return n;
    case ND_ADDR:
        n->lhs = soft_expr(c, n->lhs);
        return n;
    case ND_CAST: {
        sgcc_node_t *e = soft_expr(c, n->lhs);
        return soft_convert_to(c, e, n->ty, n->line);
    }
    case ND_NEG: {
        sgcc_node_t *e = soft_expr(c, n->lhs);
        if (soft_is_fp(e->ty)) {
            sgcc_node_t *tmp = e;
            (void)tmp;
            return soft_out_call1_ptr(c, soft_fp_helper(e->ty, "neg"),
                                      e, e->ty, n->line);
        }
        if (soft_is_ll(e->ty)) {
            return soft_out_call1_ptr(c, soft_ll_helper("neg"), e, e->ty, n->line);
        }
        n->lhs = e;
        return n;
    }
    case ND_BITNOT: {
        sgcc_node_t *e = soft_expr(c, n->lhs);
        if (soft_is_ll(e->ty))
            return soft_out_call1_ptr(c, soft_ll_helper("not"), e, e->ty, n->line);
        n->lhs = e;
        return n;
    }
    case ND_LOGNOT: {
        sgcc_node_t *e = soft_expr(c, n->lhs);
        if (soft_is_mem(e->ty)) {
            sgcc_node_t *tr = soft_truth_call(c, e, n->line);
            sgcc_node_t *out = soft_node(c, ND_LOGNOT, n->line);
            out->lhs = tr;
            out->ty = sgcc_ty_int(c->u, false);
            return out;
        }
        n->lhs = e;
        return n;
    }
    case ND_LOGAND:
    case ND_LOGOR: {
        n->lhs = soft_cond(c, n->lhs, n->line);
        n->rhs = soft_cond(c, n->rhs, n->line);
        return n;
    }
    case ND_COMMA:
        n->lhs = soft_expr(c, n->lhs);
        n->rhs = soft_expr(c, n->rhs);
        return n;
    case ND_COND: {
        n->cond = soft_cond(c, n->cond, n->line);
        n->then_br = soft_expr(c, n->then_br);
        n->else_br = soft_expr(c, n->else_br);
        if (!n->ty) sgcc_add_type(c->u, n);
        if (soft_is_mem(n->ty) || soft_is_mem(n->then_br->ty) || soft_is_mem(n->else_br->ty)) {
            n->then_br = soft_convert_to(c, n->then_br, n->ty, n->line);
            n->else_br = soft_convert_to(c, n->else_br, n->ty, n->line);
        }
        return n;
    }
    case ND_ASSIGN: {
        n->lhs = soft_expr(c, n->lhs);
        if (n->lhs && n->lhs->kind == ND_VAR && n->lhs->var &&
            n->lhs->ty && soft_is_mem(n->lhs->ty) && n->rhs) {
            sgcc_node_t *opt = soft_lower_into(c, n->rhs, n->lhs->var,
                                               (sgcc_type_t *)n->lhs->ty, n->line);
            if (opt) return opt;
        }
        n->rhs = soft_expr(c, n->rhs);
        const sgcc_type_t *lty2 = n->lhs ? n->lhs->ty : NULL;
        if (lty2 && n->rhs && n->rhs->ty && soft_is_mem(lty2)) {
            n->rhs = soft_convert_to(c, n->rhs, (sgcc_type_t *)lty2, n->line);
            n->ty = (sgcc_type_t *)lty2;
            return n;
        }
        if (lty2 && n->rhs && n->rhs->ty && soft_is_mem(n->rhs->ty)) {
            n->rhs = soft_convert_to(c, n->rhs, (sgcc_type_t *)lty2, n->line);
            n->ty = (sgcc_type_t *)lty2;
            return n;
        }
        if (lty2) n->ty = (sgcc_type_t *)lty2;
        return n;
    }
    case ND_STMT_EXPR: {
        sgcc_node_t head = {0};
        sgcc_node_t *tail = &head;
        for (sgcc_node_t *s = n->body; s;) {
            sgcc_node_t *nx = s->next;
            s->next = NULL;
            soft_list_add(&tail, soft_stmt(c, s));
            s = nx;
        }
        n->body = head.next;
        if (!n->ty) sgcc_add_type(c->u, n);
        return n;
    }
    case ND_CALL: {
        if (n->lhs) n->lhs = soft_expr(c, n->lhs);
        const sgcc_type_t *fty = NULL;
        if (n->var && n->var->ty) fty = n->var->ty;
        else if (n->lhs && n->lhs->ty) fty = n->lhs->ty;
        if (fty && fty->kind == TY_PTR) fty = fty->base;
        if (fty && fty->kind != TY_FUNC) fty = NULL;
        sgcc_node_t *arg = n->args;
        int ai = 0;
        sgcc_node_t *new_args = NULL, *new_tail = NULL;
        while (arg) {
            sgcc_node_t *nx = arg->next;
            arg->next = NULL;
            if (!arg->ty) sgcc_add_type(c->u, arg);
            sgcc_type_t *orig_ty = arg->ty;
            sgcc_node_t *ta = soft_expr(c, arg);
            sgcc_type_t *target = NULL;
            if (fty && fty->has_proto && ai < fty->n_params && fty->param_tys)
                target = fty->param_tys[ai];
            else if (orig_ty) {
                if (orig_ty->kind == TY_FLOAT) target = sgcc_ty_double(c->u);
                else if (sgcc_ty_is_int(orig_ty)) {
                    int isz = c->tgt && c->tgt->int_size > 0 ? c->tgt->int_size : 4;
                    if (orig_ty->size < isz ||
                        (orig_ty->size == isz && orig_ty->is_unsigned && isz == 2))
                        target = sgcc_ty_int(c->u, orig_ty->size == isz && orig_ty->is_unsigned);
                    else if (orig_ty->kind == TY_BOOL || orig_ty->kind == TY_CHAR ||
                             orig_ty->kind == TY_SHORT || orig_ty->kind == TY_ENUM)
                        target = sgcc_ty_int(c->u, false);
                }
            }
            if (target) {
                if (soft_is_mem(target) || soft_is_mem(ta->ty))
                    ta = soft_convert_to(c, ta, target, n->line);
                else if (target->kind == TY_BOOL ||
                         target->kind == TY_INT || target->kind == TY_CHAR ||
                         target->kind == TY_SHORT || target->kind == TY_LONG ||
                         target->kind == TY_ENUM)
                    ta = soft_cast_node(c, ta, target, n->line);
            }
            if (!new_args) new_args = ta; else new_tail->next = ta;
            new_tail = ta;
            ta->next = NULL;
            arg = nx;
            ai++;
        }
        n->args = new_args;
        if (!n->ty) sgcc_add_type(c->u, n);
        if (n->ty && soft_is_byval_mem(n->ty)) {
            sgcc_obj_t *rv = soft_new_local(c, n->ty, "ret", n->line);
            n->ret_var = rv;
        }
        return n;
    }
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        return soft_binary(c, n);
    default:
        return n;
    }
}

/* ---- 変数（仮引数）の置き換え ---- */
static void soft_replace_var(sgcc_node_t *n, sgcc_obj_t *oldv, sgcc_obj_t *newv) {
    if (!n) return;
    if (n->kind == ND_VAR && n->var == oldv) {
        n->var = newv;
        n->ty = newv->ty;
    }
    soft_replace_var(n->lhs, oldv, newv);
    soft_replace_var(n->rhs, oldv, newv);
    soft_replace_var(n->cond, oldv, newv);
    soft_replace_var(n->then_br, oldv, newv);
    soft_replace_var(n->else_br, oldv, newv);
    soft_replace_var(n->init, oldv, newv);
    soft_replace_var(n->inc, oldv, newv);
    for (sgcc_node_t *s = n->body; s; s = s->next) soft_replace_var(s, oldv, newv);
    for (sgcc_node_t *a = n->args; a; a = a->next) soft_replace_var(a, oldv, newv);
}

/* ---- 文の変換 ---- */
static sgcc_node_t *soft_stmt(soft_ctx_t *c, sgcc_node_t *n) {
    if (!n) return NULL;
    switch (n->kind) {
    case ND_BLOCK: {
        sgcc_node_t head = {0};
        sgcc_node_t *tail = &head;
        for (sgcc_node_t *s = n->body; s;) {
            sgcc_node_t *nx = s->next;
            s->next = NULL;
            sgcc_node_t *t = soft_stmt(c, s);
            if (t) soft_list_add(&tail, t);
            s = nx;
        }
        n->body = head.next;
        return n;
    }
    case ND_EXPR_STMT:
        n->lhs = soft_expr(c, n->lhs);
        return n;
    case ND_RETURN: {
        const sgcc_type_t *ret = c->cur_ret;
        if (!n->lhs) return n;
        sgcc_node_t *e = soft_expr(c, n->lhs);
        if (!ret || ret->kind == TY_VOID) {
            n->lhs = e;
            return n;
        }
        if (soft_is_byval_mem(ret)) {
            sgcc_node_t *conv = soft_convert_to(c, e, (sgcc_type_t *)ret, n->line);
            sgcc_obj_t *hv = c->sret_var;
            if (!hv) { n->lhs = conv; return n; }
            sgcc_node_t *hvnode = soft_var_node(c, hv, n->line);
            sgcc_node_t *dst = soft_deref_node(c, hvnode, n->line);
            dst->ty = (sgcc_type_t *)ret;
            sgcc_node_t *asg = soft_node(c, ND_ASSIGN, n->line);
            asg->lhs = dst;
            asg->rhs = conv;
            asg->ty = (sgcc_type_t *)ret;
            sgcc_node_t *es = soft_expr_stmt_node(c, asg, n->line);
            sgcc_node_t *r2 = soft_node(c, ND_RETURN, n->line);
            r2->lhs = NULL;
            es->next = r2;
            sgcc_node_t *blk = soft_node(c, ND_BLOCK, n->line);
            blk->body = es;
            return blk;
        }
        if (e && e->ty && soft_is_mem(e->ty)) {
            /* 実数・整数への戻り値: スカラへ変換する */
            n->lhs = soft_convert_to(c, e, (sgcc_type_t *)ret, n->line);
            return n;
        }
        if (e && e->ty) soft_convert_to(c, e, (sgcc_type_t *)ret, n->line);
        n->lhs = e;
        return n;
    }
    case ND_IF:
        n->cond = soft_cond(c, n->cond, n->line);
        n->then_br = soft_stmt(c, n->then_br);
        if (n->else_br) n->else_br = soft_stmt(c, n->else_br);
        return n;
    case ND_WHILE:
        n->cond = soft_cond(c, n->cond, n->line);
        n->then_br = soft_stmt(c, n->then_br);
        return n;
    case ND_DO:
        n->then_br = soft_stmt(c, n->then_br);
        n->cond = soft_cond(c, n->cond, n->line);
        return n;
    case ND_FOR:
        if (n->init) n->init = soft_stmt(c, n->init);
        if (n->cond) n->cond = soft_cond(c, n->cond, n->line);
        if (n->inc) n->inc = soft_expr(c, n->inc);
        n->then_br = soft_stmt(c, n->then_br);
        return n;
    case ND_SWITCH:
        n->cond = soft_expr(c, n->cond);
        n->then_br = soft_stmt(c, n->then_br);
        return n;
    case ND_CASE:
    case ND_DEFAULT:
    case ND_LABEL:
    case ND_GOTO:
    case ND_BREAK:
    case ND_CONTINUE:
        if (n->lhs) n->lhs = soft_stmt(c, n->lhs);
        return n;
    default:
        return n;
    }
}

/* ---- 型にメモリ型が含まれるか ---- */
static bool soft_type_has_mem(const sgcc_type_t *t) {
    if (!t) return false;
    if (soft_is_mem(t)) return true;
    if (t->kind == TY_ARRAY || t->kind == TY_PTR) return soft_type_has_mem(t->base);
    if (t->kind == TY_STRUCT || t->kind == TY_UNION) {
        for (sgcc_member_t *m = t->members; m; m = m->next)
            if (soft_type_has_mem(m->ty)) return true;
    }
    if (t->kind == TY_FUNC) {
        if (soft_type_has_mem(t->ret_ty)) return true;
        for (int i = 0; i < t->n_params; i++)
            if (t->param_tys && soft_type_has_mem(t->param_tys[i])) return true;
    }
    return false;
}
static bool soft_node_uses_mem(const sgcc_node_t *n) {
    if (!n) return false;
    if (n->ty && soft_type_has_mem(n->ty)) return true;
    if (n->kind == ND_VAR && n->var && n->var->ty && soft_type_has_mem(n->var->ty)) return true;
    if (n->kind == ND_CALL) {
        const sgcc_type_t *ft = NULL;
        if (n->var && n->var->ty) ft = n->var->ty;
        else if (n->lhs && n->lhs->ty) ft = n->lhs->ty;
        if (ft && ft->kind == TY_PTR) ft = ft->base;
        if (ft && ft->kind == TY_FUNC && soft_type_has_mem(ft)) return true;
    }
    if (soft_node_uses_mem(n->lhs) || soft_node_uses_mem(n->rhs) ||
        soft_node_uses_mem(n->cond) || soft_node_uses_mem(n->then_br) ||
        soft_node_uses_mem(n->else_br) || soft_node_uses_mem(n->init) ||
        soft_node_uses_mem(n->inc)) return true;
    for (const sgcc_node_t *s = n->body; s; s = s->next)
        if (soft_node_uses_mem(s)) return true;
    for (const sgcc_node_t *a = n->args; a; a = a->next)
        if (soft_node_uses_mem(a)) return true;
    return false;
}

static const char *const k_soft_math_names[] = {
    "fabs", "sqrt", "floor", "ceil", "trunc", "round", "fmod", "remainder",
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sinh", "cosh",
    "tanh", "asinh", "acosh", "atanh", "exp", "exp2", "expm1", "log",
    "log2", "log10", "log1p", "pow", "hypot", "cbrt", "ldexp", "copysign",
    "fma", "sqrtf", "fabsf", NULL
};
static const char *const k_soft_stdio_names[] = {
    "printf", "sprintf", "snprintf", "vsnprintf", NULL
};
static bool soft_name_in(const char *name, const char *const *list) {
    if (!name) return false;
    for (int i = 0; list[i]; i++) if (strcmp(name, list[i]) == 0) return true;
    return false;
}
static bool soft_user_defines(const sgcc_unit_t *u, const char *name) {
    for (const sgcc_obj_t *g = u->globals; g; g = g->next)
        if (g->is_func && g->is_defined && g->name && strcmp(g->name, name) == 0)
            return true;
    return false;
}
/* x86 の実行時 printf は整数・文字列だけを扱える。浮動小数点や 64 ビット長の
 * 変換を含む書式のときだけ、sgcc の stdio 実行時へ切り替える。 */
static bool soft_x86_printf_ok(const sgcc_node_t *call) {
    const sgcc_node_t *fmt = call ? call->args : NULL;
    if (!fmt || fmt->kind != ND_VAR || !fmt->var || !fmt->var->init_data) return false;
    const unsigned char *p = fmt->var->init_data;
    int n = fmt->var->init_len;
    for (int i = 0; i < n && p[i]; i++) {
        if (p[i] != '%') continue;
        i++;
        if (i < n && p[i] == '%') continue;
        if (i < n && (p[i] == '-' || p[i] == '+' || p[i] == ' ' ||
                         p[i] == '#' || p[i] == '0' || p[i] == '.' ||
                         (p[i] >= '0' && p[i] <= '9') || p[i] == '*')) {
            // 小さい printf は旗・幅・精度を読み飛ばすだけなので、あれば完全な版を使う
            return false;
        }
        int ll = 0;
        if (i < n && (p[i] == 'l' || p[i] == 'j' || p[i] == 'z' || p[i] == 't' || p[i] == 'L')) {
            if (p[i] == 'l') { ll = 1; i++; if (i < n && p[i] == 'l') { ll = 2; i++; } }
            else { ll = 2; i++; }
        } else if (i < n && p[i] == 'h') {
            i++; if (i < n && p[i] == 'h') i++;
        }
        if (i < n) {
            char cv = (char)p[i];
            if (cv == 'f' || cv == 'F' || cv == 'e' || cv == 'E' ||
                cv == 'g' || cv == 'G' || cv == 'a' || cv == 'A') return false;
            if (ll >= 2 && cv != 'c' && cv != 's') return false;
        }
    }
    return true;
}
typedef struct { bool math, stdio; int io; } soft_needs_t;

// sgcc_soft_stdio.c の SGCC_IO の印。書式が読めなければ全部
enum {
    IO_FLT = 1, IO_LL = 2, IO_LONG = 4, IO_FLAGS = 8, IO_BUF = 16, IO_HEX = 32,
    IO_H = 64, IO_DEC = 128, IO_ALL = 255
};

static int soft_fmt_mask(const sgcc_node_t *f) {
    while ((f != NULL) && (f->kind == ND_CAST)) f = f->lhs;
    if (f == NULL) return IO_ALL;
    if (f->kind == ND_COND) {
        return (soft_fmt_mask(f->then_br) | soft_fmt_mask(f->else_br));
    }
    if ((f->kind == ND_ADDR) && (f->lhs != NULL)) f = f->lhs;
    // 書き替えられうる配列は見ない（文字列リテラルだけ）
    if ((f->kind != ND_VAR) || (f->var == NULL) || (f->var->init_data == NULL) ||
        (f->var->name == NULL) || (strncmp(f->var->name, ".Lstr", 5) != 0)) {
        return IO_ALL;
    }
    const char *p = (const char *)f->var->init_data;
    const char *e = (p + f->var->init_len);
    int m = 0;
    while ((p < e) && (*p != '\0')) {
        if (*p++ != '%') continue;
        while ((p < e) && (*p != '\0') && (strchr("-+ #0123456789.*", *p) != NULL)) {
            m |= IO_FLAGS;
            p++;
        }
        if (p >= e) break;
        bool ll = false;
        if (*p == 'h') {
            m |= IO_H;
            while (*p == 'h') p++;
        } else if ((*p == 'l') && (p[1] == 'l')) {
            ll = true;
            p += 2;
        } else if (*p == 'l') {
            m |= IO_LONG;
            p++;
        } else if ((*p == 'j') || (*p == 'L')) {
            ll = true;
            p++;
        } else if ((*p == 'z') || (*p == 't')) {
            m |= IO_DEC;
            p++;
        }
        const char cv = *p;
        if (cv == '\0') break;
        p++;
        if (strchr("aAeEfFgG", cv) != NULL) m |= IO_FLT;
        else if (strchr("diu", cv) != NULL) m |= (IO_DEC | (ll ? IO_LL : 0));
        else if (strchr("xXop", cv) != NULL) m |= (IO_DEC | IO_HEX | (ll ? IO_LL : 0));
    }
    return m;
}

// 標準ヘッダの中で static に定義された包み関数。書式は at 番目の引数
typedef struct { const char *name; int at; int m; } soft_fmt_fn_t;
static const soft_fmt_fn_t k_soft_fmt[] = {
    {"printf", 0, 0}, {"sprintf", 1, IO_BUF}, {"snprintf", 2, IO_BUF},
    {"vsnprintf", 2, IO_BUF}, {"vsprintf", 1, IO_BUF}, {"fprintf", 1, IO_BUF},
    {"vfprintf", 1, IO_BUF}, {"vprintf", 0, IO_BUF}
};
#define N_SOFT_FMT ((int)(sizeof(k_soft_fmt) / sizeof(k_soft_fmt[0])))

static const soft_fmt_fn_t *soft_fmt_fn(const char *name) {
    for (int i = 0; (name != NULL) && (i < N_SOFT_FMT); i++) {
        if (strcmp(name, k_soft_fmt[i].name) == 0) return &k_soft_fmt[i];
    }
    return NULL;
}

static int soft_call_mask(const sgcc_node_t *call) {
    const soft_fmt_fn_t *f = soft_fmt_fn(call->func_name);
    if (f == NULL) return IO_ALL;
    int at = f->at;
    const sgcc_node_t *a = call->args;
    while ((at > 0) && (a != NULL)) {
        a = a->next;
        at--;
    }
    return (f->m | soft_fmt_mask(a));
}
static void soft_scan_calls(sgcc_node_t *n, const sgcc_unit_t *u, soft_needs_t *ne) {
    if (!n) return;
    if (n->kind == ND_CALL && n->func_name) {
        if (soft_name_in(n->func_name, k_soft_math_names) &&
            !soft_user_defines(u, n->func_name)) ne->math = true;
        if (soft_name_in(n->func_name, k_soft_stdio_names) &&
            !soft_user_defines(u, n->func_name)) {
            if (u->target && u->target->name && strcmp(u->target->name, "x86") == 0 &&
                strcmp(n->func_name, "printf") == 0 && soft_x86_printf_ok(n)) {
                /* x86 の実行時 printf で足りる */
            } else {
                ne->stdio = true;
            }
            ne->io |= soft_call_mask(n);
        } else if (u->sys_stdio && (soft_fmt_fn(n->func_name) != NULL)) {
            ne->io |= soft_call_mask(n); // ヘッダの包み関数を呼ぶ側の書式
        }
    }
    if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_func && u->sys_stdio &&
        (soft_fmt_fn(n->var->name) != NULL)) {
        ne->io = IO_ALL;
    }
    if (n->kind == ND_VAR && n->var && n->var->is_func &&
        !soft_user_defines(u, n->var->name)) {
        if (soft_name_in(n->var->name, k_soft_math_names)) ne->math = true;
        if (soft_name_in(n->var->name, k_soft_stdio_names)) {
            ne->stdio = true;
            ne->io = IO_ALL;
        }
    }
    soft_scan_calls(n->lhs, u, ne);
    soft_scan_calls(n->rhs, u, ne);
    soft_scan_calls(n->cond, u, ne);
    soft_scan_calls(n->then_br, u, ne);
    soft_scan_calls(n->else_br, u, ne);
    soft_scan_calls(n->init, u, ne);
    soft_scan_calls(n->inc, u, ne);
    for (sgcc_node_t *x = n->body; x; x = x->next) soft_scan_calls(x, u, ne);
    for (sgcc_node_t *x = n->args; x; x = x->next) soft_scan_calls(x, u, ne);
}
static void soft_scan_needs(soft_ctx_t *c, soft_needs_t *ne) {
    memset(ne, 0, sizeof *ne);
    for (sgcc_obj_t *g = c->u->globals; g; g = g->next) {
        if (g->is_func && g->is_defined) {
            if (c->u->sys_stdio && (soft_fmt_fn(g->name) != NULL)) {
                // 包み関数の中の書式は引数のまま。種類は呼ぶ側で見ている
                ne->stdio = true;
                ne->io |= IO_BUF;
            } else {
                soft_scan_calls(g->body, c->u, ne);
            }
        }
        if (!g->is_func) {
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
                if (c->u->sys_stdio && (soft_fmt_fn(gr->sym_name) != NULL)) ne->io = IO_ALL;
            }
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
                if (soft_name_in(gr->sym_name, k_soft_math_names) &&
                    !soft_user_defines(c->u, gr->sym_name)) ne->math = true;
                if (soft_name_in(gr->sym_name, k_soft_stdio_names) &&
                    !soft_user_defines(c->u, gr->sym_name)) {
                    ne->stdio = true;
                    ne->io = IO_ALL;
                }
            }
        }
    }
}
// 実行時の名前。オブジェクト出力では使う書式の種類を末尾に付け、リンカーが要る分だけを
// 組んで末尾を外す（sgcc_elf_runtime_needs）
static void soft_std_name(char *out, size_t cap, const char *name, const sgcc_unit_t *u,
                          const soft_needs_t *ne) {
    if (u->to_object && (ne->io != IO_ALL) && soft_name_in(name, k_soft_stdio_names)) {
        snprintf(out, cap, "__sgcc_std_%s.m%d", name, ne->io);
    } else {
        snprintf(out, cap, "__sgcc_std_%s", name);
    }
}
static void soft_rename_calls(sgcc_node_t *n, const sgcc_unit_t *u,
                              soft_needs_t *ne) {
    if (!n) return;
    if (n->kind == ND_CALL && n->func_name) {
        if (soft_name_in(n->func_name, k_soft_math_names) &&
            !soft_user_defines(u, n->func_name)) {
            char nb[64];
            soft_std_name(nb, sizeof nb, n->func_name, u, ne);
            free(n->func_name);
            n->func_name = soft_strdup(nb);
            ne->math = true;
        } else if (soft_name_in(n->func_name, k_soft_stdio_names) &&
                   !soft_user_defines(u, n->func_name)) {
            bool is_x86 = u->target && u->target->name && strcmp(u->target->name, "x86") == 0;
            if (!is_x86 || ne->stdio ||
                !(strcmp(n->func_name, "printf") == 0 && soft_x86_printf_ok(n))) {
                char nb[64];
                soft_std_name(nb, sizeof nb, n->func_name, u, ne);
                free(n->func_name);
                n->func_name = soft_strdup(nb);
                ne->stdio = true;
            }
        }
    }
    soft_rename_calls(n->lhs, u, ne);
    soft_rename_calls(n->rhs, u, ne);
    soft_rename_calls(n->cond, u, ne);
    soft_rename_calls(n->then_br, u, ne);
    soft_rename_calls(n->else_br, u, ne);
    soft_rename_calls(n->init, u, ne);
    soft_rename_calls(n->inc, u, ne);
    for (sgcc_node_t *x = n->body; x; x = x->next) soft_rename_calls(x, u, ne);
    for (sgcc_node_t *x = n->args; x; x = x->next) soft_rename_calls(x, u, ne);
}
static void soft_rename_std(soft_ctx_t *c, soft_needs_t *ne) {
    /* プロトタイプだけのグローバル関数名と、初期値の再配置名を付け替える */
    for (sgcc_obj_t *g = c->u->globals; g; g = g->next) {
        if (!g->is_func || g->is_defined || !g->name) continue;
        if (!soft_name_in(g->name, k_soft_math_names) &&
            !soft_name_in(g->name, k_soft_stdio_names)) continue;
        if (soft_user_defines(c->u, g->name)) continue;
        if (soft_name_in(g->name, k_soft_math_names)) ne->math = true;
        if (soft_name_in(g->name, k_soft_stdio_names)) {
            bool is_x86 = c->u->target && c->u->target->name &&
                          strcmp(c->u->target->name, "x86") == 0;
            if (!is_x86 || ne->stdio) ne->stdio = true;
            else continue;
        }
        char nb[64];
        soft_std_name(nb, sizeof nb, g->name, c->u, ne);
        free(g->name);
        g->name = soft_strdup(nb);
    }
    for (sgcc_obj_t *g = c->u->globals; g; g = g->next) {
        if (g->is_func) continue;
        for (sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
            if (!gr->sym_name) continue;
            bool is_x86 = c->u->target && c->u->target->name &&
                          strcmp(c->u->target->name, "x86") == 0;
            if ((soft_name_in(gr->sym_name, k_soft_math_names) ||
                 (soft_name_in(gr->sym_name, k_soft_stdio_names) &&
                  (!is_x86 || ne->stdio))) &&
                !soft_user_defines(c->u, gr->sym_name)) {
                char nb[64];
                soft_std_name(nb, sizeof nb, gr->sym_name, c->u, ne);
                free(gr->sym_name);
                gr->sym_name = soft_strdup(nb);
            }
        }
    }
    for (sgcc_obj_t *g = c->u->globals; g; g = g->next) {
        if (g->is_func && g->is_defined)
            soft_rename_calls(g->body, c->u, ne);
    }
}

static bool soft_unit_needs(soft_ctx_t *c) {
    for (sgcc_obj_t *g = c->u->globals; g; g = g->next) {
        if (g->ty && soft_ty_has_struct_sig(g->ty)) return true;
        if (g->ty && soft_type_has_mem(g->ty)) {
            if (!g->is_func) return true;
        }
        if (g->is_func && g->is_defined) {
            sgcc_add_type(c->u, g->body);
            if (soft_type_has_mem(g->ty)) return true;
            if (soft_node_uses_mem(g->body)) return true;
            for (sgcc_obj_t *l = g->locals; l; l = l->next)
                if (l->ty && soft_type_has_mem(l->ty)) return true;
        }
    }
    return false;
}

/* 関数 1 本の前処理（メモリ型の仮引数・戻り値・本文） */
static void soft_prepare_function(soft_ctx_t *c, sgcc_obj_t *fn) {
    if (!fn || !fn->is_func || !fn->is_defined) return;
    c->cur_fn = fn;
    c->cur_ret = fn->ty ? fn->ty->ret_ty : NULL;
    c->sret_var = NULL;
    sgcc_add_type(c->u, fn->body);

    sgcc_node_t *prologue_head = NULL, *prologue_tail = NULL;
    sgcc_node_t dummy = {0};
    sgcc_node_t *dummy_tail = &dummy;
    (void)prologue_head; (void)prologue_tail;
    (void)dummy_tail;

    /* メモリ型の仮引数: 元の名前は局所へ移し、仮引数は番地を受け取る */
    if (fn->params) {
        sgcc_obj_t *plist[256];
        int np = 0;
        for (sgcc_obj_t *p = fn->params; p && np < 256; p = p->next) plist[np++] = p;
        for (int i = 0; i < np; i++) {
            sgcc_obj_t *po = plist[i];
            if (!po || !po->ty || !soft_is_byval_mem(po->ty)) continue;
            sgcc_type_t *orig = po->ty;
            sgcc_obj_t *lv = soft_new_local(c, orig, "arg", 0);
            soft_replace_var(fn->body, po, lv);
            po->ty = sgcc_ty_ptr(c->u, orig);
            /* プロローグ: lv = *po */
            sgcc_node_t *pv = soft_var_node(c, po, 0);
            sgcc_node_t *deref = soft_deref_node(c, pv, 0);
            deref->ty = orig;
            sgcc_node_t *asg = soft_node(c, ND_ASSIGN, 0);
            asg->lhs = soft_var_node(c, lv, 0);
            asg->rhs = deref;
            asg->ty = orig;
            sgcc_node_t *es = soft_expr_stmt_node(c, asg, 0);
            soft_list_add(&dummy_tail, es);
        }
    }
    /* メモリ型の戻り値: 先頭に隠しポインタ引数 H を足す */
    if (c->cur_ret && soft_is_byval_mem(c->cur_ret)) {
        sgcc_obj_t *h = (sgcc_obj_t *)calloc(1, sizeof(*h));
        char nm[64];
        snprintf(nm, sizeof nm, ".Lsoft_sret_%d", c->id++);
        h->name = soft_strdup(nm);
        h->ty = sgcc_ty_ptr(c->u, (sgcc_type_t *)c->cur_ret);
        h->is_local = true;
        h->next = NULL;
        /* fn->params の末尾（宣言順の先頭）に足す。locals の末尾と同じ */
        if (fn->params) {
            sgcc_obj_t *t = fn->params;
            while (t->next) t = t->next;
            t->next = h;
        } else {
            if (fn->locals) {
                sgcc_obj_t *t = fn->locals;
                while (t->next) t = t->next;
                t->next = h;
            } else {
                fn->locals = h;
            }
            fn->params = h;
        }
        c->sret_var = h;
    }
    /* プロローグを本文ブロックの先頭に挿入 */
    if (dummy.next && fn->body && fn->body->kind == ND_BLOCK) {
        sgcc_node_t *t = dummy.next;
        while (t->next) t = t->next;
        t->next = fn->body->body;
        fn->body->body = dummy.next;
    }
    /* 本文を変換 */
    fn->body = soft_stmt(c, fn->body);
    c->cur_fn = NULL;
    c->cur_ret = NULL;
    c->sret_var = NULL;
}

// node の中に関数 name への参照があるか
static bool soft_refers(const sgcc_node_t *n, const char *name) {
    if (n == NULL) return false;
    if ((n->func_name != NULL) && (strcmp(n->func_name, name) == 0)) return true;
    if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_func &&
        (strcmp(n->var->name, name) == 0)) {
        return true;
    }
    if (soft_refers(n->lhs, name) || soft_refers(n->rhs, name) ||
        soft_refers(n->cond, name) || soft_refers(n->then_br, name) ||
        soft_refers(n->else_br, name) || soft_refers(n->init, name) ||
        soft_refers(n->inc, name)) {
        return true;
    }
    for (const sgcc_node_t *x = n->body; x != NULL; x = x->next) {
        if (soft_refers(x, name)) return true;
    }
    for (const sgcc_node_t *x = n->args; x != NULL; x = x->next) {
        if (soft_refers(x, name)) return true;
    }
    return false;
}

// x86: 整数・文字列だけの printf の呼び出しを、小さい実行時の版へじかにつなぐ（2026-12-19。
// x86 も FILE つきの <stdio.h> を読むようになったので、つながないと 50KB の版が入る）
static sgcc_obj_t *soft_rt_printf_decl(sgcc_unit_t *u, const sgcc_obj_t *of) {
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if (g->is_func && (strcmp(g->name, "__sgcc_rt_printf") == 0)) return g;
    }
    sgcc_obj_t *d = (sgcc_obj_t *)calloc(1, sizeof(*d));
    d->name = soft_strdup("__sgcc_rt_printf");
    d->ty = of->ty;
    d->is_func = true;
    d->is_extern = true;
    d->next = u->globals;
    u->globals = d;
    return d;
}
static void soft_x86_small_printf(sgcc_unit_t *u, sgcc_node_t *n) {
    for (; n != NULL; n = n->next) {
        if ((n->kind == ND_CALL) && (n->func_name != NULL) && (n->var != NULL) &&
            (strcmp(n->func_name, "printf") == 0) && soft_x86_printf_ok(n)) {
            // 呼び出しの節は宣言も指すので、そちらも替える（元の宣言は使われなければ消える）
            n->var = soft_rt_printf_decl(u, n->var);
            if ((n->lhs != NULL) && (n->lhs->kind == ND_VAR)) n->lhs->var = n->var;
            free(n->func_name);
            n->func_name = soft_strdup("__sgcc_rt_printf");
        }
        sgcc_node_t *const kids[] = {n->lhs, n->rhs, n->cond, n->then_br, n->else_br,
                                     n->init, n->inc, n->body, n->args};
        for (unsigned i = 0; i < (sizeof kids / sizeof kids[0]); i++) {
            soft_x86_small_printf(u, kids[i]);
        }
    }
}

// ヘッダの printf は stdout を freopen で付け替えられるように FILE を通すので、受け場と
// malloc まで付いてくる。付け替えないプログラムでは、じかに書く版へつなぐ
void sgcc_stdio_prepare(sgcc_unit_t *u, const sgcc_opts_t *opts) {
    if ((u == NULL) || !u->sys_stdio || (opts == NULL)) return;
    if ((opts->opt_level == SGCC_O0) && (strcmp(u->target->name, "x86") != 0)) return;
    if (strcmp(u->target->name, "m33-sgx") == 0) return;
    bool reopen = false;
    for (const sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if (g->is_func && g->is_defined && soft_refers(g->body, "freopen")) reopen = true;
        for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
            if ((r->sym_name != NULL) && (strcmp(r->sym_name, "freopen") == 0)) reopen = true;
        }
    }
    if (!reopen && (strcmp(u->target->name, "x86") == 0)) {
        for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
            if (g->is_func && g->is_defined) soft_x86_small_printf(u, g->body);
        }
    }
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if (!g->is_func || !g->is_defined || (g->name == NULL)) continue;
        if (((strcmp(g->name, "printf") == 0) && !reopen) ||
            (strcmp(g->name, "sprintf") == 0) || (strcmp(g->name, "snprintf") == 0)) {
            g->is_defined = false;
            g->is_static = false;
            g->is_extern = true;
            g->body = NULL;
        }
    }
}

// まだ変換していない関数を変換する。実行時の定義は利用者の宣言（<math.h> の sqrt など）の
// 項目に入ることがあるので、並びの位置ではなく印で見分ける。定数の追加で並びの先頭が
// 動くので先に集める
static bool soft_prepare_new(soft_ctx_t *c) {
    int n = 0;
    for (const sgcc_obj_t *g = c->u->globals; g != NULL; g = g->next) {
        if (g->is_func && g->is_defined && !g->soft_done) n++;
    }
    if (n == 0) return false;
    sgcc_obj_t **fns = (sgcc_obj_t **)malloc((size_t)n * sizeof(*fns));
    int nf = 0;
    for (sgcc_obj_t *g = c->u->globals; g != NULL; g = g->next) {
        if (g->is_func && g->is_defined && !g->soft_done) {
            g->soft_done = true;
            fns[nf++] = g;
        }
    }
    for (int i = 0; i < nf; i++) soft_prepare_function(c, fns[i]);
    free(fns);
    return (nf != 0);
}

static void soft_need(sgcc_names_t *l, const char *name) {
    if ((name == NULL) || (strncmp(name, "__", 2) != 0)) return; // 実行時の名前は __ で始まる
    for (int i = 0; i < l->n; i++) {
        if (strcmp(l->names[i], name) == 0) return;
    }
    if (l->n >= l->cap) {
        l->cap = ((l->cap != 0) ? (l->cap * 2) : 64);
        l->names = (const char **)realloc(l->names, ((size_t)l->cap * sizeof(*l->names)));
    }
    l->names[l->n++] = name;
}

// node の中で呼んでいる名前（all_nodes は辿らない。捨てた節の名前はもう返してある）
static void soft_need_node(sgcc_names_t *l, const sgcc_node_t *n) {
    if (n == NULL) return;
    soft_need(l, n->func_name);
    if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_func) soft_need(l, n->var->name);
    soft_need_node(l, n->lhs);
    soft_need_node(l, n->rhs);
    soft_need_node(l, n->cond);
    soft_need_node(l, n->then_br);
    soft_need_node(l, n->else_br);
    soft_need_node(l, n->init);
    soft_need_node(l, n->inc);
    for (const sgcc_node_t *x = n->body; x != NULL; x = x->next) soft_need_node(l, x);
    for (const sgcc_node_t *x = n->args; x != NULL; x = x->next) soft_need_node(l, x);
}

// 実行時ソースのうち、いまのユニットが呼んでいる関数だけを足す。足した関数を変換すると
// 演算の関数の呼び出しが増えるので、増えなくなるまで演算のソースをくり返し読む
static bool soft_add_runtime(soft_ctx_t *c, bool core, bool math, int io, const sgcc_opts_t *opts) {
    // io は使う書式の種類。0 も「%s だけの printf」なので、stdio が要らないときは負にする
    sgcc_unit_t *const u = c->u;
    bool ok = true;
    for (bool first = true, more = true; ok && more; first = false) {
        const size_t len = ((core ? strlen(sgcc_soft_rt_src) : 0) +
                            ((first && math) ? strlen(sgcc_soft_lib_src) : 0) +
                            ((first && (io >= 0)) ? strlen(sgcc_soft_stdio_src) : 0));
        char *rt = (char *)malloc(len + 64); // 読むほうが返す
        sprintf(rt, "#define SGCC_BE %d\n#define SGCC_IO %d\n",
                (u->target->is_little_endian ? 0 : 1), io);
        if (core) strcat(rt, sgcc_soft_rt_src);
        if (first && math) strcat(rt, sgcc_soft_lib_src);
        if (first && (io >= 0)) strcat(rt, sgcc_soft_stdio_src);
        sgcc_gc_nodes(u); // 変換で捨てた節を返してから読む
        sgcc_names_t need = {0};
        for (int i = 0; i < u->n_reach_roots; i++) soft_need(&need, u->reach_roots[i]);
        for (const sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
            if (g->is_func && g->is_defined) soft_need_node(&need, g->body);
            for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
                soft_need(&need, r->sym_name);
            }
        }
        ok = sgcc_parse_add_source(u, rt, "<sgcc-soft-rt>", &need, opts, c->diag);
        free(need.names);
        more = (ok && soft_prepare_new(c) && core);
    }
    return ok;
}

void sgcc_soft_prepare(sgcc_unit_t *u, const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    if (!u || !u->target || !u->target->name) return;
    if (strcmp(u->target->name, "m33-sgx") == 0) return;
    soft_ctx_t c = {0};
    c.u = u;
    c.diag = diag;
    c.tgt = u->target;
    c.id = 0;
    bool mem_need = soft_unit_needs(&c);
    soft_needs_t needs;
    memset(&needs, 0, sizeof needs);
    soft_scan_needs(&c, &needs);
    if (!mem_need && !needs.math && !needs.stdio) return;
    if ((opts == NULL) || (opts->opt_level == SGCC_O0)) needs.io = IO_ALL;
    u->to_object = ((opts != NULL) && opts->emit_object);
    soft_rename_std(&c, &needs);

    // 使う側（利用者の関数 -> printf・数学関数 -> 演算）の順に変換して、呼んでいる分だけを読む。
    // 実行時を全部読んでから捨てていたので、printf の %f だけで 2.8MB 使っていた（2026-12-19）
    if (!soft_prepare_new(&c)) return;
    if (!(opts && opts->emit_object)) {
        // 整数だけの printf なら、ソフト演算の実行時は要らない
        const bool core = (mem_need || needs.math || ((needs.io & (IO_FLT | IO_LL)) != 0));
        (void)soft_add_runtime(&c, core, needs.math, (needs.stdio ? needs.io : -1), opts);
    }
}

// リンク時に、実行時（base + 必要なら math / stdio）だけのユニットを作る。
bool sgcc_soft_build_runtime(sgcc_unit_t *u, const sgcc_opts_t *opts,
                             bool need_math, int need_stdio,
                             sgcc_diag_t *diag) {
    if (!u || !u->target) return false;
    sgcc_opts_t zero_opts;
    if (!opts) { memset(&zero_opts, 0, sizeof zero_opts); opts = &zero_opts; }
    soft_ctx_t c = {0};
    c.u = u;
    c.diag = diag;
    c.tgt = u->target;
    c.id = 0;
    if (!soft_add_runtime(&c, true, need_math, need_stdio, opts)) return false;
    return !diag->has_error;
}

#include "sgcc_soft_vm.c"
