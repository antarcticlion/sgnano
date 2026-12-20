// sgcc の 68000 の -O1・-Os の生成器（2026-12-18）。
//
// -O0 は「番地を A0 に作る → D0 へ読む」「左を push して右を作る」をそのまま並べる。こちらは
// 同じ木から、番地指定つきのオペランド・即値・比較の直後の分岐をじかに使い、-Os では局所変数を
// D3〜D7・A2・A3 に置く（-O1 はフレームのまま）。
//
// 決まり:
//  - D0〜D2・A0・A1 は作業用で、呼び出しで壊れる。D3〜D7・A2〜A4 は呼ばれた側が守る。
//  - 値はいつも 32 ビットに広げた形で持つ（レジスタの変数も）。構造体などの値はその番地。
//  - mo_val(n, rd, s) は n の値を rd へ。壊してよいのは rd と D[s]〜D2・A0 だけ。rd が作業用なら
//    s = rd + 1。mo_need(n) は要る作業用レジスタの数（rd を含む）で、MO_ALL は呼び出しなどで
//    全部を壊すもの（rd = 0・s = 1、または rd が変数のレジスタで s = 0 のときだけ出せる）。

typedef enum { Q_IMM, Q_D, Q_A, Q_IND, Q_IDX, Q_ABS, Q_PC, Q_INC, Q_DEC } mo_kind_t;
typedef struct {
    mo_kind_t k;
    int r;           // D / A の番号
    int x;           // Q_IDX の添字（D の番号、.L）
    int32_t d;       // 変位・即値
    const char *sym; // 変位に足す記号（無ければ NULL）
} mea_t;

#define MO_ALL 9
#define MO_FRAME_MAX 32000

static void mo_val(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s);
static void mo_void(t68_ctx_t *c, const sgcc_node_t *n, int s);
static void mo_br(t68_ctx_t *c, const sgcc_node_t *n, bool sense, int label, int s);
static void mo_stmt(t68_ctx_t *c, const sgcc_node_t *n);
static mea_t mo_ptr(t68_ctx_t *c, const sgcc_node_t *p, int s, bool once);
static int mo_need(const sgcc_node_t *n);
static int mo_pneed(const sgcc_node_t *p);

static bool mo_grow(t68_ctx_t *c, void **p, int n, int *cap, size_t size) {
    if (n < *cap) return true;
    const int nc = ((*cap != 0) ? (*cap * 2) : 64);
    void *q = realloc(*p, ((size_t)nc * size));
    if (q == NULL) {
        m68k_err(c->diag, 0, "68000: out of memory");
        return false;
    }
    *p = q;
    *cap = nc;
    return true;
}

// ---- 飛び先の札 ----
static int mo_label(t68_ctx_t *c) {
    if (!mo_grow(c, (void **)&c->ol, c->n_ol, &c->cap_ol, sizeof(*c->ol))) return 0;
    c->ol[c->n_ol] = 0xFFFFFFFFu;
    return c->n_ol++;
}
static void mo_forget(t68_ctx_t *c) { // フラグと D の写しは当てにできない
    c->zf_at = 0xFFFFFFFFu;
    c->nf_at = 0xFFFFFFFFu;
    c->dl_at = 0xFFFFFFFFu;
}
static void mo_here(t68_ctx_t *c, int l) {
    if (l < c->n_ol) c->ol[l] = c->img.len;
    mo_forget(c);
}
// kind: 0 = BRA、1 = Bcc、2 = 表の 1 項（base からの差）
static void mo_item(t68_ctx_t *c, int kind, int l, int base) {
    if (!mo_grow(c, (void **)&c->oj, c->n_oj, &c->cap_oj, sizeof(*c->oj))) return;
    mo_j_t *j = &c->oj[c->n_oj++];
    memset(j, 0, sizeof(*j));
    j->at = c->img.len;
    j->kind = (uint8_t)kind;
    j->label = l;
    j->base = base;
}
static void mo_bcc(t68_ctx_t *c, int cc, int l) {
    mo_item(c, ((cc == CC_T) ? 0 : 1), l, 0);
    w16(c, (uint16_t)(0x6000u | ((uint32_t)cc << 8)));
    w16(c, 0);
}
static void mo_bra(t68_ctx_t *c, int l) { mo_bcc(c, CC_T, l); }

// ---- 命令 ----
static const mea_t k_sp_push = {Q_DEC, R_A7, 0, 0, NULL};
static const mea_t k_sp_pop = {Q_INC, R_A7, 0, 0, NULL};

static mea_t mo_d(int r) { const mea_t e = {Q_D, r, 0, 0, NULL}; return e; }
static mea_t mo_a(int r) { const mea_t e = {Q_A, r, 0, 0, NULL}; return e; }
static mea_t mo_ind(int a, int32_t d) { const mea_t e = {Q_IND, a, 0, d, NULL}; return e; }
static mea_t mo_imm(int32_t v) { const mea_t e = {Q_IMM, 0, 0, v, NULL}; return e; }
static mea_t mo_reg(int v) { return ((v >= 8) ? mo_a(v - 8) : mo_d(v)); } // 変数のレジスタ

static bool mo_fit16(int32_t v) { return ((v >= -32768) && (v <= 32767)); }
static bool mo_fit8(int32_t v) { return ((v >= -128) && (v <= 127)); }

static uint32_t mo_bits(mea_t e) {
    switch (e.k) {
    case Q_IMM: return 0x3Cu;
    case Q_D: return (uint32_t)e.r;
    case Q_A: return (0x08u | (uint32_t)e.r);
    case Q_IND: return (((e.d == 0) && (e.sym == NULL)) ? (0x10u | (uint32_t)e.r)
                                                        : (0x28u | (uint32_t)e.r));
    case Q_IDX: return (0x30u | (uint32_t)e.r);
    case Q_ABS: return (((e.sym == NULL) && mo_fit16(e.d)) ? 0x38u : 0x39u);
    case Q_PC: return 0x3Au;
    case Q_INC: return (0x18u | (uint32_t)e.r);
    case Q_DEC: return (0x20u | (uint32_t)e.r);
    }
    return 0;
}

static void mo_ext(t68_ctx_t *c, mea_t e, int sz) {
    switch (e.k) {
    case Q_IMM:
        if (e.sym != NULL) emit_abs32(c, e.sym, e.d);
        else if (sz == 4) w32(c, (uint32_t)e.d);
        else w16(c, (uint16_t)((sz == 1) ? (e.d & 0xFF) : e.d));
        return;
    case Q_IND:
        if (e.sym != NULL) {
            const uint32_t off = c->img.len;
            w16(c, 0);
            fix_add_kind(c, off, M68K_FIX_A6D16, e.sym, e.d);
        } else if (e.d != 0) {
            w16(c, (uint16_t)e.d);
        }
        return;
    case Q_IDX:
        w16(c, (uint16_t)(((uint32_t)e.x << 12) | 0x0800u | ((uint32_t)e.d & 0xFFu)));
        return;
    case Q_ABS:
        if (e.sym != NULL) emit_abs32(c, e.sym, e.d);
        else if (mo_fit16(e.d)) w16(c, (uint16_t)e.d);
        else w32(c, (uint32_t)e.d);
        return;
    case Q_PC: {
        const uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, M68K_FIX_PCREL16, e.sym, e.d);
        return;
    }
    default:
        return;
    }
}

// 読むだけのオペランド。像の中の記号は、届くとみなせるうちは PC 相対で読む
static mea_t mo_src(const t68_ctx_t *c, mea_t e) {
    if ((e.k == Q_ABS) && (e.sym != NULL) && (c->near >= 2)) e.k = Q_PC;
    return e;
}

static uint32_t mo_ss(int sz) { return ((sz == 1) ? 0u : ((sz == 2) ? 0x40u : 0x80u)); }

static void mo_zn(t68_ctx_t *c, int rd, bool n) { // rd の値でフラグが立っている
    c->zf_at = c->img.len;
    c->zf_r = rd;
    c->nf_at = (n ? c->img.len : 0xFFFFFFFFu);
}

static void mo_move(t68_ctx_t *c, int sz, mea_t s, mea_t d) {
    s = mo_src(c, s);
    const uint32_t db = mo_bits(d);
    w16(c, (uint16_t)(move_sz_bits(sz) | mo_bits(s) | ((db & 7u) << 9) | ((db >> 3) << 6)));
    mo_ext(c, s, sz);
    mo_ext(c, d, sz);
    if ((d.k == Q_D) && (sz == 4)) mo_zn(c, d.r, true);
}

static void mo_one(t68_ctx_t *c, uint32_t op, int sz, mea_t e) { // CLR・TST・NEG・NOT
    w16(c, (uint16_t)(op | mo_ss(sz) | mo_bits(e)));
    mo_ext(c, e, sz);
}
enum { M_CLR = 0x4200, M_TST = 0x4A00, M_NEG = 0x4400, M_NOT = 0x4600 };
enum { M_OR = 0, M_AND = 1, M_SUB = 2, M_ADD = 3, M_EOR = 5, M_CMP = 6 };

static void mo_tst(t68_ctx_t *c, int sz, mea_t e) { mo_one(c, M_TST, sz, e); }

static void mo_lea(t68_ctx_t *c, mea_t e, int an) {
    if ((e.k == Q_IND) && (e.d == 0) && (e.sym == NULL)) {
        if (e.r != an) mo_move(c, 4, mo_a(e.r), mo_a(an));
        return;
    }
    e = mo_src(c, e);
    w16(c, (uint16_t)(0x41C0u | ((uint32_t)an << 9) | mo_bits(e)));
    mo_ext(c, e, 4);
}

static void mo_set(t68_ctx_t *c, int rd, int32_t v) { // rd = 定数
    const uint32_t u = (uint32_t)v;
    if (mo_fit8(v)) {
        e_moveq(c, rd, v);
    } else if ((v >= 128) && (v <= 255)) {
        e_moveq(c, rd, (255 - v));
        w16(c, (uint16_t)(0x4600u | (uint32_t)rd)); // NOT.B
        mo_forget(c);
        return;
    } else if (((u & 0xFFFFu) == 0) && ((u >> 16) <= 127u)) {
        e_moveq(c, rd, (int)(u >> 16));
        w16(c, (uint16_t)(0x4840u | (uint32_t)rd)); // SWAP
    } else {
        mo_move(c, 4, mo_imm(v), mo_d(rd));
    }
    mo_zn(c, rd, true);
}

// #k を ea へ（ADD / SUB / AND / OR / EOR / CMP）
static void mo_opi(t68_ctx_t *c, int op, int sz, int32_t k, mea_t e) {
    static const uint16_t k_op[7] = {0x0000, 0x0200, 0x0400, 0x0600, 0, 0x0A00, 0x0C00};
    if ((op == M_ADD) || (op == M_SUB)) {
        int32_t v = ((sz == 4) ? k : ((sz == 2) ? (int16_t)k : (int8_t)k));
        if ((v < 0) && (v >= -8)) {
            op = ((op == M_ADD) ? M_SUB : M_ADD);
            v = -v;
        }
        if (v == 0) return;
        if ((v >= 1) && (v <= 8)) {
            w16(c, (uint16_t)(((op == M_ADD) ? 0x5000u : 0x5100u) | (((uint32_t)v & 7u) << 9) |
                              mo_ss(sz) | mo_bits(e)));
            mo_ext(c, e, sz);
            return;
        }
        k = v;
    }
    w16(c, (uint16_t)(k_op[op] | mo_ss(sz) | mo_bits(e)));
    mo_ext(c, mo_imm(k), sz);
    mo_ext(c, e, sz);
}

static const uint16_t k_mo_op[7] = {0x8000, 0xC000, 0x9000, 0xD000, 0, 0xB100, 0xB000};

static void mo_op_ea(t68_ctx_t *c, int op, int sz, int dn, mea_t e) { // dn を ea へ
    w16(c, (uint16_t)(k_mo_op[op] | 0x0100u | ((uint32_t)dn << 9) | mo_ss(sz) | mo_bits(e)));
    mo_ext(c, e, sz);
}
static void mo_op_dn(t68_ctx_t *c, int op, mea_t e, int dn) { // ea を dn へ（.L、EOR 以外）
    e = mo_src(c, e);
    w16(c, (uint16_t)(k_mo_op[op] | ((uint32_t)dn << 9) | 0x80u | mo_bits(e)));
    mo_ext(c, e, 4);
}
static void mo_op_an(t68_ctx_t *c, int op, mea_t e, int an) { // ADDA / SUBA / CMPA .L
    e = mo_src(c, e);
    w16(c, (uint16_t)(k_mo_op[op] | ((uint32_t)an << 9) | 0x01C0u | mo_bits(e)));
    mo_ext(c, e, 4);
}

// t: 0 = 左、1 = 右（符号なし）、2 = 右（符号あり）。cnt は D の番号、負なら -回数
static void mo_shr(t68_ctx_t *c, int t, int cnt, int rd) {
    static const uint16_t k_sh[3] = {0xE188, 0xE088, 0xE080};
    const uint32_t f = ((cnt >= 0) ? (0x20u | ((uint32_t)cnt << 9))
                                   : (((uint32_t)(-cnt) & 7u) << 9));
    w16(c, (uint16_t)(k_sh[t] | f | (uint32_t)rd));
    mo_zn(c, rd, true);
}
static void mo_shi(t68_ctx_t *c, int t, int k, int rd, int s) { // 定数 k だけ
    if (k <= 0) return;
    if (k > 31) k = ((k > 63) ? (k & 63) : k);
    if ((t == 0) && (k <= 2)) {
        for (int i = 0; i < k; i++) e_add_l_dn_dn(c, rd, rd);
        mo_zn(c, rd, false);
        return;
    }
    if (k == 16) {
        if (t == 2) {
            w16(c, (uint16_t)(0x4840u | (uint32_t)rd));
            e_ext_l_dn(c, rd);
            mo_zn(c, rd, true);
        } else if (t == 0) {
            w16(c, (uint16_t)(0x4840u | (uint32_t)rd));
            w16(c, (uint16_t)(0x4240u | (uint32_t)rd)); // CLR.W
            mo_forget(c);
        } else {
            w16(c, (uint16_t)(0x4240u | (uint32_t)rd));
            w16(c, (uint16_t)(0x4840u | (uint32_t)rd));
            mo_zn(c, rd, true);
        }
        return;
    }
    if ((k > 8) && (s <= 2)) {
        e_moveq(c, s, k);
        mo_shr(c, t, s, rd);
        return;
    }
    for (; k > 0; k -= 8) mo_shr(c, t, -((k > 8) ? 8 : k), rd);
}

// ---- 木の見分け ----
static bool mo_is_i(const sgcc_type_t *t) { // 32 ビット以下の整数・ポインタ
    return ((t != NULL) && (!ty_is_agg(t)) && (t->kind != TY_VOID) && (val_size(t) > 0));
}
static bool mo_is_lv(const sgcc_node_t *n) {
    return (((n->kind == ND_VAR) && (n->var != NULL)) || (n->kind == ND_DEREF) ||
            ((n->kind == ND_MEMBER) && (n->member != NULL)) || (n->kind == ND_CPART));
}
static bool mo_fits(const sgcc_type_t *from, const sgcc_type_t *to) { // 変換が要らない
    if (!(mo_is_i(from) && mo_is_i(to))) return false;
    if (to->kind == TY_BOOL) return (from->kind == TY_BOOL);
    const int fs = val_size(from);
    const int ts = val_size(to);
    if ((ts == 4) || (from->kind == TY_BOOL)) return true;
    if (fs == ts) return (ty_unsigned(from) == ty_unsigned(to));
    return ((fs < ts) && (ty_unsigned(from) || (!ty_unsigned(to))));
}
static const sgcc_node_t *mo_peel(const sgcc_node_t *n) { // 値を変えない変換を外す
    while ((n->kind == ND_CAST) && mo_fits(n->lhs->ty, n->ty)) n = n->lhs;
    return n;
}
// 下の size バイトだけが要るときに、変換を外す
static const sgcc_node_t *mo_narrow(const sgcc_node_t *n, int size) {
    while ((n->kind == ND_CAST) && mo_is_i(n->ty) && mo_is_i(n->lhs->ty) &&
           (n->ty->kind != TY_BOOL) && (n->ty->size >= size) && (n->lhs->ty->size >= size)) {
        n = n->lhs;
    }
    return n;
}
static int mo_var(const sgcc_node_t *n) { // 変数のレジスタ（無ければ 0）
    return (((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_local) ? n->var->reg : 0);
}
static bool mo_is_k(const sgcc_node_t *n) { return ((n->kind == ND_NUM) && mo_is_i(n->ty)); }

static bool mo_refs(const sgcc_node_t *n, int reg) {
    for (; n != NULL; n = n->next) {
        if (mo_var(n) == reg) return true;
        if (mo_refs(n->lhs, reg) || mo_refs(n->rhs, reg) || mo_refs(n->cond, reg) ||
            mo_refs(n->then_br, reg) || mo_refs(n->else_br, reg) || mo_refs(n->init, reg) ||
            mo_refs(n->inc, reg) || mo_refs(n->body, reg) || mo_refs(n->args, reg)) return true;
    }
    return false;
}

static bool mo_same(const sgcc_node_t *a, const sgcc_node_t *b) { // 同じ場所を指す左辺値
    if ((a == NULL) || (b == NULL) || (a->kind != b->kind)) return false;
    switch (a->kind) {
    case ND_NUM: return (a->ival == b->ival);
    case ND_VAR: return (a->var == b->var);
    case ND_MEMBER: return ((a->member == b->member) && mo_same(a->lhs, b->lhs));
    case ND_DEREF: case ND_ADDR: return mo_same(a->lhs, b->lhs);
    case ND_CAST:
        return ((a->ty != NULL) && (b->ty != NULL) && (a->ty->size == b->ty->size) &&
                (a->ty->kind == b->ty->kind) &&
                (a->ty->is_unsigned == b->ty->is_unsigned) && mo_same(a->lhs, b->lhs));
    case ND_ADD: case ND_SUB: case ND_SHL: case ND_MUL:
        return (mo_same(a->lhs, b->lhs) && mo_same(a->rhs, b->rhs));
    default: return false;
    }
}

// 変数 v の off バイト目
static mea_t mo_at(const t68_ctx_t *c, const sgcc_obj_t *v, int off) {
    mea_t e = {Q_ABS, 0, 0, off, v->name};
    if (v->is_local) {
        if ((v->reg != 0) && (off == 0)) return mo_reg(v->reg);
        e.k = Q_IND;
        e.r = R_A5;
        e.d = (off - v->offset);
        e.sym = NULL;
    } else if (c->pic) {
        if (v->is_func) {
            e.k = Q_PC;
        } else {
            e.k = Q_IND;
            e.r = R_A6;
        }
    }
    return e;
}

// 計算なしで決まる番地か
static bool mo_static(const t68_ctx_t *c, const sgcc_node_t *n, mea_t *e) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if ((!mo_is_lv(n)) || (n->kind == ND_CPART)) return false;
    if (sgcc_addr_const(n, &v, &off)) {
        *e = mo_at(c, v, off);
        return ((e->k != Q_IND) || (e->sym != NULL) || mo_fit16(e->d));
    }
    if (n->kind == ND_MEMBER) {
        if (!mo_static(c, n->lhs, e)) return false;
        if ((e->k != Q_ABS) && (e->k != Q_IND) && (e->k != Q_PC)) return false;
        e->d += n->member->offset;
        return ((e->k != Q_IND) || (e->sym != NULL) || mo_fit16(e->d));
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = mo_peel(n->lhs);
    if (!mo_is_k(p)) return false;
    e->k = Q_ABS;
    e->d = (int32_t)(uint32_t)p->ival;
    e->sym = NULL;
    return true;
}

// *p++（1）・*--p（-1）の形で、p が A レジスタ、動く幅が size なら r に番号を入れる
static int mo_step(const sgcc_node_t *p, int size, int *r) {
    p = mo_peel(p);
    const sgcc_node_t *a = p;
    int64_t back = 0;
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && mo_is_k(mo_peel(p->rhs))) {
        back = (((p->kind == ND_ADD) ? 1 : -1) * mo_peel(p->rhs)->ival);
        a = mo_peel(p->lhs);
    }
    if (a->kind != ND_ASSIGN) return 0;
    const int v = mo_var(a->lhs);
    const sgcc_node_t *w = mo_peel(a->rhs);
    if ((v < 8) || ((w->kind != ND_ADD) && (w->kind != ND_SUB)) ||
        (mo_var(mo_peel(w->lhs)) != v) || (!mo_is_k(mo_peel(w->rhs)))) return 0;
    const int64_t add = (((w->kind == ND_ADD) ? 1 : -1) * mo_peel(w->rhs)->ival);
    *r = (v - 8);
    if ((back == -add) && (add == size)) return 1;
    if ((back == 0) && (add == -size)) return -1;
    return 0;
}

// 作業用のレジスタを使わずに作れる番地か（*p++ は含まない）
static bool mo_clean(const t68_ctx_t *c, const sgcc_node_t *n, mea_t *e) {
    if (mo_static(c, n, e)) return true;
    if (n->kind == ND_MEMBER) {
        if ((!mo_is_lv(n)) || (!mo_clean(c, n->lhs, e)) || (e->k != Q_IND)) return false;
        e->d += n->member->offset;
        return mo_fit16(e->d);
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = mo_peel(n->lhs);
    int64_t d = 0;
    while (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && mo_is_k(mo_peel(p->rhs))) {
        d += (((p->kind == ND_ADD) ? 1 : -1) * (int32_t)(uint32_t)mo_peel(p->rhs)->ival);
        p = mo_peel(p->lhs);
    }
    const int v = mo_var(p);
    if ((v < 8) || (d < -32768) || (d > 32767)) return false;
    *e = mo_ind((v - 8), (int32_t)d);
    return true;
}

// n の値を 32 ビットのオペランドで表せるか。cls: 0 = 何でも、1 = A は不可、2 = 即値か D だけ
static bool mo_opnd(const t68_ctx_t *c, const sgcc_node_t *n, int cls, mea_t *e) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    n = mo_peel(n);
    if (n->kind == ND_NUM) {
        if (!mo_is_i(n->ty)) return false;
        *e = mo_imm((int32_t)(uint32_t)n->ival);
        return true;
    }
    if (mo_var(n) != 0) {
        *e = mo_reg(n->var->reg);
        return ((cls == 0) || (e->k == Q_D));
    }
    if ((cls != 2) && (!c->pic) && sgcc_addr_value_const(n, &v, &off) && (!v->is_local)) {
        e->k = Q_IMM;
        e->d = off;
        e->sym = v->name;
        return true;
    }
    return ((cls != 2) && mo_is_lv(n) && mo_is_i(n->ty) && (n->ty->size == 4) &&
            mo_clean(c, n, e));
}

// ---- 要るレジスタの数 ----
static int mo_max(int a, int b) { return ((a > b) ? a : b); }
static int mo_cap(int a) { return ((a > 3) ? MO_ALL : a); }

static int mo_aneed(const sgcc_node_t *n) { // 左辺値の番地
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (mo_is_lv(n) && (n->kind != ND_CPART)) {
        if (sgcc_addr_const(n, &v, &off)) return 0;
        if (n->kind == ND_MEMBER) return mo_aneed(n->lhs);
        if (n->kind == ND_DEREF) return mo_pneed(n->lhs);
    }
    if (n->kind == ND_CPART) return mo_need(n->lhs);
    if (n->kind == ND_COMMA) return mo_max(mo_need(n->lhs), mo_aneed(n->rhs));
    return mo_need(n);
}

// 足し算の右を添字レジスタに使えるか
static bool mo_is_idx(const sgcc_node_t *p) {
    return ((p->kind == ND_ADD) && mo_is_i(p->rhs->ty) && (p->rhs->ty->kind != TY_PTR) &&
            (!mo_is_k(mo_peel(p->rhs))));
}
static int mo_pneed(const sgcc_node_t *p) { // ポインタの値が指す番地
    const sgcc_obj_t *v = NULL;
    int off = 0;
    p = mo_peel(p);
    if ((p->kind == ND_NUM) || sgcc_addr_value_const(p, &v, &off)) return 0;
    if (p->kind == ND_VAR) return 0;
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && mo_is_k(mo_peel(p->rhs))) {
        return mo_pneed(p->lhs);
    }
    if (mo_is_idx(p)) {
        const sgcc_node_t *i = mo_peel(p->rhs);
        const int vr = mo_var(i);
        const int nb = mo_pneed(p->lhs);
        if ((vr != 0) && (vr < 8)) return mo_cap(nb);
        return mo_cap(mo_max(mo_need(i), (1 + nb)));
    }
    if (mo_is_lv(p) && mo_is_i(p->ty) && (p->ty->size == 4)) return mo_aneed(p);
    return mo_need(p);
}

static bool mo_is_cmp(const sgcc_node_t *n) {
    return ((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) ||
            (n->kind == ND_LE));
}
static bool mo_comm(sgcc_node_kind_t k) {
    return ((k == ND_ADD) || (k == ND_MUL) || (k == ND_BITAND) || (k == ND_BITOR) ||
            (k == ND_BITXOR));
}
static int mo_cls(sgcc_node_kind_t k) { // 右のオペランドの制限
    if ((k == ND_BITXOR) || (k == ND_SHL) || (k == ND_SHR) || (k == ND_MUL)) return 2;
    return (((k == ND_BITAND) || (k == ND_BITOR)) ? 1 : 0);
}
static bool mo_lv4(const sgcc_node_t *n) {
    return (mo_is_lv(n) && mo_is_i(n->ty) && (n->ty->size == 4) && (mo_var(n) == 0));
}
// mo_opnd と同じ見分け（番地が届くかどうかは、届かなければ余計に見積もるだけ）
static bool mo_opnd_need0(const sgcc_node_t *n, int cls) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    n = mo_peel(n);
    if (n->kind == ND_NUM) return mo_is_i(n->ty);
    const int r = mo_var(n);
    if (r != 0) return ((cls == 0) || (r < 8));
    if (cls == 2) return false;
    (void)v;
    (void)off;
    return false;
}
static int mo_need2(const sgcc_node_t *l, const sgcc_node_t *r, int cls, bool swp) {
    const sgcc_node_t *pr = mo_peel(r);
    const int nl = mo_need(l);
    if (mo_opnd_need0(r, cls)) return nl;
    const bool calm = (sgcc_no_side(l) && sgcc_no_side(r));
    const int nr = ((mo_lv4(pr) && (cls != 2)) ? mo_aneed(pr) : mo_need(pr));
    if (swp && calm && mo_opnd_need0(l, cls)) return mo_need(pr);
    int a = mo_max(nl, (1 + nr));
    if ((a > 3) && calm) a = mo_max(mo_need(pr), (1 + nl));
    return mo_cap(a);
}

static bool mo_s16(const sgcc_node_t *n) { // 符号つき 16 ビットに収まる
    n = mo_peel(n);
    if (mo_is_k(n)) return mo_fit16((int32_t)(uint32_t)n->ival);
    return (mo_is_i(n->ty) && ((n->ty->size == 1) || ((n->ty->size == 2) && (!ty_unsigned(n->ty)))));
}
static bool mo_u16(const sgcc_node_t *n) {
    n = mo_peel(n);
    if (mo_is_k(n)) return ((uint32_t)n->ival <= 0xFFFFu);
    return (mo_is_i(n->ty) && (n->ty->size <= 2) && ty_unsigned(n->ty));
}
// k = 2^a * (2^b ± 1) の形か（b > 0）
static bool mo_mulk(uint32_t k, int *a, int *b, int *sign) {
    if (k == 0) return false;
    *a = 0;
    while ((k & 1u) == 0) { k >>= 1; (*a)++; }
    for (*b = 1; *b < 31; (*b)++) {
        if (k == ((1u << *b) + 1u)) { *sign = 1; return true; }
        if (k == ((1u << *b) - 1u)) { *sign = -1; return (*b > 1); }
    }
    return false;
}

static int mo_need(const sgcc_node_t *n) {
    if (n == NULL) return 1;
    if ((n->ty == NULL) || ((!mo_is_i(n->ty)) && (n->ty->kind != TY_VOID))) {
        if (n->kind == ND_CALL) return MO_ALL;
        if (n->kind == ND_ADDR) return mo_max(1, mo_aneed(n->lhs));
        if (mo_is_lv(n)) return mo_max(1, mo_aneed(n));
        return MO_ALL; // 構造体などの式
    }
    switch (n->kind) {
    case ND_NUM: return 1;
    case ND_VAR: case ND_DEREF: case ND_MEMBER: case ND_CPART:
        return mo_max(1, mo_aneed(n));
    case ND_ADDR: return mo_max(1, mo_aneed(n->lhs));
    case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT: return mo_need(n->lhs);
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        return mo_need2(n->lhs, n->rhs, 0, true);
    case ND_LOGAND: case ND_LOGOR: case ND_COMMA:
        return mo_max(mo_need(n->lhs), mo_need(n->rhs));
    case ND_COND:
        return mo_max(mo_need(n->cond), mo_max(mo_need(n->then_br), mo_need(n->else_br)));
    case ND_ASSIGN:
        if (!mo_is_i(n->lhs->ty)) return MO_ALL;
        if (mo_var(n->lhs) != 0) return mo_need(n->rhs);
        return mo_cap(mo_max(mo_need(n->rhs), (1 + mo_aneed(n->lhs))));
    case ND_ADD: case ND_SUB: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_SHL: case ND_SHR:
        return mo_need2(n->lhs, n->rhs, mo_cls(n->kind), mo_comm(n->kind));
    case ND_MUL: {
        int a = 0;
        int b = 0;
        int sg = 0;
        if (mo_is_k(n->rhs)) {
            const uint32_t k = (uint32_t)n->rhs->ival;
            if ((k & (k - 1u)) == 0) return mo_need(n->lhs);
            if (mo_mulk(k, &a, &b, &sg)) return mo_max(2, mo_need(n->lhs));
        }
        if ((mo_s16(n->lhs) && mo_s16(n->rhs)) || (mo_u16(n->lhs) && mo_u16(n->rhs))) {
            return mo_need2(n->lhs, n->rhs, 2, true);
        }
        return MO_ALL;
    }
    case ND_DIV:
        if (mo_is_k(n->rhs) && (!ty_unsigned(n->ty))) {
            const uint32_t k = (uint32_t)n->rhs->ival;
            if ((k > 1u) && (k <= 0x40000000u) && ((k & (k - 1u)) == 0)) return mo_need(n->lhs);
        }
        return MO_ALL;
    default: return MO_ALL;
    }
}

// ---- 番地 ----
// 番地 e に k を足す。届かなければ A0 に作り直す
static mea_t mo_plus(t68_ctx_t *c, mea_t e, int32_t k) {
    if ((k == 0) && ((e.k != Q_IND) || (e.sym != NULL) || mo_fit16(e.d))) return e;
    const int64_t d = ((int64_t)e.d + k);
    if ((e.k == Q_ABS) || (e.k == Q_PC) || ((e.k == Q_IND) && (e.sym != NULL)) ||
        ((e.k == Q_IND) && (d >= -32768) && (d <= 32767)) ||
        ((e.k == Q_IDX) && (d >= -128) && (d <= 127))) {
        e.d = (int32_t)d;
        return e;
    }
    if (e.k == Q_IND) {
        if (e.r == R_A0) {
            mo_op_an(c, M_ADD, mo_imm((int32_t)d), R_A0);
        } else {
            mo_move(c, 4, mo_imm((int32_t)d), mo_a(R_A0));
            mo_op_an(c, M_ADD, mo_a(e.r), R_A0);
        }
        return mo_ind(R_A0, 0);
    }
    mo_lea(c, e, R_A0);
    return mo_plus(c, mo_ind(R_A0, 0), k);
}

// 左辺値 n の番地。once なら (An)+ / -(An) を返してよい（1 回だけ、n の幅で使う）
static mea_t mo_lv(t68_ctx_t *c, const sgcc_node_t *n, int s, bool once) {
    mea_t e = mo_ind(R_A0, 0);
    if (c->diag->has_error) return e;
    if (mo_static(c, n, &e)) return e;
    if (mo_is_lv(n)) {
        if (n->kind == ND_VAR) return mo_plus(c, mo_at(c, n->var, 0), 0); // 遠いフレーム
        if (n->kind == ND_MEMBER) {
            return mo_plus(c, mo_lv(c, n->lhs, s, false), n->member->offset);
        }
        if (n->kind == ND_CPART) {
            const sgcc_type_t *t = n->lhs->ty;
            const int sz = (((t != NULL) && (t->base != NULL)) ? t->base->size : 8);
            return mo_plus(c, mo_ptr(c, n->lhs, s, false), ((n->ival != 0) ? sz : 0));
        }
        int r = 0;
        const int st = ((once && mo_is_i(n->ty)) ? mo_step(n->lhs, n->ty->size, &r) : 0);
        if (st != 0) {
            const mea_t q = {((st > 0) ? Q_INC : Q_DEC), r, 0, 0, NULL};
            return q;
        }
        return mo_ptr(c, n->lhs, s, false);
    }
    if (n->kind == ND_COMMA) {
        mo_void(c, n->lhs, s);
        return mo_lv(c, n->rhs, s, once);
    }
    if ((n->ty == NULL) || mo_is_i(n->ty)) {
        m68k_err(c->diag, n->line, "68000: not an lvalue");
        return e;
    }
    mo_val(c, n, s, (s + 1)); // 構造体などの式は番地が値
    e_move_dn_an(c, R_A0, s);
    return mo_ind(R_A0, 0);
}

// ポインタの値 p が指す番地
static mea_t mo_ptr(t68_ctx_t *c, const sgcc_node_t *p, int s, bool once) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    (void)once;
    if (c->diag->has_error) return mo_ind(R_A0, 0);
    p = mo_peel(p);
    if (sgcc_addr_value_const(p, &v, &off)) return mo_plus(c, mo_at(c, v, off), 0);
    if (mo_is_k(p)) {
        const mea_t e = {Q_ABS, 0, 0, (int32_t)(uint32_t)p->ival, NULL};
        return e;
    }
    if (p->kind == ND_ADDR) return mo_lv(c, p->lhs, s, false);
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && mo_is_k(mo_peel(p->rhs))) {
        const int32_t k = (int32_t)(uint32_t)mo_peel(p->rhs)->ival;
        return mo_plus(c, mo_ptr(c, p->lhs, s, false), ((p->kind == ND_ADD) ? k : -k));
    }
    const int vr = mo_var(p);
    if (vr >= 8) return mo_ind((vr - 8), 0);
    if (vr != 0) {
        e_move_dn_an(c, R_A0, vr);
        return mo_ind(R_A0, 0);
    }
    if (mo_is_idx(p) && ((s + mo_pneed(p)) <= 3)) {
        const sgcc_node_t *i = mo_peel(p->rhs);
        int x = mo_var(i);
        if ((x == 0) || (x >= 8)) {
            x = s;
            mo_val(c, i, s, (s + 1));
            s++;
        }
        mea_t b = mo_ptr(c, p->lhs, s, false);
        if ((b.k != Q_IND) || (b.sym != NULL) || (!mo_fit8(b.d))) {
            mo_lea(c, b, R_A0);
            b = mo_ind(R_A0, 0);
        }
        b.k = Q_IDX;
        b.x = x;
        return b;
    }
    if (!mo_is_i(p->ty)) return mo_lv(c, p, s, false); // 配列・関数・構造体は番地が値
    if (mo_lv4(p)) {
        mo_move(c, 4, mo_lv(c, p, s, true), mo_a(R_A0));
    } else {
        mo_val(c, p, s, (s + 1));
        e_move_dn_an(c, R_A0, s);
    }
    return mo_ind(R_A0, 0);
}

// ---- 読み書き ----
static void mo_norm(t68_ctx_t *c, int rd, const sgcc_type_t *t) { // 型の幅へ
    if (t->kind == TY_BOOL) return;
    const int sz = val_size(t);
    if (sz == 4) return;
    if (ty_unsigned(t)) {
        e_andi_l_imm_dn(c, rd, ((sz == 1) ? 0xFFu : 0xFFFFu));
    } else {
        if (sz == 1) e_ext_w_dn(c, rd);
        e_ext_l_dn(c, rd);
    }
    mo_zn(c, rd, true);
}
static void mo_bool(t68_ctx_t *c, int rd) { // rd = (rd != 0)
    e_neg_l_dn(c, rd);                                                         // X = (rd != 0)
    w16(c, (uint16_t)(0x9180u | ((uint32_t)rd << 9) | (uint32_t)rd)); // SUBX.L rd,rd
    e_neg_l_dn(c, rd);
    mo_zn(c, rd, true);
}
static void mo_conv(t68_ctx_t *c, int rd, const sgcc_type_t *from, const sgcc_type_t *to) {
    if ((!mo_is_i(from)) || (!mo_is_i(to)) || mo_fits(from, to)) return;
    if (to->kind == TY_BOOL) mo_bool(c, rd);
    else mo_norm(c, rd, to);
}

static void mo_load(t68_ctx_t *c, mea_t e, const sgcc_type_t *t, int rd) {
    const int sz = val_size(t);
    if ((e.k == Q_D) || (e.k == Q_A)) { // レジスタの変数
        if ((e.k != Q_D) || (e.r != rd)) mo_move(c, 4, e, mo_d(rd));
        return;
    }
    const bool fr = ((e.k == Q_IND) && (e.r == R_A5) && (sz == 4));
    if (fr && (c->dl_at == c->img.len) && (c->dl_d == e.d)) { // 直前に同じ変数を読み書きした
        if (c->dl_r != rd) mo_move(c, 4, mo_d(c->dl_r), mo_d(rd));
        return;
    }
    if (ty_unsigned(t) && (sz < 4) && (!((e.k == Q_IDX) && (e.x == rd)))) {
        e_moveq(c, rd, 0);
        mo_move(c, sz, e, mo_d(rd));
        c->zf_at = c->img.len;
        c->zf_r = rd;
        c->nf_at = 0xFFFFFFFFu;
        return;
    }
    mo_move(c, sz, e, mo_d(rd));
    if (t->kind == TY_BOOL) e_andi_l_imm_dn(c, rd, 0xFFu);
    else mo_norm(c, rd, t);
    if (fr) {
        c->dl_at = c->img.len;
        c->dl_d = e.d;
        c->dl_r = rd;
    }
}

static void mo_store(t68_ctx_t *c, int rs, mea_t e, int sz) {
    mo_move(c, sz, mo_d(rs), e);
    if ((e.k == Q_IND) && (e.r == R_A5) && (sz == 4)) {
        c->dl_at = c->img.len;
        c->dl_d = e.d;
        c->dl_r = rs;
    }
}

static void mo_to_d(t68_ctx_t *c, mea_t e, int rd) { // 番地 e そのものを rd へ
    if ((e.k == Q_IND) && (e.d == 0) && (e.sym == NULL)) {
        mo_move(c, 4, mo_a(e.r), mo_d(rd));
    } else if ((e.k == Q_ABS) && (e.sym == NULL)) {
        mo_set(c, rd, e.d);
    } else if ((e.k == Q_ABS) && (c->near < 2)) {
        e.k = Q_IMM;
        mo_move(c, 4, e, mo_d(rd));
    } else {
        mo_lea(c, e, R_A0);
        mo_move(c, 4, mo_a(R_A0), mo_d(rd));
    }
}

static int mo_spare(mea_t e, int s) { // e と重ならない作業用の D
    return (((e.k == Q_IDX) && (e.x < 3) && (e.x >= s)) ? (e.x + 1) : s);
}

// 左を rd に、右をオペランドにする。*swp が真で返れば左右が逆（swp が NULL なら入れ替えない）
static mea_t mo_two(t68_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, int rd, int s,
                    int cls, bool *swp) {
    mea_t e;
    const sgcc_node_t *pr = mo_peel(r);
    const bool calm = (sgcc_no_side(l) && sgcc_no_side(r));
    if (swp != NULL) *swp = false;
    if (mo_opnd(c, pr, cls, &e)) {
        mo_val(c, l, rd, s);
        return e;
    }
    if ((swp != NULL) && calm && mo_opnd(c, l, cls, &e)) {
        mo_val(c, pr, rd, s);
        *swp = true;
        return e;
    }
    if (mo_lv4(pr) && (cls != 2) && ((s + mo_aneed(pr)) <= 3)) {
        mo_val(c, l, rd, s);
        return mo_lv(c, pr, s, true);
    }
    if ((s + mo_need(pr)) <= 3) {
        mo_val(c, l, rd, s);
        mo_val(c, pr, s, (s + 1));
        return mo_d(s);
    }
    if (calm && ((s + mo_need(l)) <= 3)) {
        mo_val(c, pr, rd, s);
        mo_val(c, l, s, (s + 1));
        if (swp != NULL) *swp = true;
        else w16(c, (uint16_t)(0xC140u | ((uint32_t)rd << 9) | (uint32_t)s)); // EXG
        mo_forget(c);
        return mo_d(s);
    }
    if (rd >= 3) { // 変数のレジスタは呼び出しをまたいで残る
        mo_val(c, l, rd, s);
        mo_val(c, pr, 0, 1);
        return mo_d(0);
    }
    mo_val(c, l, 0, 1);
    mo_move(c, 4, mo_d(0), k_sp_push);
    mo_val(c, pr, 0, 1);
    if (swp != NULL) {
        *swp = true;
        if (cls != 2) return k_sp_pop;
        mo_move(c, 4, k_sp_pop, mo_d(1));
        return mo_d(1);
    }
    mo_move(c, 4, mo_d(0), mo_d(1));
    mo_move(c, 4, k_sp_pop, mo_d(0));
    return mo_d(1);
}

// ---- 演算 ----
static int mo_op_of(sgcc_node_kind_t k) {
    switch (k) {
    case ND_ADD: return M_ADD;
    case ND_SUB: return M_SUB;
    case ND_BITAND: return M_AND;
    case ND_BITOR: return M_OR;
    case ND_BITXOR: return M_EOR;
    default: return -1;
    }
}

static void mo_op_k(t68_ctx_t *c, int op, int32_t k, int rd, int s) { // rd = rd op k
    if ((op == M_SUB) && (k != INT32_MIN)) {
        op = M_ADD;
        k = -k;
    }
    if (((op == M_ADD) || (op == M_OR) || (op == M_EOR)) && (k == 0)) return;
    if ((op == M_AND) && (k == -1)) return;
    if (((op == M_AND) && (k == 0)) || ((op == M_OR) && (k == -1))) {
        mo_set(c, rd, k);
        return;
    }
    if ((op == M_EOR) && (k == -1)) {
        e_not_l_dn(c, rd);
        mo_zn(c, rd, true);
        return;
    }
    if ((op == M_ADD) && (((k >= 9) && (k <= 16)) || ((k <= -9) && (k >= -16)))) {
        const int h = ((k > 0) ? 8 : -8);
        mo_opi(c, M_ADD, 4, h, mo_d(rd));
        mo_opi(c, M_ADD, 4, (k - h), mo_d(rd));
    } else if (mo_fit8(k) && (s <= 2) && (!((op == M_ADD) && (k >= -8) && (k <= 8)))) {
        e_moveq(c, s, k);
        if (op == M_EOR) mo_op_ea(c, M_EOR, 4, s, mo_d(rd));
        else mo_op_dn(c, op, mo_d(s), rd);
    } else {
        mo_opi(c, op, 4, k, mo_d(rd));
    }
    mo_zn(c, rd, ((op != M_ADD) && (op != M_SUB)));
}

static void mo_op_r(t68_ctx_t *c, int op, mea_t e, int rd, int s) { // rd = rd op e
    if ((e.k == Q_IMM) && (e.sym == NULL)) {
        mo_op_k(c, op, e.d, rd, s);
        return;
    }
    if (op == M_EOR) mo_op_ea(c, M_EOR, 4, e.r, mo_d(rd));
    else mo_op_dn(c, op, e, rd);
    mo_zn(c, rd, ((op != M_ADD) && (op != M_SUB)));
}

static void mo_bin(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s) {
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool uns = ty_unsigned(n->ty);
    const int op = mo_op_of(n->kind);
    const int small = (val_size(n->ty) < 4);
    bool sw = false;
    if (op >= 0) {
        const bool can = mo_comm(n->kind);
        const sgcc_obj_t *v = NULL;
        int off = 0;
        if (((op == M_ADD) || (op == M_SUB)) && (!small) && mo_is_k(mo_peel(r)) &&
            sgcc_addr_value_const(n, &v, &off)) {
            mo_to_d(c, mo_plus(c, mo_at(c, v, off), 0), rd);
            return;
        }
        mea_t e = mo_two(c, l, r, rd, s, mo_cls(n->kind), (can || (op == M_SUB)) ? &sw : NULL);
        if (sw && (op == M_SUB)) { // 右 - 左 になっているので、引いてから符号を替える
            mo_op_r(c, M_SUB, e, rd, mo_spare(e, s));
            e_neg_l_dn(c, rd);
            mo_zn(c, rd, false);
        } else {
            mo_op_r(c, op, e, rd, ((e.k == Q_D) && (e.r == s)) ? (s + 1) : mo_spare(e, s));
        }
        if (small) mo_norm(c, rd, n->ty);
        return;
    }
    if ((n->kind == ND_SHL) || (n->kind == ND_SHR)) {
        const int t = ((n->kind == ND_SHL) ? 0 : (uns ? 1 : 2));
        if (mo_is_k(mo_peel(r))) {
            mo_val(c, l, rd, s);
            if (small) mo_conv(c, rd, l->ty, n->ty);
            mo_shi(c, t, (int)(mo_peel(r)->ival & 63), rd, s);
        } else {
            const mea_t e = mo_two(c, l, r, rd, s, 2, NULL);
            if (small) mo_conv(c, rd, l->ty, n->ty);
            mo_shr(c, t, e.r, rd);
        }
        if (small) mo_norm(c, rd, n->ty);
        return;
    }
    if (n->kind == ND_MUL) {
        int a = 0;
        int b = 0;
        int sg = 0;
        if (mo_is_k(l) && (!mo_is_k(r))) {
            const sgcc_node_t *t = l;
            l = r;
            r = t;
        }
        if (mo_is_k(r)) {
            const uint32_t k = (uint32_t)r->ival;
            if (k == 0) {
                mo_void(c, l, s);
                mo_set(c, rd, 0);
                return;
            }
            if ((k & (k - 1u)) == 0) {
                while ((k >> a) != 1u) a++;
                mo_val(c, l, rd, s);
                mo_shi(c, 0, a, rd, s);
                if (small) mo_norm(c, rd, n->ty);
                return;
            }
            if ((s <= 2) && mo_mulk(k, &a, &b, &sg) && ((b <= 8) || (!mo_s16(l)))) {
                mo_val(c, l, rd, s);
                mo_move(c, 4, mo_d(rd), mo_d(s));
                mo_shi(c, 0, b, rd, 3);
                if (sg > 0) e_add_l_dn_dn(c, rd, s);
                else e_sub_l_dn_dn(c, rd, s);
                mo_zn(c, rd, false);
                mo_shi(c, 0, a, rd, s);
                if (small) mo_norm(c, rd, n->ty);
                return;
            }
        }
        const bool s16 = (mo_s16(l) && mo_s16(r));
        if (s16 || (mo_u16(l) && mo_u16(r))) {
            const mea_t e = mo_two(c, l, r, rd, s, 2, &sw);
            w16(c, (uint16_t)((s16 ? 0xC1C0u : 0xC0C0u) | ((uint32_t)rd << 9) | mo_bits(e)));
            mo_ext(c, e, 2);
            mo_zn(c, rd, true);
            if (small) mo_norm(c, rd, n->ty);
            return;
        }
        const mea_t e = mo_two(c, l, r, 0, 1, 0, &sw);
        if ((e.k != Q_D) || (e.r != 1)) {
            if ((e.k == Q_IMM) && (e.sym == NULL)) mo_set(c, 1, e.d);
            else mo_move(c, 4, e, mo_d(1));
        }
        c->need_mul = true;
        mo_jsr(c, "__m68k_mul32");
        if (rd != 0) mo_move(c, 4, mo_d(0), mo_d(rd));
        if (small) mo_norm(c, rd, n->ty);
        return;
    }
    // 割り算
    if ((n->kind == ND_DIV) && mo_is_k(r) && (!uns)) {
        const uint32_t k = (uint32_t)r->ival;
        if ((k > 1u) && (k <= 0x40000000u) && ((k & (k - 1u)) == 0)) {
            int a = 0;
            while ((k >> a) != 1u) a++;
            mo_val(c, l, rd, s);
            if (!((c->nf_at == c->img.len) && (c->zf_r == rd))) e_tst_l_dn(c, rd);
            w16(c, (uint16_t)(0x6A00u | ((k <= 8u) ? 2u : 6u))); // BPL
            if (k <= 8u) e_addq_l_dn(c, (int)(k - 1u), rd);
            else e_addi_l_imm_dn(c, rd, (k - 1u));
            mo_shi(c, 2, a, rd, s);
            mo_forget(c);
            if (small) mo_norm(c, rd, n->ty);
            return;
        }
    }
    const mea_t e = mo_two(c, l, r, 0, 1, 0, NULL);
    if ((e.k != Q_D) || (e.r != 1)) {
        if ((e.k == Q_IMM) && (e.sym == NULL)) mo_set(c, 1, e.d);
        else mo_move(c, 4, e, mo_d(1));
    }
    if (uns) {
        c->need_udiv = true;
        mo_jsr(c, "__m68k_udiv32");
    } else {
        c->need_sdiv = true;
        mo_jsr(c, "__m68k_sdiv32");
    }
    const int q = ((n->kind == ND_MOD) ? 1 : 0);
    if (rd != q) mo_move(c, 4, mo_d(q), mo_d(rd));
    if (small) mo_norm(c, rd, n->ty);
}

// ---- 比較と分岐 ----
static int mo_swapcc(int cc) { // a ? b を b ? a の形で比べたときの条件
    switch (cc) {
    case CC_LT: return CC_GT;
    case CC_GT: return CC_LT;
    case CC_LE: return CC_GE;
    case CC_GE: return CC_LE;
    case CC_CS: return CC_HI;
    case CC_HI: return CC_CS;
    case CC_LS: return CC_CC;
    case CC_CC: return CC_LS;
    default: return cc;
    }
}

// rd の値（フラグが立っていればそれを使う）を 0 と比べる
static int mo_zero(t68_ctx_t *c, int rd, int cc) {
    if (cc == CC_LS) cc = CC_EQ;
    if (cc == CC_HI) cc = CC_NE;
    const bool z = ((c->zf_at == c->img.len) && (c->zf_r == rd));
    const bool nf = ((c->nf_at == c->img.len) && (c->zf_r == rd));
    if (z && ((cc == CC_EQ) || (cc == CC_NE))) return cc;
    if (nf && (cc == CC_LT)) return CC_MI;
    if (nf && (cc == CC_GE)) return CC_PL;
    e_tst_l_dn(c, rd);
    return cc;
}

// 比較 n のフラグを作り、真になる条件を返す
static int mo_flags(t68_ctx_t *c, const sgcc_node_t *n, int s) {
    const sgcc_node_t *l = mo_peel(n->lhs);
    const sgcc_node_t *r = mo_peel(n->rhs);
    bool u = false;
    mea_t e;
    (void)common_op_type(n->lhs->ty, n->rhs->ty, &u);
    int cc = ((n->kind == ND_EQ) ? CC_EQ : ((n->kind == ND_NE) ? CC_NE :
              ((n->kind == ND_LT) ? (u ? CC_CS : CC_LT) : (u ? CC_LS : CC_LE))));
    if (mo_is_k(l) && (!mo_is_k(r))) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        cc = mo_swapcc(cc);
    }
    if (mo_is_k(r)) {
        const int32_t k = (int32_t)(uint32_t)r->ival;
        const int vr = mo_var(l);
        if (mo_is_lv(l) && (vr == 0) && mo_is_i(l->ty) && (l->ty->size < 4)) { // 狭いまま比べる
            const bool b = (l->ty->size == 1);
            const bool lu = ty_unsigned(l->ty);
            const bool eq = ((cc == CC_EQ) || (cc == CC_NE));
            const bool in = (lu ? ((k >= 0) && (k <= (b ? 255 : 65535)))
                                : ((k >= (b ? -128 : -32768)) && (k <= (b ? 127 : 32767)) &&
                                   ((!u) || eq)));
            if (in) {
                if (lu && (cc == CC_LT)) cc = CC_CS;
                else if (lu && (cc == CC_LE)) cc = CC_LS;
                else if (lu && (cc == CC_GT)) cc = CC_HI;
                else if (lu && (cc == CC_GE)) cc = CC_CC;
                e = mo_lv(c, l, s, true);
                if (k == 0) mo_tst(c, l->ty->size, e);
                else mo_opi(c, M_CMP, l->ty->size, k, e);
                return cc;
            }
        }
        if (k == 0) {
            if ((vr != 0) && (vr < 8)) return mo_zero(c, vr, cc);
            if (mo_lv4(l) && (!(mo_static(c, l, &e) && (c->dl_at == c->img.len) &&
                                (e.k == Q_IND) && (e.r == R_A5) && (c->dl_d == e.d)))) {
                mo_tst(c, 4, mo_lv(c, l, s, true));
                return cc;
            }
            mo_val(c, l, s, (s + 1));
            return mo_zero(c, s, cc);
        }
        if (vr != 0) {
            if (mo_fit8(k) && (s <= 2)) {
                e_moveq(c, s, k);
                e = mo_d(s);
            } else {
                e = mo_imm(k);
            }
            if (vr >= 8) mo_op_an(c, M_CMP, e, (vr - 8));
            else if (e.k == Q_D) mo_op_dn(c, M_CMP, e, vr);
            else mo_opi(c, M_CMP, 4, k, mo_d(vr));
            return cc;
        }
        if (mo_lv4(l)) {
            e = mo_lv(c, l, s, true);
            const int t = mo_spare(e, s);
            if (mo_fit8(k) && (t <= 2)) {
                e_moveq(c, t, k);
                mo_op_dn(c, M_CMP, e, t);
                return mo_swapcc(cc);
            }
            mo_opi(c, M_CMP, 4, k, e);
            return cc;
        }
        mo_val(c, l, s, (s + 1));
        if (((cc == CC_EQ) || (cc == CC_NE)) && (k >= -8) && (k <= 8)) {
            mo_opi(c, M_SUB, 4, k, mo_d(s));
        } else if (mo_fit8(k) && (s <= 1)) {
            e_moveq(c, (s + 1), k);
            mo_op_dn(c, M_CMP, mo_d(s + 1), s);
        } else {
            mo_opi(c, M_CMP, 4, k, mo_d(s));
        }
        return cc;
    }
    if ((mo_var(l) == 0) && (mo_var(r) != 0)) { // レジスタの変数を左に
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        cc = mo_swapcc(cc);
    }
    const int vl = mo_var(l);
    if (vl != 0) {
        if (!mo_opnd(c, r, 0, &e)) {
            if (mo_lv4(r) && ((s + mo_aneed(r)) <= 3)) {
                e = mo_lv(c, r, s, true);
            } else {
                mo_val(c, r, s, (s + 1));
                e = mo_d(s);
            }
        }
        if (vl >= 8) mo_op_an(c, M_CMP, e, (vl - 8));
        else mo_op_dn(c, M_CMP, e, vl);
        return cc;
    }
    bool sw = false;
    e = mo_two(c, l, r, s, (s + 1), 0, &sw);
    mo_op_dn(c, M_CMP, e, s);
    return (sw ? mo_swapcc(cc) : cc);
}

static bool mo_cmp_ok(const sgcc_node_t *n) {
    return (mo_is_cmp(n) && ((mo_is_i(n->lhs->ty) && mo_is_i(n->rhs->ty)) ||
                             ((!ty_is_mem(n->lhs->ty)) && (!ty_is_mem(n->rhs->ty)))));
}

static void mo_br(t68_ctx_t *c, const sgcc_node_t *n, bool sense, int label, int s) {
    if (c->diag->has_error) return;
    n = mo_peel(n);
    switch (n->kind) {
    case ND_NUM:
        if (((uint32_t)n->ival != 0) == sense) mo_bra(c, label);
        return;
    case ND_LOGNOT:
        mo_br(c, n->lhs, (!sense), label, s);
        return;
    case ND_LOGAND: case ND_LOGOR:
        if ((n->kind == ND_LOGAND) == sense) { // 両方見てから
            const int skip = mo_label(c);
            mo_br(c, n->lhs, (!sense), skip, s);
            mo_br(c, n->rhs, sense, label, s);
            mo_here(c, skip);
        } else {
            mo_br(c, n->lhs, sense, label, s);
            mo_br(c, n->rhs, sense, label, s);
        }
        return;
    case ND_COMMA:
        mo_void(c, n->lhs, s);
        mo_br(c, n->rhs, sense, label, s);
        return;
    case ND_CAST:
        if ((n->ty->kind == TY_BOOL) && mo_is_i(n->lhs->ty)) {
            mo_br(c, n->lhs, sense, label, s);
            return;
        }
        break;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        if (mo_cmp_ok(n)) {
            const int cc = mo_flags(c, n, s);
            mo_bcc(c, (sense ? cc : inv_cond(cc)), label);
            return;
        }
        break;
    default:
        break;
    }
    if ((n->kind == ND_BITAND) && mo_is_k(n->rhs)) { // 1 ビットだけ見る
        const uint32_t k = (uint32_t)n->rhs->ival;
        const sgcc_node_t *l = mo_peel(n->lhs);
        if ((k != 0) && ((k & (k - 1u)) == 0)) {
            int b = 0;
            while ((k >> b) != 1u) b++;
            const int vr = mo_var(l);
            mea_t e = mo_d(vr);
            const bool m = (mo_is_lv(l) && mo_is_i(l->ty) && (vr == 0) &&
                            (b < (l->ty->size * 8)) && (l->ty->kind != TY_BOOL));
            if (m) {
                e = mo_plus(c, mo_lv(c, l, s, false), (l->ty->size - 1 - (b >> 3)));
                b &= 7;
            } else if ((vr == 0) || (vr >= 8)) {
                mo_val(c, l, s, (s + 1));
                e = mo_d(s);
            }
            w16(c, (uint16_t)(0x0800u | mo_bits(e))); // BTST #b,ea
            w16(c, (uint16_t)b);
            mo_ext(c, e, 1);
            mo_bcc(c, (sense ? CC_NE : CC_EQ), label);
            return;
        }
    }
    int cc = CC_NE;
    const int vr = mo_var(n);
    if ((vr != 0) && (vr < 8)) {
        cc = mo_zero(c, vr, cc);
    } else if (mo_is_lv(n) && mo_is_i(n->ty) && (vr == 0)) {
        mo_tst(c, n->ty->size, mo_lv(c, n, s, true));
    } else {
        mo_val(c, n, s, (s + 1));
        cc = mo_zero(c, s, cc);
    }
    mo_bcc(c, (sense ? cc : inv_cond(cc)), label);
}

// 条件の値（0 / 1）を rd に
static void mo_truth(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s) {
    const int sb = ((rd < 3) ? rd : s);
    if (mo_cmp_ok(n)) {
        const int cc = mo_flags(c, n, sb);
        const int t = ((rd < 3) ? (rd + 1) : s);
        e_scc_dn(c, cc, rd);
        if (t <= 2) {
            e_moveq(c, t, 1);
            e_and_l_dn_dn(c, rd, t);
        } else {
            e_andi_l_imm_dn(c, rd, 1);
        }
        mo_zn(c, rd, true);
        return;
    }
    if ((n->kind == ND_LOGNOT) && mo_is_i(n->lhs->ty) && (!mo_is_cmp(n->lhs)) &&
        (n->lhs->kind != ND_LOGAND) && (n->lhs->kind != ND_LOGOR)) {
        mo_val(c, n->lhs, rd, s);
        e_neg_l_dn(c, rd);
        w16(c, (uint16_t)(0x9180u | ((uint32_t)rd << 9) | (uint32_t)rd)); // SUBX.L
        e_addq_l_dn(c, 1, rd);
        mo_zn(c, rd, false);
        return;
    }
    const int end = mo_label(c);
    if ((s + mo_need(n)) <= 3) { // rd を壊さずに調べられる
        e_moveq(c, rd, 0);
        mo_br(c, n, false, end, s);
        e_moveq(c, rd, 1);
    } else {
        const int f = mo_label(c);
        mo_br(c, n, false, f, sb);
        e_moveq(c, rd, 1);
        mo_bra(c, end);
        mo_here(c, f);
        e_moveq(c, rd, 0);
    }
    mo_here(c, end);
}

// ---- 代入 ----
static void mo_to_var(t68_ctx_t *c, int v, const sgcc_type_t *t, const sgcc_node_t *rhs, int s) {
    const sgcc_node_t *r = (mo_fits(rhs->ty, t) ? mo_peel(rhs) : rhs);
    mea_t e;
    if ((t->kind != TY_BOOL) && (!mo_fits(rhs->ty, t))) r = mo_narrow(rhs, t->size);
    if (v >= 8) {
        const int an = (v - 8);
        if (mo_is_k(r) && ((uint32_t)r->ival == 0)) {
            mo_op_an(c, M_SUB, mo_a(an), an); // SUBA.L An,An
            return;
        }
        if (((r->kind == ND_ADD) || (r->kind == ND_SUB)) && mo_is_i(r->rhs->ty) &&
            (mo_var(mo_peel(r->lhs)) == v)) {
            const sgcc_node_t *y = mo_peel(r->rhs);
            const int op = ((r->kind == ND_ADD) ? M_ADD : M_SUB);
            if (mo_is_k(y)) {
                const int32_t k = (int32_t)(uint32_t)y->ival;
                if (((k >= -8) && (k <= 8)) || (!mo_fit16(k)) || (k == -32768)) {
                    if ((k >= -8) && (k <= 8)) mo_opi(c, op, 4, k, mo_a(an));
                    else mo_op_an(c, op, mo_imm(k), an);
                } else {
                    mo_lea(c, mo_ind(an, ((op == M_ADD) ? k : -k)), an);
                }
                return;
            }
            if (!mo_opnd(c, y, 0, &e)) {
                if (mo_lv4(y) && ((s + mo_aneed(y)) <= 3)) {
                    e = mo_lv(c, y, s, true);
                } else {
                    mo_val(c, y, s, (s + 1));
                    e = mo_d(s);
                }
            }
            mo_op_an(c, op, e, an);
            return;
        }
        if (mo_opnd(c, r, 0, &e)) {
            if ((e.k == Q_IMM) && (e.sym != NULL)) {
                e.k = Q_ABS;
                mo_lea(c, e, an);
            } else if (!((e.k == Q_A) && (e.r == an))) {
                mo_move(c, 4, e, mo_a(an));
            }
            return;
        }
        if (mo_lv4(r) && ((s + mo_aneed(r)) <= 3)) {
            mo_move(c, 4, mo_lv(c, r, s, true), mo_a(an));
            return;
        }
        if (((r->kind == ND_ADD) || (r->kind == ND_SUB) || (r->kind == ND_ADDR) ||
             (!mo_is_i(r->ty))) && ((s + mo_pneed(r)) <= 3)) {
            mo_lea(c, mo_ptr(c, r, s, false), an);
            return;
        }
        mo_val(c, r, s, (s + 1));
        e_move_dn_an(c, an, s);
        return;
    }
    const int op = ((mo_is_i(r->ty) && (r->ty->size == 4) && (t->kind != TY_BOOL))
                        ? mo_op_of(r->kind) : -1);
    const bool sh = (((r->kind == ND_SHL) || (r->kind == ND_SHR)) && (r->ty->size == 4) &&
                     (t->kind != TY_BOOL));
    if ((op >= 0) || sh) { // v = v op y
        const sgcc_node_t *y = NULL;
        if (mo_var(mo_peel(r->lhs)) == v) y = mo_peel(r->rhs);
        else if (mo_comm(r->kind) && (mo_var(mo_peel(r->rhs)) == v)) y = mo_peel(r->lhs);
        if (y != NULL) {
            const int cls = mo_cls(r->kind);
            int t2 = s;
            if (!mo_opnd(c, y, cls, &e)) {
                if (mo_lv4(y) && (cls != 2) && ((s + mo_aneed(y)) <= 3)) {
                    e = mo_lv(c, y, s, true);
                    t2 = mo_spare(e, s);
                } else {
                    mo_val(c, y, s, (s + 1));
                    e = mo_d(s);
                    t2 = (s + 1);
                }
            }
            if (sh) {
                const int d = ((r->kind == ND_SHL) ? 0 : (ty_unsigned(r->ty) ? 1 : 2));
                if (e.k == Q_IMM) mo_shi(c, d, (int)(e.d & 63), v, t2);
                else mo_shr(c, d, e.r, v);
            } else {
                mo_op_r(c, op, e, v, t2);
            }
            mo_norm(c, v, t);
            return;
        }
    }
    if (!mo_refs(r, v)) {
        mo_val(c, r, v, s);
        mo_conv(c, v, r->ty, t);
        return;
    }
    if (mo_var(r) == v) return;
    mo_val(c, r, s, (s + 1));
    mo_conv(c, s, r->ty, t);
    mo_move(c, 4, mo_d(s), mo_d(v));
}

// x = x op y をメモリの上でする（値は要らないとき）
static bool mo_rmw(t68_ctx_t *c, const sgcc_node_t *lv, const sgcc_node_t *r, int s) {
    const int sz = lv->ty->size;
    if ((lv->ty->kind == TY_BOOL) || (!sgcc_no_side(lv))) return false;
    r = mo_narrow(r, sz);
    if (!mo_is_i(r->ty)) return false;
    if (((r->kind == ND_NEG) || (r->kind == ND_BITNOT)) &&
        mo_same(lv, mo_narrow(r->lhs, sz)) && ((s + mo_aneed(lv)) <= 3)) {
        mo_one(c, ((r->kind == ND_NEG) ? M_NEG : M_NOT), sz, mo_lv(c, lv, s, false));
        return true;
    }
    const int op = mo_op_of(r->kind);
    if (op < 0) return false;
    const sgcc_node_t *y = r->rhs;
    if (!mo_same(lv, mo_narrow(r->lhs, sz))) {
        if ((op == M_SUB) || (!mo_same(lv, mo_narrow(y, sz)))) return false;
        y = r->lhs;
    }
    y = mo_narrow(y, sz);
    if (!mo_is_i(y->ty)) return false;
    const int na = mo_aneed(lv);
    if (mo_is_k(y)) {
        if ((s + na) > 3) return false;
        const mea_t e = mo_lv(c, lv, s, false);
        const int t = mo_spare(e, s);
        const int32_t k = (int32_t)(uint32_t)y->ival;
        if ((sz == 4) && mo_fit8(k) && (t <= 2) &&
            (!(((op == M_ADD) || (op == M_SUB)) && (k >= -8) && (k <= 8)))) {
            e_moveq(c, t, k);
            mo_op_ea(c, op, 4, t, e);
        } else {
            mo_opi(c, op, sz, k, e);
        }
        return true;
    }
    if (!sgcc_no_side(y)) return false;
    const int vy = mo_var(y);
    const int ds = (((vy != 0) && (vy < 8)) ? vy : s);
    const int s2 = ((ds == s) ? (s + 1) : s);
    if ((s2 + na) > 3) return false;
    if (ds == s) mo_val(c, y, s, (s + 1));
    mo_op_ea(c, op, sz, ds, mo_lv(c, lv, s2, false));
    return true;
}

// 代入。rd が 0 以上なら値も rd へ（-1 なら値は要らない）
static void mo_assign(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s) {
    const sgcc_node_t *lv = n->lhs;
    const sgcc_type_t *t = lv->ty;
    const int sz = t->size;
    const bool isb = (t->kind == TY_BOOL);
    const int vr = mo_var(lv);
    const int sb = (((rd >= 0) && (rd < 3)) ? rd : s);
    const sgcc_node_t *r = n->rhs;
    mea_t e;
    if (vr != 0) {
        mo_to_var(c, vr, t, r, sb);
        if ((rd >= 0) && (rd != vr)) mo_move(c, 4, mo_reg(vr), mo_d(rd));
        return;
    }
    const int na = mo_aneed(lv);
    if (rd < 0) {
        if (mo_rmw(c, lv, r, s)) return;
        const sgcc_node_t *k = (isb ? mo_peel(r) : mo_narrow(r, sz));
        if (mo_is_k(k) && ((s + na) <= 3)) {
            const int32_t v = (isb ? ((uint32_t)k->ival != 0) : (int32_t)(uint32_t)k->ival);
            e = mo_lv(c, lv, s, true);
            const int x = mo_spare(e, s);
            if ((v == 0) || ((sz == 1) && ((v & 0xFF) == 0)) || ((sz == 2) && ((v & 0xFFFF) == 0))) {
                mo_one(c, M_CLR, sz, e);
            } else if ((sz == 4) && mo_fit8(v) && (x <= 2)) {
                e_moveq(c, x, v);
                mo_store(c, x, e, 4);
            } else {
                mo_move(c, sz, mo_imm(v), e);
            }
            return;
        }
        if (!isb) r = k;
        if ((sz == 4) && mo_opnd(c, r, 0, &e) && ((s + na) <= 3)) {
            mo_move(c, 4, e, mo_lv(c, lv, s, true));
            return;
        }
        mea_t d;
        if ((!isb) && mo_is_lv(r) && mo_is_i(r->ty) && (r->ty->size >= sz) && (mo_var(r) == 0) &&
            ((s + mo_aneed(r)) <= 3) && ((s + na) <= 3)) { // 場所から場所へ
            int st = 0;
            const bool inc = ((lv->kind == ND_DEREF) && (mo_step(lv->lhs, sz, &st) != 0));
            if (mo_clean(c, lv, &d) || inc) {
                e = mo_lv(c, r, s, (r->ty->size == sz));
                e = mo_plus(c, e, (r->ty->size - sz));
                if (inc) d = mo_lv(c, lv, s, true);
                mo_move(c, sz, e, d);
                return;
            }
        }
    }
    const int x = ((rd >= 0) ? rd : s);
    const int xs = ((x < 3) ? (x + 1) : s);
    const sgcc_node_t *p = r;
    const int vy = mo_var(p);
    if ((rd < 0) && (!isb) && (vy != 0) && (vy < 8) && ((s + na) <= 3)) {
        mo_move(c, sz, mo_d(vy), mo_lv(c, lv, s, true));
        return;
    }
    mo_val(c, p, x, xs);
    if (isb || (rd >= 0)) mo_conv(c, x, r->ty, t);
    if ((xs + na) <= 3) {
        mo_store(c, x, mo_lv(c, lv, xs, true), sz);
        return;
    }
    if (x >= 3) { // 変数のレジスタにある
        mo_store(c, x, mo_lv(c, lv, 0, true), sz);
        return;
    }
    mo_move(c, 4, mo_d(x), k_sp_push);
    e = mo_lv(c, lv, 0, true);
    const int y = mo_spare(e, 0);
    if (y > 2) {
        mo_lea(c, e, R_A0);
        e = mo_ind(R_A0, 0);
    }
    const int z = ((y > 2) ? 0 : y);
    mo_move(c, 4, k_sp_pop, mo_d(z));
    mo_store(c, z, e, sz);
    if ((rd >= 0) && (rd != z)) mo_move(c, 4, mo_d(z), mo_d(rd));
}

// 構造体など。番地から番地へ写す。rd が 0 以上なら先の番地を rd へ
static void mo_copy(t68_ctx_t *c, const sgcc_node_t *n, int rd) {
    const int size = n->lhs->ty->size;
    const bool even = (n->lhs->ty->align >= 2);
    mea_t es;
    mea_t ed;
    if (size <= 0) {
        mo_void(c, n->rhs, 0);
        ed = mo_lv(c, n->lhs, 0, false);
        if (rd >= 0) mo_to_d(c, ed, rd);
        return;
    }
    if ((rd < 0) && even && (size <= 8) && ((size & 1) == 0) && mo_clean(c, n->lhs, &ed) &&
        mo_clean(c, n->rhs, &es) && ((size == 4) || (size == 8) || (size == 2)) &&
        ((es.k != Q_IND) || mo_fit16(es.d + 4)) && ((ed.k != Q_IND) || mo_fit16(ed.d + 4))) {
        mo_move(c, ((size == 2) ? 2 : 4), es, ed);
        if (size == 8) {
            es.d += 4;
            ed.d += 4;
            mo_move(c, 4, es, ed);
        }
        return;
    }
    es = mo_lv(c, n->rhs, 0, false);
    if (mo_aneed(n->lhs) <= 3) {
        mo_lea(c, es, R_A1);
        ed = mo_lv(c, n->lhs, 0, false);
    } else {
        es = mo_src(c, es);
        w16(c, (uint16_t)(0x4840u | mo_bits(es))); // PEA
        mo_ext(c, es, 4);
        ed = mo_lv(c, n->lhs, 0, false);
        mo_move(c, 4, k_sp_pop, mo_a(R_A1));
    }
    mo_lea(c, ed, R_A0);
    const mea_t from = {Q_INC, R_A1, 0, 0, NULL};
    const mea_t to = {Q_INC, R_A0, 0, 0, NULL};
    if ((!even) && (size > 4)) {
        mo_set(c, 0, size);
        c->need_copy_helper = true;
        mo_jsr(c, "__m68k_memcpy_regs");
        if (rd > 0) mo_move(c, 4, mo_d(0), mo_d(rd));
        return;
    }
    if (rd >= 0) mo_move(c, 4, mo_a(R_A0), mo_d(rd));
    if (!even) {
        for (int i = 0; i < size; i++) mo_move(c, 1, from, to);
        return;
    }
    const int cnt = ((rd == 0) ? 1 : 0);
    const int nl = (size / 4);
    if (nl <= 4) {
        for (int i = 0; i < nl; i++) mo_move(c, 4, from, to);
    } else {
        const int blk = (nl - 1);
        if (blk > 0xFFFF) {
            const int hi = (blk >> 16);
            mo_set(c, 2, hi); // 外の輪
        }
        mo_set(c, cnt, (blk & 0xFFFF));
        const uint32_t top = c->img.len;
        mo_move(c, 4, from, to);
        w16(c, (uint16_t)(0x51C8u | (uint32_t)cnt)); // DBRA
        w16(c, (uint16_t)(top - c->img.len));
        if (blk > 0xFFFF) {
            w16(c, 0x51CAu); // DBRA D2（cnt は 0xFFFF になっている）
            w16(c, (uint16_t)(top - c->img.len));
        }
    }
    if ((size & 2) != 0) mo_move(c, 2, from, to);
    if ((size & 1) != 0) mo_move(c, 1, from, to);
    mo_forget(c);
}

// ---- 呼び出し ----
static void mo_jsr(t68_ctx_t *c, const char *name) {
    if (c->near >= 1) {
        w16(c, 0x6100u); // BSR.W
        const uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, M68K_FIX_PCREL16, name, 0);
    } else {
        e_jsr(c, name);
    }
    mo_forget(c);
}

static void mo_pea(t68_ctx_t *c, mea_t e) {
    if ((e.k == Q_IND) && (e.d == 0) && (e.sym == NULL)) {
        mo_move(c, 4, mo_a(e.r), k_sp_push);
        return;
    }
    e = mo_src(c, e);
    w16(c, (uint16_t)(0x4840u | mo_bits(e)));
    mo_ext(c, e, 4);
}

static void mo_push(t68_ctx_t *c, const sgcc_node_t *n, const sgcc_type_t *t) {
    mea_t e;
    if (!mo_is_i(t)) { // 番地を渡す
        if (mo_is_i(n->ty)) {
            mo_val(c, n, 0, 1);
            mo_move(c, 4, mo_d(0), k_sp_push);
        } else {
            mo_pea(c, mo_lv(c, n, 0, false));
        }
        return;
    }
    const bool fit = ((!mo_is_i(n->ty)) || mo_fits(n->ty, t));
    const sgcc_node_t *p = mo_peel(n);
    if (fit && mo_opnd(c, p, 0, &e)) {
        if (e.k == Q_IMM) {
            if ((e.sym == NULL) && (e.d == 0)) {
                mo_one(c, M_CLR, 4, k_sp_push);
                return;
            }
            e.k = Q_ABS;
            mo_pea(c, e);
        } else {
            mo_move(c, 4, e, k_sp_push);
        }
        return;
    }
    if (fit && mo_lv4(p)) {
        mo_move(c, 4, mo_lv(c, p, 0, true), k_sp_push);
        return;
    }
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (fit && ((!mo_is_i(p->ty)) || (p->kind == ND_ADDR) || sgcc_addr_value_const(p, &v, &off) ||
                ((p->kind == ND_ADD) && (mo_pneed(p) <= 3)))) {
        mo_pea(c, mo_ptr(c, p, 0, false));
        return;
    }
    mo_val(c, n, 0, 1);
    if (mo_is_i(n->ty)) mo_conv(c, 0, n->ty, t);
    mo_move(c, 4, mo_d(0), k_sp_push);
}

static void mo_call(t68_ctx_t *c, const sgcc_node_t *n, int rd) {
    if ((n->func_name != NULL) && (strcmp(n->func_name, "__sgcc_va_start") == 0)) {
        if (rd >= 0) mo_to_d(c, mo_ind(R_A5, (int32_t)c->cur_va_off), rd);
        return;
    }
    const sgcc_type_t *fty = call_func_type(n);
    const sgcc_node_t *argv[16];
    const sgcc_type_t *aty[16];
    int argc = 0;
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (argc >= 16) {
            m68k_err(c->diag, n->line, "68000: too many arguments");
            return;
        }
        const sgcc_type_t *t = a->ty;
        if ((fty != NULL) && fty->has_proto && (argc < fty->n_params) &&
            (fty->param_tys != NULL) && (fty->param_tys[argc] != NULL)) {
            t = fty->param_tys[argc];
        } else if ((t != NULL) && ((t->kind == TY_ARRAY) || (t->kind == TY_FUNC))) {
            t = &k_ty_ptr32;
        } else if ((t == NULL) || ((t->size < 4) && (!ty_is_agg(t)))) {
            t = &k_ty_i32_s;
        }
        if ((!ty_is_agg(t)) && (val_size(t) < 1)) {
            unsupported_type(c, t, a->line);
            return;
        }
        argv[argc] = a;
        aty[argc++] = t;
    }
    const bool ret_mem = ((n->ty != NULL) && (ty_is_mem(n->ty) || (n->ty->kind == TY_STRUCT) ||
                                              (n->ty->kind == TY_UNION)));
    if (ret_mem && (n->ret_var == NULL)) {
        m68k_err(c->diag, n->line, "68000: missing hidden return storage");
        return;
    }
    if ((n->func_name != NULL) && (!user_defines_func(c, n->func_name))) {
        if (is_gfx_name(n->func_name) && (c->fmt != M68K_FMT_FLAT)) {
            m68k_err(c->diag, n->line,
                     "68000: gfx_* bridge is only available for flat images in comrun");
            return;
        }
        if (is_builtin_name(n->func_name)) mark_builtin(c, n->func_name);
    }
    int slots = argc;
    // 関数へのポインタ。作業用のレジスタで作れるものは引数のあとで読む
    const bool ind = (n->func_name == NULL);
    const bool late = (ind && sgcc_no_side(n->lhs) && (mo_pneed(n->lhs) <= 3));
    if (ind && (!late)) {
        mo_pea(c, mo_ptr(c, n->lhs, 0, false));
        slots++;
    }
    for (int i = argc - 1; i >= 0; i--) mo_push(c, argv[i], aty[i]);
    if (ret_mem) {
        mo_pea(c, mo_plus(c, mo_ind(R_A5, -n->ret_var->offset), 0));
        slots++;
    }
    if (!ind) {
        mo_jsr(c, n->func_name);
    } else {
        mea_t e;
        if (late) {
            e = mo_src(c, mo_ptr(c, n->lhs, 0, false));
        } else {
            mo_move(c, 4, mo_ind(R_A7, ((slots - 1) * 4)), mo_a(R_A0));
            e = mo_ind(R_A0, 0);
        }
        w16(c, (uint16_t)(0x4E80u | mo_bits(e))); // JSR
        mo_ext(c, e, 4);
    }
    if ((slots > 0) && (slots <= 2)) mo_opi(c, M_ADD, 4, (slots * 4), mo_a(R_A7));
    else if (slots > 0) mo_lea(c, mo_ind(R_A7, (slots * 4)), R_A7);
    mo_forget(c);
    if (rd < 0) return;
    if (ret_mem) {
        mo_to_d(c, mo_plus(c, mo_ind(R_A5, -n->ret_var->offset), 0), rd);
    } else if (rd != 0) {
        mo_move(c, 4, mo_d(0), mo_d(rd));
    }
}

// ---- 式 ----
static void mo_cond(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s) { // rd < 0 なら値は要らない
    const int other = mo_label(c);
    const int end = mo_label(c);
    mo_br(c, n->cond, false, other, (((rd >= 0) && (rd < 3)) ? rd : s));
    for (int i = 0; i < 2; i++) {
        const sgcc_node_t *b = ((i == 0) ? n->then_br : n->else_br);
        if (i == 1) {
            mo_bra(c, end);
            mo_here(c, other);
        }
        if (rd < 0) {
            mo_void(c, b, s);
        } else {
            mo_val(c, b, rd, s);
            mo_conv(c, rd, b->ty, n->ty);
        }
    }
    mo_here(c, end);
}

static void mo_void(t68_ctx_t *c, const sgcc_node_t *n, int s) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_NUM: case ND_VAR: case ND_ADDR:
        if ((n->kind != ND_ADDR) || sgcc_no_side(n)) return;
        break;
    case ND_ASSIGN:
        if (mo_is_i(n->lhs->ty)) mo_assign(c, n, -1, s);
        else mo_copy(c, n, -1);
        return;
    case ND_CALL:
        mo_call(c, n, -1);
        return;
    case ND_COMMA:
        mo_void(c, n->lhs, s);
        mo_void(c, n->rhs, s);
        return;
    case ND_COND:
        mo_cond(c, n, -1, s);
        return;
    case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
        mo_void(c, n->lhs, s);
        return;
    case ND_LOGAND: case ND_LOGOR: {
        const int end = mo_label(c);
        mo_br(c, n->lhs, (n->kind == ND_LOGOR), end, s);
        mo_void(c, n->rhs, s);
        mo_here(c, end);
        return;
    }
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        mo_void(c, n->lhs, s);
        mo_void(c, n->rhs, s);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) mo_stmt(c, b);
        return;
    default:
        break;
    }
    if (n->ty == NULL) return;
    mo_val(c, n, s, (s + 1));
}

static void mo_val(t68_ctx_t *c, const sgcc_node_t *n, int rd, int s) {
    if ((n == NULL) || c->diag->has_error) return;
    const int sb = ((rd < 3) ? rd : s);
    if (sb > 2) { // 見積もりの誤り。黙って壊さない
        m68k_err(c->diag, n->line, "68000: internal error (no scratch register)");
        return;
    }
    if (n->kind == ND_STMT_EXPR) {
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) {
            // 最後の式の値が全体の値
            if ((b->next == NULL) && (b->kind == ND_EXPR_STMT)) mo_val(c, b->lhs, rd, s);
            else mo_stmt(c, b);
        }
        return;
    }
    if (n->kind == ND_CALL) {
        mo_call(c, n, rd);
        return;
    }
    if (n->kind == ND_COMMA) {
        mo_void(c, n->lhs, sb);
        mo_val(c, n->rhs, rd, s);
        return;
    }
    if (n->kind == ND_COND) {
        mo_cond(c, n, rd, s);
        return;
    }
    if ((n->kind == ND_ASSIGN) && (!mo_is_i(n->lhs->ty))) {
        mo_copy(c, n, rd);
        return;
    }
    if (n->kind == ND_ADDR) {
        mo_to_d(c, mo_lv(c, n->lhs, sb, false), rd);
        return;
    }
    if (!mo_is_i(n->ty)) {
        if ((n->ty != NULL) && (n->ty->kind == TY_VOID)) {
            mo_void(c, n, sb);
        } else if (mo_is_lv(n)) {
            mo_to_d(c, mo_lv(c, n, sb, false), rd);
        } else if (n->kind == ND_CAST) {
            mo_val(c, n->lhs, rd, s);
        } else {
            unsupported_type(c, n->ty, n->line);
        }
        return;
    }
    switch (n->kind) {
    case ND_NUM:
        mo_set(c, rd, (int32_t)(uint32_t)n->ival);
        return;
    case ND_VAR: case ND_DEREF: case ND_MEMBER: case ND_CPART:
        mo_load(c, mo_lv(c, n, sb, true), n->ty, rd);
        return;
    case ND_CAST: {
        const sgcc_node_t *p = n->lhs;
        if (!mo_is_i(p->ty)) {
            mo_val(c, p, rd, s);
            return;
        }
        if (n->ty->kind != TY_BOOL) {
            p = mo_narrow(p, n->ty->size);
            if (mo_is_lv(p) && (p->ty->size > n->ty->size) && (mo_var(p) == 0)) {
                const int d = (p->ty->size - n->ty->size); // 狭く読む
                mo_load(c, mo_plus(c, mo_lv(c, p, sb, false), d), n->ty, rd);
                return;
            }
        }
        mo_val(c, p, rd, s);
        mo_conv(c, rd, p->ty, n->ty);
        return;
    }
    case ND_NEG: case ND_BITNOT:
        mo_val(c, n->lhs, rd, s);
        if (n->kind == ND_NEG) e_neg_l_dn(c, rd);
        else e_not_l_dn(c, rd);
        mo_zn(c, rd, (n->kind == ND_BITNOT));
        mo_norm(c, rd, n->ty);
        return;
    case ND_LOGNOT: case ND_LOGAND: case ND_LOGOR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        mo_truth(c, n, rd, s);
        return;
    case ND_ASSIGN:
        mo_assign(c, n, rd, s);
        return;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        mo_bin(c, n, rd, s);
        return;
    default:
        m68k_err(c->diag, n->line, "68000: unsupported expression node %d", (int)n->kind);
        return;
    }
}

// ---- 文 ----
// 名前（goto）や節（case）に付けた札。無ければ作る
static int mo_key(t68_ctx_t *c, const char *name, const void *node) {
    for (int i = c->n_ok - 1; i >= 0; i--) {
        if ((node != NULL) ? (c->ok[i].node == node)
                           : ((c->ok[i].name != NULL) && (strcmp(c->ok[i].name, name) == 0))) {
            return c->ok[i].label;
        }
    }
    if (!mo_grow(c, (void **)&c->ok, c->n_ok, &c->cap_ok, sizeof(*c->ok))) return 0;
    const int l = mo_label(c);
    c->ok[c->n_ok].name = name;
    c->ok[c->n_ok].node = node;
    c->ok[c->n_ok++].label = l;
    return l;
}

static bool mo_enter(t68_ctx_t *c, bool sw, int brk, int cont) {
    if (c->loop_depth >= 64) {
        m68k_err(c->diag, 0, "68000: too deeply nested loops");
        return false;
    }
    const int d = c->loop_depth++;
    c->frame_switch[d] = sw;
    c->obrk[d] = brk;
    c->ocont[d] = cont;
    return true;
}

static void mo_switch(t68_ctx_t *c, const sgcc_node_t *n) {
    const int end = mo_label(c);
    int ncase = 0;
    int64_t lo = 0;
    int64_t hi = 0;
    for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next, ncase++) {
        const int32_t v = (int32_t)(uint32_t)k->ival;
        if ((ncase == 0) || (v < lo)) lo = v;
        if ((ncase == 0) || (v > hi)) hi = v;
    }
    mo_val(c, n->cond, 0, 1);
    const int def = ((n->default_case != NULL) ? mo_key(c, NULL, n->default_case) : end);
    if ((ncase >= 7) && ((hi - lo) < (ncase * 3)) && (!c->no_tab)) { // 表で飛ぶ
        mo_op_k(c, M_SUB, (int32_t)lo, 0, 1);
        mo_set(c, 1, (int32_t)(hi - lo));
        mo_op_dn(c, M_CMP, mo_d(1), 0);
        mo_bcc(c, CC_HI, def);
        e_add_l_dn_dn(c, 0, 0);
        w16(c, 0x303Bu); w16(c, 0x0006u); // MOVE.W 表(PC,D0.W),D0
        w16(c, 0x4EFBu); w16(c, 0x0002u); // JMP 表(PC,D0.W)
        const int tab = mo_label(c);
        mo_here(c, tab);
        for (int64_t v = lo; v <= hi; v++) {
            int l = def;
            for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
                if ((int32_t)(uint32_t)k->ival == v) l = mo_key(c, NULL, k);
            }
            mo_item(c, 2, l, tab);
            w16(c, 0);
        }
    } else { // 引きながら 0 と比べる
        uint32_t now = 0;
        for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
            const int32_t d = (int32_t)((uint32_t)k->ival - now);
            int cc = CC_EQ;
            if (d == 0) cc = mo_zero(c, 0, CC_EQ);
            else if ((d >= -8) && (d <= 8)) mo_opi(c, M_SUB, 4, d, mo_d(0));
            else mo_op_k(c, M_SUB, d, 0, 1);
            now = (uint32_t)k->ival;
            mo_bcc(c, cc, mo_key(c, NULL, k));
        }
        mo_bra(c, def);
    }
    if (!mo_enter(c, true, end, 0)) return;
    mo_stmt(c, n->then_br);
    c->loop_depth--;
    mo_here(c, end);
}

static void mo_loop(t68_ctx_t *c, const sgcc_node_t *n) {
    const int top = mo_label(c);
    const int next = mo_label(c);
    const int test = mo_label(c);
    const int end = mo_label(c);
    if (n->init != NULL) mo_stmt(c, n->init);
    if ((n->kind != ND_DO) && (n->cond != NULL)) mo_bra(c, test);
    mo_here(c, top);
    if (!mo_enter(c, false, end, ((n->kind == ND_FOR) ? next : test))) return;
    mo_stmt(c, n->then_br);
    c->loop_depth--;
    mo_here(c, next);
    if (n->inc != NULL) mo_void(c, n->inc, 0);
    mo_here(c, test);
    if (n->cond != NULL) mo_br(c, n->cond, true, top, 0);
    else mo_bra(c, top);
    mo_here(c, end);
}

static void mo_stmt(t68_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) mo_stmt(c, s);
        return;
    case ND_EXPR_STMT:
        mo_void(c, n->lhs, 0);
        return;
    case ND_RETURN:
        if (n->lhs != NULL) {
            if ((c->cur_ret_ty == NULL) || (c->cur_ret_ty->kind == TY_VOID)) {
                mo_void(c, n->lhs, 0);
            } else {
                mo_val(c, n->lhs, 0, 1);
                mo_conv(c, 0, n->lhs->ty, c->cur_ret_ty);
            }
        }
        if (c->bare_rts) {
            e_rts(c);
            mo_forget(c);
        } else {
            mo_bra(c, 0);
        }
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            m68k_err(c->diag, n->line, "68000: break outside loop");
            return;
        }
        mo_bra(c, c->obrk[c->loop_depth - 1]);
        return;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while ((d >= 0) && c->frame_switch[d]) d--;
        if (d < 0) {
            m68k_err(c->diag, n->line, "68000: continue outside loop");
            return;
        }
        mo_bra(c, c->ocont[d]);
        return;
    }
    case ND_LABEL:
        if (n->label_name != NULL) mo_here(c, mo_key(c, n->label_name, NULL));
        mo_stmt(c, n->lhs);
        return;
    case ND_GOTO:
        if (n->label_name != NULL) mo_bra(c, mo_key(c, n->label_name, NULL));
        return;
    case ND_IF: {
        const int other = mo_label(c);
        mo_br(c, n->cond, false, other, 0);
        mo_stmt(c, n->then_br);
        if (n->else_br != NULL) {
            const int end = mo_label(c);
            mo_bra(c, end);
            mo_here(c, other);
            mo_stmt(c, n->else_br);
            mo_here(c, end);
        } else {
            mo_here(c, other);
        }
        return;
    }
    case ND_WHILE: case ND_DO: case ND_FOR:
        mo_loop(c, n);
        return;
    case ND_SWITCH:
        mo_switch(c, n);
        return;
    case ND_CASE: case ND_DEFAULT:
        mo_here(c, mo_key(c, NULL, n));
        mo_stmt(c, n->lhs);
        return;
    default:
        m68k_err(c->diag, n->line, "68000: unsupported statement node %d", (int)n->kind);
        return;
    }
}

// ---- 関数 ----
// 重みの大きい変数から、D3〜D7（ポインタは A2・A3 を先に）へ置く。番号は A が 8 から
static uint32_t mo_alloc(sgcc_obj_t *fn) {
    static const uint8_t k_ptr[7] = {10, 11, 3, 4, 5, 6, 7};
    static const uint8_t k_int[5] = {3, 4, 5, 6, 7};
    uint32_t used = 0;
    for (;;) {
        sgcc_obj_t *best = NULL;
        for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
            if ((v->reg != 0) || v->cg_skip || v->cg_taken || (v->cg_uses == 0) ||
                (!mo_is_i(v->ty))) continue;
            if ((best == NULL) || (v->cg_w > best->cg_w)) best = v;
        }
        if (best == NULL) return used;
        best->cg_skip = true;
        const bool ptr = (best->ty->kind == TY_PTR);
        const uint8_t *list = (ptr ? k_ptr : k_int);
        for (int i = 0; (i < (ptr ? 7 : 5)) && (best->reg == 0); i++) {
            bool hit = false;
            for (const sgcc_obj_t *v = fn->locals; (v != NULL) && (!hit); v = v->next) {
                hit = ((v->reg == list[i]) && (v->cg_lo <= best->cg_hi) &&
                       (best->cg_lo <= v->cg_hi));
            }
            if (hit) continue;
            // 新しく使うレジスタは、しまって戻す 4 バイトの元を取れる変数だけ
            if (((used & (1u << list[i])) == 0) && (best->cg_w < 3)) continue;
            best->reg = list[i];
            used |= (1u << list[i]);
        }
    }
}

static uint32_t mo_moved(const t68_ctx_t *c, const uint32_t *cut, uint32_t at) {
    int lo = 0;
    int hi = c->n_oj;
    while (lo < hi) { // at より前にある分岐の数
        const int m = ((lo + hi) / 2);
        if (c->oj[m].at < at) lo = (m + 1);
        else hi = m;
    }
    return (at + cut[lo]); // cut は増えた量（減れば 2 の補数）
}

// 飛び先を埋め、届くものを短い形にする。偽なら表が届かない（表なしで作り直す）
static bool mo_relax(t68_ctx_t *c, uint32_t start, int fx0, const char *fname) {
    const int n = c->n_oj;
    if (n == 0) return true;
    uint32_t *cut = (uint32_t *)calloc(((size_t)n + 1u), sizeof(uint32_t));
    const uint32_t len = (c->img.len - start);
    uint8_t *old = (uint8_t *)malloc((len != 0) ? len : 1u);
    if ((cut == NULL) || (old == NULL)) {
        free(cut);
        free(old);
        m68k_err(c->diag, 0, "68000: out of memory");
        return true;
    }
    memcpy(old, &c->img.data[start], len);
    const bool big = ((len > 30000u) && (!c->pic));
    for (int i = 0; i < n; i++) {
        mo_j_t *j = &c->oj[i];
        j->to = c->ol[j->label];
        if (j->to == 0xFFFFFFFFu) {
            m68k_err(c->diag, 0, "68000: undefined label in '%s'", fname);
            j->to = start;
        }
        j->old = ((j->kind == 2) ? 2 : 4);
        j->now = ((j->kind == 2) ? 2 : (big ? ((j->kind == 1) ? 8 : 6) : 4));
    }
    for (int i = 0; i < n; i++) { // 飛び先がまた無条件の分岐なら、その先へ
        for (int k = 0; k < 8; k++) {
            int lo = 0;
            int hi = n;
            while (lo < hi) {
                const int m = ((lo + hi) / 2);
                if (c->oj[m].at < c->oj[i].to) lo = (m + 1);
                else hi = m;
            }
            if ((lo >= n) || (c->oj[lo].at != c->oj[i].to) || (c->oj[lo].kind != 0) ||
                (lo == i)) break;
            c->oj[i].to = c->oj[lo].to;
        }
    }
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < n; i++) {
            cut[i + 1] = (cut[i] + (uint32_t)((int)c->oj[i].now - (int)c->oj[i].old));
        }
        for (int i = 0; i < n; i++) {
            mo_j_t *j = &c->oj[i];
            if (j->kind == 2) continue;
            const uint32_t at = (j->at + cut[i]);
            const uint32_t to = mo_moved(c, cut, j->to);
            const int32_t d = ((int32_t)to - (int32_t)(at + 2u));
            int want = j->now;
            if (to == (at + j->now)) want = 0;
            else if ((d >= -126) && (d <= 126) && (d != 0) && (want > 2)) want = 2;
            else if ((d >= -32000) && (d <= 32000) && (want > 4)) want = 4;
            if (want < j->now) { // 間が縮むだけなので、このまま続けても安全側
                j->now = (uint8_t)want;
                again = true;
            }
        }
        if (again) continue;
        for (int i = 0; i < n; i++) { // 短い形にしたあと、飛び先が直後になったもの
            mo_j_t *j = &c->oj[i];
            if ((j->kind != 2) && (j->now == 2) &&
                (mo_moved(c, cut, j->to) == (j->at + cut[i] + 2u))) {
                j->now = 0;
                again = true;
            }
        }
    }
    bool ok = true;
    c->img.len = start;
    uint32_t from = start;
    for (int i = 0; i <= n; i++) {
        const uint32_t stop = ((i < n) ? c->oj[i].at : (start + len));
        for (uint32_t k = from; k < stop; k++) b8(&c->img, old[k - start]);
        if (i == n) break;
        const mo_j_t *j = &c->oj[i];
        from = (stop + j->old);
        const uint32_t to = mo_moved(c, cut, j->to);
        if (j->kind == 2) {
            const int32_t d = ((int32_t)to - (int32_t)mo_moved(c, cut, c->ol[j->base]));
            if ((d < -32768) || (d > 32767)) ok = false;
            w16(c, (uint16_t)d);
            continue;
        }
        const uint32_t op = (uint32_t)old[stop - start];
        const int32_t d = ((int32_t)to - (int32_t)(c->img.len + 2u));
        if (j->now == 2) {
            w16(c, (uint16_t)((op << 8) | ((uint32_t)d & 0xFFu)));
        } else if (j->now == 4) {
            if ((d < -32768) || (d > 32767)) {
                m68k_err(c->diag, 0, "68000: function '%s' is too large", fname);
            }
            w16(c, (uint16_t)(op << 8));
            w16(c, (uint16_t)d);
        } else if (j->now != 0) { // 遠い飛び先（逆の条件で JMP を飛び越す）
            if (j->kind == 1) w16(c, (uint16_t)(((op ^ 1u) << 8) | 6u));
            w16(c, 0x4EF9u);
            const uint32_t off = c->img.len;
            w32(c, 0);
            fix_add(c, off, fname, (int32_t)(to - start));
            c->fixes[c->n_fixes - 1].kind |= 0x80u; // 下で動かさない印
        }
    }
    for (int i = fx0; i < c->n_fixes; i++) {
        fix_t *f = &c->fixes[i];
        if ((f->kind & 0x80u) != 0) {
            f->kind &= 0x7Fu;
            continue;
        }
        const uint32_t d = (mo_moved(c, cut, f->off) - f->off);
        f->off += d;
        f->chunk_off += d;
    }
    free(cut);
    free(old);
    return ok;
}

static void mo_movem(t68_ctx_t *c, uint32_t mask, bool save) {
    int n = 0;
    int last = 0;
    for (int i = 0; i < 16; i++) {
        if ((mask & (1u << i)) != 0) { n++; last = i; }
    }
    if (n == 0) return;
    if (n <= 2) { // 2 本までは MOVE のほうが短いか同じ
        for (int i = (save ? 0 : 15); (i >= 0) && (i < 16); i += (save ? 1 : -1)) {
            if ((mask & (1u << i)) == 0) continue;
            if (save) mo_move(c, 4, mo_reg(i), k_sp_push);
            else mo_move(c, 4, k_sp_pop, mo_reg(i));
        }
        (void)last;
        return;
    }
    uint32_t rev = 0;
    for (int i = 0; i < 16; i++) {
        if ((mask & (1u << i)) != 0) rev |= (0x8000u >> i);
    }
    w16(c, (save ? 0x48E7u : 0x4CDFu));
    w16(c, (uint16_t)(save ? rev : mask));
}

static bool mo_body(t68_ctx_t *c, sgcc_obj_t *fn, const sgcc_scan_t *sc) {
    const uint32_t start = c->img.len;
    const int fx0 = c->n_fixes;
    c->n_ol = 0;
    c->n_oj = 0;
    c->n_ok = 0;
    c->loop_depth = 0;
    mo_forget(c);
    (void)mo_label(c); // 0 番は関数の出口
    uint32_t mask = 0;
    for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
        v->reg = 0;
        v->cg_skip = false;
    }
    if ((c->opt >= SGCC_OS) && (!sc->has_setjmp)) mask = mo_alloc(fn);

    sgcc_obj_t *pl[16];
    int np = 0;
    for (sgcc_obj_t *p = fn->params; p != NULL; p = p->next) {
        if (np >= 16) {
            m68k_err(c->diag, 0, "68000: function '%s' has too many parameters (max 16)",
                     fn->name);
            return true;
        }
        pl[np++] = p;
    }
    bool fp = (sc->sp_moves || sc->has_setjmp);
    int off = 0;
    for (sgcc_obj_t *l = fn->locals; l != NULL; l = l->next) {
        bool par = false;
        for (int i = 0; i < np; i++) par = (par || (pl[i] == l));
        if (par) {
            if ((l->reg == 0) && (l->cg_uses != 0)) fp = true;
            continue;
        }
        if ((l->reg != 0) || ((l->cg_uses == 0) && (!l->cg_taken))) continue;
        const int sz = alloc_type_size(c, l->ty, 0);
        if (sz <= 0) return true;
        int al = (((l->ty != NULL) && (l->ty->align > 0)) ? l->ty->align : 1);
        if (al > 8) al = 8;
        off = ((int)align_up_u32((uint32_t)off, (uint32_t)al) + sz);
        l->offset = off;
    }
    const uint32_t frame = align_up_u32((uint32_t)off, 2);
    if (frame > 0x100000u) {
        m68k_err(c->diag, 0, "68000: function '%s' frame is too large", fn->name);
        return true;
    }
    if (frame != 0) fp = true;
    if ((fn->ty != NULL) && fn->ty->is_variadic) fp = true;
    for (int i = 0; i < np; i++) { // 積まれた場所をそのまま使う
        sgcc_obj_t *p = pl[np - 1 - i];
        const int sz = param_size(c, p->ty, 0);
        if (sz <= 0) return true;
        p->offset = -((8 + (i * 4)) + ((sz < 4) ? (4 - sz) : 0));
    }
    fn->stack_size = (int)frame;
    c->cur_va_off = (uint32_t)(8 + (np * 4));
    if (fp) {
        w16(c, 0x4E55u); // LINK A5,#-frame
        w16(c, (uint16_t)((frame <= 32767u) ? (0u - frame) : 0u));
        if (frame > 32767u) mo_op_an(c, M_SUB, mo_imm((int32_t)frame), R_A7);
    }
    mo_movem(c, mask, true);
    int nsave = 0;
    for (uint32_t m = mask; m != 0; m &= (m - 1u)) nsave++;
    for (int i = 0; i < np; i++) {
        const sgcc_obj_t *p = pl[np - 1 - i];
        if (p->reg == 0) continue;
        mea_t e = mo_ind(R_A5, -p->offset);
        if (!fp) {
            e.r = R_A7;
            e.d += ((nsave * 4) - 4);
        }
        if (p->reg >= 8) mo_move(c, 4, e, mo_reg(p->reg));
        else mo_load(c, e, p->ty, p->reg);
    }
    mo_forget(c);
    c->bare_rts = ((!fp) && (mask == 0));
    mo_stmt(c, fn->body);
    mo_here(c, 0);
    if (sc->sp_moves && (mask != 0)) {
        mo_lea(c, mo_plus(c, mo_ind(R_A5, -(int32_t)(frame + ((uint32_t)nsave * 4u))), 0), R_A7);
    }
    mo_movem(c, mask, false);
    if (fp) e_unlk_a5(c);
    e_rts(c);
    if (c->diag->has_error) return true;
    return mo_relax(c, start, fx0, fn->name);
}

// 偽なら元の生成器で出す（インラインアセンブラのある関数）
static bool mo_function(t68_ctx_t *c, sgcc_obj_t *fn) {
    sgcc_scan_t sc;
    sgcc_scan_locals(fn, &sc);
    if (sc.has_asm) return false;
    c->fn_seq++;
    const uint32_t start = c->img.len;
    const int fx0 = c->n_fixes;
    fn->sym_addr = start;
    sym_define(c, fn->name, start);
    c->cur_ret_ty = ((fn->ty != NULL) ? fn->ty->ret_ty : NULL);
    c->no_tab = false;
    if (!mo_body(c, fn, &sc)) { // 表が届かなかった
        while (c->n_fixes > fx0) free(c->fixes[--c->n_fixes].sym);
        c->img.len = start;
        c->no_tab = true;
        (void)mo_body(c, fn, &sc);
    }
    return true;
}

// ---- 補助ルーチン（D0・D1・D2・A0・A1 だけを壊す）----
static void mo_words(t68_ctx_t *c, const uint16_t *w, int n) {
    for (int i = 0; i < n; i++) w16(c, w[i]);
}
