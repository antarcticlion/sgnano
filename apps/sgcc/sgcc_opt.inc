// sgcc_opt.inc — ターゲットに依らない最適化（-O1 / -Os、MIT License）
// 2026-12-18。sgcc_type.c の末尾から取り込む（組み立ての並びを増やさないため）。
//   構文木の上で、定数の畳み込み・恒等式の整理・死んだ枝と式の除去・++ などの
//   一時変数の除去・どこからも届かない関数と変数の除去をする。-O0 では何もしない。
//   注意: 複合代入の左辺の節は 2 か所から共有されている（木ではなく DAG）。節を
//   その場で書き替えるのは「値も左辺値としての意味も変わらない」ときだけにし、
//   ほかの節で置き換えるときは親のつなぎ先を替える。
//   volatile は構文解析で捨てているので、ポインタ越しの読み出しは消さない。

typedef struct {
    sgcc_unit_t *u;
    int int_size;
    int ptr_size;
    bool fold_mul; // 2 のべき乗の掛け算をシフトに替える
} opt_ctx_t;

static sgcc_node_t *opt_expr(opt_ctx_t *c, sgcc_node_t *n);
static sgcc_node_t *opt_void(opt_ctx_t *c, sgcc_node_t *n);
static sgcc_node_t *opt_stmt(opt_ctx_t *c, sgcc_node_t *n);

static sgcc_node_t *opt_new(opt_ctx_t *c, sgcc_node_kind_t k, int line) {
    sgcc_node_t *n = (sgcc_node_t *)calloc(1, sizeof(*n));
    if (n == NULL) return NULL;
    n->kind = k;
    n->line = line;
    n->alloc_next = c->u->all_nodes;
    c->u->all_nodes = n;
    return n;
}

static bool opt_is_int(const sgcc_type_t *t) {
    return (sgcc_ty_is_int(t) && (t->size >= 1) && (t->size <= 8));
}

static bool opt_is_num(const sgcc_node_t *n) {
    return ((n != NULL) && (n->kind == ND_NUM) && opt_is_int(n->ty));
}

// 型の幅と符号に合わせて値を直す
static int64_t opt_norm(const sgcc_type_t *t, int64_t v) {
    if (t->kind == TY_BOOL) return (v != 0);
    const int bits = (t->size * 8);
    if (bits >= 64) return v;
    const uint64_t mask = ((1ull << bits) - 1u);
    uint64_t u = ((uint64_t)v & mask);
    if ((!t->is_unsigned) && ((u >> (bits - 1)) != 0)) u |= ~mask;
    return (int64_t)u;
}

static sgcc_node_t *opt_num(opt_ctx_t *c, sgcc_type_t *ty, int64_t v, int line) {
    sgcc_node_t *n = opt_new(c, ND_NUM, line);
    if (n == NULL) return NULL;
    n->ty = ty;
    n->ival = opt_norm(ty, v);
    return n;
}

static bool opt_same_int(const sgcc_type_t *a, const sgcc_type_t *b) {
    return (opt_is_int(a) && opt_is_int(b) && (a->size == b->size) &&
            (a->is_unsigned == b->is_unsigned) &&
            ((a->kind == TY_BOOL) == (b->kind == TY_BOOL)));
}

// 整数の節 x の値を型 ty で読めるようにする（同じ型ならそのまま）
static sgcc_node_t *opt_cast(opt_ctx_t *c, sgcc_node_t *x, sgcc_type_t *ty) {
    if ((x == NULL) || opt_same_int(x->ty, ty)) return x;
    if (opt_is_num(x) && opt_is_int(ty)) {
        return opt_num(c, ty, x->ival, x->line);
    }
    sgcc_node_t *n = opt_new(c, ND_CAST, x->line);
    if (n == NULL) return x;
    n->ty = ty;
    n->lhs = x;
    return n;
}

// 呼び出し・代入などを含まない（メモリは読むかもしれない）
static bool opt_no_side(const sgcc_node_t *n) {
    if (n == NULL) return true;
    switch (n->kind) {
    case ND_CALL: case ND_ASSIGN: case ND_STMT_EXPR: case ND_ASM:
        return false;
    case ND_NUM: case ND_STR: case ND_VAR:
        return true;
    default:
        break;
    }
    return (opt_no_side(n->lhs) && opt_no_side(n->rhs) && opt_no_side(n->cond) &&
            opt_no_side(n->then_br) && opt_no_side(n->else_br));
}

static bool opt_is_tmp(const sgcc_node_t *n) {
    return ((n != NULL) && (n->kind == ND_VAR) && (n->var != NULL) &&
            n->var->is_local && (n->var->name != NULL) &&
            (strncmp(n->var->name, ".Ltmp_", 6) == 0));
}

// 消してよい式。ポインタ越し・大域変数の読み出しは volatile かもしれないので残す
static bool opt_pure(const sgcc_node_t *n) {
    if (n == NULL) return true;
    switch (n->kind) {
    case ND_NUM: case ND_STR:
        return true;
    case ND_VAR:
        return ((n->var == NULL) || n->var->is_local || n->var->is_func ||
                ((n->ty != NULL) && (n->ty->kind == TY_ARRAY)));
    case ND_DEREF:
        return opt_is_tmp(n->lhs);
    case ND_MEMBER:
        return opt_pure(n->lhs);
    case ND_ADDR:
        return opt_no_side(n->lhs);
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_LOGAND:
    case ND_LOGOR: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
    case ND_CAST: case ND_COMMA: case ND_COND:
        return (opt_pure(n->lhs) && opt_pure(n->rhs) && opt_pure(n->cond) &&
                opt_pure(n->then_br) && opt_pure(n->else_br));
    default:
        return false;
    }
}

// 左辺値 n（as_value なら、番地になる値 n）が「変数 + 定数」か
static bool opt_addr_walk(const sgcc_node_t *n, bool as_value,
                          const sgcc_obj_t **var, int64_t *off) {
    if (n == NULL) return false;
    if (as_value) {
        switch (n->kind) {
        case ND_ADDR:
            return opt_addr_walk(n->lhs, false, var, off);
        case ND_CAST:
            if ((n->ty == NULL) || (n->ty->kind != TY_PTR) || (n->lhs == NULL) ||
                (!sgcc_ty_is_ptr_like(n->lhs->ty))) return false;
            return opt_addr_walk(n->lhs, true, var, off);
        case ND_ADD:
        case ND_SUB:
            if ((!sgcc_ty_is_ptr_like(n->ty)) || (!opt_is_num(n->rhs)) ||
                (!opt_addr_walk(n->lhs, true, var, off))) return false;
            *off += ((n->kind == ND_ADD) ? n->rhs->ival : -n->rhs->ival);
            return true;
        default:
            // 配列の値は先頭の番地
            if ((n->ty == NULL) || (n->ty->kind != TY_ARRAY)) return false;
            return opt_addr_walk(n, false, var, off);
        }
    }
    switch (n->kind) {
    case ND_VAR:
        if (n->var == NULL) return false;
        *var = n->var;
        *off = 0;
        return true;
    case ND_MEMBER:
        if ((n->member == NULL) || (!opt_addr_walk(n->lhs, false, var, off))) {
            return false;
        }
        *off += n->member->offset;
        return true;
    case ND_DEREF:
        return opt_addr_walk(n->lhs, true, var, off);
    default:
        return false;
    }
}

bool sgcc_no_side(const sgcc_node_t *n) { return opt_no_side(n); }

bool sgcc_addr_const(const sgcc_node_t *n, const sgcc_obj_t **var, int *off) {
    int64_t o = 0;
    const sgcc_obj_t *v = NULL;
    if ((!opt_addr_walk(n, false, &v, &o)) || (v == NULL)) return false;
    if ((o < -32768) || (o > 0x3FFFFFFF)) return false;
    *var = v;
    *off = (int)o;
    return true;
}

bool sgcc_addr_value_const(const sgcc_node_t *n, const sgcc_obj_t **var, int *off) {
    int64_t o = 0;
    const sgcc_obj_t *v = NULL;
    if ((!opt_addr_walk(n, true, &v, &o)) || (v == NULL)) return false;
    if ((o < -32768) || (o > 0x3FFFFFFF)) return false;
    *var = v;
    *off = (int)o;
    return true;
}

// ---- 局所変数の使い方（レジスタへの割り付けの下調べ）----
typedef struct {
    sgcc_obj_t *fn;
    sgcc_scan_t *o;
    int pos;    // 文の番号
    int loop;   // 輪の深さ
    int inexpr; // 文の式の中（番号を進めない）
} scan_ctx_t;

static void scan_stmt(scan_ctx_t *s, const sgcc_node_t *n);

static void scan_use(scan_ctx_t *s, sgcc_obj_t *v) {
    const int w = ((s->loop == 0) ? 1 : ((s->loop == 1) ? 8 : ((s->loop == 2) ? 64 : 512)));
    if ((v->cg_uses == 0) || (s->pos < v->cg_lo)) v->cg_lo = s->pos;
    if (s->pos > v->cg_hi) v->cg_hi = s->pos;
    v->cg_uses++;
    if (v->cg_w < 0x100000) v->cg_w += w;
}

static void scan_expr(scan_ctx_t *s, const sgcc_node_t *n) {
    if (n == NULL) return;
    if (n->ret_var != NULL) {
        scan_use(s, n->ret_var);
        n->ret_var->cg_taken = true;
    }
    if (n->kind == ND_VAR) {
        if ((n->var != NULL) && n->var->is_local) scan_use(s, n->var);
        return;
    }
    if ((n->kind == ND_ADDR) || (n->kind == ND_CPART)) {
        const sgcc_node_t *l = n->lhs;
        while ((l != NULL) && (l->kind == ND_MEMBER)) l = l->lhs;
        if ((l != NULL) && (l->kind == ND_VAR) && (l->var != NULL)) l->var->cg_taken = true;
    }
    if (n->kind == ND_ASM) s->o->has_asm = true;
    if ((n->kind == ND_CALL) && (n->func_name != NULL)) {
        if ((strcmp(n->func_name, "setjmp") == 0) || (strcmp(n->func_name, "_setjmp") == 0)) {
            s->o->has_setjmp = true;
        }
        if (strncmp(n->func_name, "__sgcc_", 7) == 0) s->o->sp_moves = true;
    }
    scan_expr(s, n->lhs);
    scan_expr(s, n->rhs);
    scan_expr(s, n->cond);
    scan_expr(s, n->then_br);
    scan_expr(s, n->else_br);
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) scan_expr(s, a);
    if (n->kind == ND_STMT_EXPR) {
        s->inexpr++;
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) scan_stmt(s, b);
        s->inexpr--;
    }
}

static void scan_step(scan_ctx_t *s) {
    if (s->inexpr == 0) s->pos++;
}

static void scan_stmt(scan_ctx_t *s, const sgcc_node_t *n) {
    if (n == NULL) return;
    scan_step(s);
    switch (n->kind) {
    case ND_ASM:
        s->o->has_asm = true;
        return;
    case ND_BLOCK:
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) scan_stmt(s, b);
        return;
    case ND_RETURN:
        if (s->inexpr != 0) s->o->sp_moves = s->o->jumps = true;
        scan_expr(s, n->lhs);
        return;
    case ND_IF:
    case ND_SWITCH:
        scan_expr(s, n->cond);
        scan_stmt(s, n->then_br);
        scan_stmt(s, n->else_br);
        return;
    case ND_WHILE: case ND_DO: case ND_FOR: {
        scan_stmt(s, n->init);
        scan_step(s);
        const int top = s->pos;
        s->loop++;
        scan_expr(s, n->cond);
        scan_stmt(s, n->then_br);
        scan_step(s);
        scan_expr(s, n->inc);
        s->loop--;
        scan_step(s);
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
        s->o->label = true;
        scan_stmt(s, n->lhs);
        return;
    case ND_CASE: case ND_DEFAULT:
        scan_stmt(s, n->lhs);
        return;
    case ND_GOTO: case ND_BREAK: case ND_CONTINUE:
        if (s->inexpr != 0) s->o->sp_moves = s->o->jumps = true;
        return;
    case ND_EXPR_STMT:
        scan_expr(s, n->lhs);
        return;
    default:
        scan_expr(s, n);
        return;
    }
}

void sgcc_scan_locals(sgcc_obj_t *fn, sgcc_scan_t *out) {
    scan_ctx_t s;
    memset(&s, 0, sizeof(s));
    memset(out, 0, sizeof(*out));
    s.fn = fn;
    s.o = out;
    for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
        v->reg = 0;
        v->cg_taken = false;
        v->cg_skip = false;
        v->cg_uses = 0;
        v->cg_w = 0;
        v->cg_lo = 0;
        v->cg_hi = 0;
    }
    scan_stmt(&s, fn->body);
    out->last = s.pos;
    for (sgcc_obj_t *p = fn->params; p != NULL; p = p->next) p->cg_lo = 0;
    if (out->label) {
        for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) {
            v->cg_lo = 0;
            v->cg_hi = s.pos;
        }
    }
}

// 2 のべき乗なら指数、そうでなければ -1
static int opt_log2(const sgcc_type_t *t, int64_t v) {
    uint64_t u = (uint64_t)v;
    if (t->size < 8) u &= ((1ull << (t->size * 8)) - 1u);
    if ((u == 0) || ((u & (u - 1u)) != 0)) return -1;
    int k = 0;
    while ((u >> k) != 1u) k++;
    return k;
}

// 通常の算術変換のあとの幅と符号（C99 6.3.1.8）
static void opt_common(const opt_ctx_t *c, const sgcc_type_t *a,
                       const sgcc_type_t *b, sgcc_type_t *out) {
    int as = a->size, bs = b->size;
    bool au = a->is_unsigned, bu = b->is_unsigned;
    if (as < c->int_size) { as = c->int_size; au = false; }
    if (bs < c->int_size) { bs = c->int_size; bu = false; }
    memset(out, 0, sizeof(*out));
    out->kind = TY_INT;
    out->size = ((as > bs) ? as : bs);
    out->is_unsigned = ((as == bs) ? (au || bu) : ((as > bs) ? au : bu));
}

static bool opt_fold2(const opt_ctx_t *c, const sgcc_node_t *n, int64_t *out) {
    const sgcc_node_t *l = n->lhs, *r = n->rhs;
    if ((!opt_is_num(l)) || (!opt_is_num(r))) return false;
    if ((n->kind == ND_SHL) || (n->kind == ND_SHR)) {
        const int bits = (n->ty->size * 8);
        if ((r->ival < 0) || (r->ival >= bits)) return false;
        const int64_t v = opt_norm(n->ty, l->ival);
        if (n->kind == ND_SHL) {
            *out = (int64_t)((uint64_t)v << r->ival);
        } else if (n->ty->is_unsigned) {
            *out = (int64_t)((uint64_t)v >> r->ival);
        } else {
            *out = (v >> r->ival);
        }
        return true;
    }
    sgcc_type_t t;
    opt_common(c, l->ty, r->ty, &t);
    const int64_t a = opt_norm(&t, l->ival), b = opt_norm(&t, r->ival);
    const uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch (n->kind) {
    case ND_ADD: *out = (int64_t)(ua + ub); break;
    case ND_SUB: *out = (int64_t)(ua - ub); break;
    case ND_MUL: *out = (int64_t)(ua * ub); break;
    case ND_DIV:
    case ND_MOD:
        if (b == 0) return false;
        if (t.is_unsigned) {
            *out = (int64_t)((n->kind == ND_DIV) ? (ua / ub) : (ua % ub));
        } else {
            if (b == -1) return false; // 最小値 / -1 は未定義。実行時のままにする
            *out = ((n->kind == ND_DIV) ? (a / b) : (a % b));
        }
        break;
    case ND_BITAND: *out = (a & b); break;
    case ND_BITOR: *out = (a | b); break;
    case ND_BITXOR: *out = (a ^ b); break;
    case ND_EQ: *out = (a == b); break;
    case ND_NE: *out = (a != b); break;
    case ND_LT: *out = (t.is_unsigned ? (ua < ub) : (a < b)); break;
    case ND_LE: *out = (t.is_unsigned ? (ua <= ub) : (a <= b)); break;
    default: return false;
    }
    return true;
}

static sgcc_node_t *opt_binary(opt_ctx_t *c, sgcc_node_t *n) {
    if ((n->lhs == NULL) || (n->rhs == NULL) || (n->ty == NULL) ||
        (n->lhs->ty == NULL) || (n->rhs->ty == NULL)) return n;
    int64_t v = 0;
    if (opt_is_int(n->ty) && opt_fold2(c, n, &v)) {
        return opt_num(c, n->ty, v, n->line);
    }
    const bool li = opt_is_int(n->lhs->ty);
    const bool lp = (n->lhs->ty->kind == TY_PTR);
    const bool la = (n->lhs->ty->kind == TY_ARRAY);
    if ((!li) && (!lp) && (!la)) return n;
    // 定数は右へ寄せる
    switch (n->kind) {
    case ND_ADD: case ND_MUL: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_EQ: case ND_NE:
        if (opt_is_num(n->lhs) && opt_is_int(n->rhs->ty) && (!opt_is_num(n->rhs))) {
            sgcc_node_t *t = n->lhs;
            n->lhs = n->rhs;
            n->rhs = t;
        }
        break;
    default:
        break;
    }
    if (!opt_is_num(n->rhs)) return n;
    sgcc_node_t *l = n->lhs, *r = n->rhs;
    const bool ptr = (n->ty->kind == TY_PTR);
    if ((!opt_is_int(n->ty)) && (!ptr)) return n;
    const int w = (ptr ? c->ptr_size : n->ty->size);

    // x - c -> x + (-c)
    if ((n->kind == ND_SUB) && (r->ty->size == w)) {
        sgcc_node_t *m = opt_num(c, r->ty, (int64_t)(0u - (uint64_t)r->ival), n->line);
        if (m == NULL) return n;
        n->kind = ND_ADD;
        n->rhs = m;
        r = m;
    }
    // (x + c1) + c2 -> x + (c1 + c2)
    if ((n->kind == ND_ADD) && (l->kind == ND_ADD) && opt_is_num(l->rhs) &&
        (l->ty != NULL) && (r->ty->size == w) && (l->rhs->ty->size == w) &&
        (ptr ? (l->ty->kind == TY_PTR)
             : (opt_is_int(l->ty) && (l->ty->size == w) &&
                (l->lhs->ty != NULL) && opt_is_int(l->lhs->ty)))) {
        sgcc_node_t *m = opt_num(c, r->ty,
                                 (int64_t)((uint64_t)l->rhs->ival + (uint64_t)r->ival),
                                 n->line);
        if (m == NULL) return n;
        sgcc_node_t *x = l->lhs;
        // 内側が int へ上げていた分（char など）は外側の型の足し算でも同じに上がる。
        // 符号だけ違う同じ幅の型なら 2 の補数で同じ値になる
        n->lhs = x;
        n->rhs = m;
        l = x;
        r = m;
    }
    if (ptr) {
        if ((n->kind == ND_ADD) && (r->ival == 0) && (l->ty->kind == TY_PTR)) return l;
        return n;
    }
    if (!li) return n;
    const int64_t k = r->ival;
    const int64_t ones = opt_norm(n->ty, -1);
    switch (n->kind) {
    case ND_ADD: case ND_SUB: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        if (k == 0) return opt_cast(c, l, n->ty);
        break;
    case ND_BITAND:
        if (opt_norm(n->ty, k) == ones) return opt_cast(c, l, n->ty);
        if ((k == 0) && opt_pure(l)) return opt_num(c, n->ty, 0, n->line);
        // (x & c1) & c2
        if ((l->kind == ND_BITAND) && opt_is_num(l->rhs) && (l->ty != NULL) &&
            (l->ty->size == w) && (r->ty->size == w) && (l->rhs->ty->size == w)) {
            sgcc_node_t *m = opt_num(c, r->ty, (k & l->rhs->ival), n->line);
            if (m != NULL) {
                n->lhs = l->lhs;
                n->rhs = m;
            }
        }
        break;
    case ND_MUL: {
        if (k == 1) return opt_cast(c, l, n->ty);
        if ((k == 0) && opt_pure(l)) return opt_num(c, n->ty, 0, n->line);
        const int s = opt_log2(n->ty, opt_norm(n->ty, k));
        if ((s > 0) && c->fold_mul && (n->ty->size <= 4)) {
            sgcc_node_t *m = opt_num(c, sgcc_ty_int(c->u, false), s, n->line);
            if (m != NULL) {
                n->lhs = opt_cast(c, l, n->ty);
                n->rhs = m;
                n->kind = ND_SHL;
            }
        }
        break;
    }
    case ND_DIV: {
        if (k == 1) return opt_cast(c, l, n->ty);
        const int s = opt_log2(n->ty, opt_norm(n->ty, k));
        if ((s > 0) && n->ty->is_unsigned && (n->ty->size <= 4)) {
            sgcc_node_t *m = opt_num(c, sgcc_ty_int(c->u, false), s, n->line);
            if (m != NULL) {
                n->lhs = opt_cast(c, l, n->ty);
                n->rhs = m;
                n->kind = ND_SHR;
            }
        }
        break;
    }
    case ND_MOD: {
        const int64_t d = opt_norm(n->ty, k);
        if (n->ty->is_unsigned && (opt_log2(n->ty, d) >= 0) && (n->ty->size <= 4)) {
            sgcc_node_t *m = opt_num(c, n->ty, (d - 1), n->line);
            if (m != NULL) {
                n->rhs = m;
                n->lhs = opt_cast(c, l, n->ty);
                n->kind = ND_BITAND;
            }
        }
        break;
    }
    default:
        break;
    }
    return n;
}

// 文の中にラベル・case があるか（あれば外から飛び込めるので消せない）
static bool opt_has_label(const sgcc_node_t *n) {
    if (n == NULL) return false;
    if ((n->kind == ND_LABEL) || (n->kind == ND_CASE) || (n->kind == ND_DEFAULT)) {
        return true;
    }
    if (opt_has_label(n->lhs) || opt_has_label(n->rhs) || opt_has_label(n->cond) ||
        opt_has_label(n->then_br) || opt_has_label(n->else_br) ||
        opt_has_label(n->init) || opt_has_label(n->inc)) return true;
    for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) {
        if (opt_has_label(s)) return true;
    }
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (opt_has_label(a)) return true;
    }
    return false;
}

static int opt_count_var(const sgcc_node_t *n, const sgcc_obj_t *v, bool deref_only) {
    if (n == NULL) return 0;
    if ((n->kind == ND_VAR) && (n->var == v)) return 1;
    if (deref_only && (n->kind == ND_DEREF) && (n->lhs != NULL) &&
        (n->lhs->kind == ND_VAR) && (n->lhs->var == v)) return 0;
    int k = (opt_count_var(n->lhs, v, deref_only) + opt_count_var(n->rhs, v, deref_only) +
             opt_count_var(n->cond, v, deref_only) +
             opt_count_var(n->then_br, v, deref_only) +
             opt_count_var(n->else_br, v, deref_only) +
             opt_count_var(n->init, v, deref_only) + opt_count_var(n->inc, v, deref_only));
    for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) {
        k += opt_count_var(s, v, deref_only);
    }
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        k += opt_count_var(a, v, deref_only);
    }
    return k;
}

// 節の写し（リストのつながりと確保の鎖は新しく、文字列は持たない節だけ）
static sgcc_node_t *opt_copy(opt_ctx_t *c, const sgcc_node_t *x) {
    sgcc_node_t *n = opt_new(c, x->kind, x->line);
    if (n == NULL) return NULL;
    sgcc_node_t *an = n->alloc_next;
    *n = *x;
    n->alloc_next = an;
    n->next = NULL;
    if (x->func_name != NULL) n->func_name = low_dup(x->func_name);
    if (x->label_name != NULL) n->label_name = low_dup(x->label_name);
    if (x->asm_text != NULL) n->asm_text = low_dup(x->asm_text);
    return n;
}

// 変数 v（deref なら *v）を式 x に置き換える
static sgcc_node_t *opt_subst(opt_ctx_t *c, sgcc_node_t *n, const sgcc_obj_t *v,
                              bool deref, const sgcc_node_t *x) {
    if (n == NULL) return NULL;
    if (deref) {
        if ((n->kind == ND_DEREF) && (n->lhs != NULL) && (n->lhs->kind == ND_VAR) &&
            (n->lhs->var == v)) {
            sgcc_node_t *r = opt_copy(c, x);
            if (r != NULL) r->next = n->next;
            return r;
        }
    } else if ((n->kind == ND_VAR) && (n->var == v)) {
        sgcc_node_t *r = opt_copy(c, x);
        if (r != NULL) r->next = n->next;
        return r;
    }
    n->lhs = opt_subst(c, n->lhs, v, deref, x);
    n->rhs = opt_subst(c, n->rhs, v, deref, x);
    n->cond = opt_subst(c, n->cond, v, deref, x);
    n->then_br = opt_subst(c, n->then_br, v, deref, x);
    n->else_br = opt_subst(c, n->else_br, v, deref, x);
    for (sgcc_node_t **pp = &n->body; *pp != NULL; pp = &(*pp)->next) {
        *pp = opt_subst(c, *pp, v, deref, x);
        if (*pp == NULL) break;
    }
    for (sgcc_node_t **pp = &n->args; *pp != NULL; pp = &(*pp)->next) {
        *pp = opt_subst(c, *pp, v, deref, x);
        if (*pp == NULL) break;
    }
    return n;
}

// { pv = &L; ... *pv ... } の L が「変数 + 定数」なら *pv を L にして pv を無くす
static void opt_stmt_expr_ptr(opt_ctx_t *c, sgcc_node_t *n) {
    sgcc_node_t *s = n->body;
    if ((s == NULL) || (s->next == NULL) || (s->kind != ND_EXPR_STMT) ||
        (s->lhs == NULL) || (s->lhs->kind != ND_ASSIGN) || (!opt_is_tmp(s->lhs->lhs)) ||
        (s->lhs->rhs == NULL) || (s->lhs->rhs->kind != ND_ADDR)) return;
    sgcc_node_t *lv = s->lhs->rhs->lhs;
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if ((lv == NULL) || (!sgcc_addr_const(lv, &v, &off)) || v->is_func) return;
    const sgcc_obj_t *pv = s->lhs->lhs->var;
    // *pv と左辺値の型が違う（char * で構造体を触るなど）なら置き換えられない
    if ((pv->ty == NULL) || (pv->ty->base == NULL) || (lv->ty == NULL) ||
        (pv->ty->base->kind != lv->ty->kind) || (pv->ty->base->size != lv->ty->size) ||
        (pv->ty->base->is_unsigned != lv->ty->is_unsigned)) return;
    for (const sgcc_node_t *t = s->next; t != NULL; t = t->next) {
        if (opt_count_var(t, pv, true) != 0) return;
    }
    n->body = s->next;
    for (sgcc_node_t *t = n->body; t != NULL; t = t->next) {
        t->lhs = opt_subst(c, t->lhs, pv, true, lv);
    }
}

// { t = E; X = f(t); } で t を 1 回しか使わないなら X = f(E)
static void opt_forward_tmp(opt_ctx_t *c, sgcc_node_t *n) {
    sgcc_node_t *s = n->body;
    if ((s == NULL) || (s->next == NULL) || (s->kind != ND_EXPR_STMT) ||
        (s->lhs == NULL) || (s->lhs->kind != ND_ASSIGN) || (!opt_is_tmp(s->lhs->lhs))) return;
    sgcc_node_t *t = s->next;
    const sgcc_obj_t *v = s->lhs->lhs->var;
    if ((t->next != NULL) || (t->kind != ND_EXPR_STMT) || (t->lhs == NULL) ||
        (t->lhs->kind != ND_ASSIGN)) return;
    if ((opt_count_var(t->lhs->lhs, v, false) != 0) ||
        (opt_count_var(t->lhs->rhs, v, false) != 1) || (!opt_no_side(t->lhs->rhs)) ||
        (!opt_no_side(s->lhs->rhs)) || (s->lhs->rhs->ty == NULL) ||
        (!opt_same_int(s->lhs->rhs->ty, v->ty))) return;
    t->lhs->rhs = opt_subst(c, t->lhs->rhs, v, false, s->lhs->rhs);
    n->body = t;
}

static sgcc_node_t *opt_list(opt_ctx_t *c, sgcc_node_t *head) {
    sgcc_node_t *out = NULL;
    sgcc_node_t **tail = &out;
    for (sgcc_node_t *a = head; a != NULL;) {
        sgcc_node_t *nx = a->next;
        sgcc_node_t *r = opt_expr(c, a);
        if (r != a) {
            // 置き換えた節はほかの所からも指されているかもしれないので写しをつなぐ
            sgcc_node_t *cp = opt_copy(c, r);
            if (cp != NULL) r = cp;
            else r = a;
        }
        r->next = NULL;
        *tail = r;
        tail = &r->next;
        a = nx;
    }
    return out;
}

static sgcc_node_t *opt_expr(opt_ctx_t *c, sgcc_node_t *n) {
    if (n == NULL) return NULL;
    switch (n->kind) {
    case ND_NUM: case ND_STR: case ND_VAR:
        return n;
    case ND_CALL:
        n->lhs = opt_expr(c, n->lhs);
        n->args = opt_list(c, n->args);
        return n;
    case ND_STMT_EXPR: {
        opt_stmt_expr_ptr(c, n);
        // 最後の文は式の値なので、文としては消さない
        sgcc_node_t *out = NULL;
        sgcc_node_t **tail = &out;
        for (sgcc_node_t *s = n->body; s != NULL;) {
            sgcc_node_t *nx = s->next;
            sgcc_node_t *r = s;
            if (nx != NULL) r = opt_stmt(c, s);
            else if (s->kind == ND_EXPR_STMT) s->lhs = opt_expr(c, s->lhs);
            else r = opt_stmt(c, s);
            if ((r == NULL) && (nx == NULL)) r = opt_new(c, ND_BLOCK, s->line);
            if (r != NULL) {
                r->next = NULL;
                *tail = r;
                tail = &r->next;
            }
            s = nx;
        }
        n->body = out;
        if ((out != NULL) && (out->next == NULL) && (out->kind == ND_EXPR_STMT) &&
            (out->lhs != NULL) && (out->lhs->ty == n->ty)) return out->lhs;
        return n;
    }
    case ND_LOGAND:
    case ND_LOGOR:
        n->lhs = opt_expr(c, n->lhs);
        n->rhs = opt_expr(c, n->rhs);
        if (opt_is_num(n->lhs)) {
            const bool t = (n->lhs->ival != 0);
            if (t == (n->kind == ND_LOGOR)) return opt_num(c, n->ty, t, n->line);
            if (opt_is_num(n->rhs)) {
                return opt_num(c, n->ty, (n->rhs->ival != 0), n->line);
            }
        }
        return n;
    case ND_COND:
        n->cond = opt_expr(c, n->cond);
        n->then_br = opt_expr(c, n->then_br);
        n->else_br = opt_expr(c, n->else_br);
        if (opt_is_num(n->cond)) {
            sgcc_node_t *r = ((n->cond->ival != 0) ? n->then_br : n->else_br);
            if ((r == NULL) || (r->ty == NULL) || (n->ty == NULL)) return n;
            if (r->ty == n->ty) return r;
            if (opt_is_int(r->ty) && opt_is_int(n->ty)) return opt_cast(c, r, n->ty);
        }
        return n;
    case ND_COMMA:
        n->lhs = opt_void(c, n->lhs);
        n->rhs = opt_expr(c, n->rhs);
        if (n->lhs == NULL) {
            if ((n->rhs != NULL) && (n->rhs->ty == n->ty)) return n->rhs;
            n->lhs = opt_num(c, sgcc_ty_int(c->u, false), 0, n->line);
        }
        return n;
    case ND_CAST: {
        n->lhs = opt_expr(c, n->lhs);
        sgcc_node_t *l = n->lhs;
        if ((l == NULL) || (l->ty == NULL) || (n->ty == NULL)) return n;
        if (opt_same_int(l->ty, n->ty)) return l;
        if (opt_is_num(l)) {
            if (opt_is_int(n->ty)) return opt_num(c, n->ty, l->ival, n->line);
            if (sgcc_ty_is_float(n->ty) && (l->ival >= -0x1000000) &&
                (l->ival <= 0x1000000)) {
                // float でも正確に表せる範囲だけ
                sgcc_node_t *m = opt_new(c, ND_NUM, n->line);
                if (m == NULL) return n;
                m->ty = n->ty;
                m->fval = (double)l->ival;
                return m;
            }
        }
        // 狭い型への変換の前の、それより狭くならない整数どうしの変換は要らない
        if (opt_is_int(n->ty) && (n->ty->kind != TY_BOOL) && (l->kind == ND_CAST) &&
            opt_is_int(l->ty) && (l->ty->kind != TY_BOOL) && (l->lhs != NULL) &&
            opt_is_int(l->lhs->ty) && (n->ty->size <= l->ty->size) &&
            (n->ty->size <= l->lhs->ty->size)) {
            n->lhs = l->lhs;
        }
        return n;
    }
    case ND_NEG:
    case ND_BITNOT:
        n->lhs = opt_expr(c, n->lhs);
        if (opt_is_num(n->lhs) && opt_is_int(n->ty)) {
            const int64_t v = n->lhs->ival;
            return opt_num(c, n->ty,
                           ((n->kind == ND_NEG) ? (int64_t)(0u - (uint64_t)v) : ~v), n->line);
        }
        return n;
    case ND_LOGNOT: {
        n->lhs = opt_expr(c, n->lhs);
        sgcc_node_t *l = n->lhs;
        if (opt_is_num(l)) return opt_num(c, n->ty, (l->ival == 0), n->line);
        if ((l != NULL) && (l->lhs != NULL) && (l->rhs != NULL) &&
            ((l->kind == ND_EQ) || (l->kind == ND_NE) || (l->kind == ND_LT) ||
             (l->kind == ND_LE)) && opt_is_int(l->lhs->ty) && opt_is_int(l->rhs->ty)) {
            // 否定は逆の比較に（浮動小数点は NaN があるので触らない）
            sgcc_node_t *m = opt_copy(c, l);
            if (m == NULL) return n;
            if (l->kind == ND_EQ) {
                m->kind = ND_NE;
            } else if (l->kind == ND_NE) {
                m->kind = ND_EQ;
            } else {
                m->kind = ((l->kind == ND_LT) ? ND_LE : ND_LT);
                m->lhs = l->rhs;
                m->rhs = l->lhs;
            }
            return m;
        }
        return n;
    }
    case ND_DEREF: {
        n->lhs = opt_expr(c, n->lhs);
        sgcc_node_t *l = n->lhs;
        if ((l != NULL) && (l->kind == ND_ADDR) && (l->lhs != NULL) &&
            (l->lhs->ty == n->ty) && (n->ty != NULL)) return l->lhs;
        return n;
    }
    case ND_ADDR: {
        n->lhs = opt_expr(c, n->lhs);
        sgcc_node_t *l = n->lhs;
        if ((l != NULL) && (l->kind == ND_DEREF) && (l->lhs != NULL) &&
            (l->lhs->ty != NULL) && (l->lhs->ty->kind == TY_PTR) &&
            ((l->ty == NULL) || (l->ty->kind != TY_FUNC))) return l->lhs;
        return n;
    }
    case ND_MEMBER:
    case ND_CPART:
        n->lhs = opt_expr(c, n->lhs);
        return n;
    case ND_ASSIGN:
        n->rhs = opt_expr(c, n->rhs);
        n->lhs = opt_expr(c, n->lhs);
        // 狭い型へ書くなら、それより広い型への変換は要らない
        if ((n->rhs != NULL) && (n->rhs->kind == ND_CAST) && (n->rhs->lhs != NULL) &&
            opt_is_int(n->lhs->ty) && (n->lhs->ty->kind != TY_BOOL) &&
            opt_is_int(n->rhs->ty) && (n->rhs->ty->kind != TY_BOOL) &&
            opt_is_int(n->rhs->lhs->ty) && (n->lhs->kind != ND_MEMBER) &&
            (n->lhs->ty->size <= n->rhs->ty->size) &&
            (n->lhs->ty->size <= n->rhs->lhs->ty->size)) {
            n->rhs = n->rhs->lhs;
        }
        return n;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        n->lhs = opt_expr(c, n->lhs);
        n->rhs = opt_expr(c, n->rhs);
        return opt_binary(c, n);
    default:
        return n;
    }
}

// 値を使わない式。要らなければ NULL を返す
static sgcc_node_t *opt_void(opt_ctx_t *c, sgcc_node_t *n) {
    if (n == NULL) return NULL;
    if (n->kind == ND_STMT_EXPR) {
        opt_stmt_expr_ptr(c, n);
        sgcc_node_t *out = NULL;
        sgcc_node_t **tail = &out;
        for (sgcc_node_t *s = n->body; s != NULL;) {
            sgcc_node_t *nx = s->next;
            sgcc_node_t *r = opt_stmt(c, s);
            if (r != NULL) {
                r->next = NULL;
                *tail = r;
                tail = &r->next;
            }
            s = nx;
        }
        n->body = out;
        opt_forward_tmp(c, n);
        out = n->body;
        if (out == NULL) return NULL;
        n->ty = sgcc_ty_void(c->u);
        if ((out->next == NULL) && (out->kind == ND_EXPR_STMT)) return out->lhs;
        return n;
    }
    n = opt_expr(c, n);
    for (;;) {
        if ((n == NULL) || opt_pure(n)) return NULL;
        switch (n->kind) {
        case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
            if ((n->lhs == NULL) || (n->lhs->ty == NULL) ||
                sgcc_ty_is_float(n->lhs->ty)) return n;
            n = n->lhs;
            continue;
        case ND_ADD: case ND_SUB: case ND_MUL: case ND_BITAND: case ND_BITOR:
        case ND_BITXOR: case ND_SHL: case ND_SHR:
        case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
            if (opt_pure(n->rhs)) { n = n->lhs; continue; }
            if (opt_pure(n->lhs)) { n = n->rhs; continue; }
            return n;
        default:
            return n;
        }
    }
}

// ブロックの並び。戻れない文のあとで、ラベルの無い文は捨てる
static sgcc_node_t *opt_stmts(opt_ctx_t *c, sgcc_node_t *head) {
    sgcc_node_t *out = NULL;
    sgcc_node_t **tail = &out;
    bool dead = false;
    for (sgcc_node_t *s = head; s != NULL;) {
        sgcc_node_t *nx = s->next;
        if (dead && (!opt_has_label(s))) {
            s = nx;
            continue;
        }
        dead = false;
        sgcc_node_t *r = opt_stmt(c, s);
        if (r != NULL) {
            r->next = NULL;
            *tail = r;
            tail = &r->next;
            dead = ((r->kind == ND_RETURN) || (r->kind == ND_GOTO) ||
                    (r->kind == ND_BREAK) || (r->kind == ND_CONTINUE));
        }
        s = nx;
    }
    return out;
}

static sgcc_node_t *opt_body(opt_ctx_t *c, sgcc_node_t *s, int line) {
    sgcc_node_t *r = opt_stmt(c, s);
    return ((r != NULL) ? r : opt_new(c, ND_BLOCK, line));
}

static sgcc_node_t *opt_stmt(opt_ctx_t *c, sgcc_node_t *n) {
    if (n == NULL) return NULL;
    switch (n->kind) {
    case ND_EXPR_STMT: {
        sgcc_node_t *e = opt_void(c, n->lhs);
        if (e == NULL) return NULL;
        if (e->kind == ND_STMT_EXPR) {
            e->kind = ND_BLOCK;
            return e;
        }
        n->lhs = e;
        return n;
    }
    case ND_BLOCK:
        n->body = opt_stmts(c, n->body);
        return ((n->body != NULL) ? n : NULL);
    case ND_RETURN:
        n->lhs = opt_expr(c, n->lhs);
        return n;
    case ND_IF:
        n->cond = opt_expr(c, n->cond);
        n->then_br = opt_stmt(c, n->then_br);
        n->else_br = opt_stmt(c, n->else_br);
        if (opt_is_num(n->cond)) {
            sgcc_node_t *keep = ((n->cond->ival != 0) ? n->then_br : n->else_br);
            sgcc_node_t *drop = ((n->cond->ival != 0) ? n->else_br : n->then_br);
            if (!opt_has_label(drop)) return keep;
        }
        if (n->then_br == NULL) {
            if (n->else_br == NULL) {
                n->kind = ND_EXPR_STMT;
                n->lhs = n->cond;
                n->cond = NULL;
                n->ty = NULL;
                return opt_stmt(c, n);
            }
            n->then_br = opt_new(c, ND_BLOCK, n->line);
        }
        return n;
    case ND_WHILE:
        n->cond = opt_expr(c, n->cond);
        n->then_br = opt_body(c, n->then_br, n->line);
        if (opt_is_num(n->cond) && (n->cond->ival == 0) &&
            (!opt_has_label(n->then_br))) return NULL;
        return n;
    case ND_DO:
        n->then_br = opt_body(c, n->then_br, n->line);
        n->cond = opt_expr(c, n->cond);
        return n;
    case ND_FOR:
        n->init = opt_stmt(c, n->init);
        n->cond = opt_expr(c, n->cond);
        n->inc = opt_void(c, n->inc);
        n->then_br = opt_body(c, n->then_br, n->line);
        if (opt_is_num(n->cond) && (n->cond->ival != 0)) n->cond = NULL;
        return n;
    case ND_SWITCH:
        n->cond = opt_expr(c, n->cond);
        n->then_br = opt_body(c, n->then_br, n->line);
        return n;
    case ND_CASE:
    case ND_DEFAULT:
    case ND_LABEL:
        n->lhs = opt_body(c, n->lhs, n->line);
        return n;
    default:
        return n;
    }
}

// ---- 届かない関数・変数の除去 ----
#define OPT_HASH 256

typedef struct opt_ent {
    struct opt_ent *next;
    sgcc_obj_t *obj;
    bool live;
} opt_ent_t;

typedef struct {
    opt_ent_t *tab[OPT_HASH];
    opt_ent_t *ents;
    opt_ent_t **work;
    int nwork;
} opt_live_t;

static unsigned opt_hash(const char *s) {
    unsigned h = 5381u;
    while (*s != '\0') h = ((h * 33u) ^ (unsigned char)*s++);
    return (h % OPT_HASH);
}

static void opt_mark(opt_live_t *L, const char *name) {
    if (name == NULL) return;
    for (opt_ent_t *e = L->tab[opt_hash(name)]; e != NULL; e = e->next) {
        if (e->live || (strcmp(e->obj->name, name) != 0)) continue;
        e->live = true; // 宣言と定義が別の項目でも、同じ名前はみな残す
        L->work[L->nwork++] = e;
    }
}

static void opt_mark_asm(opt_live_t *L, const char *s) {
    char id[96];
    while (*s != '\0') {
        size_t k = 0;
        while ((*s != '\0') && ((*s == '_') || ((*s >= '0') && (*s <= '9')) ||
                                ((*s >= 'A') && (*s <= 'Z')) ||
                                ((*s >= 'a') && (*s <= 'z')))) {
            if (k < (sizeof(id) - 1)) id[k++] = *s;
            s++;
        }
        id[k] = '\0';
        if (k > 0) opt_mark(L, id);
        else s++;
    }
}

static void opt_mark_walk(opt_live_t *L, const sgcc_node_t *n) {
    if (n == NULL) return;
    if ((n->kind == ND_CALL) && (n->func_name != NULL)) opt_mark(L, n->func_name);
    if ((n->kind == ND_VAR) && (n->var != NULL) && (!n->var->is_local)) {
        opt_mark(L, n->var->name);
    }
    if (n->asm_text != NULL) opt_mark_asm(L, n->asm_text);
    opt_mark_walk(L, n->lhs);
    opt_mark_walk(L, n->rhs);
    opt_mark_walk(L, n->cond);
    opt_mark_walk(L, n->then_br);
    opt_mark_walk(L, n->else_br);
    opt_mark_walk(L, n->init);
    opt_mark_walk(L, n->inc);
    for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) opt_mark_walk(L, s);
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) opt_mark_walk(L, a);
}

static void opt_free_obj(sgcc_obj_t *g) {
    free(g->name);
    free(g->section);
    free(g->init_data);
    for (sgcc_greloc_t *r = g->init_relocs; r != NULL;) {
        sgcc_greloc_t *rn = r->next;
        free(r->sym_name);
        free(r);
        r = rn;
    }
    if (g->is_func) {
        for (sgcc_obj_t *l = g->locals; l != NULL;) {
            sgcc_obj_t *ln = l->next;
            free(l->name);
            free(l);
            l = ln;
        }
    }
    free(g);
}

// コード生成と起動コードが名前で引くもの
static bool opt_is_root_name(const char *nm) {
    static const char *const k_roots[] = {"main", "memcpy", "memset", "memmove",
                                          "errno", NULL};
    for (int i = 0; k_roots[i] != NULL; i++) {
        if (strcmp(nm, k_roots[i]) == 0) return true;
    }
    return (strncmp(nm, "__sgcc_start", 12) == 0);
}

static void opt_drop_dead(sgcc_unit_t *u, const sgcc_opts_t *opts) {
    int n = 0;
    for (const sgcc_obj_t *g = u->globals; g != NULL; g = g->next) n++;
    if (n == 0) return;
    opt_live_t L;
    memset(&L, 0, sizeof(L));
    L.ents = (opt_ent_t *)calloc((size_t)n, sizeof(*L.ents));
    L.work = (opt_ent_t **)calloc((size_t)n, sizeof(*L.work));
    if ((L.ents == NULL) || (L.work == NULL)) {
        free(L.ents); // 足りなければ消さないだけ（出力は正しい）
        free(L.work);
        return;
    }
    const bool keep_ext = (opts->emit_object || (opts->linker_script != NULL) ||
                           (u->reach_roots != NULL));
    bool has_main = false;
    int i = 0;
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next, i++) {
        opt_ent_t *e = &L.ents[i];
        e->obj = g;
        const unsigned h = opt_hash((g->name != NULL) ? g->name : "");
        e->next = L.tab[h];
        L.tab[h] = e;
        if (g->is_func && g->is_defined && (g->name != NULL) &&
            (strcmp(g->name, "main") == 0)) has_main = true;
    }
    for (i = 0; i < n; i++) {
        const sgcc_obj_t *g = L.ents[i].obj;
        if ((g->name == NULL) || L.ents[i].live) continue;
        const bool def = (g->is_func ? g->is_defined : (!g->is_extern));
        if (opt_is_root_name(g->name) || (g->section != NULL) || (!has_main && !keep_ext) ||
            (def && keep_ext && (!g->is_static) && (g->name[0] != '.') &&
             (u->reach_roots == NULL))) {
            opt_mark(&L, g->name);
        }
    }
    for (i = 0; i < u->n_reach_roots; i++) opt_mark(&L, u->reach_roots[i]);
    while (L.nwork > 0) {
        const sgcc_obj_t *g = L.work[--L.nwork]->obj;
        for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
            opt_mark(&L, r->sym_name);
        }
        if (g->is_func && g->is_defined) opt_mark_walk(&L, g->body);
    }
    sgcc_obj_t **pp = &u->globals;
    for (i = 0; i < n; i++) {
        sgcc_obj_t *g = L.ents[i].obj;
        if (L.ents[i].live || (g->name == NULL)) {
            pp = &g->next;
            continue;
        }
        *pp = g->next;
        opt_free_obj(g);
    }
    free(L.ents);
    free(L.work);
}

void sgcc_optimize(sgcc_unit_t *u, const sgcc_opts_t *opts) {
    if ((u == NULL) || (u->target == NULL) || (opts == NULL) || (opts->opt_level == 0)) return;
    opt_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.u = u;
    c.int_size = ((u->target->int_size > 0) ? u->target->int_size : 4);
    c.ptr_size = u->target->ptr_size;
    c.fold_mul = true;
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if ((!g->is_func) || (!g->is_defined) || (g->body == NULL)) continue;
        g->body = opt_body(&c, g->body, 0);
    }
    opt_drop_dead(u, opts);
}
