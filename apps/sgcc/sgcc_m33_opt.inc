// sgcc_m33_opt.inc — M33 の最適化つきのコード生成（-O1 / -Os、MIT License）
// 2026-12-18。target_m33.c が gen_expr の前で取り込む。
//   ・「軽い式」（32 ビット以下の整数・ポインタ・float だけで、呼び出しの無い式）は、
//     行き先のレジスタと使用中の r0〜r3 の組（u）を渡して直接組み立てる（gi）。
//   ・局所変数は、番地を取られない 32 ビット以下のものを r4〜r11 に割り付ける（-Os）。
//   ・シンボルの番地と大きな定数は関数の後ろのプールにまとめ、分岐とリテラルの
//     読み出しは、届くものを 16 ビットの命令に縮める（m33_fo_finish）。
//   ・asm と setjmp を使う関数は、前からの生成器（-O0 と同じ）に任せる。
//   r12 はこのファイルの emit の下請けだけが使う。

// ---- 命令の組み立ての下請け ----
static void op16(m33_ctx_t *c, uint32_t v) { emit16(&c->img, (uint16_t)v); }
static void op32(m33_ctx_t *c, uint32_t a, uint32_t b) {
    emit32_inst(&c->img, (uint16_t)a, (uint16_t)b);
}

static void o_mov(m33_ctx_t *c, int rd, int rm) {
    if (rd != rm) op16(c, (0x4600u | ((uint32_t)(rd & 8) << 4) | ((uint32_t)rm << 3) |
                           (uint32_t)(rd & 7)));
}

// Thumb-2 の即値の形にできれば 12 ビット、できなければ -1
static int o_modimm(uint32_t v) {
    const uint32_t b = (v & 0xFFu);
    if (v < 256u) return (int)v;
    if (v == (b | (b << 16))) return (int)(0x100u | b);
    if (v == (b * 0x01010101u)) return (int)(0x300u | b);
    const uint32_t h = ((v >> 8) & 0xFFu);
    if (v == ((h << 8) | (h << 24))) return (int)(0x200u | h);
    for (uint32_t r = 8; r < 32u; r++) {
        const uint32_t x = ((v << r) | (v >> (32u - r)));
        if ((x >= 0x80u) && (x <= 0xFFu)) return (int)((r << 7) | (x & 0x7Fu));
    }
    return -1;
}

enum { DP_AND = 0, DP_BIC = 1, DP_ORR = 2, DP_ORN = 3, DP_EOR = 4, DP_ADD = 8,
       DP_SUB = 13, DP_RSB = 14 };

static void o_dpi(m33_ctx_t *c, int op, int s, int rd, int rn, int imm12) {
    op32(c, (0xF000u | (((uint32_t)imm12 >> 11) << 10) | ((uint32_t)op << 5) |
             ((uint32_t)s << 4) | (uint32_t)rn),
         ((((uint32_t)imm12 >> 8) & 7u) << 12) | ((uint32_t)rd << 8) |
             ((uint32_t)imm12 & 0xFFu));
}

static void o_dpr(m33_ctx_t *c, int op, int s, int rd, int rn, int rm, int lsl) {
    op32(c, (0xEA00u | ((uint32_t)op << 5) | ((uint32_t)s << 4) | (uint32_t)rn),
         (((uint32_t)lsl >> 2) << 12) | ((uint32_t)rd << 8) |
             (((uint32_t)lsl & 3u) << 6) | (uint32_t)rm);
}

// ---- 関数の後ろのプール ----
static int o_lit(m33_ctx_t *c, const char *name, int32_t v) {
    for (int i = 0; i < c->n_olits; i++) {
        const m33_olit_t *l = &c->olits[i];
        if ((l->v == v) && ((l->name == NULL) == (name == NULL)) &&
            ((name == NULL) || (strcmp(l->name, name) == 0))) return i;
    }
    if (c->n_olits >= c->cap_olits) {
        const int nc = ((c->cap_olits != 0) ? (c->cap_olits * 2) : 32);
        m33_olit_t *n = (m33_olit_t *)realloc(c->olits, (size_t)nc * sizeof(*n));
        if (n == NULL) {
            sgcc_error(c->diag, NULL, 0, "out of memory");
            return 0;
        }
        c->olits = n;
        c->cap_olits = nc;
    }
    c->olits[c->n_olits].name = name;
    c->olits[c->n_olits].v = v;
    return c->n_olits++;
}

static void o_load_lit(m33_ctx_t *c, int rd, const char *name, int32_t v) {
    const int i = o_lit(c, name, v);
    m33_item_add(&c->img, c->img.len, 0, M33_IT_LIT, rd, i);
    op32(c, 0xF8DFu, ((uint32_t)rd << 12));
}

// フラグを壊してよい所でだけ使う
static void o_imm(m33_ctx_t *c, int rd, uint32_t v) {
    int m;
    if ((rd < 8) && (v < 256u)) {
        op16(c, (0x2000u | ((uint32_t)rd << 8) | v));
    } else if ((m = o_modimm(v)) >= 0) {
        o_dpi(c, DP_ORR, 0, rd, 15, m); // MOV.W
    } else if ((m = o_modimm(~v)) >= 0) {
        o_dpi(c, DP_ORN, 0, rd, 15, m); // MVN.W
    } else if (v <= 0xFFFFu) {
        t_movw(&c->img, rd, (uint16_t)v);
    } else {
        o_load_lit(c, rd, NULL, (int32_t)v);
    }
}

static void o_addi(m33_ctx_t *c, int rd, int rn, int32_t k) {
    const bool lo = ((rd < 8) && (rn < 8));
    const uint32_t a = ((k < 0) ? (0u - (uint32_t)k) : (uint32_t)k);
    const bool neg = (k < 0);
    int m;
    if (k == 0) {
        o_mov(c, rd, rn);
    } else if (lo && (a < 8u)) {
        op16(c, ((neg ? 0x1E00u : 0x1C00u) | (a << 6) | ((uint32_t)rn << 3) | (uint32_t)rd));
    } else if (lo && (rd == rn) && (a < 256u)) {
        op16(c, ((neg ? 0x3800u : 0x3000u) | ((uint32_t)rd << 8) | a));
    } else if (a < 4096u) {
        if (neg) t_subw(&c->img, rd, rn, a);
        else t_addw(&c->img, rd, rn, a);
    } else if ((m = o_modimm(a)) >= 0) {
        o_dpi(c, (neg ? DP_SUB : DP_ADD), 0, rd, rn, m);
    } else {
        o_imm(c, 12, (uint32_t)k);
        o_dpr(c, DP_ADD, 0, rd, rn, 12, 0);
    }
}

// 種類 t: 0 = LSL, 1 = LSR, 2 = ASR
static void o_shi(m33_ctx_t *c, int t, int rd, int rm, int k) {
    if (k == 0) {
        o_mov(c, rd, rm);
    } else if ((rd < 8) && (rm < 8)) {
        op16(c, (((uint32_t)t << 11) | ((uint32_t)k << 6) | ((uint32_t)rm << 3) | (uint32_t)rd));
    } else {
        op32(c, 0xEA4Fu, (((uint32_t)k >> 2) << 12) | ((uint32_t)rd << 8) |
                             (((uint32_t)k & 3u) << 6) | ((uint32_t)t << 4) | (uint32_t)rm);
    }
}

// UXTB / SXTB / UXTH / SXTH
static void o_ext(m33_ctx_t *c, int rd, int rm, int size, bool uns) {
    if ((rd < 8) && (rm < 8)) {
        const uint32_t b = ((size == 1) ? (uns ? 0xB2C0u : 0xB240u) : (uns ? 0xB280u : 0xB200u));
        op16(c, (b | ((uint32_t)rm << 3) | (uint32_t)rd));
    } else {
        const uint32_t b = ((size == 1) ? (uns ? 0xFA5Fu : 0xFA4Fu) : (uns ? 0xFA1Fu : 0xFA0Fu));
        op32(c, b, (0xF080u | ((uint32_t)rd << 8) | (uint32_t)rm));
    }
}

static void o_push1(m33_ctx_t *c, int r) { op16(c, (0xB400u | (1u << r))); }
static void o_pop1(m33_ctx_t *c, int r) { op16(c, (0xBC00u | (1u << r))); }

// ---- 型と節の見分け ----
static bool o_is_i(const sgcc_type_t *t) { // 32 ビット以下の整数・ポインタ（配列・関数は番地）
    if (t == NULL) return false;
    if ((t->kind == TY_ARRAY) || (t->kind == TY_FUNC) || (t->kind == TY_PTR)) return true;
    return (sgcc_ty_is_int(t) && (t->size >= 1) && (t->size <= 4));
}
static bool o_is_32(const sgcc_type_t *t) { return (o_is_i(t) || ty_is_f32(t)); }
static bool o_is_scalar(const sgcc_type_t *t) {
    return (o_is_32(t) && (t->kind != TY_ARRAY) && (t->kind != TY_FUNC));
}

static bool o_light(const sgcc_node_t *cn);

// 左辺値の番地が軽い式で作れるか
static bool o_light_lv(const sgcc_node_t *n) {
    if (n == NULL) return false;
    if (n->kind == ND_VAR) return (n->var != NULL);
    if (n->kind == ND_DEREF) return o_light(n->lhs);
    if (n->kind == ND_MEMBER) return ((n->member != NULL) && o_light_lv(n->lhs));
    return false;
}

static bool o_bf(const sgcc_node_t *n) {
    return ((n->kind == ND_MEMBER) && (n->member != NULL) && (n->member->bit_width > 0));
}

static bool o_light_calc(const sgcc_node_t *n) {
    if (!o_is_32(n->ty)) return false;
    switch (n->kind) {
    case ND_NUM:
        return true;
    case ND_VAR:
    case ND_DEREF:
        return o_light_lv(n);
    case ND_MEMBER:
        return (o_light_lv(n) &&
                ((!o_bf(n)) || ((n->member->bit_width + n->member->bit_offset) <= 32)));
    case ND_ADDR:
        return o_light_lv(n->lhs);
    case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
        return (o_light(n->lhs) &&
                ((n->kind != ND_BITNOT) || o_is_i(n->lhs->ty)));
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        return (o_light(n->lhs) && o_light(n->rhs));
    case ND_MOD: case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        return (o_light(n->lhs) && o_light(n->rhs) && o_is_i(n->lhs->ty) &&
                o_is_i(n->rhs->ty));
    case ND_LOGAND: case ND_LOGOR:
        return (o_light(n->lhs) && o_light(n->rhs));
    case ND_COMMA:
        return (o_light(n->lhs) && o_light(n->rhs));
    case ND_COND:
        return (o_light(n->cond) && o_light(n->then_br) && o_light(n->else_br) &&
                (ty_is_f32(n->ty) == ty_is_f32(n->then_br->ty)) &&
                (ty_is_f32(n->ty) == ty_is_f32(n->else_br->ty)));
    case ND_ASSIGN:
        return (o_is_scalar(n->lhs->ty) && o_light(n->rhs) && o_light_lv(n->lhs) &&
                ((!o_bf(n->lhs)) ||
                 ((n->lhs->member->bit_width + n->lhs->member->bit_offset) <= 32)));
    default:
        return false;
    }
}

static bool o_light(const sgcc_node_t *cn) {
    sgcc_node_t *n = (sgcc_node_t *)cn;
    if (n == NULL) return false;
    if (n->cg == 0) n->cg = (o_light_calc(n) ? 1u : 2u); // 同じ節を何度も調べない
    return (n->cg == 1);
}

static int o_var_reg(const sgcc_node_t *n) {
    return (((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_local) ? n->var->reg : 0);
}

// 型 from の値（32 ビットに広げてある）は、型 to としてもそのまま正しいか
static bool o_fits(const sgcc_type_t *from, const sgcc_type_t *to) {
    if ((from == NULL) || (to == NULL)) return true;
    if (ty_is_f32(from) != ty_is_f32(to)) return false;
    if (to->kind == TY_BOOL) return (from->kind == TY_BOOL);
    if ((to->size >= 4) || (!sgcc_ty_is_int(to))) return true;
    if (!sgcc_ty_is_int(from)) return false;
    if (from->size == to->size) return (from->is_unsigned == to->is_unsigned);
    return ((from->size < to->size) && (from->is_unsigned || (!to->is_unsigned)));
}

static bool o_is_01(const sgcc_node_t *n) {
    return ((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) ||
            (n->kind == ND_LE) || (n->kind == ND_LOGNOT) || (n->kind == ND_LOGAND) ||
            (n->kind == ND_LOGOR) || (n->ty->kind == TY_BOOL) ||
            ((n->kind == ND_NUM) && (!ty_is_f32(n->ty)) && ((n->ival & ~1ll) == 0)));
}

// 値が変わらない変換を剥がす
static const sgcc_node_t *o_peel(const sgcc_node_t *n) {
    while ((n->kind == ND_CAST) && o_is_32(n->ty) && o_is_32(n->lhs->ty) &&
           (o_fits(n->lhs->ty, n->ty) || ((n->ty->kind == TY_BOOL) && o_is_01(n->lhs)))) {
        n = n->lhs;
    }
    return n;
}

static bool o_is_k(const sgcc_node_t *n) {
    return ((n->kind == ND_NUM) && (!ty_is_f32(n->ty)));
}
static bool o_leaf(const sgcc_node_t *n) { return (o_is_k(n) || (o_var_reg(n) != 0)); }

static bool o_refs(const sgcc_node_t *n, int reg) {
    if (n == NULL) return false;
    if (o_var_reg(n) == reg) return true;
    return (o_refs(n->lhs, reg) || o_refs(n->rhs, reg) || o_refs(n->cond, reg) ||
            o_refs(n->then_br, reg) || o_refs(n->else_br, reg));
}

// n を変数のレジスタ reg へ直に組み立ててよいか（途中で書いても読み間違えないか）
static bool o_safe(const sgcc_node_t *n, int reg) {
    n = o_peel(n);
    if (!o_refs(n, reg)) return true;
    switch (n->kind) {
    case ND_VAR:
        return true;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD: case ND_BITAND:
    case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR: {
        const sgcc_node_t *l = o_peel(n->lhs), *r = o_peel(n->rhs);
        if (ty_is_f32(l->ty) || ty_is_f32(r->ty) || (!o_leaf(r))) return false;
        if (o_var_reg(r) == reg) return o_leaf(l);
        return o_safe(l, reg);
    }
    case ND_NEG: case ND_BITNOT: case ND_CAST: case ND_LOGNOT:
        return o_safe(n->lhs, reg);
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_LOGAND: case ND_LOGOR:
        return true; // 行き先へは最後に書くだけ
    case ND_COND:
        return (o_safe(n->then_br, reg) && o_safe(n->else_br, reg));
    case ND_DEREF: case ND_MEMBER: {
        if (o_bf(n)) return false;
        while (n->kind == ND_MEMBER) n = n->lhs;
        if (n->kind != ND_DEREF) return false;
        n = o_peel(n->lhs);
        if ((n->kind == ND_ADD) && o_is_k(o_peel(n->rhs))) n = o_peel(n->lhs);
        return (n->kind == ND_VAR);
    }
    default:
        return false;
    }
}

// ---- 作業のレジスタ（r0〜r3）----
typedef struct {
    int r;  // 値のあるレジスタ
    int sp; // 退避して使っているならそのレジスタ、でなければ -1
} opd_t;

static uint32_t o_bit(int r) { return (((r >= 0) && (r < 4)) ? (1u << r) : 0u); }

// u と own に無い r0〜r3。足りなければ own に無いものを退避して使う
static opd_t o_tmp(m33_ctx_t *c, uint32_t u, uint32_t own) {
    opd_t o = {0, -1};
    for (int r = 0; r <= c->tmax; r++) {
        if (((u | own) & (1u << r)) == 0) {
            o.r = r;
            return o;
        }
    }
    for (int r = c->tmax; r >= 0; r--) {
        if ((own & (1u << r)) == 0) {
            o.r = r;
            o.sp = r;
            o_push1(c, r);
            return o;
        }
    }
    sgcc_error(c->diag, NULL, 0, "expression is too complex");
    return o;
}

static void o_rel(m33_ctx_t *c, opd_t o) {
    if (o.sp >= 0) o_pop1(c, o.sp);
}

static void gi(m33_ctx_t *c, const sgcc_node_t *n, int rd, uint32_t u);
static void gv(m33_ctx_t *c, const sgcc_node_t *n);
static void o_assign(m33_ctx_t *c, const sgcc_node_t *n, int rd, uint32_t u);

// 式の値をどこかのレジスタに。hint があればそこへ作ってよい
static opd_t o_opd(m33_ctx_t *c, const sgcc_node_t *n, int hint, uint32_t u, uint32_t own) {
    n = o_peel(n);
    opd_t o = {o_var_reg(n), -1};
    if (o.r != 0) return o;
    if ((n->kind == ND_ASSIGN) && (o_var_reg(n->lhs) != 0)) {
        o_assign(c, n, -1, (u | own));
        o.r = o_var_reg(n->lhs);
        return o;
    }
    if (hint >= 0) o.r = hint;
    else o = o_tmp(c, u, own);
    gi(c, n, o.r, (u | own));
    return o;
}

// ---- 番地 ----
typedef struct {
    int base, idx, sh;
    int32_t off;
    opd_t ob, oi;
} amode_t;

static void o_am_rel(m33_ctx_t *c, const amode_t *a) {
    o_rel(c, a->oi);
    o_rel(c, a->ob);
}

// 添字つきの番地を base + off の形にする
static void o_am_flat(m33_ctx_t *c, amode_t *a, int hint, uint32_t u, uint32_t own) {
    if (a->idx < 0) return;
    int d = a->base;
    if (a->ob.r < 0) { // base は変数のレジスタなので書けない
        if ((a->oi.r >= 0)) {
            d = a->idx;
        } else {
            if (hint >= 0) a->ob.r = hint;
            else a->ob = o_tmp(c, u, own);
            d = a->ob.r;
        }
    }
    if ((a->sh == 0) && (d < 8) && (a->base < 8) && (a->idx < 8)) {
        op16(c, (0x1800u | ((uint32_t)a->idx << 6) | ((uint32_t)a->base << 3) | (uint32_t)d));
    } else {
        o_dpr(c, DP_ADD, 0, d, a->base, a->idx, a->sh);
    }
    a->base = d;
    a->idx = -1;
}

// 左辺値 n の番地。hint のレジスタは使ってよい（読み出しの行き先など）。
// ob.r / oi.r は、自分で作った（書いてよい）レジスタなら 0 以上
static amode_t o_am(m33_ctx_t *c, const sgcc_node_t *n, int hint, uint32_t u, uint32_t own) {
    amode_t a = {-1, -1, 0, 0, {-1, -1}, {-1, -1}};
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (sgcc_addr_const(n, &v, &off) && ((!v->is_local) || (v->reg == 0))) {
        if (v->is_local) {
            a.base = 7;
            a.off = ((c->fframe - v->offset) + off);
            return a;
        }
        if (hint >= 0) a.ob.r = hint;
        else a.ob = o_tmp(c, u, own);
        a.base = a.ob.r;
        const bool in = ((off >= 0) && (off < 4096));
        o_load_lit(c, a.base, v->name, (in ? 0 : off));
        a.off = (in ? off : 0);
        return a;
    }
    if (n->kind == ND_MEMBER) {
        a = o_am(c, n->lhs, hint, u, own);
        if ((a.idx >= 0) && (n->member->offset != 0)) o_am_flat(c, &a, hint, u, own);
        a.off += n->member->offset;
        return a;
    }
    if (n->kind != ND_DEREF) {
        sgcc_error(c->diag, NULL, n->line, "not an lvalue");
        return a;
    }
    const sgcc_node_t *p = o_peel(n->lhs);
    while (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && o_is_k(o_peel(p->rhs)) &&
           o_is_i(p->lhs->ty)) {
        const int32_t k = (int32_t)o_peel(p->rhs)->ival;
        a.off += ((p->kind == ND_ADD) ? k : -k);
        p = o_peel(p->lhs);
    }
    if ((p->kind == ND_ADD) && (a.off == 0)) {
        const sgcc_node_t *b = o_peel(p->lhs), *x = o_peel(p->rhs);
        int sh = 0;
        if ((!sgcc_ty_is_ptr_like(b->ty)) && sgcc_ty_is_ptr_like(x->ty)) {
            const sgcc_node_t *t = b;
            b = x;
            x = t;
        }
        if ((x->kind == ND_SHL) && o_is_k(o_peel(x->rhs)) &&
            (o_peel(x->rhs)->ival >= 0) && (o_peel(x->rhs)->ival <= 3)) {
            sh = (int)o_peel(x->rhs)->ival;
            x = o_peel(x->lhs);
        }
        // 手間のかかるほうを先に hint へ
        const opd_t none = {-1, -1};
        const int br = o_var_reg(b), xr = o_var_reg(x);
        a.ob = none;
        a.oi = none;
        if ((xr == 0) && (br != 0)) {
            a.oi = o_opd(c, x, hint, u, own);
            a.idx = a.oi.r;
            if ((a.idx != hint) && (a.oi.sp < 0) && (a.idx > c->tmax)) a.oi.r = -1;
            a.base = br;
        } else {
            opd_t o = o_opd(c, b, ((xr != hint) ? hint : -1), u, own);
            a.base = o.r;
            a.ob = o;
            if (br != 0) a.ob.r = -1;
            else if (o.r > c->tmax && (o.r != hint)) a.ob.r = -1;
            o = o_opd(c, x, -1, u, (own | o_bit(a.base)));
            a.idx = o.r;
            a.oi = o;
            if ((xr != 0) || (o.r > c->tmax)) a.oi.r = -1;
        }
        a.sh = sh;
        return a;
    }
    a.ob = o_opd(c, p, hint, u, own);
    a.base = a.ob.r;
    if ((a.ob.sp < 0) && (a.ob.r != hint) && (a.ob.r > c->tmax)) a.ob.r = -1;
    return a;
}

// 番地の値そのものを rd へ
static void o_lea(m33_ctx_t *c, const sgcc_node_t *lv, int rd, uint32_t u) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (sgcc_addr_const(lv, &v, &off) && (!v->is_local)) {
        o_load_lit(c, rd, v->name, off);
        return;
    }
    amode_t a = o_am(c, lv, rd, u, o_bit(rd));
    if (a.idx >= 0) {
        if ((a.sh == 0) && (rd < 8) && (a.base < 8) && (a.idx < 8)) {
            op16(c, (0x1800u | ((uint32_t)a.idx << 6) | ((uint32_t)a.base << 3) | (uint32_t)rd));
        } else {
            o_dpr(c, DP_ADD, 0, rd, a.base, a.idx, a.sh);
        }
        a.base = rd;
    }
    o_addi(c, rd, a.base, a.off);
    o_am_rel(c, &a);
}

// 読み書き。size 1/2/4、ld と sign で種類
static void o_mem(m33_ctx_t *c, int rt, const amode_t *a, int size, bool ld, bool sign) {
    static const uint16_t r16[8] = {0x5400u, 0x5200u, 0x5000u, 0x5C00u, 0x5A00u, 0x5800u,
                                    0x5600u, 0x5E00u}; // STRB STRH STR LDRB LDRH LDR LDRSB LDRSH
    static const uint16_t i32[8] = {0xF880u, 0xF8A0u, 0xF8C0u, 0xF890u, 0xF8B0u, 0xF8D0u,
                                    0xF990u, 0xF9B0u};
    const int lg = ((size == 1) ? 0 : ((size == 2) ? 1 : 2));
    const int k = (ld ? ((sign && (lg < 2)) ? (6 + lg) : (3 + lg)) : lg);
    const bool lo = ((rt < 8) && (a->base < 8));
    if (a->idx >= 0) {
        if (lo && (a->idx < 8) && (a->sh == 0)) {
            op16(c, ((uint32_t)r16[k] | ((uint32_t)a->idx << 6) | ((uint32_t)a->base << 3) |
                     (uint32_t)rt));
        } else {
            op32(c, ((uint32_t)(i32[k] & ~0x80u) | (uint32_t)a->base),
                 ((uint32_t)rt << 12) | ((uint32_t)a->sh << 4) | (uint32_t)a->idx);
        }
        return;
    }
    if (lo && (k < 6) && (a->off >= 0) && ((a->off & (size - 1)) == 0) &&
        ((a->off >> lg) < 32)) {
        static const uint16_t i16[6] = {0x7000u, 0x8000u, 0x6000u, 0x7800u, 0x8800u, 0x6800u};
        op16(c, ((uint32_t)i16[k] | ((uint32_t)(a->off >> lg) << 6) | ((uint32_t)a->base << 3) |
                 (uint32_t)rt));
    } else if ((a->off >= 0) && (a->off < 4096)) {
        op32(c, ((uint32_t)i32[k] | (uint32_t)a->base), ((uint32_t)rt << 12) | (uint32_t)a->off);
    } else if ((a->off < 0) && (a->off > -256)) {
        op32(c, ((uint32_t)(i32[k] & ~0x80u) | (uint32_t)a->base),
             ((uint32_t)rt << 12) | 0x0C00u | (uint32_t)(-a->off));
    } else {
        o_imm(c, 12, (uint32_t)a->off);
        op32(c, ((uint32_t)(i32[k] & ~0x80u) | (uint32_t)a->base), ((uint32_t)rt << 12) | 12u);
    }
}

// ---- 変換 ----
static void o_vmov_sr(m33_ctx_t *c, int s, int r) { // VMOV s<s>, r
    op32(c, (0xEE00u | ((uint32_t)s >> 1)), (((uint32_t)r << 12) | 0x0A10u | (((uint32_t)s & 1u) << 7)));
}
static void o_vmov_rs(m33_ctx_t *c, int r, int s) {
    op32(c, (0xEE10u | ((uint32_t)s >> 1)), (((uint32_t)r << 12) | 0x0A10u | (((uint32_t)s & 1u) << 7)));
}

static void o_set(m33_ctx_t *c, int rd, int cond) { // rd = cond ? 1 : 0
    if (rd < 8) {
        op16(c, (0xBF04u | ((uint32_t)cond << 4) | (((uint32_t)(cond ^ 1) & 1u) << 3)));
        op16(c, (0x2001u | ((uint32_t)rd << 8)));
        op16(c, (0x2000u | ((uint32_t)rd << 8)));
    } else {
        o_dpi(c, DP_ORR, 0, rd, 15, 0);
        op16(c, (0xBF08u | ((uint32_t)cond << 4)));
        o_dpi(c, DP_ORR, 0, rd, 15, 1);
    }
}

static void o_cmp0(m33_ctx_t *c, int r, const sgcc_type_t *t) {
    if (ty_is_f32(t)) {
        o_vmov_sr(c, 0, r);
        op32(c, 0xEEB5u, 0x0A40u); // VCMP.F32 s0, #0.0
        op32(c, 0xEEF1u, 0xFA10u); // VMRS APSR_nzcv, FPSCR
    } else if (r < 8) {
        op16(c, (0x2800u | ((uint32_t)r << 8)));
        c->cz_at = c->img.len; // すぐ後ろの分岐は CBZ / CBNZ にできる
    } else {
        o_dpi(c, DP_SUB, 1, 15, r, 0);
    }
}

// rd = (to)ra。どちらも 32 ビット以下
static void o_conv(m33_ctx_t *c, int rd, int ra, const sgcc_type_t *from, const sgcc_type_t *to) {
    if (o_fits(from, to)) {
        o_mov(c, rd, ra);
        return;
    }
    if (to->kind == TY_BOOL) {
        o_cmp0(c, ra, from);
        o_set(c, rd, COND_NE);
        return;
    }
    if (ty_is_f32(to)) {
        o_vmov_sr(c, 0, ra);
        op32(c, 0xEEB8u, (from->is_unsigned ? 0x0A40u : 0x0AC0u)); // VCVT.F32.{U32,S32} s0, s0
        o_vmov_rs(c, rd, 0);
        return;
    }
    if (ty_is_f32(from)) {
        o_vmov_sr(c, 0, ra);
        op32(c, (0xEEBDu - (to->is_unsigned ? 1u : 0u)), 0x0AC0u); // VCVT.{S32,U32}.F32
        o_vmov_rs(c, rd, 0);
        ra = rd;
        if (to->size >= 4) return;
    }
    o_ext(c, rd, ra, to->size, to->is_unsigned);
}

// ---- 比較と分岐 ----
// float の項を s<s> へ
static void o_to_s(m33_ctx_t *c, const sgcc_node_t *n, int s, int hint, uint32_t u, uint32_t own) {
    const opd_t o = o_opd(c, n, hint, u, own);
    o_vmov_sr(c, s, o.r);
    if (!ty_is_f32(n->ty)) {
        const uint32_t d = ((s == 0) ? 0xEEB8u : 0xEEF8u);
        op32(c, d, ((n->ty->is_unsigned ? 0x0A40u : 0x0AC0u) | ((s == 0) ? 0u : 0x20u)));
    }
    o_rel(c, o);
}

static bool o_heavy_ok(const sgcc_node_t *n) { return o_is_32(n->ty); }

// 二項の両辺を、レジスタ 2 つ（または定数）へ。重い式が入るのは u == 0 のときだけ
static void o_two(m33_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, int hint,
                  uint32_t u, uint32_t own, opd_t *a, opd_t *b) {
    const bool hl = (!o_light(l)), hr = (!o_light(r));
    if (hl || hr) {
        if (hl && hr) {
            gen_expr(c, l);
            op16(c, 0xB403u); // PUSH {r0, r1}
            gen_expr(c, r);
            op16(c, 0xBC06u); // POP {r1, r2}
            a->r = 1;
            b->r = 0;
            a->sp = -1;
            b->sp = -1;
        } else if (hl) {
            gen_expr(c, l);
            a->r = 0;
            a->sp = -1;
            *b = o_opd(c, r, -1, 1u, 1u);
        } else {
            gen_expr(c, r);
            b->r = 0;
            b->sp = -1;
            *a = o_opd(c, l, -1, 1u, 1u);
        }
        return;
    }
    const sgcc_node_t *pl = o_peel(l), *pr = o_peel(r);
    const int vr = ((hint > c->tmax) ? hint : 0); // 行き先が変数のレジスタ
    if (o_leaf(pl) && (!o_leaf(pr))) {
        *b = o_opd(c, pr, (((vr != 0) && (o_var_reg(pl) == vr)) ? -1 : hint), u, own);
        *a = o_opd(c, pl, -1, u, (own | o_bit(b->r)));
        if (a->sp >= 0) { // 外すときは逆の順なので入れ替えておく
            return;
        }
    } else {
        *a = o_opd(c, pl, (((vr != 0) && (o_var_reg(pr) == vr)) ? -1 : hint), u, own);
        *b = o_opd(c, pr, -1, u, (own | o_bit(a->r)));
    }
}

static void o_two_rel(m33_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, opd_t a, opd_t b) {
    if (o_light(l) && o_light(r) && o_leaf(o_peel(l)) && (!o_leaf(o_peel(r)))) {
        o_rel(c, a);
        o_rel(c, b);
    } else {
        o_rel(c, b);
        o_rel(c, a);
    }
}

static void o_cmp_rr(m33_ctx_t *c, int a, int b) {
    if ((a < 8) && (b < 8)) op16(c, (0x4280u | ((uint32_t)b << 3) | (uint32_t)a));
    else op16(c, (0x4500u | ((uint32_t)(a & 8) << 4) | ((uint32_t)b << 3) | (uint32_t)(a & 7)));
}

static void o_cmp_ri(m33_ctx_t *c, int a, uint32_t k) {
    int m;
    if ((a < 8) && (k < 256u)) {
        op16(c, (0x2800u | ((uint32_t)a << 8) | k));
        if (k == 0) c->cz_at = c->img.len;
    } else if ((m = o_modimm(k)) >= 0) {
        o_dpi(c, DP_SUB, 1, 15, a, m);
    } else if ((m = o_modimm(0u - k)) >= 0) {
        o_dpi(c, DP_ADD, 1, 15, a, m); // CMN（k は 0 と 0x80000000 ではない）
    } else {
        o_imm(c, 12, k);
        o_cmp_rr(c, a, 12);
    }
}

static bool o_is_cmp(const sgcc_node_t *n) {
    return ((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) || (n->kind == ND_LE));
}

// 比較 n のフラグを立て、成り立つ条件を返す
static int o_flags(m33_ctx_t *c, const sgcc_node_t *n, uint32_t u, uint32_t own) {
    const sgcc_node_t *l = n->lhs, *r = n->rhs;
    opd_t a, b;
    if (ty_is_f32(l->ty) || ty_is_f32(r->ty)) {
        o_two(c, l, r, -1, u, own, &a, &b);
        o_vmov_sr(c, 1, a.r);
        if (!ty_is_f32(l->ty)) op32(c, 0xEEF8u, (l->ty->is_unsigned ? 0x0A60u : 0x0AE0u));
        o_vmov_sr(c, 0, b.r);
        if (!ty_is_f32(r->ty)) op32(c, 0xEEB8u, (r->ty->is_unsigned ? 0x0A40u : 0x0AC0u));
        op32(c, 0xEEF4u, 0x0A40u); // VCMP.F32 s1, s0
        op32(c, 0xEEF1u, 0xFA10u);
        o_two_rel(c, l, r, a, b);
        return ((n->kind == ND_EQ) ? COND_EQ : ((n->kind == ND_NE) ? COND_NE :
                ((n->kind == ND_LT) ? COND_MI : COND_LS)));
    }
    const bool uns = ((sgcc_ty_is_ptr_like(l->ty) || (l->ty->is_unsigned && (l->ty->size >= 4))) ||
                      (sgcc_ty_is_ptr_like(r->ty) || (r->ty->is_unsigned && (r->ty->size >= 4))));
    const sgcc_node_t *pl = o_peel(l), *pr = o_peel(r);
    bool swap = false;
    if (o_is_k(pl) && (!o_is_k(pr))) {
        const sgcc_node_t *t = pl;
        pl = pr;
        pr = t;
        swap = true;
    }
    if (o_is_k(pr)) {
        const uint32_t k = (uint32_t)pr->ival;
        const bool eq = ((n->kind == ND_EQ) || (n->kind == ND_NE));
        if ((k == 0) && eq && (pl->kind == ND_BITAND) && o_light(pl) && o_is_k(o_peel(pl->rhs)) &&
            (o_modimm((uint32_t)o_peel(pl->rhs)->ival) >= 0)) {
            a = o_opd(c, pl->lhs, -1, u, own);
            o_dpi(c, DP_AND, 1, 15, a.r, o_modimm((uint32_t)o_peel(pl->rhs)->ival)); // TST
            o_rel(c, a);
            return ((n->kind == ND_EQ) ? COND_EQ : COND_NE);
        }
        if (o_light(pl)) {
            a = o_opd(c, pl, -1, u, own);
        } else {
            gen_expr(c, pl);
            a.r = 0;
            a.sp = -1;
        }
        o_cmp_ri(c, a.r, k);
        o_rel(c, a);
    } else {
        o_two(c, l, r, -1, u, own, &a, &b);
        o_cmp_rr(c, a.r, b.r);
        o_two_rel(c, l, r, a, b);
    }
    switch (n->kind) {
    case ND_EQ: return COND_EQ;
    case ND_NE: return COND_NE;
    case ND_LT:
        if (swap) return (uns ? COND_HI : COND_GT);
        return (uns ? COND_CC : COND_LT);
    default:
        if (swap) return (uns ? COND_CS : COND_GE);
        return (uns ? COND_LS : COND_LE);
    }
}

// 飛び先があとで決まる分岐の並び（置き場と条件を 1 組に）
static void o_jump(m33_ctx_t *c, u32_vec_t *jl, int cond) {
    u32_push(jl, c->img.len);
    u32_push(jl, ((uint32_t)cond | ((c->cz_at == c->img.len) ? 0x100u : 0u)));
    op32(c, 0xF000u, 0x8000u);
}
static void o_land(m33_ctx_t *c, u32_vec_t *jl, uint32_t to) {
    for (uint32_t i = 0; i < jl->n; i += 2) {
        const int cond = (int)(jl->offs[i + 1] & 15u);
        const bool cz = (((jl->offs[i + 1] & 0x100u) != 0) && (cond <= COND_NE));
        if (cond == COND_AL) patch_bw(&c->img, jl->offs[i], to, false);
        else m33_item_add(&c->img, jl->offs[i], to, (cz ? M33_IT_CZ : M33_IT_BCC), cond, 0);
    }
    free(jl->offs);
    memset(jl, 0, sizeof(*jl));
}

static bool o_is_cmp2(const sgcc_node_t *n);
static int o_flags2(m33_ctx_t *c, const sgcc_node_t *n);

// n の真偽が want のとき jl へ飛ぶ
static void o_branch(m33_ctx_t *c, const sgcc_node_t *n, bool want, u32_vec_t *jl, uint32_t u,
                     uint32_t own) {
    while ((n->kind == ND_CAST) && (n->ty->kind == TY_BOOL)) n = n->lhs;
    n = o_peel(n);
    if (o_is_k(n)) {
        if ((n->ival != 0) == want) o_jump(c, jl, COND_AL);
        return;
    }
    if (n->kind == ND_LOGNOT) {
        o_branch(c, n->lhs, (!want), jl, u, own);
        return;
    }
    if ((n->kind == ND_LOGAND) || (n->kind == ND_LOGOR)) {
        const bool any = ((n->kind == ND_LOGOR) == want); // どちらか一方で決まる
        if (any) {
            o_branch(c, n->lhs, want, jl, u, own);
            o_branch(c, n->rhs, want, jl, u, own);
        } else {
            u32_vec_t skip = {0};
            o_branch(c, n->lhs, (!want), &skip, u, own);
            o_branch(c, n->rhs, want, jl, u, own);
            o_land(c, &skip, c->img.len);
        }
        return;
    }
    int cond = COND_NE;
    if (o_is_cmp(n) && o_heavy_ok(n->lhs) && o_heavy_ok(n->rhs)) {
        cond = o_flags(c, n, u, own);
    } else if ((n->kind == ND_BITAND) && o_light(n) && o_is_k(o_peel(n->rhs)) &&
               (o_modimm((uint32_t)o_peel(n->rhs)->ival) >= 0)) {
        const opd_t a = o_opd(c, n->lhs, -1, u, own);
        o_dpi(c, DP_AND, 1, 15, a.r, o_modimm((uint32_t)o_peel(n->rhs)->ival));
        o_rel(c, a);
    } else if (o_light(n)) {
        const opd_t a = o_opd(c, n, -1, u, own);
        o_cmp0(c, a.r, n->ty);
        o_rel(c, a);
    } else if (o_is_cmp2(n)) {
        cond = o_flags2(c, n);
    } else {
        gen_expr(c, n);
        emit_cmp_zero(c, n->ty);
        if (o_is_i(n->ty)) c->cz_at = c->img.len;
    }
    o_jump(c, jl, (want ? cond : (cond ^ 1)));
}

// ---- 演算 ----
static void o_op_rr(m33_ctx_t *c, sgcc_node_kind_t k, int rd, int a, int b, bool uns) {
    const bool lo = ((rd < 8) && (a < 8) && (b < 8));
    uint32_t h = 0;
    int dp = -1;
    switch (k) {
    case ND_ADD:
        if (lo) op16(c, (0x1800u | ((uint32_t)b << 6) | ((uint32_t)a << 3) | (uint32_t)rd));
        else o_dpr(c, DP_ADD, 0, rd, a, b, 0);
        return;
    case ND_SUB:
        if (lo) op16(c, (0x1A00u | ((uint32_t)b << 6) | ((uint32_t)a << 3) | (uint32_t)rd));
        else o_dpr(c, DP_SUB, 0, rd, a, b, 0);
        return;
    case ND_MUL:
        if (lo && ((rd == a) || (rd == b))) {
            op16(c, (0x4340u | ((uint32_t)((rd == a) ? b : a) << 3) | (uint32_t)rd));
        } else {
            op32(c, (0xFB00u | (uint32_t)a), (0xF000u | ((uint32_t)rd << 8) | (uint32_t)b));
        }
        return;
    case ND_DIV:
        op32(c, ((uns ? 0xFBB0u : 0xFB90u) | (uint32_t)a),
             (0xF0F0u | ((uint32_t)rd << 8) | (uint32_t)b));
        return;
    case ND_MOD:
        op32(c, ((uns ? 0xFBB0u : 0xFB90u) | (uint32_t)a), (0xFCF0u | (uint32_t)b));
        op32(c, 0xFB0Cu, (((uint32_t)a << 12) | ((uint32_t)rd << 8) | 0x10u | (uint32_t)b));
        return;
    case ND_BITAND: h = 0x4000u; dp = DP_AND; break;
    case ND_BITOR: h = 0x4300u; dp = DP_ORR; break;
    case ND_BITXOR: h = 0x4040u; dp = DP_EOR; break;
    case ND_SHL: case ND_SHR: {
        const uint32_t t = ((k == ND_SHL) ? 0u : (uns ? 1u : 2u));
        if (lo && (rd == a)) {
            op16(c, (((t == 0) ? 0x4080u : ((t == 1) ? 0x40C0u : 0x4100u)) | ((uint32_t)b << 3) |
                     (uint32_t)rd));
        } else {
            op32(c, (0xFA00u | (t << 5) | (uint32_t)a),
                 (0xF000u | ((uint32_t)rd << 8) | (uint32_t)b));
        }
        return;
    }
    default:
        sgcc_error(c->diag, NULL, 0, "unsupported expression node %d", (int)k);
        return;
    }
    if (lo && ((rd == a) || (rd == b))) {
        op16(c, (h | ((uint32_t)((rd == a) ? b : a) << 3) | (uint32_t)rd));
    } else {
        o_dpr(c, dp, 0, rd, a, b, 0);
    }
}

// rd = a op k。できたら true
static bool o_op_ri(m33_ctx_t *c, sgcc_node_kind_t k, int rd, int a, uint32_t v, bool uns) {
    int m = o_modimm(v);
    switch (k) {
    case ND_ADD: o_addi(c, rd, a, (int32_t)v); return true;
    case ND_SUB: o_addi(c, rd, a, (int32_t)(0u - v)); return true;
    case ND_SHL: case ND_SHR:
        if (v > 31u) return false;
        o_shi(c, ((k == ND_SHL) ? 0 : (uns ? 1 : 2)), rd, a, (int)v);
        return true;
    case ND_BITAND:
        if ((v == 0xFFu) || (v == 0xFFFFu)) {
            o_ext(c, rd, a, ((v == 0xFFu) ? 1 : 2), true);
            return true;
        }
        if (m >= 0) {
            o_dpi(c, DP_AND, 0, rd, a, m);
            return true;
        }
        m = o_modimm(~v);
        if (m < 0) return false;
        o_dpi(c, DP_BIC, 0, rd, a, m);
        return true;
    case ND_BITOR:
        if (m < 0) return false;
        o_dpi(c, DP_ORR, 0, rd, a, m);
        return true;
    case ND_BITXOR:
        if (v == 0xFFFFFFFFu) {
            o_dpr(c, DP_ORN, 0, rd, 15, a, 0);
            return true;
        }
        if (m < 0) return false;
        o_dpi(c, DP_EOR, 0, rd, a, m);
        return true;
    default:
        return false;
    }
}

// 32 ビット以下の二項演算。片方が重い式でもよい（u == 0 のとき）
static void o_bin(m33_ctx_t *c, const sgcc_node_t *n, int rd, uint32_t u) {
    const sgcc_node_t *l = n->lhs, *r = n->rhs;
    const uint32_t own = o_bit(rd);
    opd_t a = {0, -1}, b = {0, -1};
    if (ty_is_f32(l->ty) || ty_is_f32(r->ty)) {
        static const uint16_t h1[4] = {0xEE30u, 0xEE30u, 0xEE20u, 0xEE80u};
        static const uint16_t h2[4] = {0x0A80u, 0x0AC0u, 0x0A80u, 0x0A80u};
        const int k = ((n->kind == ND_ADD) ? 0 : ((n->kind == ND_SUB) ? 1 :
                       ((n->kind == ND_MUL) ? 2 : 3)));
        o_two(c, l, r, ((rd <= c->tmax) ? rd : -1), u, own, &a, &b);
        o_vmov_sr(c, 1, a.r);
        if (!ty_is_f32(l->ty)) op32(c, 0xEEF8u, (l->ty->is_unsigned ? 0x0A60u : 0x0AE0u));
        o_vmov_sr(c, 0, b.r);
        if (!ty_is_f32(r->ty)) op32(c, 0xEEB8u, (r->ty->is_unsigned ? 0x0A40u : 0x0AC0u));
        op32(c, h1[k], h2[k]); // s0 = s1 op s0
        o_vmov_rs(c, rd, 0);
        o_two_rel(c, l, r, a, b);
        return;
    }
    const bool uns = n->ty->is_unsigned;
    const sgcc_node_t *pl = o_peel(l), *pr = o_peel(r);
    const bool com = ((n->kind == ND_ADD) || (n->kind == ND_MUL) || (n->kind == ND_BITAND) ||
                      (n->kind == ND_BITOR) || (n->kind == ND_BITXOR));
    if (com && o_is_k(pl) && (!o_is_k(pr))) {
        const sgcc_node_t *t = pl;
        pl = pr;
        pr = t;
        l = pl;
        r = pr;
    }
    if (o_is_k(pr) && (n->kind != ND_MUL) && (n->kind != ND_DIV) && (n->kind != ND_MOD)) {
        const uint32_t v = (uint32_t)pr->ival;
        const bool sh = ((n->kind == ND_SHL) || (n->kind == ND_SHR));
        if ((sh && (v <= 31u)) || (n->kind == ND_ADD) || (n->kind == ND_SUB) ||
            ((!sh) && ((o_modimm(v) >= 0) ||
                       ((n->kind == ND_BITAND) && ((v == 0xFFFFu) || (o_modimm(~v) >= 0)))))) {
            if (o_light(pl)) a = o_opd(c, pl, rd, u, own);
            else gen_expr(c, pl);
            if (!o_op_ri(c, n->kind, rd, a.r, v, uns)) {
                sgcc_error(c->diag, NULL, n->line, "internal error: immediate operand");
            }
            o_rel(c, a);
            return;
        }
    }
    if ((n->kind == ND_SUB) && o_is_k(pl) && o_light(pr) && (o_modimm((uint32_t)pl->ival) >= 0)) {
        a = o_opd(c, pr, rd, u, own);
        if ((pl->ival == 0) && (rd < 8) && (a.r < 8)) {
            op16(c, (0x4240u | ((uint32_t)a.r << 3) | (uint32_t)rd));
        } else {
            o_dpi(c, DP_RSB, 0, rd, a.r, o_modimm((uint32_t)pl->ival));
        }
        o_rel(c, a);
        return;
    }
    o_two(c, l, r, rd, u, own, &a, &b);
    o_op_rr(c, n->kind, rd, a.r, b.r, uns);
    o_two_rel(c, l, r, a, b);
}

// ビットフィールドを取り出す: rd = (rs >> bo) の w ビット
static void o_bfx(m33_ctx_t *c, int rd, int rs, const sgcc_member_t *m) {
    const bool uns = (m->ty->is_unsigned || (m->ty->kind == TY_BOOL));
    if (m->bit_width >= 32) {
        o_mov(c, rd, rs);
        return;
    }
    op32(c, ((uns ? 0xF3C0u : 0xF340u) | (uint32_t)rs),
         ((((uint32_t)m->bit_offset >> 2) << 12) | ((uint32_t)rd << 8) |
          (((uint32_t)m->bit_offset & 3u) << 6) | (uint32_t)(m->bit_width - 1)));
}

// *p++ / *p-- なら、p のレジスタ（足す数は *k）。でなければ 0
static int o_postinc(const sgcc_node_t *n, int *k) {
    if ((n->kind != ND_DEREF) || (!o_is_scalar(n->ty))) return 0;
    const sgcc_node_t *s = o_peel(n->lhs);
    if (((s->kind != ND_ADD) && (s->kind != ND_SUB)) || (!o_is_k(o_peel(s->rhs)))) return 0;
    const sgcc_node_t *a = o_peel(s->lhs);
    if (a->kind != ND_ASSIGN) return 0;
    const int r = o_var_reg(a->lhs);
    const sgcc_node_t *v = o_peel(a->rhs);
    if ((r == 0) || ((v->kind != ND_ADD) && (v->kind != ND_SUB)) ||
        (o_var_reg(o_peel(v->lhs)) != r) || (!o_is_k(o_peel(v->rhs)))) return 0;
    const int64_t back = ((s->kind == ND_ADD) ? 1 : -1) * o_peel(s->rhs)->ival;
    const int64_t add = ((v->kind == ND_ADD) ? 1 : -1) * o_peel(v->rhs)->ival;
    if ((back != -add) || (add == 0) || (add <= -256) || (add >= 256)) return 0;
    *k = (int)add;
    return r;
}

static void o_mem_post(m33_ctx_t *c, int rt, int rn, int k, int size, bool ld, bool sign) {
    const int lg = ((size == 1) ? 0 : ((size == 2) ? 1 : 2));
    const uint32_t h = (0xF800u | ((uint32_t)lg << 5) | (ld ? 0x10u : 0u) |
                        ((ld && sign && (lg < 2)) ? 0x100u : 0u));
    op32(c, (h | (uint32_t)rn),
         (((uint32_t)rt << 12) | 0x0900u | ((k > 0) ? 0x200u : 0u) |
          (uint32_t)((k > 0) ? k : -k)));
}

// 代入。rd が 0 以上なら値も rd へ（-1 なら値は要らない）
static void o_assign(m33_ctx_t *c, const sgcc_node_t *n, int rd, uint32_t u) {
    const sgcc_node_t *l = n->lhs, *r = n->rhs;
    const uint32_t own = o_bit(rd);
    const sgcc_type_t *lt = l->ty;
    const int vr = o_var_reg(l);
    if (vr != 0) {
        const sgcc_node_t *p = o_peel(r);
        if (o_fits(p->ty, lt) || o_fits(r->ty, lt) || ((lt->kind == TY_BOOL) && o_is_01(r))) {
            if (o_safe(p, vr)) {
                gi(c, p, vr, (u | own));
            } else {
                const opd_t t = o_opd(c, p, rd, u, own);
                o_mov(c, vr, t.r);
                o_rel(c, t);
            }
        } else {
            const opd_t t = o_opd(c, r, rd, u, own);
            o_conv(c, vr, t.r, r->ty, lt);
            o_rel(c, t);
        }
        if (rd >= 0) o_mov(c, rd, vr);
        return;
    }
    // 値。書くだけなら狭める変換は要らない（STRB / STRH が下の桁だけを書く）
    const bool bf = o_bf(l);
    const bool isb = ((bf ? l->member->ty->kind : lt->kind) == TY_BOOL);
    const bool fcv = (ty_is_f32(r->ty) != ty_is_f32(lt));
    opd_t v;
    if (isb || fcv || ((rd >= 0) && (!o_fits(r->ty, lt)))) {
        v = o_opd(c, r, rd, u, own);
        const int from = v.r;
        if ((v.r > 3) && (v.r != rd)) { // 変数のレジスタは書き替えない
            if (rd >= 0) v.r = rd;
            else v = o_tmp(c, u, own);
        }
        o_conv(c, v.r, from, r->ty, (bf ? l->member->ty : lt));
    } else {
        const sgcc_node_t *p = o_peel(r);
        // (狭い型)x を同じ幅へ書くだけなら、変換の中身をそのまま書く
        while ((rd < 0) && (!bf) && (p->kind == ND_CAST) && (lt->size < 4) &&
               (p->ty->size >= lt->size) && (p->ty->kind != TY_BOOL) && o_is_i(p->ty) &&
               o_is_i(p->lhs->ty)) {
            p = o_peel(p->lhs);
        }
        v = o_opd(c, p, rd, u, own);
    }
    uint32_t mine = (own | o_bit(v.r));
    if (bf) {
        amode_t a = o_am(c, l, -1, u, mine);
        o_am_flat(c, &a, -1, u, mine);
        const opd_t t = o_tmp(c, u, (mine | o_bit(a.base)));
        o_mem(c, t.r, &a, 4, true, false);
        const uint32_t msb = (uint32_t)(l->member->bit_offset + l->member->bit_width - 1);
        op32(c, (0xF360u | (uint32_t)v.r),
             ((((uint32_t)l->member->bit_offset >> 2) << 12) | ((uint32_t)t.r << 8) |
              (((uint32_t)l->member->bit_offset & 3u) << 6) | msb)); // BFI
        o_mem(c, t.r, &a, 4, false, false);
        if (rd >= 0) o_bfx(c, rd, t.r, l->member);
        o_rel(c, t);
        o_am_rel(c, &a);
        o_rel(c, v);
        return;
    }
    int k = 0;
    const int pi = o_postinc(l, &k);
    if ((pi != 0) && (pi != v.r)) {
        o_mem_post(c, v.r, pi, k, lt->size, false, false);
    } else {
        const amode_t a = o_am(c, l, -1, u, mine);
        o_mem(c, v.r, &a, lt->size, false, false);
        o_am_rel(c, &a);
    }
    if (rd >= 0) o_mov(c, rd, v.r);
    o_rel(c, v);
}

// 軽い式 n の値を rd へ。u は使用中の r0〜r3
static void gi(m33_ctx_t *c, const sgcc_node_t *n, int rd, uint32_t u) {
    if (c->diag->has_error) return;
    const uint32_t own = o_bit(rd);
    n = o_peel(n);
    u &= ~own;
    switch (n->kind) {
    case ND_NUM:
        o_imm(c, rd, (ty_is_f32(n->ty) ? f32_bits(n->fval) : (uint32_t)n->ival));
        return;
    case ND_VAR:
    case ND_DEREF:
    case ND_MEMBER: {
        const int vr = o_var_reg(n);
        if (vr != 0) {
            o_mov(c, rd, vr);
            return;
        }
        if (!o_is_scalar(n->ty)) {
            o_lea(c, n, rd, u);
            return;
        }
        const bool sign = ((!n->ty->is_unsigned) && (n->ty->kind != TY_BOOL) &&
                           (n->ty->kind != TY_PTR));
        int k = 0;
        const int pi = o_postinc(n, &k);
        if ((pi != 0) && (pi != rd)) {
            o_mem_post(c, rd, pi, k, n->ty->size, true, sign);
            return;
        }
        amode_t a = o_am(c, n, rd, u, own);
        if (o_bf(n)) {
            o_am_flat(c, &a, rd, u, own);
            o_mem(c, rd, &a, 4, true, false);
            o_bfx(c, rd, rd, n->member);
        } else {
            o_mem(c, rd, &a, n->ty->size, true, sign);
        }
        o_am_rel(c, &a);
        return;
    }
    case ND_ADDR:
        o_lea(c, n->lhs, rd, u);
        return;
    case ND_CAST: {
        if (ty_is_f32(n->lhs->ty) && (!ty_is_f32(n->ty)) && (n->ty->kind != TY_BOOL)) {
            // float -> 整数は s0 で
            o_to_s(c, n->lhs, 0, ((rd <= c->tmax) ? rd : -1), u, own);
            op32(c, 0xEEBDu - (n->ty->is_unsigned ? 1u : 0u), 0x0AC0u); // VCVT.{S32,U32}.F32
            o_vmov_rs(c, rd, 0);
            if (n->ty->size < 4) o_ext(c, rd, rd, n->ty->size, n->ty->is_unsigned);
            return;
        }
        const opd_t a = o_opd(c, n->lhs, rd, u, own);
        o_conv(c, rd, a.r, n->lhs->ty, n->ty);
        o_rel(c, a);
        return;
    }
    case ND_NEG:
    case ND_BITNOT: {
        const opd_t a = o_opd(c, n->lhs, rd, u, own);
        if (ty_is_f32(n->ty)) {
            o_dpi(c, DP_EOR, 0, rd, a.r, o_modimm(0x80000000u));
        } else if (n->kind == ND_NEG) {
            if ((rd < 8) && (a.r < 8)) op16(c, (0x4240u | ((uint32_t)a.r << 3) | (uint32_t)rd));
            else o_dpi(c, DP_RSB, 0, rd, a.r, 0);
        } else {
            if ((rd < 8) && (a.r < 8)) op16(c, (0x43C0u | ((uint32_t)a.r << 3) | (uint32_t)rd));
            else o_dpr(c, DP_ORN, 0, rd, 15, a.r, 0);
        }
        o_rel(c, a);
        return;
    }
    case ND_LOGNOT: {
        if (o_is_cmp(n->lhs)) {
            o_set(c, rd, (o_flags(c, n->lhs, u, own) ^ 1));
            return;
        }
        const opd_t a = o_opd(c, n->lhs, rd, u, own);
        o_cmp0(c, a.r, n->lhs->ty);
        o_set(c, rd, COND_EQ);
        o_rel(c, a);
        return;
    }
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        o_set(c, rd, o_flags(c, n, u, own));
        return;
    case ND_LOGAND:
    case ND_LOGOR: {
        u32_vec_t f = {0};
        u32_vec_t e = {0};
        o_branch(c, n, false, &f, u, own);
        o_imm(c, rd, 1);
        o_jump(c, &e, COND_AL);
        o_land(c, &f, c->img.len);
        o_imm(c, rd, 0);
        o_land(c, &e, c->img.len);
        return;
    }
    case ND_COND: {
        u32_vec_t f = {0};
        u32_vec_t e = {0};
        o_branch(c, n->cond, false, &f, u, own);
        gi(c, n->then_br, rd, u);
        o_jump(c, &e, COND_AL);
        o_land(c, &f, c->img.len);
        gi(c, n->else_br, rd, u);
        o_land(c, &e, c->img.len);
        return;
    }
    case ND_COMMA: {
        const opd_t a = o_opd(c, n->lhs, rd, u, own);
        o_rel(c, a);
        gi(c, n->rhs, rd, u);
        return;
    }
    case ND_ASSIGN:
        o_assign(c, n, rd, u);
        return;
    default:
        o_bin(c, n, rd, u);
        return;
    }
}

// ---- 2 語の値（double・long long）----
// 番地が軽い読み出しか定数なら true（lo / hi へ直に読める）
static bool o_simple2(const sgcc_node_t *n) {
    if (!ty_two_words(n->ty)) return false;
    if (n->kind == ND_NUM) return true;
    return (((n->kind == ND_VAR) || (n->kind == ND_DEREF) || (n->kind == ND_MEMBER)) &&
            o_light_lv(n) && (!o_bf(n)));
}

static void o_mem2(m33_ctx_t *c, int lo, int hi, const amode_t *a, bool ld) {
    if (((a->off & 3) == 0) && (a->off > -1024) && (a->off < 1024)) {
        const uint32_t k = (uint32_t)((a->off < 0) ? -a->off : a->off);
        op32(c, ((ld ? 0xE950u : 0xE940u) | ((a->off >= 0) ? 0x80u : 0u) | (uint32_t)a->base),
             (((uint32_t)lo << 12) | ((uint32_t)hi << 8) | (k >> 2)));
        return;
    }
    amode_t b = *a;
    b.off += 4;
    if (ld && (lo == a->base)) { // 先に読むと番地が消える
        o_mem(c, hi, &b, 4, ld, false);
        o_mem(c, lo, a, 4, ld, false);
    } else {
        o_mem(c, lo, a, 4, ld, false);
        o_mem(c, hi, &b, 4, ld, false);
    }
}

static void o_load2(m33_ctx_t *c, const sgcc_node_t *n, int lo, int hi, uint32_t u) {
    if (n->kind == ND_NUM) {
        uint64_t bits = (uint64_t)n->ival;
        if (ty_is_dbl(n->ty)) {
            const double dv = n->fval;
            memcpy(&bits, &dv, 8);
        }
        o_imm(c, lo, (uint32_t)bits);
        o_imm(c, hi, (uint32_t)(bits >> 32));
        return;
    }
    const uint32_t own = (o_bit(lo) | o_bit(hi));
    u &= ~own;
    amode_t a = o_am(c, n, lo, (u | o_bit(hi)), own);
    o_am_flat(c, &a, lo, u, own);
    o_mem2(c, lo, hi, &a, true);
    o_am_rel(c, &a);
}

// 二項の両辺を r0:r1 と r2:r3 へ（型 ty に直して）
static void o_two2(m33_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r,
                   const sgcc_type_t *ty) {
    if (c->fo && o_simple2(r) && (ty_is_dbl(ty) == ty_is_dbl(r->ty))) {
        gen_expr(c, l);
        emit_convert(c, l->ty, ty);
        o_load2(c, r, 2, 3, 3u);
        return;
    }
    if (c->fo && ty_is_i64(ty) && o_light(r) && o_is_i(r->ty)) {
        gen_expr(c, l);
        emit_convert(c, l->ty, ty);
        gi(c, r, 2, 3u);
        if (r->ty->is_unsigned || sgcc_ty_is_ptr_like(r->ty)) o_imm(c, 3, 0);
        else o_shi(c, 2, 3, 2, 31);
        return;
    }
    gen_expr(c, l);
    emit_convert(c, l->ty, ty);
    op16(c, 0xB403u); // PUSH {r0, r1}
    gen_expr(c, r);
    emit_convert(c, r->ty, ty);
    op16(c, 0x4602u); // MOV r2, r0
    op16(c, 0x460Bu); // MOV r3, r1
    op16(c, 0xBC03u); // POP {r0, r1}
}

// 2 語の比較 n のフラグを立て、成り立つ条件を返す
static int o_flags2(m33_ctx_t *c, const sgcc_node_t *n) {
    if (ty_is_dbl(n->lhs->ty) || ty_is_dbl(n->rhs->ty)) {
        o_two2(c, n->lhs, n->rhs, &k_ty_double);
        emit_dcall(c, ((n->kind == ND_LT) ? DF_DCMPLT :
                       ((n->kind == ND_LE) ? DF_DCMPLE : DF_DCMPEQ)));
        o_cmp0(c, 0, &k_ty_int);
        return ((n->kind == ND_NE) ? COND_EQ : COND_NE);
    }
    const bool uns = i64_op_unsigned(n);
    o_two2(c, n->lhs, n->rhs, (uns ? &k_ty_u64 : &k_ty_i64));
    if ((n->kind == ND_EQ) || (n->kind == ND_NE)) {
        op16(c, 0x4050u); // EORS r0, r2
        op16(c, 0x4059u); // EORS r1, r3
        op16(c, 0x4308u); // ORRS r0, r1
        return ((n->kind == ND_EQ) ? COND_EQ : COND_NE);
    }
    if (n->kind == ND_LT) {
        op16(c, 0x4290u); // CMP r0, r2
        op16(c, 0x4199u); // SBCS r1, r3
        return (uns ? COND_CC : COND_LT);
    }
    op16(c, 0x4282u); // CMP r2, r0（l <= r は !(r < l)）
    op16(c, 0x418Bu); // SBCS r3, r1
    return (uns ? COND_CS : COND_GE);
}
static bool o_is_cmp2(const sgcc_node_t *n) {
    return (o_is_cmp(n) && (ty_two_words(n->lhs->ty) || ty_two_words(n->rhs->ty)) &&
            (!ty_is_aggr(n->lhs->ty)) && (!ty_is_aggr(n->rhs->ty)));
}

// ---- 構造体の複写: r0 = 元、r2 = 先 ----
static void o_copy(m33_ctx_t *c, int size) {
    if (size > 32) {
        op16(c, 0x4601u); // MOV r1, r0
        op16(c, 0x4610u); // MOV r0, r2
        o_imm(c, 2, (uint32_t)size);
        const uint32_t bl = c->img.len;
        op32(c, 0xF000u, 0xD000u);
        add_call_fixup(c, bl, "memcpy");
        return;
    }
    amode_t s = {0, -1, 0, 0, {-1, -1}, {-1, -1}};
    amode_t d = {2, -1, 0, 0, {-1, -1}, {-1, -1}};
    int i = 0;
    while (i < size) {
        const int k = (((size - i) >= 4) ? 4 : (((size - i) >= 2) ? 2 : 1));
        s.off = i;
        d.off = i;
        o_mem(c, 3, &s, k, true, false);
        o_mem(c, 3, &d, k, false, false);
        i += k;
    }
}

// ---- 呼び出し ----
static void o_call(m33_ctx_t *c, const sgcc_node_t *n, const sgcc_node_t *const *argv,
                   const sgcc_type_t *const *aty, const int *aw, int argc, int stack_words,
                   bool ret_aggr) {
    const bool indirect = (n->func_name == NULL);
    const sgcc_node_t *fp = (indirect ? n->lhs : NULL);
    bool fp_pushed = false;
    // 関数ポインタの式の * は、関数の型では何もしない
    while ((fp != NULL) && (fp->kind == ND_DEREF) && (fp->ty != NULL) &&
           (fp->ty->kind == TY_FUNC)) fp = fp->lhs;
    if (indirect && (!o_light(fp))) {
        gen_expr(c, fp);
        op16(c, 0xB403u); // PUSH {r0, r1}
        fp_pushed = true;
    }
    if (stack_words > 0) op16(c, (0xB080u | (uint32_t)stack_words)); // SUB sp
    // スタックに置く引数
    for (int i = 0; i < argc; i++) {
        if (aw[i] < 4) continue;
        const uint32_t k = (uint32_t)(aw[i] - 4);
        gen_expr(c, argv[i]);
        emit_convert(c, argv[i]->ty, aty[i]);
        op16(c, (0x9000u | k));
        if (ty_two_words(aty[i])) op16(c, (0x9100u | (k + 1u)));
    }
    // レジスタに置く引数のうち、重いものを先に。最後の 1 つのほかは積んでおく
    bool heavy[16];
    int last = -1;
    for (int i = 0; i < argc; i++) {
        heavy[i] = false;
        if (aw[i] >= 4) continue;
        if (ty_two_words(aty[i])) {
            heavy[i] = !(o_simple2(argv[i]) && (ty_is_dbl(aty[i]) == ty_is_dbl(argv[i]->ty)));
        } else {
            heavy[i] = !(o_light(argv[i]) && o_is_32(aty[i]));
        }
        if (heavy[i]) last = i;
    }
    uint32_t u = 0;
    for (int i = 0; i < argc; i++) {
        if (!heavy[i]) continue;
        gen_expr(c, argv[i]);
        emit_convert(c, argv[i]->ty, aty[i]);
        if (i != last) {
            op16(c, 0xB403u); // PUSH {r0, r1}
            continue;
        }
        if (ty_two_words(aty[i])) {
            if (aw[i] != 0) {
                o_mov(c, 3, 1);
                o_mov(c, 2, 0);
            }
            u |= (3u << aw[i]);
        } else {
            o_mov(c, aw[i], 0);
            u |= (1u << aw[i]);
        }
    }
    for (int i = (last - 1); i >= 0; i--) {
        if (!heavy[i]) continue;
        if (ty_two_words(aty[i])) {
            op16(c, (0xBC00u | (3u << aw[i]))); // POP {r, r+1}
            u |= (3u << aw[i]);
        } else {
            op32(c, 0xF85Du, (((uint32_t)aw[i] << 12) | 0x0B08u)); // LDR.W r, [sp], #8
            u |= (1u << aw[i]);
        }
    }
    for (int i = 0; i < argc; i++) {
        if (heavy[i] || (aw[i] >= 4)) continue;
        if (ty_two_words(aty[i])) {
            o_load2(c, argv[i], aw[i], (aw[i] + 1), u);
            u |= (3u << aw[i]);
        } else {
            const sgcc_node_t *a = o_peel(argv[i]);
            if (o_fits(a->ty, aty[i])) {
                gi(c, a, aw[i], u);
            } else {
                const opd_t o = o_opd(c, a, aw[i], u, (1u << aw[i]));
                o_conv(c, aw[i], o.r, a->ty, aty[i]);
                o_rel(c, o);
            }
            u |= (1u << aw[i]);
        }
    }
    if (ret_aggr) {
        o_addi(c, 0, 7, (c->fframe - n->ret_var->offset));
        u |= 1u;
    }
    if (!indirect) {
        const uint32_t bl = c->img.len;
        op32(c, 0xF000u, 0xD000u);
        add_call_fixup(c, bl, n->func_name);
    } else if (fp_pushed) {
        op32(c, 0xF8DDu, (0xC000u | (uint32_t)(stack_words * 4))); // LDR.W r12, [sp, #k]
        op16(c, 0x47E0u);                                          // BLX r12
    } else {
        opd_t o = o_opd(c, fp, -1, u, 0);
        if (o.sp >= 0) {
            o_mov(c, 12, o.r);
            o_rel(c, o);
            o.r = 12;
        }
        op16(c, (0x4780u | ((uint32_t)o.r << 3)));
    }
    const int drop = (stack_words + (fp_pushed ? 2 : 0));
    if (drop > 0) op16(c, (0xB000u | (uint32_t)drop)); // ADD sp
    if (ret_aggr) o_addi(c, 0, 7, (c->fframe - n->ret_var->offset));
}

// ---- 重い式のうち、ここで扱うほうがよいもの。扱ったら true ----
static bool o_expr(m33_ctx_t *c, const sgcc_node_t *n) {
    if (o_light(n)) {
        gi(c, n, 0, 0);
        return true;
    }
    switch (n->kind) {
    case ND_VAR: case ND_DEREF: case ND_MEMBER: case ND_NUM:
        if (!o_simple2(n)) return false;
        o_load2(c, n, 0, 1, 0);
        return true;
    case ND_ASSIGN: {
        const sgcc_type_t *t = n->lhs->ty;
        if (!o_light_lv(n->lhs)) return false;
        if (o_bf(n->lhs)) return false;
        const bool two = ty_two_words(t);
        const bool agg = ((t != NULL) && ((t->kind == TY_STRUCT) || (t->kind == TY_UNION) ||
                                          (t->kind == TY_COMPLEX)));
        if ((!two) && (!agg) && (!o_is_scalar(t))) return false;
        gen_expr(c, n->rhs);
        if (agg) {
            o_lea(c, n->lhs, 2, 1u);
            o_copy(c, t->size);
            return true;
        }
        emit_convert(c, n->rhs->ty, t);
        const int vr = o_var_reg(n->lhs);
        if (vr != 0) {
            o_mov(c, vr, 0);
            return true;
        }
        const uint32_t own = (two ? 3u : 1u);
        amode_t a = o_am(c, n->lhs, -1, 0, own);
        if (two) {
            o_am_flat(c, &a, -1, 0, own);
            o_mem2(c, 0, 1, &a, false);
        } else {
            o_mem(c, 0, &a, t->size, false, false);
        }
        o_am_rel(c, &a);
        return true;
    }
    case ND_LOGNOT:
    case ND_LOGAND:
    case ND_LOGOR: {
        u32_vec_t f = {0};
        u32_vec_t e = {0};
        o_branch(c, n, false, &f, 0, 0);
        o_imm(c, 0, 1);
        o_jump(c, &e, COND_AL);
        o_land(c, &f, c->img.len);
        o_imm(c, 0, 0);
        o_land(c, &e, c->img.len);
        return true;
    }
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) {
            // 最後の式の値が全体の値
            if ((s->next == NULL) && (s->kind == ND_EXPR_STMT)) gen_expr(c, s->lhs);
            else gen_stmt(c, s);
        }
        return true;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        if (o_is_cmp2(n) && (!ty_is_dbl(n->lhs->ty)) && (!ty_is_dbl(n->rhs->ty))) {
            o_set(c, 0, o_flags2(c, n));
            return true;
        }
        if ((!o_heavy_ok(n->lhs)) || (!o_heavy_ok(n->rhs))) return false;
        o_set(c, 0, o_flags(c, n, 0, 0));
        return true;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        if ((!o_is_32(n->ty)) || (!o_heavy_ok(n->lhs)) || (!o_heavy_ok(n->rhs))) return false;
        o_bin(c, n, 0, 0);
        return true;
    case ND_COND: {
        u32_vec_t f = {0};
        u32_vec_t e = {0};
        const bool cv = ((n->ty != NULL) && (sgcc_ty_is_float(n->ty) || ty_is_i64(n->ty)));
        o_branch(c, n->cond, false, &f, 0, 0);
        gen_expr(c, n->then_br);
        if (cv) emit_convert(c, n->then_br->ty, n->ty);
        o_jump(c, &e, COND_AL);
        o_land(c, &f, c->img.len);
        gen_expr(c, n->else_br);
        if (cv) emit_convert(c, n->else_br->ty, n->ty);
        o_land(c, &e, c->img.len);
        return true;
    }
    case ND_COMMA:
        gv(c, n->lhs);
        gen_expr(c, n->rhs);
        return true;
    default:
        return false;
    }
}

// プールを挟んでよい所。after は「上から落ちてこない所」
static void o_point(m33_ctx_t *c, bool after) {
    u32_push(&c->points, ((c->img.len << 1) | (after ? 1u : 0u)));
}

// 値の要らない式
static void gv(m33_ctx_t *c, const sgcc_node_t *n) {
    if (n == NULL) return;
    if (n->kind == ND_COMMA) {
        gv(c, n->lhs);
        o_point(c, false);
        gv(c, n->rhs);
        return;
    }
    if (n->kind == ND_STMT_EXPR) {
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) gen_stmt(c, s);
        return;
    }
    if (n->kind == ND_COND) {
        u32_vec_t f = {0};
        u32_vec_t e = {0};
        o_branch(c, n->cond, false, &f, 0, 0);
        gv(c, n->then_br);
        o_jump(c, &e, COND_AL);
        o_land(c, &f, c->img.len);
        gv(c, n->else_br);
        o_land(c, &e, c->img.len);
        return;
    }
    if ((n->kind == ND_CAST) && (n->ty != NULL) && (n->ty->kind == TY_VOID)) {
        gv(c, n->lhs);
        return;
    }
    if ((n->kind == ND_ASSIGN) && o_light(n)) {
        o_assign(c, n, -1, 0);
        return;
    }
    if (((n->kind == ND_ADD) || (n->kind == ND_SUB)) && (n->lhs->kind == ND_ASSIGN) &&
        (n->rhs->kind == ND_NUM)) { // 後置の ++ / --
        gv(c, n->lhs);
        return;
    }
    gen_expr(c, n);
}

// ---- 文 ----
static void o_goto(m33_ctx_t *c, uint32_t to) { // 後ろ向きの飛び先
    const uint32_t b = c->img.len;
    op32(c, 0xF000u, 0x9000u);
    patch_bw(&c->img, b, to, false);
    o_point(c, true);
}

static bool o_case(m33_ctx_t *c, const sgcc_node_t *cs, uint32_t off, bool tab) {
    if (c->n_sw_patches >= M33_MAX_CASES) {
        sgcc_error(c->diag, NULL, cs->line, "too many case labels");
        return false;
    }
    sw_case_patch_t *p = &c->sw_patches[c->n_sw_patches++];
    p->node = cs;
    p->j_off = off; // 表なら、その項の番号（img.items の中）
    p->is_default = false;
    p->is_tab = tab;
    return true;
}

static void o_switch(m33_ctx_t *c, const sgcc_node_t *n) {
    int r = 0;
    if (o_light(n->cond)) r = o_opd(c, n->cond, -1, 0, 0).r;
    else gen_expr(c, n->cond);
    int count = 0;
    int32_t lo = INT32_MAX, hi = INT32_MIN;
    for (const sgcc_node_t *cs = n->case_next; cs != NULL; cs = cs->case_next) {
        const int32_t v = (int32_t)cs->ival;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        count++;
    }
    const uint32_t range = ((count != 0) ? ((uint32_t)hi - (uint32_t)lo + 1u) : 0u);
    const bool tab = ((count >= 4) && (range != 0) && (range < 4096u) &&
                      ((c->opt >= SGCC_OS) ? (((range * 2u) + 8u) <= ((uint32_t)count * 4u))
                                           : (range <= ((uint32_t)count * 4u))));
    u32_vec_t dj = {0};
    uint32_t t0 = 0;
    if (tab) {
        if (lo != 0) {
            o_addi(c, 0, r, (int32_t)(0u - (uint32_t)lo));
            r = 0;
        }
        o_cmp_ri(c, r, (range - 1u));
        o_jump(c, &dj, COND_HI);
        op32(c, 0xE8DFu, (0xF010u | (uint32_t)r)); // TBH [pc, r, LSL #1]
        const uint32_t base = c->img.len;
        t0 = c->img.n_items;
        for (uint32_t i = 0; i < range; i++) { // 飛び先はあとで決まる
            m33_item_add(&c->img, c->img.len, M33_NO_TGT, M33_IT_TAB, 0, (int)base);
            op16(c, 0u);
        }
        for (const sgcc_node_t *cs = n->case_next; cs != NULL; cs = cs->case_next) {
            if (!o_case(c, cs, (t0 + ((uint32_t)(int32_t)cs->ival - (uint32_t)lo)), true)) return;
        }
    } else {
        for (const sgcc_node_t *cs = n->case_next; cs != NULL; cs = cs->case_next) {
            o_cmp_ri(c, r, (uint32_t)cs->ival);
            if (!o_case(c, cs, c->img.len, false)) return;
            op32(c, 0xF000u, 0x8000u);
        }
        o_jump(c, &dj, COND_AL);
        o_point(c, true);
    }
    gen_stmt(c, n->then_br);
    // default の置き場は gen_stmt が節に書いておく
    const uint32_t def = ((n->default_case != NULL) ? (uint32_t)n->default_case->ival
                                                    : c->img.len);
    o_land(c, &dj, def);
    if (tab && (c->img.n_items >= (t0 + range))) {
        for (uint32_t i = t0; i < (t0 + range); i++) {
            if (c->img.items[i].tgt == M33_NO_TGT) c->img.items[i].tgt = def;
        }
    }
}

// 文。扱ったら true
static bool o_stmt(m33_ctx_t *c, const sgcc_node_t *n) {
    switch (n->kind) {
    case ND_EXPR_STMT:
        o_point(c, false);
        gv(c, n->lhs);
        return true;
    case ND_IF: {
        u32_vec_t f = {0};
        o_point(c, false);
        o_branch(c, n->cond, false, &f, 0, 0);
        gen_stmt(c, n->then_br);
        if (n->else_br != NULL) {
            u32_vec_t e = {0};
            o_jump(c, &e, COND_AL);
            o_point(c, true);
            o_land(c, &f, c->img.len);
            gen_stmt(c, n->else_br);
            o_land(c, &e, c->img.len);
        } else {
            o_land(c, &f, c->img.len);
        }
        return true;
    }
    case ND_WHILE:
    case ND_DO:
    case ND_FOR: {
        if ((n->kind == ND_FOR) && (n->init != NULL)) gen_stmt(c, n->init);
        const int d = loop_enter(c, n);
        if (d < 0) return true;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        u32_vec_t in = {0};
        const bool test = ((n->cond != NULL) && (!(o_is_k(n->cond) && (n->cond->ival != 0))));
        // 条件は後ろに置き、初めだけそこへ飛ぶ
        if ((n->kind != ND_DO) && test) o_jump(c, &in, COND_AL);
        o_point(c, ((n->kind != ND_DO) && test));
        const uint32_t top = c->img.len;
        gen_stmt(c, n->then_br);
        const uint32_t cont = c->img.len;
        if ((n->kind == ND_FOR) && (n->inc != NULL)) gv(c, n->inc);
        o_land(c, &in, c->img.len);
        if (test) {
            u32_vec_t b = {0};
            o_branch(c, n->cond, true, &b, 0, 0);
            o_land(c, &b, top);
        } else {
            o_goto(c, top);
        }
        const uint32_t end = c->img.len;
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++) {
            patch_bw(&c->img, c->break_jumps[d].offs[i], end, false);
        }
        for (uint32_t i = 0; i < c->cont_jumps[d].n; i++) {
            patch_bw(&c->img, c->cont_jumps[d].offs[i], cont, false);
        }
        c->loop_depth--;
        return true;
    }
    case ND_SWITCH: {
        if (ty_is_i64(n->cond->ty)) return false;
        const int d = loop_enter(c, n);
        if (d < 0) return true;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        c->is_switch_frame[d] = true;
        const int base = c->n_sw_patches;
        o_switch(c, n);
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++) {
            patch_bw(&c->img, c->break_jumps[d].offs[i], c->img.len, false);
        }
        c->n_sw_patches = base;
        c->is_switch_frame[d] = false;
        c->loop_depth--;
        return true;
    }
    case ND_RETURN: {
        const sgcc_type_t *rt = c->cur_ret_ty;
        o_point(c, false);
        if ((n->lhs != NULL) && ty_is_byval_ret(rt)) {
            if (c->cur_sret == NULL) {
                sgcc_error(c->diag, NULL, n->line, "missing hidden return parameter");
                return true;
            }
            gen_expr(c, n->lhs);
            o_mov(c, 1, 0);
            if (c->cur_sret->reg != 0) {
                o_mov(c, 0, c->cur_sret->reg);
            } else {
                const amode_t a = {7, -1, 0, (c->fframe - c->cur_sret->offset),
                                   {-1, -1}, {-1, -1}};
                o_mem(c, 0, &a, 4, true, false);
            }
            o_imm(c, 2, (uint32_t)rt->size);
            const uint32_t bl = c->img.len;
            op32(c, 0xF000u, 0xD000u);
            add_call_fixup(c, bl, "memcpy");
        } else if ((n->lhs != NULL) && ((rt == NULL) || (rt->kind == TY_VOID))) {
            gv(c, n->lhs);
        } else if (n->lhs != NULL) {
            if (o_light(n->lhs) && o_is_32(rt)) {
                const sgcc_node_t *p = o_peel(n->lhs);
                const opd_t o = (o_fits(p->ty, rt) ? o_opd(c, p, 0, 0, 1u)
                                                   : o_opd(c, n->lhs, 0, 0, 1u));
                o_conv(c, 0, o.r, (o_fits(p->ty, rt) ? rt : n->lhs->ty), rt);
                o_rel(c, o);
            } else {
                gen_expr(c, n->lhs);
                emit_convert(c, n->lhs->ty, rt);
            }
        }
        u32_push(&c->ret_jumps, c->img.len);
        op32(c, 0xF000u, 0x9000u);
        o_point(c, true);
        return true;
    }
    default:
        return false;
    }
}

// ---- 局所変数の割り付け ----
typedef struct {
    m33_ctx_t *c;
    sgcc_obj_t *fn;
    int pos;       // 文の番号
    int loop;      // 輪の深さ
    int inexpr;    // 文の式の中（番号を進めない）
    bool ok;       // ここで扱えるか（asm・setjmp があれば偽）
    bool leaf;     // 呼び出しが無い
    bool label;    // goto で戻れる（生存区間を分けない）
    bool sp_moves; // alloca や、式の途中からの return がある
} o_scan_t;

static void os_stmt(o_scan_t *s, const sgcc_node_t *n);

static void os_expr(o_scan_t *s, const sgcc_node_t *n) {
    if (n == NULL) return;
    if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_local) {
        sgcc_obj_t *v = n->var;
        const int w = ((s->loop == 0) ? 1 : ((s->loop == 1) ? 8 : ((s->loop == 2) ? 64 : 512)));
        if ((v->cg_uses == 0) || (s->pos < v->cg_lo)) v->cg_lo = s->pos;
        if (s->pos > v->cg_hi) v->cg_hi = s->pos;
        v->cg_uses++;
        if (v->cg_w < 0x100000) v->cg_w += w;
        return;
    }
    if ((n->kind == ND_ADDR) || (n->kind == ND_CPART)) {
        const sgcc_node_t *l = n->lhs;
        while ((l != NULL) && (l->kind == ND_MEMBER)) l = l->lhs;
        if ((l != NULL) && (l->kind == ND_VAR) && (l->var != NULL)) l->var->cg_taken = true;
    }
    if (n->kind == ND_ASM) s->ok = false;
    if ((n->kind == ND_CALL) && (n->func_name != NULL)) {
        if ((strcmp(n->func_name, "setjmp") == 0) || (strcmp(n->func_name, "_setjmp") == 0)) {
            s->ok = false;
        }
        if (strcmp(n->func_name, "__sgcc_alloca") == 0) s->sp_moves = true;
    }
    os_expr(s, n->lhs);
    os_expr(s, n->rhs);
    os_expr(s, n->cond);
    os_expr(s, n->then_br);
    os_expr(s, n->else_br);
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) os_expr(s, a);
    if (n->kind == ND_STMT_EXPR) {
        s->inexpr++;
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) os_stmt(s, b);
        s->inexpr--;
    }
}

static void os_root(o_scan_t *s, const sgcc_node_t *n) {
    if (n == NULL) return;
    if (!o_light(n)) s->leaf = false;
    os_expr(s, n);
}

static void os_step(o_scan_t *s) {
    if (s->inexpr == 0) s->pos++;
}

static void os_stmt(o_scan_t *s, const sgcc_node_t *n) {
    if (n == NULL) return;
    os_step(s);
    switch (n->kind) {
    case ND_ASM:
        s->ok = false;
        return;
    case ND_BLOCK:
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) os_stmt(s, b);
        return;
    case ND_EXPR_STMT:
        os_root(s, n->lhs);
        return;
    case ND_RETURN:
        if (s->inexpr != 0) s->sp_moves = true;
        if ((n->lhs != NULL) && (!o_is_32(s->c->cur_ret_ty))) s->leaf = false;
        os_root(s, n->lhs);
        return;
    case ND_IF:
    case ND_SWITCH:
        os_root(s, n->cond);
        os_stmt(s, n->then_br);
        os_stmt(s, n->else_br);
        return;
    case ND_WHILE: case ND_DO: case ND_FOR: {
        if (n->init != NULL) os_stmt(s, n->init);
        os_step(s);
        const int top = s->pos;
        s->loop++;
        os_root(s, n->cond);
        os_stmt(s, n->then_br);
        os_step(s);
        os_root(s, n->inc);
        s->loop--;
        os_step(s);
        if (s->loop == 0) { // 輪の中で使う変数は、輪の全体で生きているとみなす
            for (sgcc_obj_t *v = s->fn->locals; v != NULL; v = v->next) {
                if ((v->cg_uses == 0) || (v->cg_hi < top)) continue;
                if (v->cg_lo > top) v->cg_lo = top;
                v->cg_hi = s->pos;
            }
        }
        return;
    }
    case ND_LABEL:
        s->label = true;
        os_stmt(s, n->lhs);
        return;
    case ND_CASE:
    case ND_DEFAULT:
        os_stmt(s, n->lhs);
        return;
    default:
        return;
    }
}

static void o_alloc_regs(m33_ctx_t *c, sgcc_obj_t *fn) {
    static const uint8_t regs[7] = {4, 5, 6, 8, 9, 10, 11};
    for (int left = 1; left != 0; ) {
        sgcc_obj_t *best = NULL;
        for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
            if ((v->reg != 0) || v->cg_skip || v->cg_taken || (v->cg_uses == 0) ||
                (!o_is_scalar(v->ty))) continue;
            if ((best == NULL) || (v->cg_w > best->cg_w)) best = v;
        }
        if (best == NULL) break;
        best->cg_skip = true;
        for (int i = 0; (i < 7) && (best->reg == 0); i++) {
            // r8 から上は命令が長くなるので、よく使う変数だけ
            if ((i >= 3) && (best->cg_w < 24)) break;
            bool hit = false;
            for (const sgcc_obj_t *v = fn->locals; (v != NULL) && (!hit); v = v->next) {
                hit = ((v->reg == regs[i]) && (v->cg_lo <= best->cg_hi) &&
                       (best->cg_lo <= v->cg_hi));
            }
            if (!hit) {
                best->reg = regs[i];
                c->used_regs |= (1u << regs[i]);
            }
        }
    }
}

// ---- 関数の頭と終わり ----
static void o_push(m33_ctx_t *c, uint32_t mask) {
    if (mask == 0) return;
    if ((mask & 0x1F00u) == 0) {
        op16(c, (0xB400u | (mask & 0xFFu) | (((mask >> 14) & 1u) << 8)));
    } else {
        op32(c, 0xE92Du, mask);
    }
}

static bool o_fn_begin(m33_ctx_t *c, sgcc_obj_t *fn) {
    o_scan_t s;
    memset(&s, 0, sizeof(s));
    s.c = c;
    s.fn = fn;
    s.ok = true;
    s.leaf = true;
    for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
        v->reg = 0;
        v->cg_taken = false;
        v->cg_skip = false;
        v->cg_uses = 0;
        v->cg_w = 0;
        v->cg_lo = 0;
        v->cg_hi = 0;
    }
    os_stmt(&s, fn->body);
    if (!s.ok) return false;
    const bool var = ((fn->ty != NULL) && (fn->ty->kind == TY_FUNC) && fn->ty->is_variadic);
    sgcc_obj_t *pl[16];
    int np = 0;
    for (sgcc_obj_t *p = fn->params; (p != NULL) && (np < 16); p = p->next) pl[np++] = p;
    if (c->cur_sret != NULL) {
        c->cur_sret->cg_uses = 2;
        c->cur_sret->cg_w = 2;
        c->cur_sret->cg_hi = s.pos;
        s.leaf = false;
    }
    for (int i = 0; i < np; i++) pl[i]->cg_lo = 0; // 引数は初めから生きている
    if (s.label) {
        for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
            v->cg_lo = 0;
            v->cg_hi = s.pos;
        }
    }
    c->used_regs = 0;
    c->tmax = 3;
    c->cz_at = 0;
    if (c->opt >= SGCC_OS) o_alloc_regs(c, fn);

    // 引数の置き場
    int slot[16];
    int ncrn = 0, nsaa = 0;
    for (int i = 0; i < np; i++) {
        slot[i] = aapcs_slot(ty_two_words(pl[np - 1 - i]->ty), &ncrn, &nsaa);
        if (ty_is_aggr(pl[np - 1 - i]->ty)) s.leaf = false;
    }
    // フレーム: 大きなものを上に、よく使う 1 語のものを r7 の近くに置く
    int off = 0;
    bool fp = (var || s.sp_moves);
    for (int pass = 0; pass < 2; pass++) {
        for (sgcc_obj_t *l = fn->locals; l != NULL; l = l->next) {
            const bool small = (l->ty->size <= 8);
            if (small != (pass == 1)) continue;
            if (l->reg != 0) continue;
            bool skip = ((l->cg_uses == 0) && (!l->cg_taken) && (!ty_is_aggr(l->ty)));
            for (int i = 0; i < np; i++) { // スタックで来た引数は、来た場所をそのまま使う
                if ((pl[np - 1 - i] == l) && (slot[i] >= 4) && (!ty_is_aggr(l->ty))) {
                    if (!skip) fp = true;
                    skip = true;
                }
            }
            if (skip) continue;
            const int al = ((l->ty->align < 4) ? 4 : l->ty->align);
            const int sz = ((l->ty->size < 4) ? 4 : l->ty->size);
            off = ((off + al - 1) & ~(al - 1)) + sz;
            l->offset = off;
        }
    }
    c->fframe = ((off + 7) & ~7);
    if (c->fframe != 0) fp = true;
    for (int i = 0; i < np; i++) {
        if ((slot[i] >= 4) && (pl[np - 1 - i]->reg != 0)) fp = true;
    }
    uint32_t mask = c->used_regs;
    if (fp) mask |= 0x80u;
    if ((!s.leaf) || (mask != 0)) mask |= 0x4000u;
    int nsave = 0;
    for (uint32_t m = mask; m != 0; m &= (m - 1u)) nsave++;
    if ((nsave & 1) != 0) { // 8 バイトの境界に
        mask |= ((c->fframe >= 8) || ((mask & 0x1F00u) != 0)) ? 0x1000u : 0x8u;
        if ((mask & 0x1000u) != 0) mask = ((mask & ~0x1000u) | 0x8u);
        nsave++;
    }
    c->save_mask = mask;
    c->has_fp = fp;
    c->sp_moves = s.sp_moves;
    c->is_var = var;
    if (var) op16(c, 0xB40Fu); // PUSH {r0-r3}
    o_push(c, mask);
    if (c->fframe != 0) {
        if (c->fframe <= 508) op16(c, (0xB080u | (uint32_t)(c->fframe / 4)));
        else t_sub_reg_imm(&c->img, 13, 13, (uint32_t)c->fframe);
    }
    if (fp) op16(c, 0x466Fu); // MOV r7, sp
    const int args = (c->fframe + (nsave * 4) + (var ? 16 : 0));
    for (int i = 0; i < np; i++) {
        sgcc_obj_t *p = pl[np - 1 - i];
        const int nw = (ty_two_words(p->ty) ? 2 : 1);
        amode_t a = {7, -1, 0, 0, {-1, -1}, {-1, -1}};
        if ((slot[i] >= 4) && (!ty_is_aggr(p->ty))) {
            a.off = (args + ((slot[i] - 4) * 4));
            if (p->reg != 0) o_mem(c, p->reg, &a, 4, true, false);
            else p->offset = (c->fframe - a.off);
            continue;
        }
        if ((p->cg_uses == 0) && (!p->cg_taken) && (!ty_is_aggr(p->ty))) continue;
        if (p->reg != 0) {
            o_mov(c, p->reg, slot[i]);
            continue;
        }
        for (int k = 0; k < nw; k++) {
            a.off = ((c->fframe - p->offset) + (k * 4));
            if (slot[i] >= 4) { // 値渡しの構造体の番地
                const amode_t in = {7, -1, 0, (args + ((slot[i] - 4) * 4)), {-1, -1}, {-1, -1}};
                o_mem(c, 12, &in, 4, true, false);
                o_mem(c, 12, &a, 4, false, false);
            } else {
                o_mem(c, (slot[i] + k), &a, 4, false, false);
            }
        }
    }
    for (int i = 0; i < np; i++) { // 構造体の値渡し: 呼ぶ側の値を局所へ写す
        const sgcc_obj_t *p = pl[np - 1 - i];
        if ((!ty_is_byval_ret(p->ty)) || (p->ty->size == 0)) continue;
        o_addi(c, 0, 7, (c->fframe - p->offset));
        op16(c, 0x6801u); // LDR r1, [r0]
        o_imm(c, 2, (uint32_t)p->ty->size);
        const uint32_t bl = c->img.len;
        op32(c, 0xF000u, 0xD000u);
        add_call_fixup(c, bl, "memcpy");
    }
    c->cur_va_off = (uint32_t)(c->fframe + (nsave * 4) + (4 * ncrn) + (4 * nsaa));
    return true;
}

static void o_fn_end(m33_ctx_t *c) {
    if (c->sp_moves) op16(c, 0x46BDu); // MOV sp, r7
    if (c->fframe != 0) {
        if (c->fframe <= 508) op16(c, (0xB000u | (uint32_t)(c->fframe / 4)));
        else t_add_reg_imm(&c->img, 13, 13, (uint32_t)c->fframe);
    }
    const uint32_t m = c->save_mask;
    if (c->is_var) {
        if ((m & 0x1F00u) == 0) op16(c, (0xBC00u | (m & 0xFFu)));
        else op32(c, 0xE8BDu, (m & ~0x4000u));
        op32(c, 0xF85Du, 0xEB14u); // LDR lr, [sp], #20
        op16(c, 0x4770u);          // BX lr
    } else if (m == 0) {
        op16(c, 0x4770u);
    } else if ((m & 0x1F00u) == 0) {
        op16(c, (0xBD00u | (m & 0xFFu)));
    } else {
        op32(c, 0xE8BDu, ((m & ~0x4000u) | 0x8000u));
    }
}

// ---- 縮約: 分岐とリテラルの読み出しを短くし、プールを置く ----
static uint32_t fi_start(const m33_item_t *i) {
    return ((i->kind == M33_IT_CZ) ? (i->off - 2u) : i->off);
}
static uint32_t fi_old(const m33_item_t *i) {
    switch (i->kind) {
    case M33_IT_ISL: return 0;
    case M33_IT_TAB: return 2;
    case M33_IT_CZ: return 6;
    default: return 4;
    }
}
static int fi_cmp(const void *a, const void *b) {
    const m33_item_t *x = (const m33_item_t *)a, *y = (const m33_item_t *)b;
    const uint32_t sx = fi_start(x), sy = fi_start(y);
    if (sx != sy) return ((sx < sy) ? -1 : 1);
    return ((y->kind == M33_IT_ISL) - (x->kind == M33_IT_ISL));
}

// 前の番地 t の命令の、新しい番地
static uint32_t fi_map(const m33_item_t *it, uint32_t n, uint32_t fs, uint32_t t) {
    uint32_t lo = 0, hi = n; // t より前に始まる項の数
    while (lo < hi) {
        const uint32_t m = ((lo + hi) / 2u);
        const uint32_t s = fi_start(&it[m]);
        if ((s < t) || ((s == t) && (it[m].kind == M33_IT_ISL))) lo = (m + 1u);
        else hi = m;
    }
    (void)fs;
    if (lo == 0) return t;
    const m33_item_t *e = &it[lo - 1u];
    return (e->npos + e->sz + (t - (fi_start(e) + fi_old(e))));
}

// プールの中の置き場（同じ値は 1 つに）。番号を返す
static uint32_t fi_slot(m33_ctx_t *c, uint32_t from, int lit) {
    for (uint32_t i = from; i < c->pool.n; i++) {
        if (c->pool.offs[i] == (uint32_t)lit) return (i - from);
    }
    u32_push(&c->pool, (uint32_t)lit);
    return (c->pool.n - 1u - from);
}

static bool m33_fo_finish(m33_ctx_t *c, uint32_t fs, int fx0) {
    buf_t *b = &c->img;
    const uint32_t end = b->len;
    b->rec = false;
    if (b->n_items > 1u) qsort(b->items, b->n_items, sizeof(m33_item_t), fi_cmp);
    const uint32_t n0 = b->n_items;
    // 無条件の分岐の先が無条件の分岐なら、その先へ直に飛ぶ
    for (uint32_t i = 0; i < n0; i++) {
        m33_item_t *x = &b->items[i];
        if ((x->kind != M33_IT_BW) && (x->kind != M33_IT_BCC) && (x->kind != M33_IT_CZ) &&
            (x->kind != M33_IT_TAB)) continue;
        for (int k = 0; k < 8; k++) {
            uint32_t lo = 0, hi = n0;
            while (lo < hi) {
                const uint32_t m = ((lo + hi) / 2u);
                if (fi_start(&b->items[m]) < x->tgt) lo = (m + 1u);
                else hi = m;
            }
            if ((lo >= n0) || (b->items[lo].off != x->tgt) ||
                (b->items[lo].kind != M33_IT_BW) || (b->items[lo].tgt == x->tgt) ||
                (&b->items[lo] == x) ||
                ((x->kind == M33_IT_TAB) && (b->items[lo].tgt < x->off))) break;
            x->tgt = b->items[lo].tgt;
        }
    }
    // 関数が大きければ、途中にもプールを置く
    uint32_t pi = 0;
    c->pool.n = 0;
    c->pool_at.n = 0; // 区切りごとの「pool の始まり」
    uint32_t seg = 0;
    uint32_t i = 0;
    u32_push(&c->pool_at, 0);
    while (i < n0) {
        while ((i < n0) && (b->items[i].kind != M33_IT_LIT)) i++;
        if (i >= n0) break;
        const uint32_t first = b->items[i].off;
        uint32_t cnt = 0, j = i, best = 0, besta = 0;
        while ((pi < c->points.n) && ((c->points.offs[pi] >> 1) <= first)) pi++;
        uint32_t q = pi;
        bool fits = false;
        for (;;) { // 届くうちでいちばん後ろの切れ目を探す
            const uint32_t p = ((q < c->points.n) ? (c->points.offs[q] >> 1) : end);
            while ((j < n0) && (b->items[j].off < p)) {
                if (b->items[j].kind == M33_IT_LIT) cnt++;
                j++;
            }
            if (((p - first) + (cnt * 4u) + 16u) > 3900u) break;
            if (q >= c->points.n) {
                fits = true;
                break;
            }
            best = p;
            if ((c->points.offs[q] & 1u) != 0) besta = p;
            q++;
        }
        uint32_t cut = end;
        bool after = true;
        if (!fits) {
            if (best == 0) return false;
            after = ((besta != 0) && ((besta + 1200u) > best));
            cut = (after ? besta : best);
            m33_item_add(b, cut, 0, M33_IT_ISL, (after ? 1 : 0), (int)seg);
            if (b->items == NULL) return false;
        }
        const uint32_t from = c->pool.n;
        while ((i < n0) && (b->items[i].off < cut)) {
            if (b->items[i].kind == M33_IT_LIT) {
                b->items[i].tgt = seg;
                b->items[i].idx = (int32_t)fi_slot(c, from, b->items[i].idx);
            }
            i++;
        }
        seg++;
        u32_push(&c->pool_at, c->pool.n);
    }
    m33_item_t *it = b->items;
    const uint32_t n = b->n_items;
    if (n != n0) qsort(it, n, sizeof(m33_item_t), fi_cmp);
    // if (x) break; などの「条件で 1 つ飛ばす + 分岐」を 1 つに
    for (uint32_t k = 0; (k + 1u) < n; k++) {
        m33_item_t *x = &it[k], *y = &it[k + 1u];
        if (((x->kind != M33_IT_BCC) && (x->kind != M33_IT_CZ)) || (y->kind != M33_IT_BW) ||
            (y->off != (x->off + 4u)) || (x->tgt != (y->off + 4u))) continue;
        bool hit = false;
        for (uint32_t m = 0; (m < n) && (!hit); m++) {
            hit = (((it[m].kind == M33_IT_ISL) && (it[m].off == x->tgt)) ||
                   ((it[m].kind < M33_IT_LIT) && (it[m].tgt == y->off)));
        }
        if (hit) continue;
        x->tgt = y->tgt;
        x->reg ^= 1u;
        y->tgt = (y->off + 4u); // 次の命令へ = 消える
    }
    // いちばん短い形から始め、届かないものだけ延ばす
    for (uint32_t k = 0; k < n; k++) {
        it[k].sz = 2;
        if ((it[k].kind == M33_IT_LIT) && (it[k].reg >= 8)) it[k].sz = 4;
        if ((it[k].kind == M33_IT_BW) && (it[k].tgt == (it[k].off + 4u))) {
            it[k].sz = 0;
            for (uint32_t m = (k + 1u); (m < n) && (it[m].off <= it[k].tgt); m++) {
                if ((it[m].kind == M33_IT_ISL) && (it[m].off == it[k].tgt)) it[k].sz = 2;
            }
        }
    }
    uint32_t nend = 0;
    for (bool again = true; again; ) {
        again = false;
        uint32_t cur = fs, old = fs;
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t s = fi_start(&it[k]);
            cur += (s - old);
            it[k].npos = cur;
            if (it[k].kind == M33_IT_ISL) {
                const uint32_t w = (c->pool_at.offs[it[k].idx + 1] - c->pool_at.offs[it[k].idx]);
                uint32_t z = ((it[k].reg != 0) ? 0u : ((w > 400u) ? 4u : 2u));
                if (((cur + z) & 3u) != 0) z += 2u;
                it[k].sz = (z + (w * 4u));
            }
            cur += it[k].sz;
            old = (s + fi_old(&it[k]));
        }
        nend = (cur + (end - old));
        for (uint32_t k = 0; k < n; k++) {
            m33_item_t *x = &it[k];
            if ((x->kind == M33_IT_ISL) || (x->kind == M33_IT_TAB) || (x->sz == 0)) continue;
            uint32_t want = x->sz;
            if (x->kind == M33_IT_LIT) {
                uint32_t at = ((nend + 3u) & ~3u);
                for (uint32_t m = (k + 1u); m < n; m++) {
                    if ((it[m].kind == M33_IT_ISL) && ((uint32_t)it[m].idx == x->tgt)) {
                        at = (it[m].npos + it[m].sz -
                              (4u * (c->pool_at.offs[x->tgt + 1u] - c->pool_at.offs[x->tgt])));
                        break;
                    }
                }
                x->lit = (at + ((uint32_t)x->idx * 4u));
                const uint32_t d = (x->lit - ((x->npos + 4u) & ~3u));
                if (d > 1020u) want = 4;
                if (d > 4095u) return false;
            } else {
                const uint32_t t = fi_map(it, n, fs, x->tgt);
                const int32_t d = ((int32_t)t - (int32_t)(x->npos + 4u));
                if (x->kind == M33_IT_BW) {
                    if ((d < -2048) || (d > 2046)) want = 4;
                } else if (x->kind == M33_IT_BCC) {
                    if ((d < -256) || (d > 254)) want = 4;
                } else {
                    if ((want == 2u) && ((d < 0) || (d > 126))) want = 4;
                    if ((want == 4u) && (((d - 2) < -256) || ((d - 2) > 254))) want = 6;
                }
            }
            if (want > x->sz) {
                x->sz = (uint8_t)want;
                again = true;
            }
        }
    }
    // 書き出す
    buf_t o;
    memset(&o, 0, sizeof(o));
    buf_reserve(&o, ((nend - fs) + 8u + (c->pool.n * 4u)));
    if (o.data == NULL) return false;
    uint32_t old = fs;
    const int fx1 = c->n_call_fixups;
    for (int f = fx0; f < fx1; f++) {
        c->call_fixups[f].inst_off = fi_map(it, n, fs, c->call_fixups[f].inst_off);
    }
    for (uint32_t k = 0; k <= n; k++) {
        const uint32_t s = ((k < n) ? fi_start(&it[k]) : end);
        while (old < s) {
            emit16(&o, (uint16_t)(b->data[old] | ((uint16_t)b->data[old + 1u] << 8)));
            old += 2u;
        }
        if (k == n) break;
        const m33_item_t *x = &it[k];
        const uint32_t at = o.len; // o の中の位置
        old += fi_old(x);
        if (x->kind == M33_IT_ISL) {
            const uint32_t a0 = c->pool_at.offs[x->idx], a1 = c->pool_at.offs[x->idx + 1];
            const uint32_t words = (a1 - a0);
            if (x->reg == 0) {
                if (words > 400u) {
                    emit32_inst(&o, 0xF000u, 0x9000u);
                    patch_bw(&o, at, (at + x->sz), false);
                } else {
                    emit16(&o, (uint16_t)(0xE000u | (((x->sz - 4u) / 2u) & 0x7FFu)));
                }
            }
            while (o.len < ((at + x->sz) - (words * 4u))) emit16(&o, 0xBF00u);
            for (uint32_t w = a0; w < a1; w++) {
                const m33_olit_t *l = &c->olits[c->pool.offs[w]];
                if (l->name != NULL) add_abs_fixup(c, (fs + o.len), l->name, l->v);
                emit32_le(&o, ((l->name != NULL) ? 0u : (uint32_t)l->v));
            }
            continue;
        }
        if (x->kind == M33_IT_LIT) {
            const uint32_t d = (x->lit - ((x->npos + 4u) & ~3u));
            if (x->sz == 2) emit16(&o, (uint16_t)(0x4800u | ((uint32_t)x->reg << 8) | (d / 4u)));
            else emit32_inst(&o, 0xF8DFu, (uint16_t)(((uint32_t)x->reg << 12) | d));
            continue;
        }
        if (x->sz == 0) continue;
        const uint32_t t = (fi_map(it, n, fs, x->tgt) - fs);
        if (x->kind == M33_IT_TAB) {
            const uint32_t base = (fi_map(it, n, fs, (uint32_t)x->idx) - fs);
            emit16(&o, (uint16_t)((t - base) / 2u));
            continue;
        }
        const uint32_t d = (t - (at + 4u));
        if (x->kind == M33_IT_BW) {
            if (x->sz == 2) {
                emit16(&o, (uint16_t)(0xE000u | ((d >> 1) & 0x7FFu)));
            } else {
                emit32_inst(&o, 0xF000u, 0x9000u);
                patch_bw(&o, at, t, false);
            }
            continue;
        }
        uint32_t p = at;
        uint32_t left = x->sz;
        if (x->kind == M33_IT_CZ) {
            const uint32_t hw = ((uint32_t)b->data[x->off - 2u] |
                                 ((uint32_t)b->data[x->off - 1u] << 8));
            if (left == 2u) {
                emit16(&o, (uint16_t)(0xB100u | ((x->reg == COND_NE) ? 0x800u : 0u) |
                                      ((d & 0x40u) << 3) | ((d & 0x3Eu) << 2) |
                                      ((hw >> 8) & 7u)));
                continue;
            }
            emit16(&o, (uint16_t)hw);
            p += 2u;
            left -= 2u;
        }
        if (left == 2u) {
            emit16(&o, (uint16_t)(0xD000u | ((uint32_t)x->reg << 8) |
                                  (((t - (p + 4u)) >> 1) & 0xFFu)));
        } else {
            emit32_inst(&o, 0xF000u, 0x8000u);
            patch_bcond_w(&o, p, t, x->reg);
        }
    }
    // 最後のプール
    const uint32_t nisl = (n - n0);
    if (seg > nisl) {
        while (((fs + o.len) & 3u) != 0) emit16(&o, 0xBF00u);
        for (uint32_t w = c->pool_at.offs[seg - 1u]; w < c->pool_at.offs[seg]; w++) {
            const m33_olit_t *l = &c->olits[c->pool.offs[w]];
            if (l->name != NULL) add_abs_fixup(c, (fs + o.len), l->name, l->v);
            emit32_le(&o, ((l->name != NULL) ? 0u : (uint32_t)l->v));
        }
    }
    b->len = fs;
    buf_reserve(b, o.len);
    memcpy(b->data + fs, o.data, o.len);
    b->len = (fs + o.len);
    free(o.data);
    return true;
}
