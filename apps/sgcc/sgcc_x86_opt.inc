// sgcc の x86（8086 / 186 / 286）の -O1・-Os の生成器（2026-12-18）。
//
// -O0 は「番地を AX に作る → BX へ → 読む」「左を push して右を作る」をそのまま並べる。
// こちらは同じ木から、メモリのオペランド・即値・比較の直後の分岐をじかに使う。値の置き場の
// 決まり（16 ビットは AX、32 ビットは DX:AX、1 バイトは AX へ広げた形）は -O0 と同じなので、
// ここで扱わない節（浮動小数点など）は元の gen_expr へそのまま任せられる。
// 局所変数はレジスタに置かない（x86 はメモリのオペランドが短く、SI / DI を守る決まりも無い）。

typedef enum { EA_IMM, EA_BP, EA_ABS, EA_BX, EA_BPSI } ea_mode_t;
typedef struct {
    ea_mode_t m;
    int d;           // 変位、または即値
    const char *sym; // 変位に足す記号（無ければ NULL）
} ea_t;

enum { A_ADD = 0, A_OR = 1, A_ADC = 2, A_SBB = 3, A_AND = 4, A_SUB = 5, A_XOR = 6, A_CMP = 7 };
enum { J_B = 2, J_AE = 3, J_E = 4, J_NE = 5, J_BE = 6, J_L = 12, J_GE = 13 };

static void ox_void(x86_ctx_t *c, const sgcc_node_t *n);
static void ox_br(x86_ctx_t *c, const sgcc_node_t *n, bool sense, int label);
static ea_t ox_ptr(x86_ctx_t *c, const sgcc_node_t *p);
static bool ox_expr(x86_ctx_t *c, const sgcc_node_t *n);

// ---- 飛び先の札 ----
static int ox_label(x86_ctx_t *c) {
    u32_vec_push(&c->ol, &c->n_ol, &c->cap_ol, 0xFFFFFFFFu);
    return (int)c->n_ol - 1;
}
static void ox_here(x86_ctx_t *c, int l) {
    c->ol[l] = c->code.len;
    c->code.ax_at = 0xFFFFFFFFu; // 合流するので、AX とフラグの中身は分からない
    c->code.zf_at = 0xFFFFFFFFu;
}
static void ox_pend(x86_ctx_t *c, uint32_t at, int l) {
    u32_vec_push(&c->op, &c->n_op, &c->cap_op, at);
    u32_vec_push(&c->op, &c->n_op, &c->cap_op, (uint32_t)l);
}
static void ox_jmp(x86_ctx_t *c, int l) { ox_pend(c, xb_jmp_placeholder(&c->code), l); }
static void ox_jcc(x86_ctx_t *c, int cond, int l) {
    ox_pend(c, xb_jcc_placeholder(&c->code, cond), l);
}

// ---- 命令 ----
static void ox_imm16(x86_ctx_t *c, const char *sym, int d) {
    if (sym != NULL) add_fix(c, c->code.len, X86_FIX_ABS16, false, sym, d);
    xb16(&c->code, (uint16_t)((sym != NULL) ? 0 : d));
}

// op reg, [ea + add]（向きは op で決まる）
static void ox_mem(x86_ctx_t *c, int op, int reg, ea_t e, int add) {
    xbuf_t *b = &c->code;
    const int d = (int16_t)(e.d + add);
    const int r = (reg << 3);
    if ((e.m == EA_ABS) && (reg == R_AX) && (op >= 0x88) && (op <= 0x8B)) {
        static const uint8_t k[4] = {0xA2, 0xA3, 0xA0, 0xA1};
        xb8(b, k[op - 0x88]);
        ox_imm16(c, e.sym, d);
        return;
    }
    xb8(b, (uint8_t)op);
    if (e.m == EA_ABS) {
        xb8(b, (uint8_t)(r | 6));
        ox_imm16(c, e.sym, d);
        return;
    }
    const int rm = ((e.m == EA_BP) ? 6 : ((e.m == EA_BX) ? 7 : 2));
    if (e.sym != NULL) {
        xb8(b, (uint8_t)(0x80 | r | rm));
        ox_imm16(c, e.sym, d);
    } else if ((d == 0) && (e.m != EA_BP)) {
        xb8(b, (uint8_t)(r | rm));
    } else if ((d >= -128) && (d <= 127)) {
        xb8(b, (uint8_t)(0x40 | r | rm));
        xb8(b, (uint8_t)d);
    } else {
        xb8(b, (uint8_t)(0x80 | r | rm));
        xb16(b, (uint16_t)d);
    }
}

static void ox_movi(x86_ctx_t *c, int r, uint16_t v) {
    if (v == 0) {
        xb_alu_rr(&c->code, 0x31u, r, r);
    } else {
        xb_mov_reg_imm16(&c->code, r, v);
    }
}

// reg = reg op e の hi 番目の語
static void ox_alu(x86_ctx_t *c, int op, int r, ea_t e, int hi) {
    xbuf_t *b = &c->code;
    if (e.m != EA_IMM) {
        ox_mem(c, ((op << 3) | 3), r, e, (hi * 2));
    } else if (e.sym != NULL) {
        if (r == R_AX) {
            xb8(b, (uint8_t)((op << 3) | 5));
        } else {
            xb8(b, 0x81u);
            xb8(b, (uint8_t)(0xC0 | (op << 3) | r));
        }
        ox_imm16(c, e.sym, e.d);
    } else {
        const int v = (int16_t)((uint32_t)e.d >> (hi * 16));
        if ((op == A_AND) && ((v & 0xFFFF) == 0xFF) && (r == R_AX)) {
            xb8(b, 0x30u); xb8(b, 0xE4u); // XOR AH,AH（ZF は AL を見ない）
            return;
        }
        if ((v >= -128) && (v <= 127)) {
            xb8(b, 0x83u);
            xb8(b, (uint8_t)(0xC0 | (op << 3) | r));
            xb8(b, (uint8_t)v);
        } else if (r == R_AX) {
            xb8(b, (uint8_t)((op << 3) | 5));
            xb16(b, (uint16_t)v);
        } else {
            xb8(b, 0x81u);
            xb8(b, (uint8_t)(0xC0 | (op << 3) | r));
            xb16(b, (uint16_t)v);
        }
    }
    if ((r == R_AX) && (op != A_CMP)) b->zf_at = b->len;
}

static void ox_addi(x86_ctx_t *c, int k) { // AX += k
    k = (int16_t)k;
    if ((k >= -2) && (k <= 2)) {
        for (int i = 0; i < ((k < 0) ? -k : k); i++) xb8(&c->code, ((k < 0) ? 0x48u : 0x40u));
        return;
    }
    const ea_t e = {EA_IMM, k, NULL};
    ox_alu(c, A_ADD, R_AX, e, 0);
}

// ---- 木の見分け ----
static bool ox_is_i(const sgcc_type_t *t) {
    return ((t != NULL) && (!ty_is_agg(t)) && (t->kind != TY_VOID) &&
            ((ty_bytes(t) == 1) || (ty_bytes(t) == 2) || (ty_bytes(t) == 4)));
}
static bool ox_is_lv(const sgcc_node_t *n) {
    return ((n->kind == ND_VAR) || (n->kind == ND_DEREF) || (n->kind == ND_MEMBER));
}

// 実行時の計算なしで決まる番地か
static bool ox_static(const sgcc_node_t *n, ea_t *e) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (!ox_is_lv(n)) return false;
    if (sgcc_addr_const(n, &v, &off)) {
        e->m = (v->is_local ? EA_BP : EA_ABS);
        e->d = (v->is_local ? (off - v->offset) : off);
        e->sym = (v->is_local ? NULL : v->name);
        return true;
    }
    if (n->kind == ND_MEMBER) {
        if ((n->member == NULL) || (!ox_static(n->lhs, e))) return false;
        e->d += n->member->offset;
        return true;
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = n->lhs;
    while ((p->kind == ND_CAST) && ox_is_i(p->ty) && ox_is_i(p->lhs->ty) &&
           (ty_bytes(p->ty) == 2)) {
        p = p->lhs;
    }
    if ((p->kind != ND_NUM) || (!ox_is_i(p->ty))) return false;
    e->m = EA_ABS;
    e->d = (int16_t)p->ival;
    e->sym = NULL;
    return true;
}

// n の値を size（2 か 4）バイトの即値・メモリのオペランドで表せるか
static bool ox_opnd(const sgcc_node_t *n, int size, ea_t *e) {
    while ((n->kind == ND_CAST) && ox_is_i(n->ty) && ox_is_i(n->lhs->ty) &&
           (ty_bytes(n->ty) == size) && (ty_bytes(n->lhs->ty) >= size)) {
        n = n->lhs;
    }
    if (n->kind == ND_NUM) {
        if ((!ox_is_i(n->ty)) || ((size == 4) && (ty_bytes(n->ty) != 4))) return false;
        e->m = EA_IMM;
        e->d = ((size == 4) ? (int32_t)(uint32_t)n->ival : (int16_t)n->ival);
        e->sym = NULL;
        return true;
    }
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if ((size == 2) && (n->ty != NULL) && sgcc_addr_value_const(n, &v, &off)) {
        if (v->is_local) return false;
        e->m = EA_IMM;
        e->d = off;
        e->sym = v->name;
        return true;
    }
    return (ox_is_lv(n) && ox_is_i(n->ty) && (ty_bytes(n->ty) >= size) && ox_static(n, e));
}

// 計算すると副作用があるか、順番を入れ替えられないか
static bool ox_calm(const sgcc_node_t *n) { return sgcc_no_side(n); }

// 左辺値の番地を AX・DX・CX に触らずに作れるか
static bool ox_clean_ptr(const sgcc_node_t *p) {
    ea_t e;
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if (sgcc_addr_value_const(p, &v, &off)) return true;
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && (p->rhs->kind == ND_NUM)) {
        return ox_clean_ptr(p->lhs);
    }
    return ox_opnd(p, 2, &e);
}
static bool ox_clean(const sgcc_node_t *n) {
    ea_t e;
    if (ox_static(n, &e)) return true;
    if (n->kind == ND_MEMBER) return ox_clean(n->lhs);
    return ((n->kind == ND_DEREF) && ox_clean_ptr(n->lhs));
}

// 同じ場所を指す左辺値か（副作用の無い形だけ）
static bool ox_same(const sgcc_node_t *a, const sgcc_node_t *b) {
    if ((a == NULL) || (b == NULL) || (a->kind != b->kind)) return false;
    switch (a->kind) {
    case ND_NUM: return (a->ival == b->ival);
    case ND_VAR: return (a->var == b->var);
    case ND_MEMBER: return ((a->member == b->member) && ox_same(a->lhs, b->lhs));
    case ND_DEREF: case ND_ADDR: return ox_same(a->lhs, b->lhs);
    case ND_CAST:
        return ((ty_bytes(a->ty) == ty_bytes(b->ty)) && ox_same(a->lhs, b->lhs));
    case ND_ADD: return (ox_same(a->lhs, b->lhs) && ox_same(a->rhs, b->rhs));
    default: return false;
    }
}

// ---- 番地 ----
static ea_t ox_lv(x86_ctx_t *c, const sgcc_node_t *n) {
    ea_t e;
    if (ox_static(n, &e)) return e;
    if (n->kind == ND_MEMBER) {
        e = ox_lv(c, n->lhs);
        e.d += n->member->offset;
        return e;
    }
    if (n->kind == ND_DEREF) return ox_ptr(c, n->lhs);
    if (n->kind == ND_COMMA) {
        ox_void(c, n->lhs);
        return ox_lv(c, n->rhs);
    }
    gen_addr(c, n);
    xb8(&c->code, 0x93u); // XCHG AX,BX
    e.m = EA_BX;
    e.d = 0;
    e.sym = NULL;
    return e;
}

// 値 p が指す番地
static ea_t ox_ptr(x86_ctx_t *c, const sgcc_node_t *p) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    ea_t e = {EA_BX, 0, NULL};
    if (sgcc_addr_value_const(p, &v, &off)) {
        e.m = (v->is_local ? EA_BP : EA_ABS);
        e.d = (v->is_local ? (off - v->offset) : off);
        e.sym = (v->is_local ? NULL : v->name);
        return e;
    }
    while ((p->kind == ND_CAST) && ox_is_i(p->ty) && ox_is_i(p->lhs->ty) &&
           (ty_bytes(p->ty) == 2) && (ty_bytes(p->lhs->ty) == 2)) {
        p = p->lhs;
    }
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && (p->rhs->kind == ND_NUM) &&
        ox_is_i(p->rhs->ty) && (p->lhs->ty != NULL) && (ty_bytes(p->lhs->ty) == 2)) {
        e = ox_ptr(c, p->lhs);
        e.d += (int)((p->kind == ND_ADD) ? p->rhs->ival : -p->rhs->ival);
        return e;
    }
    if ((p->kind == ND_ADD) && ox_is_i(p->rhs->ty) && (ty_bytes(p->rhs->ty) == 2) &&
        sgcc_addr_value_const(p->lhs, &v, &off)) {
        // 配列 + 添字。番地のほうは変位に入る
        ea_t i;
        e.d = (v->is_local ? (off - v->offset) : off);
        e.sym = (v->is_local ? NULL : v->name);
        e.m = (v->is_local ? EA_BPSI : EA_BX);
        if (ox_opnd(p->rhs, 2, &i) && (i.m != EA_IMM)) {
            ox_mem(c, 0x8B, (v->is_local ? R_SI : R_BX), i, 0);
        } else {
            gen_expr(c, p->rhs);
            xb8(&c->code, (v->is_local ? 0x96u : 0x93u)); // XCHG AX,SI / BX
        }
        return e;
    }
    ea_t o;
    if (ox_opnd(p, 2, &o)) {
        if (o.m == EA_IMM) {
            o.m = EA_ABS;
            return o;
        }
        if (c->code.ax_at != c->code.len) {
            ox_mem(c, 0x8B, R_BX, o, 0);
            return e;
        }
    }
    gen_expr(c, p);
    xb_mov_rr(&c->code, R_BX, R_AX);
    return e;
}

static void ox_lea(x86_ctx_t *c, int r, ea_t e) { // 変数の番地
    if (e.m == EA_ABS) {
        xb8(&c->code, (uint8_t)(0xB8 + r));
        ox_imm16(c, e.sym, e.d);
    } else {
        ox_mem(c, 0x8D, r, e, 0);
    }
}

// gen_addr の代わり。扱わなければ false
static bool ox_addr(x86_ctx_t *c, const sgcc_node_t *n) {
    ea_t e;
    if (ox_static(n, &e)) {
        ox_lea(c, R_AX, e);
        return true;
    }
    if (n->kind != ND_MEMBER) return false;
    gen_addr(c, n->lhs);
    ox_addi(c, n->member->offset);
    return true;
}

// ---- 読み書き ----
// 直前に同じ局所変数を読み書きしていれば、AX にもうある（大域変数は volatile かもしれない）
static bool ox_in_ax(const x86_ctx_t *c, ea_t e, int size) {
    return ((c->code.ax_at == c->code.len) && (e.m == EA_BP) && (c->code.ax_d == e.d) &&
            (c->code.ax_size == size));
}
static void ox_note_ax(x86_ctx_t *c, ea_t e, int size) {
    if ((e.m != EA_BP) || (size == 1)) return;
    c->code.ax_at = c->code.len;
    c->code.ax_d = e.d;
    c->code.ax_size = size;
}

static void ox_load(x86_ctx_t *c, ea_t e, const sgcc_type_t *t) {
    const int size = ty_bytes(t);
    if (ox_in_ax(c, e, size)) return;
    if (size == 1) {
        ox_mem(c, 0x8A, R_AX, e, 0);
        if (ty_is_unsigned(t) || (t->kind == TY_BOOL)) {
            xb8(&c->code, 0x30u); xb8(&c->code, 0xE4u); // XOR AH,AH
        } else {
            xb_cbw(&c->code);
        }
        return;
    }
    ox_mem(c, 0x8B, R_AX, e, 0);
    if (size == 4) ox_mem(c, 0x8B, R_DX, e, 2);
    ox_note_ax(c, e, size);
}

static void ox_store(x86_ctx_t *c, ea_t e, int size) {
    ox_mem(c, ((size == 1) ? 0x88 : 0x89), R_AX, e, 0);
    if (size == 4) ox_mem(c, 0x89, R_DX, e, 2);
    ox_note_ax(c, e, size);
}

static void ox_bool(x86_ctx_t *c, int size) { // AX = (値 != 0)
    xbuf_t *b = &c->code;
    if (size == 4) xb_alu_rr(b, 0x09u, R_AX, R_DX);
    xb8(b, 0xF7u); xb8(b, 0xD8u);       // NEG AX（0 でなければ CF = 1）
    xb_alu_rr(b, 0x19u, R_AX, R_AX);    // SBB AX,AX
    xb8(b, 0xF7u); xb8(b, 0xD8u);       // NEG AX
}

static void ox_conv(x86_ctx_t *c, const sgcc_type_t *from, const sgcc_type_t *to) {
    if (!(ox_is_i(from) && ox_is_i(to))) {
        emit_convert(c, from, to);
        return;
    }
    const int f = ty_bytes(from);
    const int t = ty_bytes(to);
    if (to->kind == TY_BOOL) {
        if (from->kind != TY_BOOL) ox_bool(c, f);
        return;
    }
    if ((t == 1) && (f == 1) && (ty_is_unsigned(from) == ty_is_unsigned(to))) return;
    if ((t == 1) && (from->kind == TY_BOOL)) return;
    if ((t == 2) && (f <= 2)) return; // 1 バイトは AX へ広げてある
    emit_convert(c, from, to);
}

// 値を作って型 t にする。幅を落とすだけの変換は、初めから狭く読む
static void ox_val(x86_ctx_t *c, const sgcc_node_t *n, const sgcc_type_t *t) {
    ea_t e;
    if (ox_is_i(t) && (t->kind != TY_BOOL)) {
        while ((n->kind == ND_CAST) && ox_is_i(n->ty) && ox_is_i(n->lhs->ty) &&
               (n->ty->kind != TY_BOOL) && (ty_bytes(n->ty) >= ty_bytes(t)) &&
               (ty_bytes(n->lhs->ty) >= ty_bytes(t))) {
            n = n->lhs;
        }
        if (ox_is_lv(n) && ox_is_i(n->ty) && (ty_bytes(n->ty) > ty_bytes(t)) &&
            ox_static(n, &e)) {
            ox_load(c, e, t);
            return;
        }
    }
    gen_expr(c, n);
    ox_conv(c, n->ty, t);
}

// ---- 代入 ----
static int ox_rmw_op(sgcc_node_kind_t k) {
    switch (k) {
    case ND_ADD: return A_ADD;
    case ND_SUB: return A_SUB;
    case ND_BITAND: return A_AND;
    case ND_BITOR: return A_OR;
    case ND_BITXOR: return A_XOR;
    default: return -1;
    }
}

// 幅 size より下のバイトだけが要るときに、変換を外す
static const sgcc_node_t *ox_narrow(const sgcc_node_t *n, int size) {
    while ((n->kind == ND_CAST) && ox_is_i(n->ty) && ox_is_i(n->lhs->ty) &&
           (n->ty->kind != TY_BOOL) && (ty_bytes(n->ty) >= size) &&
           (ty_bytes(n->lhs->ty) >= size)) {
        n = n->lhs;
    }
    return n;
}

// x = x op y を、メモリの上でする（値は要らないとき）
static bool ox_rmw(x86_ctx_t *c, const sgcc_node_t *lv, const sgcc_node_t *r) {
    const int size = ty_bytes(lv->ty);
    if (lv->ty->kind == TY_BOOL) return false;
    r = ox_narrow(r, size);
    if ((!ox_is_i(r->ty)) || (r->lhs == NULL) || (r->rhs == NULL)) return false;
    const int op = ox_rmw_op(r->kind);
    const bool shl = ((r->kind == ND_SHL) && (r->rhs->kind == ND_NUM) &&
                      (r->rhs->ival == 1) && (size <= 2));
    if ((op < 0) && (!shl)) return false;
    const sgcc_node_t *a = ox_narrow(r->lhs, size);
    const sgcc_node_t *y = r->rhs;
    if (!ox_same(lv, a)) {
        if ((op == A_SUB) || (op < 0) || (!ox_same(lv, ox_narrow(y, size)))) return false;
        y = r->lhs;
    }
    if (!ox_clean(lv)) return false;
    const int w = ((size == 1) ? 0 : 1);
    xbuf_t *b = &c->code;
    y = ox_narrow(y, size);
    if (y->kind == ND_NUM) {
        if (!ox_is_i(y->ty)) return false;
        const ea_t e = ox_lv(c, lv);
        uint32_t v = (uint32_t)y->ival;
        if (shl) {
            ox_mem(c, (0xD0 | w), 4, e, 0);
            return true;
        }
        if (size == 4) {
            for (int i = 0; i < 2; i++, v >>= 16) {
                const int o = (((i == 1) && (op == A_ADD)) ? A_ADC :
                               (((i == 1) && (op == A_SUB)) ? A_SBB : op));
                const int s = (int16_t)v;
                if ((op == A_AND) && (s == -1)) continue;
                if (((op == A_OR) || (op == A_XOR)) && (s == 0)) continue;
                const bool sh = ((s >= -128) && (s <= 127));
                ox_mem(c, (sh ? 0x83 : 0x81), o, e, (i * 2));
                if (sh) xb8(b, (uint8_t)s);
                else xb16(b, (uint16_t)s);
            }
            return true;
        }
        const int s = ((size == 1) ? (int8_t)v : (int16_t)v);
        if (((op == A_ADD) || (op == A_SUB)) && ((s == 1) || (s == -1))) {
            ox_mem(c, (0xFE | w), (((op == A_ADD) == (s == 1)) ? 0 : 1), e, 0);
            return true;
        }
        const bool sh = ((s >= -128) && (s <= 127));
        ox_mem(c, ((size == 1) ? 0x80 : (sh ? 0x83 : 0x81)), op, e, 0);
        if (sh) xb8(b, (uint8_t)s);
        else xb16(b, (uint16_t)s);
        return true;
    }
    if (shl || (!ox_is_i(y->ty)) || (!ox_calm(y))) return false;
    gen_expr(c, y);
    if (size == 4) ox_conv(c, y->ty, lv->ty);
    const ea_t e = ox_lv(c, lv);
    ox_mem(c, ((op << 3) | w), R_AX, e, 0);
    if (size == 4) {
        ox_mem(c, (((op == A_ADD) ? A_ADC : ((op == A_SUB) ? A_SBB : op)) << 3) | 1,
               R_DX, e, 2);
    }
    return true;
}

static void ox_assign(x86_ctx_t *c, const sgcc_node_t *n, bool need) {
    const sgcc_node_t *lv = n->lhs;
    const sgcc_type_t *t = lv->ty;
    const int size = ty_bytes(t);
    const sgcc_node_t *r = n->rhs;
    ea_t e;
    ea_t o;
    if (!need) {
        if (ox_rmw(c, lv, r)) return;
        const sgcc_node_t *k = ((t->kind == TY_BOOL) ? r : ox_narrow(r, size));
        if ((k->kind == ND_NUM) && ox_is_i(k->ty) && (size <= 2)) {
            e = ox_lv(c, lv);
            const int v = ((t->kind == TY_BOOL) ? (k->ival != 0) : (int)k->ival);
            ox_mem(c, ((size == 1) ? 0xC6 : 0xC7), 0, e, 0);
            if (size == 1) xb8(&c->code, (uint8_t)v);
            else xb16(&c->code, (uint16_t)v);
            return;
        }
        if ((size == 2) && ox_opnd(r, 2, &o) && (o.m == EA_IMM) && (o.sym != NULL)) {
            e = ox_lv(c, lv);
            ox_mem(c, 0xC7, 0, e, 0);
            ox_imm16(c, o.sym, o.d);
            return;
        }
        if (t->kind != TY_BOOL) r = k;
    }
    const bool raw = ((!need) && (t->kind != TY_BOOL) && (size == 1)); // 広げなくてよい
    if ((!ox_clean(lv)) && ox_calm(lv) &&
        (ox_opnd(r, 2, &o) || ((size == 4) && ox_opnd(r, 4, &o))) &&
        ((o.m == EA_IMM) || ox_is_i(r->ty))) {
        e = ox_lv(c, lv); // 右辺は BX・SI に触らずに読める
        ox_val(c, r, t);
        ox_store(c, e, size);
        return;
    }
    if (raw) gen_expr(c, r);
    else ox_val(c, r, t);
    if (ox_clean(lv)) {
        // BX を使うだけなので AX はそのまま。ただし ox_ptr が AX の写しを使わないようにする
        const uint32_t at = c->code.ax_at;
        if (at == c->code.len) c->code.ax_at = 0xFFFFFFFFu;
        e = ox_lv(c, lv);
    } else {
        if (size == 4) xb_push_reg(&c->code, R_DX);
        xb_push_reg(&c->code, R_AX);
        e = ox_lv(c, lv);
        xb_pop_reg(&c->code, R_AX);
        if (size == 4) xb_pop_reg(&c->code, R_DX);
    }
    ox_store(c, e, size);
}

// 構造体など。番地から番地へ写す
static void ox_copy(x86_ctx_t *c, const sgcc_node_t *n, bool need) {
    xbuf_t *b = &c->code;
    const int size = n->lhs->ty->size;
    ea_t e;
    gen_expr(c, n->rhs);
    if (ox_static(n->lhs, &e)) {
        xb8(b, 0x96u); // XCHG AX,SI
        ox_lea(c, R_DI, e);
    } else {
        xb_push_reg(b, R_AX);
        gen_addr(c, n->lhs);
        xb8(b, 0x97u); // XCHG AX,DI
        xb_pop_reg(b, R_SI);
    }
    xb8(b, 0x06u); // PUSH ES
    xb8(b, 0x1Eu); // PUSH DS
    xb8(b, 0x07u); // POP ES
    xb8(b, 0xFCu); // CLD
    if (size <= 8) {
        for (int i = 0; i < (size / 2); i++) xb8(b, 0xA5u); // MOVSW
    } else {
        xb_mov_reg_imm16(b, R_CX, (uint16_t)(size / 2));
        xb8(b, 0xF3u); xb8(b, 0xA5u); // REP MOVSW
    }
    if ((size & 1) != 0) xb8(b, 0xA4u); // MOVSB
    xb8(b, 0x07u); // POP ES
    if (!need) return;
    xb8(b, 0x97u); // XCHG AX,DI（式の値は左辺の番地）
    ox_addi(c, -size);
}

// ---- 比較と分岐 ----
static int ox_swap(int cond) { // a ? b を b ? a の形で比べたときの条件
    switch (cond) {
    case J_B: return 7;   // JA
    case J_BE: return 3;  // JAE
    case J_L: return 15;  // JG
    case 14: return J_GE; // JLE
    default: return cond;
    }
}

// 1 バイトのままで比べられるか（左が char の場所、右が定数）
static bool ox_cmp8(x86_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, bool is_u,
                    int *cond) {
    while ((l->kind == ND_CAST) && ox_is_i(l->ty) && ox_is_i(l->lhs->ty) &&
           (l->ty->kind != TY_BOOL) && (ty_bytes(l->ty) == 2)) {
        l = l->lhs;
    }
    if ((r->kind != ND_NUM) || (!ox_is_lv(l)) || (!ox_is_i(l->ty)) ||
        (ty_bytes(l->ty) != 1)) return false;
    const int v = (int16_t)r->ival;
    if (ty_is_unsigned(l->ty) || (l->ty->kind == TY_BOOL)) {
        if ((v < 0) || (v > 255)) return false;
        static const uint8_t u[4] = {J_B, J_AE, J_BE, 7}; // JL JGE JLE JG の代わり
        if (*cond >= J_L) *cond = u[*cond - J_L];
    } else {
        if (is_u || (v < -128) || (v > 127)) return false;
    }
    const ea_t e = ox_lv(c, l);
    ox_mem(c, 0x80, A_CMP, e, 0);
    xb8(&c->code, (uint8_t)v);
    return true;
}

// 16 ビット以下の比較。フラグを作り、真になる条件を返す
static int ox_cmp(x86_ctx_t *c, const sgcc_node_t *n) {
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool is_u = common_is_unsigned(l->ty, r->ty);
    int cond = J_E;
    if (n->kind == ND_NE) cond = J_NE;
    else if (n->kind == ND_LT) cond = (is_u ? J_B : J_L);
    else if (n->kind == ND_LE) cond = (is_u ? J_BE : 14);
    ea_t e;
    ea_t m;
    if (ox_cmp8(c, l, r, is_u, &cond)) return cond;
    if ((l->kind == ND_NUM) && (r->kind != ND_NUM)) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        cond = ox_swap(cond);
        if (ox_cmp8(c, l, r, is_u, &cond)) return cond;
    }
    if (ox_opnd(r, 2, &e)) {
        if ((e.m == EA_IMM) && ox_opnd(l, 2, &m) && (m.m != EA_IMM) &&
            (!ox_in_ax(c, m, 2))) {
            const bool sh = ((e.sym == NULL) && ((int8_t)e.d == e.d));
            ox_mem(c, (sh ? 0x83 : 0x81), A_CMP, m, 0);
            if (sh) xb8(&c->code, (uint8_t)e.d);
            else ox_imm16(c, e.sym, e.d);
            return cond;
        }
        gen_expr(c, l);
        if ((e.m == EA_IMM) && (e.sym == NULL) && (e.d == 0)) {
            if ((cond != J_E) && (cond != J_NE)) c->code.zf_at = 0xFFFFFFFFu;
            if (c->code.zf_at != c->code.len) xb_alu_rr(&c->code, 0x09u, R_AX, R_AX);
        } else {
            ox_alu(c, A_CMP, R_AX, e, 0);
        }
        return cond;
    }
    if (ox_opnd(l, 2, &e) && ((e.m == EA_IMM) || ox_calm(r))) {
        gen_expr(c, r);
        ox_alu(c, A_CMP, R_AX, e, 0);
        return ox_swap(cond);
    }
    gen_expr(c, l);
    xb_push_reg(&c->code, R_AX);
    gen_expr(c, r);
    xb_pop_reg(&c->code, R_CX);
    xb_alu_rr(&c->code, 0x39u, R_CX, R_AX); // CMP CX,AX
    return cond;
}

static const sgcc_type_t *ox_ty32(const sgcc_node_t *n) {
    return (ty_is_unsigned(n->ty) || ((n->ty != NULL) && (n->ty->kind == TY_PTR)))
               ? &k_ty_ulong32_x86 : &k_ty_long32_x86;
}

// 左を CX:BX、右を DX:AX に置く
static void ox_pair32(x86_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r) {
    ea_t e;
    ox_val(c, l, ox_ty32(l));
    if (ox_opnd(r, 4, &e)) {
        xb_mov_rr(&c->code, R_CX, R_DX);
        xb8(&c->code, 0x93u); // XCHG AX,BX
        gen_expr(c, r);
        return;
    }
    xb_push_reg(&c->code, R_DX);
    xb_push_reg(&c->code, R_AX);
    ox_val(c, r, ox_ty32(r));
    xb_pop_reg(&c->code, R_BX);
    xb_pop_reg(&c->code, R_CX);
}

static void ox_br32(x86_ctx_t *c, const sgcc_node_t *n, bool sense, int label) {
    const bool is_u = common_is_unsigned(n->lhs->ty, n->rhs->ty);
    const bool eq = ((n->kind == ND_EQ) || (n->kind == ND_NE));
    xbuf_t *b = &c->code;
    ea_t e;
    const bool k = ox_opnd(n->rhs, 4, &e);
    if (eq) {
        const bool on_eq = ((n->kind == ND_EQ) == sense);
        if (k && (e.m == EA_IMM) && (e.d == 0)) {
            ox_val(c, n->lhs, ox_ty32(n->lhs));
            xb_alu_rr(b, 0x09u, R_AX, R_DX);
            ox_jcc(c, (on_eq ? J_E : J_NE), label);
            return;
        }
        const int skip = (on_eq ? ox_label(c) : label);
        if (k) {
            ox_val(c, n->lhs, ox_ty32(n->lhs));
            ox_alu(c, A_CMP, R_AX, e, 0);
            ox_jcc(c, J_NE, skip);
            ox_alu(c, A_CMP, R_DX, e, 1);
        } else {
            ox_pair32(c, n->lhs, n->rhs);
            xb_alu_rr(b, 0x39u, R_AX, R_BX);
            ox_jcc(c, J_NE, skip);
            xb_alu_rr(b, 0x39u, R_DX, R_CX);
        }
        ox_jcc(c, (on_eq ? J_E : J_NE), label);
        if (on_eq) ox_here(c, skip);
        return;
    }
    const int lt = (is_u ? J_B : J_L);
    if (k && (n->kind == ND_LT)) { // a - b の借りだけを見る
        ox_val(c, n->lhs, ox_ty32(n->lhs));
        ox_alu(c, A_CMP, R_AX, e, 0);
        ox_alu(c, A_SBB, R_DX, e, 1);
        ox_jcc(c, (sense ? lt : (lt ^ 1)), label);
        return;
    }
    ox_pair32(c, n->lhs, n->rhs);
    if (n->kind == ND_LT) {
        xb_alu_rr(b, 0x39u, R_BX, R_AX); // CMP BX,AX
        xb_alu_rr(b, 0x19u, R_CX, R_DX); // SBB CX,DX
        ox_jcc(c, (sense ? lt : (lt ^ 1)), label);
    } else { // a <= b は !(b < a)
        xb_alu_rr(b, 0x39u, R_AX, R_BX);
        xb_alu_rr(b, 0x19u, R_DX, R_CX);
        ox_jcc(c, (sense ? (lt ^ 1) : lt), label);
    }
}

static bool ox_is_cmp(const sgcc_node_t *n) {
    return (((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) ||
             (n->kind == ND_LE)) && ox_is_i(n->lhs->ty) && ox_is_i(n->rhs->ty));
}
static bool ox_wide(const sgcc_node_t *n) {
    return ((ty_bytes(n->lhs->ty) == 4) || (ty_bytes(n->rhs->ty) == 4));
}

// n の真偽が sense なら label へ飛ぶ
static void ox_br(x86_ctx_t *c, const sgcc_node_t *n, bool sense, int label) {
    if (c->diag->has_error) return;
    switch (n->kind) {
    case ND_NUM:
        if (!ox_is_i(n->ty)) break;
        if ((n->ival != 0) == sense) ox_jmp(c, label);
        return;
    case ND_LOGNOT:
        ox_br(c, n->lhs, (!sense), label);
        return;
    case ND_LOGAND:
    case ND_LOGOR:
        if ((n->kind == ND_LOGAND) == sense) { // 両方見てから
            const int skip = ox_label(c);
            ox_br(c, n->lhs, (!sense), skip);
            ox_br(c, n->rhs, sense, label);
            ox_here(c, skip);
        } else {
            ox_br(c, n->lhs, sense, label);
            ox_br(c, n->rhs, sense, label);
        }
        return;
    case ND_COMMA:
        ox_void(c, n->lhs);
        ox_br(c, n->rhs, sense, label);
        return;
    case ND_CAST:
        if (ox_is_i(n->ty) && ox_is_i(n->lhs->ty) &&
            ((n->ty->kind == TY_BOOL) || (ty_bytes(n->ty) >= ty_bytes(n->lhs->ty)))) {
            ox_br(c, n->lhs, sense, label);
            return;
        }
        break;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        if (!ox_is_cmp(n)) break;
        if (ox_wide(n)) {
            ox_br32(c, n, sense, label);
        } else {
            const int cond = ox_cmp(c, n);
            ox_jcc(c, (sense ? cond : (cond ^ 1)), label);
        }
        return;
    default:
        break;
    }
    const int size = (ox_is_i(n->ty) ? ty_bytes(n->ty) : 0);
    ea_t e;
    if ((n->kind == ND_BITAND) && (size == 2) && (n->rhs->kind == ND_NUM) &&
        ox_is_i(n->lhs->ty)) { // TEST [m],imm
        const sgcc_node_t *l = n->lhs;
        const int v = (uint16_t)n->rhs->ival;
        while ((l->kind == ND_CAST) && ox_is_i(l->ty) && ox_is_i(l->lhs->ty) &&
               (l->ty->kind != TY_BOOL) &&
               ((ty_bytes(l->lhs->ty) >= 2) || (v <= 0xFF)) && (ty_bytes(l->ty) >= 2)) {
            l = l->lhs;
        }
        if (ox_is_lv(l) && ox_is_i(l->ty) && ((v <= 0xFF) || (ty_bytes(l->ty) >= 2))) {
            e = ox_lv(c, l);
            ox_mem(c, ((v <= 0xFF) ? 0xF6 : 0xF7), 0, e, 0);
            if (v <= 0xFF) xb8(&c->code, (uint8_t)v);
            else xb16(&c->code, (uint16_t)v);
            ox_jcc(c, (sense ? J_NE : J_E), label);
            return;
        }
    }
    if (((size == 1) || (size == 2)) && ox_is_lv(n) && (!(ox_static(n, &e) &&
                                                         ox_in_ax(c, e, size)))) {
        e = ox_lv(c, n);
        ox_mem(c, ((size == 1) ? 0x80 : 0x83), A_CMP, e, 0);
        xb8(&c->code, 0u);
    } else if ((size == 4) && ox_is_lv(n)) {
        e = ox_lv(c, n);
        ox_mem(c, 0x8B, R_AX, e, 0);
        ox_mem(c, 0x0B, R_AX, e, 2);
    } else {
        gen_expr(c, n);
        if (size == 4) xb_alu_rr(&c->code, 0x09u, R_AX, R_DX);
        else if ((size == 0) || (c->code.zf_at != c->code.len)) emit_test_zero(c, n->ty);
    }
    ox_jcc(c, (sense ? J_NE : J_E), label);
}

// 条件の値（0 / 1）を AX に
static void ox_truth(x86_ctx_t *c, const sgcc_node_t *n) {
    xbuf_t *b = &c->code;
    if (ox_is_cmp(n) && (!ox_wide(n))) {
        const int cond = ox_cmp(c, n);
        if (cond == J_B) {
            xb_alu_rr(b, 0x19u, R_AX, R_AX); // SBB AX,AX
            xb8(b, 0xF7u); xb8(b, 0xD8u);    // NEG AX
            return;
        }
        xb_mov_reg_imm16(b, R_AX, 0);
        xb8(b, (uint8_t)(0x70 | (cond ^ 1))); // 偽なら INC を飛ばす
        xb8(b, 1u);
        xb8(b, 0x40u);
        return;
    }
    if ((n->kind == ND_LOGNOT) && ox_is_i(n->lhs->ty) && (!ox_is_cmp(n->lhs)) &&
        (n->lhs->kind != ND_LOGAND) && (n->lhs->kind != ND_LOGOR)) {
        const ea_t one = {EA_IMM, 1, NULL};
        gen_expr(c, n->lhs);
        if (ty_bytes(n->lhs->ty) == 4) xb_alu_rr(b, 0x09u, R_AX, R_DX);
        ox_alu(c, A_CMP, R_AX, one, 0);  // 0 のときだけ CF = 1
        xb_alu_rr(b, 0x19u, R_AX, R_AX);
        xb8(b, 0xF7u); xb8(b, 0xD8u);
        return;
    }
    const int f = ox_label(c);
    const int end = ox_label(c);
    ox_br(c, n, false, f);
    xb_mov_reg_imm16(b, R_AX, 1);
    ox_jmp(c, end);
    ox_here(c, f);
    ox_movi(c, R_AX, 0);
    ox_here(c, end);
}

// ---- 二項演算 ----
// 定数 k だけずらす。t: 0 = 左、1 = 右（符号なし）、2 = 右（符号あり）
static void ox_shift(x86_ctx_t *c, int t, int r, int k) {
    static const uint8_t ext[3] = {0xE0, 0xE8, 0xF8};
    xbuf_t *b = &c->code;
    const uint8_t m = (uint8_t)(ext[t] | r);
    if (k == 0) return;
    if ((k == 8) && (r == R_AX)) {
        xb8(b, 0x88u); xb8(b, ((t == 0) ? 0xC4u : 0xE0u)); // MOV AH,AL / AL,AH
        if (t == 2) {
            xb_cbw(b);
        } else {
            xb8(b, 0x30u); xb8(b, ((t == 0) ? 0xC0u : 0xE4u));
        }
    } else if ((k == 1) || ((k == 2) && (c->cpu < X86_CPU_186))) {
        for (int i = 0; i < k; i++) { xb8(b, 0xD1u); xb8(b, m); }
    } else if (c->cpu >= X86_CPU_186) {
        xb8(b, 0xC1u); xb8(b, m); xb8(b, (uint8_t)k);
    } else {
        xb8(b, 0xB1u); xb8(b, (uint8_t)k); // MOV CL,k
        xb8(b, 0xD3u); xb8(b, m);
    }
}

static void ox_bin16(x86_ctx_t *c, const sgcc_node_t *n) {
    xbuf_t *b = &c->code;
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool shift = ((n->kind == ND_SHL) || (n->kind == ND_SHR));
    const bool is_u = (shift ? ty_is_unsigned(n->ty) : common_is_unsigned(l->ty, r->ty));
    const int t = ((n->kind == ND_SHL) ? 0 : (is_u ? 1 : 2));
    const bool comm = ((n->kind == ND_ADD) || (n->kind == ND_MUL) || (n->kind == ND_BITAND) ||
                       (n->kind == ND_BITOR) || (n->kind == ND_BITXOR));
    ea_t e;
    if (shift && (r->kind == ND_NUM)) {
        gen_expr(c, l);
        ox_shift(c, t, R_AX, (int)(r->ival & 31));
        return;
    }
    bool have = ox_opnd(r, 2, &e);
    if ((!have) && comm && ox_opnd(l, 2, &e) && ((e.m == EA_IMM) || ox_calm(r))) {
        have = true;
        l = r;
    }
    const int op = ox_rmw_op(n->kind);
    if (op >= 0) {
        if (have) {
            gen_expr(c, l);
            if ((e.m == EA_IMM) && (e.sym == NULL) && ((op == A_ADD) || (op == A_SUB))) {
                ox_addi(c, ((op == A_ADD) ? e.d : -e.d));
            } else {
                ox_alu(c, op, R_AX, e, 0);
            }
            return;
        }
        gen_expr(c, l);
        xb_push_reg(b, R_AX);
        gen_expr(c, r);
        xb_pop_reg(b, R_CX);
        if (op == A_SUB) xb8(b, 0x91u); // XCHG AX,CX
        xb_alu_rr(b, (uint8_t)((op << 3) | 1), R_AX, R_CX);
        b->zf_at = b->len;
        return;
    }
    // 掛け算・割り算・変数の回数のずらし。右は CX かメモリ
    bool mem = false;
    if (have) {
        gen_expr(c, l);
        if ((n->kind == ND_MUL) && (e.m == EA_IMM) && (c->cpu >= X86_CPU_186)) {
            const bool sh = ((e.sym == NULL) && ((int8_t)e.d == e.d));
            xb8(b, (sh ? 0x6Bu : 0x69u)); // IMUL AX,AX,imm
            xb8(b, 0xC0u);
            if (sh) xb8(b, (uint8_t)e.d);
            else ox_imm16(c, e.sym, e.d);
            return;
        }
        if (e.m == EA_IMM) {
            xb8(b, 0xB9u);
            ox_imm16(c, e.sym, e.d);
        } else if (shift) {
            ox_mem(c, 0x8B, R_CX, e, 0);
        } else {
            mem = true;
        }
    } else if (ox_opnd(l, 2, &e) && ((e.m == EA_IMM) || ox_calm(r))) {
        gen_expr(c, r);
        xb8(b, 0x91u); // XCHG AX,CX
        gen_expr(c, l);
    } else {
        gen_expr(c, l);
        xb_push_reg(b, R_AX);
        gen_expr(c, r);
        xb8(b, 0x91u);
        xb_pop_reg(b, R_AX);
    }
    if (shift) {
        xb8(b, 0xD3u);
        xb8(b, (uint8_t)((t == 0) ? 0xE0 : ((t == 1) ? 0xE8 : 0xF8)));
        return;
    }
    int ext = 5; // IMUL（下の 16 ビットは符号によらない）
    if (n->kind != ND_MUL) {
        ext = (is_u ? 6 : 7); // DIV / IDIV
        if (is_u) xb_alu_rr(b, 0x31u, R_DX, R_DX);
        else xb_cwd(b);
    }
    if (mem) {
        ox_mem(c, 0xF7, ext, e, 0);
    } else {
        xb8(b, 0xF7u);
        xb8(b, (uint8_t)(0xC0 | (ext << 3) | R_CX));
    }
    if (n->kind == ND_MOD) xb8(b, 0x92u); // XCHG AX,DX
}

static void ox_shift32(x86_ctx_t *c, int t, int k) { // DX:AX を定数 k だけ
    xbuf_t *b = &c->code;
    if (k >= 16) {
        if (t == 0) {
            xb8(b, 0x92u); // XCHG AX,DX
            ox_movi(c, R_AX, 0);
            ox_shift(c, 0, R_DX, (k - 16));
        } else {
            xb8(b, 0x92u);
            ox_shift(c, t, R_AX, (k - 16));
            if (t == 1) ox_movi(c, R_DX, 0);
            else xb_cwd(b);
        }
        return;
    }
    if ((k >= 8) && (t != 2)) {
        static const uint8_t sl[8] = {0x88, 0xD6, 0x88, 0xE2, 0x88, 0xC4, 0x30, 0xC0};
        static const uint8_t sr[8] = {0x88, 0xE0, 0x88, 0xD4, 0x88, 0xF2, 0x30, 0xF6};
        for (int i = 0; i < 8; i++) xb8(b, ((t == 0) ? sl[i] : sr[i]));
        k -= 8;
    }
    if (k == 0) return;
    uint32_t top = 0;
    const int rep = ((k <= 2) ? k : 1);
    if (k > 2) {
        xb_mov_reg_imm16(b, R_CX, (uint16_t)k);
        top = b->len;
    }
    for (int i = 0; i < rep; i++) {
        xb8(b, 0xD1u); xb8(b, ((t == 0) ? 0xE0u : ((t == 1) ? 0xEAu : 0xFAu)));
        xb8(b, 0xD1u); xb8(b, ((t == 0) ? 0xD2u : 0xD8u)); // RCL DX,1 / RCR AX,1
    }
    if (k > 2) {
        xb8(b, 0xE2u); // LOOP
        xb8(b, (uint8_t)(top - (b->len + 1u)));
    }
}

static void ox_bin32(x86_ctx_t *c, const sgcc_node_t *n) {
    xbuf_t *b = &c->code;
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool shift = ((n->kind == ND_SHL) || (n->kind == ND_SHR));
    const bool is_u = (shift ? ty_is_unsigned(n->ty) : common_is_unsigned(l->ty, r->ty));
    ea_t e;
    if (shift) {
        const int t = ((n->kind == ND_SHL) ? 0 : (is_u ? 1 : 2));
        if (r->kind == ND_NUM) {
            ox_val(c, l, ox_ty32(l));
            ox_shift32(c, t, (int)(r->ival & 31));
            return;
        }
        if (ox_opnd(r, 2, &e)) {
            ox_val(c, l, ox_ty32(l));
            ox_mem(c, 0x8B, R_CX, e, 0);
        } else {
            ox_val(c, l, ox_ty32(l));
            xb_push_reg(b, R_DX);
            xb_push_reg(b, R_AX);
            ox_val(c, r, &k_ty_int_x86);
            xb8(b, 0x91u); // XCHG AX,CX
            xb_pop_reg(b, R_AX);
            xb_pop_reg(b, R_DX);
        }
        xb8(b, 0xE3u); xb8(b, 6u); // JCXZ 終わり
        xb8(b, 0xD1u); xb8(b, ((t == 0) ? 0xE0u : ((t == 1) ? 0xEAu : 0xFAu)));
        xb8(b, 0xD1u); xb8(b, ((t == 0) ? 0xD2u : 0xD8u));
        xb8(b, 0xE2u); xb8(b, 0xFAu); // LOOP
        return;
    }
    const int op = ox_rmw_op(n->kind);
    if (op >= 0) {
        const int oh = ((op == A_ADD) ? A_ADC : ((op == A_SUB) ? A_SBB : op));
        bool have = ox_opnd(r, 4, &e);
        if ((!have) && (op != A_SUB) && ox_opnd(l, 4, &e) &&
            ((e.m == EA_IMM) || ox_calm(r))) {
            have = true;
            l = r;
        }
        if (have) {
            ox_val(c, l, ox_ty32(l));
            for (int i = 0; i < 2; i++) {
                const int v = ((e.m == EA_IMM) ? (int16_t)((uint32_t)e.d >> (i * 16)) : 1);
                const int reg = ((i == 0) ? R_AX : R_DX);
                if (((op == A_OR) || (op == A_XOR)) && (v == 0)) continue;
                if ((op == A_AND) && (e.m == EA_IMM) && (v == -1)) continue;
                if ((op == A_AND) && (v == 0)) {
                    ox_movi(c, reg, 0);
                    continue;
                }
                ox_alu(c, ((i == 0) ? op : oh), reg, e, i);
            }
            return;
        }
        ox_pair32(c, l, r);
        if (op == A_SUB) {
            xb_alu_rr(b, 0x29u, R_BX, R_AX);
            xb_alu_rr(b, 0x19u, R_CX, R_DX);
            xb8(b, 0x93u); // XCHG AX,BX
            xb_mov_rr(b, R_DX, R_CX);
        } else {
            xb_alu_rr(b, (uint8_t)((op << 3) | 1), R_AX, R_BX);
            xb_alu_rr(b, (uint8_t)((oh << 3) | 1), R_DX, R_CX);
        }
        return;
    }
    if (n->kind == ND_MUL) {
        const sgcc_node_t *x = ((l->kind == ND_CAST) ? l->lhs : NULL);
        const sgcc_node_t *y = ((r->kind == ND_CAST) ? r->lhs : NULL);
        if ((x != NULL) && (y != NULL) && ox_is_i(x->ty) && ox_is_i(y->ty) &&
            ox_is_i(l->ty) && ox_is_i(r->ty) && (ty_bytes(x->ty) == 2) &&
            (ty_bytes(y->ty) == 2) && (ty_is_unsigned(x->ty) == ty_is_unsigned(y->ty))) {
            gen_expr(c, x); // 16 x 16 -> 32
            xb_push_reg(b, R_AX);
            gen_expr(c, y);
            xb_pop_reg(b, R_CX);
            xb8(b, 0xF7u);
            xb8(b, (ty_is_unsigned(x->ty) ? 0xE1u : 0xE9u));
            return;
        }
        // CX:BX x DX:AX の下の 32 ビット
        static const uint8_t k[16] = {
            0x92,       // XCHG AX,DX
            0x89, 0xD6, // MOV SI,DX（右の下）
            0xF7, 0xE3, // MUL BX    右の上 x 左の下
            0x91,       // XCHG AX,CX
            0xF7, 0xE6, // MUL SI    左の上 x 右の下
            0x01, 0xC1, // ADD CX,AX
            0x89, 0xF0, // MOV AX,SI
            0xF7, 0xE3, // MUL BX    下 x 下
            0x01, 0xCA  // ADD DX,CX
        };
        ox_pair32(c, l, r);
        for (int i = 0; i < 16; i++) xb8(b, k[i]);
        return;
    }
    // 割り算は実行時の関数へ
    if (ox_calm(l) && ox_calm(r)) {
        ox_val(c, r, ox_ty32(r));
        xb_push_reg(b, R_DX);
        xb_push_reg(b, R_AX);
        ox_val(c, l, ox_ty32(l));
        xb_push_reg(b, R_DX);
        xb_push_reg(b, R_AX);
    } else {
        ox_pair32(c, l, r);
        xb_push_reg(b, R_DX);
        xb_push_reg(b, R_AX);
        xb_push_reg(b, R_CX);
        xb_push_reg(b, R_BX);
    }
    const uint32_t co = xb_call_placeholder(b);
    add_fix(c, co, X86_FIX_REL16, false, (is_u ? "udiv32" : "sdiv32"), 0);
    xb8(b, 0x83u); xb8(b, 0xC4u); xb8(b, 8u); // ADD SP,8
    if (n->kind == ND_MOD) {
        xb8(b, 0x93u); // XCHG AX,BX（余りは CX:BX）
        xb_mov_rr(b, R_DX, R_CX);
    }
}

// ---- 呼び出し ----
static bool ox_call(x86_ctx_t *c, const sgcc_node_t *n) {
    xbuf_t *b = &c->code;
    const sgcc_node_t *argv[16];
    const sgcc_type_t *aty[16];
    int argc = 0;
    const sgcc_type_t *fty = call_func_type(n);
    if ((n->func_name != NULL) && (strcmp(n->func_name, "__sgcc_va_start") == 0)) return false;
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (argc >= 16) return false;
        const sgcc_type_t *t = a->ty;
        if ((fty != NULL) && fty->has_proto && (argc < fty->n_params) &&
            (fty->param_tys != NULL) && (fty->param_tys[argc] != NULL)) {
            t = fty->param_tys[argc];
        } else if ((t != NULL) && (t->size == 1)) {
            t = &k_ty_int_x86;
        }
        if (t == NULL) return false;
        if (ty_is_fp(t)) return false; // 8087 の値は元のほうで
        argv[argc] = a;
        aty[argc++] = t;
    }
    const bool ret_mem = ((n->ty != NULL) && (ty_is_mem(n->ty) || (n->ty->kind == TY_STRUCT) ||
                                              (n->ty->kind == TY_UNION)));
    if (ret_mem && (n->ret_var == NULL)) return false;
    int total = 0;
    ea_t e;
    const bool indirect = (n->func_name == NULL);
    const bool direct_mem = (indirect && ox_opnd(n->lhs, 2, &e) && (e.m != EA_IMM));
    if (indirect && (!direct_mem)) {
        gen_expr(c, n->lhs);
        xb_push_reg(b, R_AX);
        total += 2;
    }
    for (int i = argc - 1; i >= 0; i--) {
        const bool agg = (ty_is_mem(aty[i]) || (aty[i]->kind == TY_STRUCT) ||
                          (aty[i]->kind == TY_UNION));
        const int size = (agg ? 2 : ty_bytes(aty[i]));
        ea_t o;
        if ((!agg) && (size >= 2) && ox_opnd(argv[i], size, &o) && (o.sym == NULL) &&
            ((o.m != EA_IMM) || (c->cpu >= X86_CPU_186))) {
            for (int w = ((size / 2) - 1); w >= 0; w--) {
                if (o.m == EA_IMM) {
                    const int v = (int16_t)((uint32_t)o.d >> (w * 16));
                    const bool sh = ((v >= -128) && (v <= 127));
                    xb8(b, (sh ? 0x6Au : 0x68u));
                    if (sh) xb8(b, (uint8_t)v);
                    else xb16(b, (uint16_t)v);
                } else if ((w == 0) && (size == 2) && ox_in_ax(c, o, 2)) {
                    xb_push_reg(b, R_AX);
                } else {
                    ox_mem(c, 0xFF, 6, o, (w * 2));
                }
            }
        } else {
            if (agg) gen_expr(c, argv[i]);
            else ox_val(c, argv[i], aty[i]);
            if (size == 4) xb_push_reg(b, R_DX);
            xb_push_reg(b, R_AX);
        }
        total += ((size == 4) ? 4 : 2);
    }
    const ea_t rv = {EA_BP, (ret_mem ? -n->ret_var->offset : 0), NULL};
    if (ret_mem) {
        ox_lea(c, R_AX, rv);
        xb_push_reg(b, R_AX);
        total += 2;
    }
    if (direct_mem) {
        ox_mem(c, 0xFF, 2, e, 0); // CALL [m]
    } else if (indirect) {
        const ea_t s = {EA_BX, (total - 2), NULL};
        xb_mov_bx_sp(b);
        ox_mem(c, 0xFF, 2, s, 0);
    } else {
        const uint32_t co = xb_call_placeholder(b);
        add_fix(c, co, X86_FIX_REL16, false, n->func_name, 0);
    }
    if ((total == 2) || (total == 4)) {
        for (int i = 0; i < total; i += 2) xb_pop_reg(b, R_CX);
    } else if ((total > 0) && (total <= 127)) {
        xb8(b, 0x83u); xb8(b, 0xC4u); xb8(b, (uint8_t)total);
    } else if (total > 0) {
        xb_add_sp_imm16(b, (uint16_t)total);
    }
    if (ret_mem) ox_lea(c, R_AX, rv);
    return true;
}

// ---- 式 ----
static void ox_cond(x86_ctx_t *c, const sgcc_node_t *n, bool need) {
    const int other = ox_label(c);
    const int end = ox_label(c);
    ox_br(c, n->cond, false, other);
    if (need) {
        gen_expr(c, n->then_br);
        ox_conv(c, n->then_br->ty, n->ty);
    } else {
        ox_void(c, n->then_br);
    }
    ox_jmp(c, end);
    ox_here(c, other);
    if (need) {
        gen_expr(c, n->else_br);
        ox_conv(c, n->else_br->ty, n->ty);
    } else {
        ox_void(c, n->else_br);
    }
    ox_here(c, end);
}

static void ox_void(x86_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_ASSIGN:
        if (ox_is_i(n->lhs->ty)) {
            ox_assign(c, n, false);
            return;
        }
        break;
    case ND_COMMA:
        ox_void(c, n->lhs);
        ox_void(c, n->rhs);
        return;
    case ND_COND:
        if ((n->then_br == NULL) || (n->else_br == NULL)) break;
        ox_cond(c, n, false);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) gen_stmt(c, s);
        return;
    case ND_CAST:
        if (n->lhs->ty == NULL) break;
        if (ox_is_i(n->lhs->ty) || (n->lhs->ty->kind == TY_VOID)) {
            ox_void(c, n->lhs);
            return;
        }
        break;
    case ND_LOGAND:
    case ND_LOGOR: {
        const int end = ox_label(c);
        ox_br(c, n->lhs, (n->kind == ND_LOGOR), end);
        ox_void(c, n->rhs);
        ox_here(c, end);
        return;
    }
    default:
        break;
    }
    gen_expr(c, n);
}

static bool ox_expr(x86_ctx_t *c, const sgcc_node_t *n) {
    xbuf_t *b = &c->code;
    const bool in = ox_is_i(n->ty);
    ea_t e;
    switch (n->kind) {
    case ND_NUM:
        if (!in) return false;
        ox_movi(c, R_AX, (uint16_t)n->ival);
        if (ty_bytes(n->ty) == 4) {
            const uint16_t hi = (uint16_t)((uint64_t)n->ival >> 16);
            if (hi == ((((uint64_t)n->ival & 0x8000u) != 0) ? 0xFFFFu : 0u)) xb_cwd(b);
            else ox_movi(c, R_DX, hi);
        }
        return true;
    case ND_VAR: case ND_DEREF: case ND_MEMBER:
        if (!in) return false;
        if (ox_static(n, &e) && ox_in_ax(c, e, ty_bytes(n->ty))) return true;
        e = ox_lv(c, n);
        ox_load(c, e, n->ty);
        return true;
    case ND_CAST:
        if (!(in && ox_is_i(n->lhs->ty))) return false;
        ox_val(c, n->lhs, n->ty);
        return true;
    case ND_NEG:
        if (!in) return false;
        ox_val(c, n->lhs, n->ty);
        if (ty_bytes(n->ty) == 4) {
            xb8(b, 0xF7u); xb8(b, 0xDAu);               // NEG DX
            xb8(b, 0xF7u); xb8(b, 0xD8u);               // NEG AX
            xb8(b, 0x83u); xb8(b, 0xDAu); xb8(b, 0u);   // SBB DX,0
        } else {
            xb8(b, 0xF7u); xb8(b, 0xD8u);
        }
        return true;
    case ND_LOGNOT: case ND_LOGAND: case ND_LOGOR:
        ox_truth(c, n);
        return true;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        if (!ox_is_cmp(n)) return false;
        ox_truth(c, n);
        return true;
    case ND_ASSIGN:
        if (ox_is_i(n->lhs->ty)) {
            ox_assign(c, n, true);
            return true;
        }
        if ((n->lhs->ty != NULL) && (n->lhs->ty->size > 0) &&
            ((n->lhs->ty->kind == TY_STRUCT) || (n->lhs->ty->kind == TY_UNION) ||
             ty_is_mem(n->lhs->ty))) {
            ox_copy(c, n, true);
            return true;
        }
        return false;
    case ND_COMMA:
        ox_void(c, n->lhs);
        gen_expr(c, n->rhs);
        return true;
    case ND_COND:
        ox_cond(c, n, true);
        return true;
    case ND_CALL:
        return ox_call(c, n);
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) {
            // 最後の式の値が全体の値
            if ((s->next == NULL) && (s->kind == ND_EXPR_STMT)) gen_expr(c, s->lhs);
            else gen_stmt(c, s);
        }
        return true;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR: {
        const bool l_ok = (ox_is_i(n->lhs->ty) || ((n->lhs->ty != NULL) &&
                                                  (n->lhs->ty->kind == TY_ARRAY)));
        const bool r_ok = (ox_is_i(n->rhs->ty) || ((n->rhs->ty != NULL) &&
                                                  (n->rhs->ty->kind == TY_ARRAY)));
        if (!(in && l_ok && r_ok)) return false;
        const bool w32 = (ox_wide(n) || (ty_bytes(n->ty) == 4));
        if (w32) ox_bin32(c, n);
        else ox_bin16(c, n);
        return true;
    }
    default:
        return false;
    }
}

// ---- 文 ----
static int ox_sw_label(x86_ctx_t *c, const sgcc_node_t *n) {
    for (int i = 0; i < c->n_sw_patches; i++) {
        if (c->sw_patches[i].node == n) return (int)c->sw_patches[i].j_off;
    }
    return -1;
}

static bool ox_sw_add(x86_ctx_t *c, const sgcc_node_t *n, int label) {
    if (c->n_sw_patches >= X86_MAX_CASES) {
        x86_error(c, n, "too many case labels");
        return false;
    }
    c->sw_patches[c->n_sw_patches].node = n;
    c->sw_patches[c->n_sw_patches].j_off = (uint32_t)label;
    c->sw_patches[c->n_sw_patches].is_default = false;
    c->n_sw_patches++;
    return true;
}

static void ox_switch(x86_ctx_t *c, const sgcc_node_t *n) {
    const int d = loop_enter(c, n);
    if (d < 0) return;
    const int base = c->n_sw_patches;
    const int end = ox_label(c);
    const bool w32 = (ty_bytes(n->cond->ty) == 4);
    c->is_switch_frame[d] = true;
    c->obrk[d] = end;
    gen_expr(c, n->cond);
    for (const sgcc_node_t *cs = n->case_next; cs != NULL; cs = cs->case_next) {
        const int l = ox_label(c);
        const ea_t k = {EA_IMM, (int)(uint32_t)cs->ival, NULL};
        const int skip = (w32 ? ox_label(c) : 0);
        if (!ox_sw_add(c, cs, l)) return;
        if (w32) {
            ox_alu(c, A_CMP, R_DX, k, 1);
            ox_jcc(c, J_NE, skip);
        }
        if ((uint16_t)k.d == 0) xb_alu_rr(&c->code, 0x09u, R_AX, R_AX);
        else ox_alu(c, A_CMP, R_AX, k, 0);
        ox_jcc(c, J_E, l);
        if (w32) ox_here(c, skip);
    }
    int def = end;
    if (n->default_case != NULL) {
        def = ox_label(c);
        if (!ox_sw_add(c, n->default_case, def)) return;
    }
    ox_jmp(c, def);
    gen_stmt(c, n->then_br);
    ox_here(c, end);
    c->n_sw_patches = base;
    c->is_switch_frame[d] = false;
    c->loop_depth--;
}

static void ox_loop(x86_ctx_t *c, const sgcc_node_t *n) {
    const int d = loop_enter(c, n);
    if (d < 0) return;
    const int top = ox_label(c);
    const int next = ox_label(c);
    const int test = ox_label(c);
    const int end = ox_label(c);
    c->is_switch_frame[d] = false;
    c->obrk[d] = end;
    c->ocont[d] = ((n->kind == ND_FOR) ? next : test);
    if (n->init != NULL) gen_stmt(c, n->init);
    if ((n->kind != ND_DO) && (n->cond != NULL)) ox_jmp(c, test);
    ox_here(c, top);
    gen_stmt(c, n->then_br);
    ox_here(c, next);
    if (n->inc != NULL) ox_void(c, n->inc);
    ox_here(c, test);
    if (n->cond != NULL) ox_br(c, n->cond, true, top);
    else ox_jmp(c, top);
    ox_here(c, end);
    c->loop_depth--;
}

static bool ox_stmt(x86_ctx_t *c, const sgcc_node_t *n) {
    switch (n->kind) {
    case ND_EXPR_STMT:
        if ((n->lhs != NULL) && (n->lhs->kind == ND_ASSIGN) && (n->lhs->lhs->ty != NULL) &&
            (!ox_is_i(n->lhs->lhs->ty)) && (n->lhs->lhs->ty->size > 0) &&
            ((n->lhs->lhs->ty->kind == TY_STRUCT) || (n->lhs->lhs->ty->kind == TY_UNION) ||
             ty_is_mem(n->lhs->lhs->ty))) {
            ox_copy(c, n->lhs, false);
        } else {
            ox_void(c, n->lhs);
        }
        return true;
    case ND_RETURN:
        if (n->lhs != NULL) {
            if ((c->cur_ret_ty == NULL) || (c->cur_ret_ty->kind == TY_VOID)) {
                ox_void(c, n->lhs);
            } else {
                ox_val(c, n->lhs, c->cur_ret_ty);
            }
        }
        ox_jmp(c, 0);
        return true;
    case ND_BREAK:
        if (c->loop_depth <= 0) return false;
        ox_jmp(c, c->obrk[c->loop_depth - 1]);
        return true;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while ((d >= 0) && c->is_switch_frame[d]) d--;
        if (d < 0) return false;
        ox_jmp(c, c->ocont[d]);
        return true;
    }
    case ND_LABEL:
        c->code.ax_at = 0xFFFFFFFFu;
        c->code.zf_at = 0xFFFFFFFFu;
        return false; // 札の控えは元のほうで
    case ND_SWITCH:
        ox_switch(c, n);
        return true;
    case ND_CASE:
    case ND_DEFAULT: {
        const int l = ox_sw_label(c, n);
        if (l >= 0) ox_here(c, l);
        gen_stmt(c, n->lhs);
        return true;
    }
    case ND_IF: {
        const int other = ox_label(c);
        ox_br(c, n->cond, false, other);
        gen_stmt(c, n->then_br);
        if (n->else_br != NULL) {
            const int end = ox_label(c);
            ox_jmp(c, end);
            ox_here(c, other);
            gen_stmt(c, n->else_br);
            ox_here(c, end);
        } else {
            ox_here(c, other);
        }
        return true;
    }
    case ND_WHILE: case ND_DO: case ND_FOR:
        ox_loop(c, n);
        return true;
    default:
        return false;
    }
}

// ---- 関数 ----
typedef struct {
    bool has_asm;  // インラインアセンブラがある（元の形で出す）
    bool sp_moves; // 式の途中で抜けることがある
} ox_scan_t;

static void ox_scan(const sgcc_node_t *n, ox_scan_t *s) {
    for (; n != NULL; n = n->next) {
        if (n->var != NULL) n->var->cg_uses++;
        if (n->ret_var != NULL) n->ret_var->cg_uses++;
        if (n->kind == ND_ASM) s->has_asm = true;
        if (n->kind == ND_STMT_EXPR) s->sp_moves = true;
        if ((n->kind == ND_CALL) && (n->func_name != NULL) &&
            (strncmp(n->func_name, "__sgcc_", 7) == 0)) {
            s->sp_moves = true;
        }
        ox_scan(n->lhs, s);
        ox_scan(n->rhs, s);
        ox_scan(n->cond, s);
        ox_scan(n->then_br, s);
        ox_scan(n->else_br, s);
        ox_scan(n->init, s);
        ox_scan(n->inc, s);
        ox_scan(n->body, s);
        ox_scan(n->args, s);
    }
}

// 置き場を決める。仮引数は積まれた場所のまま使い、使わない変数には場所を取らない
static int ox_layout(sgcc_obj_t *fn) {
    int off = 0;
    for (int pass = 0; pass < 2; pass++) { // 小さいものを BP の近くに（変位が 1 バイトで済む）
        for (sgcc_obj_t *l = fn->locals; l != NULL; l = l->next) {
            const int size = ((l->ty->size > 0) ? l->ty->size : 1);
            const int al = ((l->ty->align > 0) ? l->ty->align : 1);
            if ((l->cg_uses == 0) || ((size <= 8) != (pass == 0))) continue;
            off = (int)align_up((uint32_t)off, (uint32_t)al) + size;
            l->offset = off;
        }
    }
    return ((off + 1) & ~1);
}

// 飛び先を埋め、届くものを短い形にする。命令が縮む分、後ろの番地をずらす
typedef struct { uint32_t at, old, now, to; bool cc; } ox_j_t;

static uint32_t ox_moved(const ox_j_t *j, uint32_t n, const uint32_t *cut, uint32_t at) {
    uint32_t lo = 0;
    uint32_t hi = n;
    while (lo < hi) { // at より前にある分岐の数
        const uint32_t m = (lo + hi) / 2u;
        if (j[m].at < at) lo = m + 1u;
        else hi = m;
    }
    return (at - cut[lo]);
}

static void ox_relax(x86_ctx_t *c, uint32_t start) {
    xbuf_t *b = &c->code;
    for (uint32_t i = 0; i < c->n_op; i += 2) {
        xb_patch_rel16(b, c->op[i], c->ol[c->op[i + 1u]]);
    }
    const uint32_t n = b->n_j;
    if (n == 0) return;
    ox_j_t *j = (ox_j_t *)calloc(n, sizeof(ox_j_t));
    uint32_t *cut = (uint32_t *)calloc((size_t)n + 1u, sizeof(uint32_t));
    uint8_t *old = (uint8_t *)malloc(b->len - start);
    if ((j == NULL) || (cut == NULL) || (old == NULL)) {
        free(j);
        free(cut);
        free(old);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = (b->j[i] & 0x7FFFFFFFu);
        j[i].cc = ((b->j[i] >> 31) != 0);
        j[i].at = (j[i].cc ? (at - 2u) : at);
        j[i].old = (j[i].cc ? 5u : 3u);
        j[i].now = j[i].old;
        j[i].to = at + 3u + (uint32_t)(int32_t)(int16_t)(b->data[at + 1u] |
                                                        (b->data[at + 2u] << 8));
    }
    for (uint32_t i = 0; i < n; i++) { // 飛び先がまた無条件の分岐なら、その先へ
        for (int k = 0; k < 8; k++) {
            uint32_t lo = 0;
            uint32_t hi = n;
            while (lo < hi) {
                const uint32_t m = (lo + hi) / 2u;
                if (j[m].at < j[i].to) lo = m + 1u;
                else hi = m;
            }
            if ((lo >= n) || (j[lo].at != j[i].to) || j[lo].cc || (lo == i)) break;
            j[i].to = j[lo].to;
        }
    }
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < n; i++) cut[i + 1u] = cut[i] + (j[i].old - j[i].now);
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t end = (j[i].at - cut[i]) + j[i].now;
            const int32_t d = (int32_t)ox_moved(j, n, cut, j[i].to) - (int32_t)end;
            uint32_t want = j[i].now;
            if (d == 0) want = 0;
            else if ((d >= -126) && (d <= 127) && (want > 2u)) want = 2u;
            if (want < j[i].now) {
                j[i].now = want; // 間が縮むだけなので、このまま続けても安全側
                again = true;
            }
        }
    }
    const uint32_t end = b->len;
    memcpy(old, &b->data[start], (end - start));
    b->len = start;
    uint32_t from = start;
    for (uint32_t i = 0; i <= n; i++) {
        const uint32_t stop = ((i < n) ? j[i].at : end);
        memcpy(&b->data[b->len], &old[from - start], (stop - from));
        b->len += (stop - from);
        if (i == n) break;
        from = stop + j[i].old;
        const uint32_t to = ox_moved(j, n, cut, j[i].to);
        const uint8_t cc = old[stop - start];
        if (j[i].now == 2u) {
            xb8(b, (j[i].cc ? (uint8_t)(cc ^ 1u) : 0xEBu));
            xb8(b, (uint8_t)(to - (b->len + 1u)));
        } else if (j[i].now != 0u) {
            if (j[i].cc) { xb8(b, cc); xb8(b, 3u); }
            xb8(b, 0xE9u);
            xb16(b, (uint16_t)(to - (b->len + 2u)));
        }
    }
    for (x86_fixup_t *f = c->fixups; f != NULL; f = f->next) {
        if (f->in_data) continue;
        if (f->off < start) break; // 新しいものが先に並ぶ
        f->off = ox_moved(j, n, cut, f->off);
    }
    free(j);
    free(cut);
    free(old);
}

static bool ox_function(x86_ctx_t *c, sgcc_obj_t *fn) {
    xbuf_t *b = &c->code;
    ox_scan_t s = {false, false};
    for (sgcc_obj_t *l = fn->locals; l != NULL; l = l->next) l->cg_uses = 0;
    ox_scan(fn->body, &s);
    if (s.has_asm) return false;
    int np = 0;
    for (sgcc_obj_t *p = fn->params; p != NULL; p = p->next) {
        p->cg_uses = 0;
        np++;
    }
    if (np > 16) return false;
    const int frame = ox_layout(fn);
    int in_off = 4;
    for (int i = np - 1; i >= 0; i--) { // 並びは後ろの引数が先
        sgcc_obj_t *p = fn->params;
        for (int k = 0; k < i; k++) p = p->next;
        p->offset = -in_off;
        in_off += ((ty_bytes(p->ty) + 1) & ~1);
    }
    fn->stack_size = frame;
    fn->sym_addr = (uint32_t)X86_COM_BASE + b->len;
    const uint32_t start = b->len;
    c->cur_va_off = (uint32_t)in_off;
    c->cur_ret_ty = ((fn->ty != NULL) ? fn->ty->ret_ty : NULL);
    c->n_labels = 0;
    c->n_gotos = 0;
    c->loop_depth = 0;
    c->n_ol = 0;
    c->n_op = 0;
    b->n_j = 0;
    b->ax_at = 0xFFFFFFFFu;
    b->zf_at = 0xFFFFFFFFu;
    c->fo = true;
    (void)ox_label(c); // 0 番は関数の出口
    xb_push_reg(b, R_BP);
    xb_mov_rr(b, R_BP, R_SP);
    if (frame == 2) {
        xb_push_reg(b, R_AX);
    } else if ((frame > 0) && (frame <= 127)) {
        xb8(b, 0x83u); xb8(b, 0xECu); xb8(b, (uint8_t)frame);
    } else if (frame > 0) {
        xb_sub_sp_imm16(b, (uint16_t)frame);
    }
    gen_stmt(c, fn->body);
    ox_here(c, 0);
    for (int g = 0; g < c->n_gotos; g++) {
        int l = 0;
        while ((l < c->n_labels) && (strcmp(c->gotos[g].name, c->labels[l].name) != 0)) l++;
        if (l == c->n_labels) {
            x86_error(c, NULL, "undefined label '%s'", c->gotos[g].name);
            break;
        }
        xb_patch_rel16(b, c->gotos[g].inst_off, c->labels[l].addr);
    }
    if ((frame > 0) || s.sp_moves) {
        if (c->cpu >= X86_CPU_186) xb8(b, 0xC9u); // LEAVE
        else { xb_mov_rr(b, R_SP, R_BP); xb_pop_reg(b, R_BP); }
    } else {
        xb_pop_reg(b, R_BP);
    }
    xb8(b, 0xC3u);
    if (!c->diag->has_error) ox_relax(c, start);
    c->fo = false;
    return true;
}
