// sgcc_type.c — ターゲット非依存 C99 型システム (MIT License)
// 2026-12-14
#include "sgcc.h"
#include <stdlib.h>
#include <string.h>

static sgcc_type_t *alloc_ty(sgcc_unit_t *u, sgcc_ty_kind_t k, int sz, int al, bool is_u) {
    const bool basic = ((k <= TY_DOUBLE) && (k != TY_PTR));
    if (basic && (u->basic[k][is_u] != NULL)) return u->basic[k][is_u];
    sgcc_type_t *t = (sgcc_type_t *)calloc(1, sizeof(sgcc_type_t));
    if (!t) return NULL;
    if (basic) u->basic[k][is_u] = t;
    t->kind = k;
    t->size = sz;
    t->align = al;
    t->is_unsigned = is_u;
    t->next = u->all_types;
    u->all_types = t;
    return t;
}

sgcc_type_t *sgcc_ty_void(sgcc_unit_t *u)  { return alloc_ty(u, TY_VOID, 1, 1, false); }
sgcc_type_t *sgcc_ty_bool(sgcc_unit_t *u)  { return alloc_ty(u, TY_BOOL, 1, 1, true); }
sgcc_type_t *sgcc_ty_char(sgcc_unit_t *u, bool is_u) { return alloc_ty(u, TY_CHAR, 1, 1, is_u); }
sgcc_type_t *sgcc_ty_short(sgcc_unit_t *u, bool is_u) { return alloc_ty(u, TY_SHORT, 2, 2, is_u); }
sgcc_type_t *sgcc_ty_int(sgcc_unit_t *u, bool is_u) {
    int sz = (u->target && u->target->int_size > 0) ? u->target->int_size : 4;
    int al = (u->target && u->target->int_align > 0) ? u->target->int_align : sz;
    return alloc_ty(u, TY_INT, sz, al, is_u);
}

sgcc_type_t *sgcc_ty_long(sgcc_unit_t *u, bool is_u) {
    int sz = u->target ? u->target->long_size : 4;
    int al = u->target ? u->target->long_align : 4;
    return alloc_ty(u, TY_LONG, sz, al, is_u);
}

sgcc_type_t *sgcc_ty_llong(sgcc_unit_t *u, bool is_u) {
    return alloc_ty(u, TY_LLONG, 8, 8, is_u);
}

sgcc_type_t *sgcc_ty_float(sgcc_unit_t *u) {
    return alloc_ty(u, TY_FLOAT, 4, 4, false);
}

sgcc_type_t *sgcc_ty_double(sgcc_unit_t *u) {
    // 2026-12-14: 本物の 64 ビット倍精度（IEEE 754 binary64）。演算はファームの
    // double_funcs の表（RP2350 DCP の版）を呼ぶ。整列は AAPCS の 8 バイト
    int al = (u->target && u->target->double_align > 0) ? u->target->double_align : 8;
    return alloc_ty(u, TY_DOUBLE, 8, al, false);
}

sgcc_type_t *sgcc_ty_complex(sgcc_unit_t *u, sgcc_type_t *elem) {
    int es = (elem && elem->size > 0) ? elem->size : 8;
    int ea = (elem && elem->align > 0) ? elem->align : 8;
    sgcc_type_t *t = alloc_ty(u, TY_COMPLEX, es * 2, ea, false);
    if (t) t->base = elem;
    return t;
}

sgcc_type_t *sgcc_ty_struct(sgcc_unit_t *u, bool is_union) {
    sgcc_type_t *t = alloc_ty(u, is_union ? TY_UNION : TY_STRUCT, 0, 1, false);
    if (t) t->is_incomplete = true;
    return t;
}

sgcc_type_t *sgcc_ty_ptr(sgcc_unit_t *u, sgcc_type_t *base) {
    if ((base != NULL) && (base->ptr_to != NULL)) return base->ptr_to;
    int sz = u->target ? u->target->ptr_size : 4;
    int al = u->target ? u->target->ptr_align : 4;
    sgcc_type_t *t = alloc_ty(u, TY_PTR, sz, al, true);
    if (t) t->base = base;
    if (base != NULL) base->ptr_to = t;
    return t;
}

sgcc_type_t *sgcc_ty_array(sgcc_unit_t *u, sgcc_type_t *base, int len) {
    sgcc_type_t *t = alloc_ty(u, TY_ARRAY, base->size * len, base->align, false);
    if (t) {
        t->base = base;
        t->array_len = len;
    }
    return t;
}

// double -> float のビット列（最近接偶数への丸め、非正規化数も保つ）。整数だけで計算する:
// 実機のファームの d2f は非正規化数を 0 にするので、定数の変換にはそれを使わない（2026-12-15）
uint32_t sgcc_f64_to_f32_bits(double v) {
    uint64_t d = 0;
    memcpy(&d, &v, 8);
    uint32_t sign = (uint32_t)(d >> 32) & 0x80000000u;
    int e = (int)((d >> 52) & 0x7FF);
    uint64_t m = d & 0xFFFFFFFFFFFFFull;
    if (e == 0x7FF) // Inf / NaN（NaN は静かな NaN に）
        return sign | 0x7F800000u | (m ? (0x400000u | (uint32_t)(m >> 29)) : 0u);
    if (e == 0) return sign; // double の非正規化数は float では 0
    m |= 1ull << 52;           // 53 ビットの仮数（1.xxx）
    int fe = e - 1023 + 127;   // float の指数
    int shift = 29;            // 53 -> 24 ビット
    if (fe <= 0) {             // float の非正規化数
        shift += 1 - fe;
        fe = 0;
        if (shift > 63) return sign;
    }
    uint64_t q = m >> shift;
    uint64_t rem = m & ((1ull << shift) - 1u);
    uint64_t half = 1ull << (shift - 1);
    if (rem > half || (rem == half && (q & 1u))) q++;
    if (fe == 0) {
        // 丸めで最小の正規化数に上がったときも、q のビット 23 が指数 1 になる
        return sign | (uint32_t)q;
    }
    if (q >> 24) { q >>= 1; fe++; } // 丸めで桁が上がった
    if (fe >= 0xFF) return sign | 0x7F800000u;
    return sign | ((uint32_t)fe << 23) | ((uint32_t)q & 0x7FFFFFu);
}

// float のビット列 -> double（整数だけで組み立てる）
double sgcc_f32_bits_to_f64(uint32_t f) {
    uint64_t sign = (uint64_t)(f & 0x80000000u) << 32;
    int e = (int)((f >> 23) & 0xFF);
    uint64_t m = f & 0x7FFFFFu;
    uint64_t d;
    if (e == 0xFF) {
        d = sign | 0x7FF0000000000000ull | (m << 29);
    } else if (e == 0) {
        if (m == 0) {
            d = sign;
        } else {
            int de = 1023 - 126; // 非正規化数を正規化する
            while (!(m & 0x800000u)) { m <<= 1; de--; }
            d = sign | ((uint64_t)de << 52) | ((m & 0x7FFFFFu) << 29);
        }
    } else {
        d = sign | ((uint64_t)(e - 127 + 1023) << 52) | (m << 29);
    }
    double v;
    memcpy(&v, &d, 8);
    return v;
}

// double を float の精度に丸めた値（double で返す）
double sgcc_round_f32(double v) { return sgcc_f32_bits_to_f64(sgcc_f64_to_f32_bits(v)); }

sgcc_type_t *sgcc_ty_func(sgcc_unit_t *u, sgcc_type_t *ret) {
    sgcc_type_t *t = alloc_ty(u, TY_FUNC, 1, 1, false);
    if (t) t->ret_ty = ret;
    return t;
}

bool sgcc_ty_is_int(const sgcc_type_t *t) {
    if (!t) return false;
    return t->kind == TY_BOOL || t->kind == TY_CHAR || t->kind == TY_SHORT ||
           t->kind == TY_INT || t->kind == TY_LONG || t->kind == TY_LLONG ||
           t->kind == TY_ENUM;
}

bool sgcc_ty_is_float(const sgcc_type_t *t) {
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}

bool sgcc_ty_is_complex(const sgcc_type_t *t) {
    return t && t->kind == TY_COMPLEX;
}

bool sgcc_ty_is_ptr_like(const sgcc_type_t *t) {
    return t && (t->kind == TY_PTR || t->kind == TY_ARRAY);
}

static sgcc_type_t *int_ty_for_size(sgcc_unit_t *u, int sz, bool is_u) {
    int isz = (u->target && u->target->int_size > 0) ? u->target->int_size : 4;
    int lsz = (u->target && u->target->long_size > 0) ? u->target->long_size : 4;
    if (sz == isz) return sgcc_ty_int(u, is_u);
    if (sz == lsz) return sgcc_ty_long(u, is_u);
    if (sz == 8) return sgcc_ty_llong(u, is_u);
    if (sz == 2) return sgcc_ty_short(u, is_u);
    return sgcc_ty_int(u, is_u);
}

static sgcc_type_t *common_ty(sgcc_unit_t *u, sgcc_type_t *a, sgcc_type_t *b) {
    if (sgcc_ty_is_ptr_like(a)) return sgcc_ty_ptr(u, a->base);
    if (sgcc_ty_is_ptr_like(b)) return sgcc_ty_ptr(u, b->base);
    if (a->kind == TY_DOUBLE || b->kind == TY_DOUBLE) return sgcc_ty_double(u);
    if (a->kind == TY_FLOAT || b->kind == TY_FLOAT) return sgcc_ty_float(u);
    int isz = (u->target && u->target->int_size > 0) ? u->target->int_size : 4;
    if (a->size < isz) a = sgcc_ty_int(u, false);
    if (b->size < isz) b = sgcc_ty_int(u, false);
    if (a->size != b->size) return (a->size > b->size) ? a : b;
    return int_ty_for_size(u, a->size, a->is_unsigned || b->is_unsigned);
}

char *sgcc_intern(sgcc_intern_t *t, const char *s) {
    if ((t->n * 4u) >= (t->cap * 3u)) {
        const uint32_t nc = ((t->cap != 0u) ? (t->cap * 2u) : 256u);
        char **const nt = (char **)calloc(nc, sizeof(*nt));
        for (uint32_t i = 0; i < t->cap; i++) {
            if (t->tab[i] == NULL) continue;
            uint32_t h = 2166136261u;
            for (const char *p = t->tab[i]; *p != 0; p++) h = ((h ^ (uint8_t)*p) * 16777619u);
            while (nt[h & (nc - 1u)] != NULL) h++;
            nt[h & (nc - 1u)] = t->tab[i];
        }
        free(t->tab);
        t->tab = nt;
        t->cap = nc;
    }
    uint32_t h = 2166136261u;
    for (const char *p = s; *p != 0; p++) h = ((h ^ (uint8_t)*p) * 16777619u);
    for (;; h++) {
        char **const e = &t->tab[h & (t->cap - 1u)];
        if (*e == NULL) {
            const size_t n = (strlen(s) + 1u);
            *e = (char *)malloc(n);
            memcpy(*e, s, n);
            t->n++;
            return *e;
        }
        if (strcmp(*e, s) == 0) return *e;
    }
}

void sgcc_intern_free(sgcc_intern_t *t) {
    for (uint32_t i = 0; i < t->cap; i++) free(t->tab[i]);
    free(t->tab);
    memset(t, 0, sizeof(*t));
}

void sgcc_add_type(sgcc_unit_t *u, sgcc_node_t *node) {
    if (!node) return;
    sgcc_add_type(u, node->lhs);
    sgcc_add_type(u, node->rhs);
    sgcc_add_type(u, node->cond);
    sgcc_add_type(u, node->then_br);
    sgcc_add_type(u, node->else_br);
    sgcc_add_type(u, node->init);
    sgcc_add_type(u, node->inc);
    for (sgcc_node_t *n = node->body; n; n = n->next) sgcc_add_type(u, n);
    for (sgcc_node_t *n = node->args; n; n = n->next) sgcc_add_type(u, n);
    if (node->ty) return;

    switch (node->kind) {
    case ND_NUM:
        node->ty = sgcc_ty_int(u, false);
        return;
    case ND_VAR:
        node->ty = node->var ? node->var->ty : sgcc_ty_int(u, false);
        return;
    case ND_ADD:
    case ND_SUB:
    case ND_MUL:
    case ND_DIV:
    case ND_MOD:
    case ND_BITAND:
    case ND_BITOR:
    case ND_BITXOR:
        node->ty = common_ty(u, node->lhs->ty, node->rhs->ty);
        return;
    case ND_SHL:
    case ND_SHR:
    case ND_NEG:
    case ND_BITNOT: {
        int isz = (u->target && u->target->int_size > 0) ? u->target->int_size : 4;
        node->ty = node->lhs->ty->size < isz ? sgcc_ty_int(u, false) : node->lhs->ty;
        return;
    }
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE:
    case ND_LOGAND:
    case ND_LOGOR:
    case ND_LOGNOT:
        node->ty = sgcc_ty_int(u, false);
        return;
    case ND_ASSIGN:
        node->ty = node->lhs->ty;
        return;
    case ND_COMMA:
        node->ty = node->rhs->ty;
        return;
    case ND_COND:
        node->ty = common_ty(u, node->then_br->ty, node->else_br->ty);
        return;
    case ND_ADDR:
        if (node->lhs->ty->kind == TY_ARRAY)
            node->ty = sgcc_ty_ptr(u, node->lhs->ty->base);
        else
            node->ty = sgcc_ty_ptr(u, node->lhs->ty);
        return;
    case ND_DEREF:
        if (sgcc_ty_is_ptr_like(node->lhs->ty))
            node->ty = node->lhs->ty->base;
        else
            node->ty = sgcc_ty_int(u, false);
        return;
    case ND_CPART:
        if (node->lhs && node->lhs->ty && node->lhs->ty->kind == TY_COMPLEX)
            node->ty = node->lhs->ty->base;
        else
            node->ty = sgcc_ty_double(u);
        return;
    case ND_MEMBER:
        if (node->member && node->member->bit_width > 0) {
            // C99 6.3.1.1: ビットフィールドの整数格上げ。int に収まれば int、収まらなければ宣言した型
            int isz = (u->target && u->target->int_size > 0) ? u->target->int_size : 4;
            int ib = isz * 8;
            int w = node->member->bit_width;
            if (w < ib) node->ty = sgcc_ty_int(u, false);
            else if (w == ib) node->ty = sgcc_ty_int(u, node->member->ty && node->member->ty->is_unsigned);
            else node->ty = node->member->ty ? node->member->ty : sgcc_ty_int(u, false);
        } else {
            node->ty = node->member ? node->member->ty : sgcc_ty_int(u, false);
        }
        return;
    case ND_CAST:
        // node->ty はパーサで設定済みだが子ノードは上で再帰済み
        return;
    case ND_CALL:
        if (node->var && node->var->ty && node->var->ty->kind == TY_FUNC)
            node->ty = node->var->ty->ret_ty;
        else if (node->lhs && node->lhs->ty && node->lhs->ty->kind == TY_PTR &&
                 node->lhs->ty->base && node->lhs->ty->base->kind == TY_FUNC)
            node->ty = node->lhs->ty->base->ret_ty;
        else if (node->lhs && node->lhs->ty && node->lhs->ty->kind == TY_FUNC)
            node->ty = node->lhs->ty->ret_ty;
        else
            node->ty = sgcc_ty_int(u, false);
        return;
    case ND_STMT_EXPR: {
        sgcc_node_t *last = node->body;
        while (last && last->next) last = last->next;
        if (last && last->kind == ND_EXPR_STMT && last->lhs && last->lhs->ty)
            node->ty = last->lhs->ty;
        else
            node->ty = sgcc_ty_void(u);
        return;
    }
    default:
        node->ty = sgcc_ty_void(u);
        return;
    }
}

#include "sgcc_lower.inc"
#include "sgcc_opt.inc"
#include "sgcc_plan.inc"
