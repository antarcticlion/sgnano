// sgcc_lower.inc — M33 以外のターゲットのための下ごしらえ（MIT License）
// 2026-12-18。sgcc_type.c の末尾から取り込む。どの -O の段でも通る。
//   1. ビットフィールドの読み書きを、バイト単位のシフトとマスクに直す。
//      前はふつうのメンバーとして読み書きしていて、幅が効かず、構造体の外まで触った。
//      バイト単位なので、エンディアンに依らず、初期値の置き方（下のビットから）と合う。
//   2. long long の switch を、比べた番号（int）の switch に直す。
//   M33 は生成器が自分で扱うので通さない。

typedef struct {
    sgcc_unit_t *u;
    sgcc_obj_t *fn;
    sgcc_diag_t *diag;
    sgcc_type_t *uc; // unsigned char
} low_ctx_t;

static sgcc_node_t *low_node(low_ctx_t *c, sgcc_node_kind_t k, int line) {
    sgcc_node_t *n = (sgcc_node_t *)calloc(1, sizeof(*n));
    if (n == NULL) {
        sgcc_error(c->diag, NULL, line, "out of memory");
        return NULL;
    }
    n->kind = k;
    n->line = line;
    n->alloc_next = c->u->all_nodes;
    c->u->all_nodes = n;
    return n;
}

static sgcc_node_t *low_bin(low_ctx_t *c, sgcc_node_kind_t k, sgcc_type_t *ty,
                            sgcc_node_t *l, sgcc_node_t *r, int line) {
    sgcc_node_t *n = low_node(c, k, line);
    if (n == NULL) return NULL;
    n->ty = ty;
    n->lhs = l;
    n->rhs = r;
    return n;
}

static sgcc_node_t *low_num(low_ctx_t *c, sgcc_type_t *ty, int64_t v, int line) {
    sgcc_node_t *n = low_node(c, ND_NUM, line);
    if (n == NULL) return NULL;
    n->ty = ty;
    n->ival = v;
    return n;
}

static sgcc_node_t *low_cast(low_ctx_t *c, sgcc_type_t *ty, sgcc_node_t *x) {
    return low_bin(c, ND_CAST, ty, x, NULL, ((x != NULL) ? x->line : 0));
}

// 文字列の写し（strdup は C11 の範囲に無い）
static char *low_dup(const char *s) {
    const size_t n = (strlen(s) + 1u);
    char *p = (char *)malloc(n);
    if (p != NULL) memcpy(p, s, n);
    return p;
}

static sgcc_obj_t *low_tmp(low_ctx_t *c, sgcc_type_t *ty) {
    sgcc_obj_t *o = (sgcc_obj_t *)calloc(1, sizeof(*o));
    char nm[32];
    if (o == NULL) return NULL;
    snprintf(nm, sizeof(nm), ".Ltmp_low%d", c->u->str_id++);
    o->name = low_dup(nm);
    o->ty = ty;
    o->is_local = true;
    o->next = c->fn->locals;
    c->fn->locals = o;
    return o;
}

static sgcc_node_t *low_var(low_ctx_t *c, sgcc_obj_t *v, int line) {
    sgcc_node_t *n = low_node(c, ND_VAR, line);
    if (n == NULL) return NULL;
    n->var = v;
    n->ty = ((v != NULL) ? v->ty : NULL);
    return n;
}

static sgcc_node_t *low_stmt(low_ctx_t *c, sgcc_node_t *e) {
    return low_bin(c, ND_EXPR_STMT, NULL, e, NULL, ((e != NULL) ? e->line : 0));
}

// p[k]（p は unsigned char * の一時変数）
static sgcc_node_t *low_byte(low_ctx_t *c, sgcc_obj_t *p, int k, int line) {
    sgcc_node_t *a = low_var(c, p, line);
    if (k != 0) {
        a = low_bin(c, ND_ADD, p->ty, a,
                    low_num(c, sgcc_ty_int(c->u, false), k, line), line);
    }
    return low_bin(c, ND_DEREF, c->uc, a, NULL, line);
}

// v（型 ut、下の w ビットが値）を、フィールドの符号に合わせて広げる
static sgcc_node_t *low_extend(low_ctx_t *c, sgcc_node_t *v, sgcc_type_t *ut,
                               const sgcc_member_t *m, sgcc_type_t *rt, int line) {
    const int w = m->bit_width;
    if ((!m->ty->is_unsigned) && (m->ty->kind != TY_BOOL) && (w < (ut->size * 8))) {
        // (x ^ s) - s。s は符号のビット
        const int64_t s = ((int64_t)1 << (w - 1));
        v = low_bin(c, ND_SUB, ut,
                    low_bin(c, ND_BITXOR, ut, v, low_num(c, ut, s, line), line),
                    low_num(c, ut, s, line), line);
    }
    return low_cast(c, rt, v);
}

static bool low_is_bf(const sgcc_node_t *n) {
    return ((n != NULL) && (n->kind == ND_MEMBER) && (n->member != NULL) &&
            (n->member->bit_width > 0));
}

// フィールドを含む計算の型。int に入れば unsigned int、入らなければ unsigned long
static sgcc_type_t *low_work_type(low_ctx_t *c, const sgcc_member_t *m, int line) {
    if (m->bit_width > 32) {
        sgcc_error(c->diag, NULL, line, "bit-field wider than 32 bits is not supported yet");
    }
    if (m->bit_width <= (c->u->target->int_size * 8)) return sgcc_ty_int(c->u, true);
    return sgcc_ty_long(c->u, true);
}

// p = (unsigned char *)&構造体 + フィールドの頭のバイト
static sgcc_node_t *low_set_ptr(low_ctx_t *c, sgcc_obj_t *p, const sgcc_node_t *mem) {
    const int line = mem->line;
    sgcc_node_t *a = low_bin(c, ND_ADDR, sgcc_ty_ptr(c->u, mem->lhs->ty), mem->lhs,
                             NULL, line);
    a = low_cast(c, p->ty, a);
    if (mem->member->offset != 0) {
        a = low_bin(c, ND_ADD, p->ty, a,
                    low_num(c, sgcc_ty_int(c->u, false), mem->member->offset, line), line);
    }
    return low_stmt(c, low_bin(c, ND_ASSIGN, p->ty, low_var(c, p, line), a, line));
}

static sgcc_node_t *low_bf_read(low_ctx_t *c, sgcc_node_t *n) {
    const sgcc_member_t *m = n->member;
    const int line = n->line, w = m->bit_width, bo = m->bit_offset;
    sgcc_type_t *ut = low_work_type(c, m, line);
    sgcc_obj_t *p = low_tmp(c, sgcc_ty_ptr(c->u, c->uc));
    if ((p == NULL) || c->diag->has_error) return n;
    sgcc_node_t *st = low_set_ptr(c, p, n);
    sgcc_node_t *v = NULL;
    const int bytes = ((bo + w + 7) / 8);
    for (int k = 0; k < bytes; k++) {
        sgcc_node_t *b = low_cast(c, ut, low_byte(c, p, k, line));
        const int sh = ((k * 8) - bo);
        if (sh != 0) {
            b = low_bin(c, ((sh > 0) ? ND_SHL : ND_SHR), ut, b,
                        low_num(c, sgcc_ty_int(c->u, false), ((sh > 0) ? sh : -sh), line),
                        line);
        }
        v = ((v == NULL) ? b : low_bin(c, ND_BITOR, ut, v, b, line));
    }
    if (w < 32) {
        v = low_bin(c, ND_BITAND, ut, v,
                    low_num(c, ut, (((int64_t)1 << w) - 1), line), line);
    }
    sgcc_node_t *se = low_node(c, ND_STMT_EXPR, line);
    if ((se == NULL) || (st == NULL)) return n;
    st->next = low_stmt(c, low_extend(c, v, ut, m, n->ty, line));
    se->body = st;
    se->ty = n->ty;
    return se;
}

static sgcc_node_t *low_bf_write(low_ctx_t *c, sgcc_node_t *n, bool need_value) {
    const sgcc_node_t *mem = n->lhs;
    const sgcc_member_t *m = mem->member;
    const int line = n->line, w = m->bit_width, bo = m->bit_offset;
    sgcc_type_t *ut = low_work_type(c, m, line);
    sgcc_obj_t *p = low_tmp(c, sgcc_ty_ptr(c->u, c->uc));
    sgcc_obj_t *t = low_tmp(c, ut);
    if ((p == NULL) || (t == NULL) || c->diag->has_error) return n;
    // 右辺を先に（ほかの代入と同じ順）
    sgcc_node_t *rv = n->rhs;
    if (m->ty->kind == TY_BOOL) rv = low_cast(c, m->ty, rv);
    sgcc_node_t *first = low_stmt(c, low_bin(c, ND_ASSIGN, ut, low_var(c, t, line),
                                             low_cast(c, ut, rv), line));
    sgcc_node_t *tail = low_set_ptr(c, p, mem);
    if ((first == NULL) || (tail == NULL)) return n;
    first->next = tail;
    const uint64_t field = ((((uint64_t)1 << w) - 1u) << bo);
    const int bytes = ((bo + w + 7) / 8);
    for (int k = 0; k < bytes; k++) {
        const int mask = (int)((field >> (k * 8)) & 0xFFu);
        const int sh = ((k * 8) - bo);
        sgcc_node_t *v = low_var(c, t, line);
        if (sh != 0) {
            v = low_bin(c, ((sh > 0) ? ND_SHR : ND_SHL), ut, v,
                        low_num(c, sgcc_ty_int(c->u, false), ((sh > 0) ? sh : -sh), line),
                        line);
        }
        sgcc_type_t *ui = sgcc_ty_int(c->u, true);
        if (mask != 0xFF) {
            v = low_bin(c, ND_BITAND, ui, low_cast(c, ui, v), low_num(c, ui, mask, line),
                        line);
            sgcc_node_t *old = low_bin(c, ND_BITAND, ui,
                                       low_cast(c, ui, low_byte(c, p, k, line)),
                                       low_num(c, ui, (0xFF & ~mask), line), line);
            v = low_bin(c, ND_BITOR, ui, old, v, line);
        }
        sgcc_node_t *s = low_stmt(c, low_bin(c, ND_ASSIGN, c->uc, low_byte(c, p, k, line),
                                             v, line));
        if (s == NULL) return n;
        tail->next = s;
        tail = s;
    }
    if (need_value) {
        // 代入の値は、書いたフィールドの値（C99 6.5.16）
        sgcc_node_t *v = low_var(c, t, line);
        if (w < 32) {
            v = low_bin(c, ND_BITAND, ut, v,
                        low_num(c, ut, (((int64_t)1 << w) - 1), line), line);
        }
        tail->next = low_stmt(c, low_extend(c, v, ut, m, mem->ty, line));
    }
    sgcc_node_t *se = low_node(c, ND_STMT_EXPR, line);
    if (se == NULL) return n;
    se->body = first;
    se->ty = (need_value ? mem->ty : sgcc_ty_void(c->u));
    return se;
}

// long long の switch: t = 条件; switch ((t == c1) ? 1 : (t == c2) ? 2 : 0)
static void low_switch(low_ctx_t *c, sgcc_node_t *n) {
    sgcc_type_t *it = sgcc_ty_int(c->u, false);
    sgcc_type_t *ty = n->cond->ty;
    sgcc_obj_t *t = low_tmp(c, ty);
    if (t == NULL) return;
    sgcc_node_t *chain = low_num(c, it, 0, n->line);
    int i = 0;
    for (sgcc_node_t *cs = n->case_next; cs != NULL; cs = cs->case_next) {
        sgcc_node_t *q = low_node(c, ND_COND, n->line);
        if (q == NULL) return;
        i++;
        q->ty = it;
        q->cond = low_bin(c, ND_EQ, it, low_var(c, t, n->line),
                          low_num(c, ty, cs->ival, n->line), n->line);
        q->then_br = low_num(c, it, i, n->line);
        q->else_br = chain;
        chain = q;
        cs->ival = i;
    }
    sgcc_node_t *set = low_bin(c, ND_ASSIGN, ty, low_var(c, t, n->line), n->cond, n->line);
    n->cond = low_bin(c, ND_COMMA, it, set, chain, n->line);
}

static sgcc_node_t *low_walk(low_ctx_t *c, sgcc_node_t *n, bool need_value);

static sgcc_node_t *low_list(low_ctx_t *c, sgcc_node_t *head) {
    sgcc_node_t *out = NULL;
    sgcc_node_t **tail = &out;
    for (sgcc_node_t *a = head; a != NULL;) {
        sgcc_node_t *nx = a->next;
        sgcc_node_t *r = low_walk(c, a, true);
        r->next = NULL;
        *tail = r;
        tail = &r->next;
        a = nx;
    }
    return out;
}

static sgcc_node_t *low_walk(low_ctx_t *c, sgcc_node_t *n, bool need_value) {
    if ((n == NULL) || c->diag->has_error) return n;
    if ((n->kind == ND_ASSIGN) && low_is_bf(n->lhs)) {
        n->rhs = low_walk(c, n->rhs, true);
        n->lhs->lhs = low_walk(c, n->lhs->lhs, true);
        return low_bf_write(c, n, need_value);
    }
    if (n->kind == ND_EXPR_STMT) {
        n->lhs = low_walk(c, n->lhs, false);
        return n;
    }
    // 値を使わない後置の ++ は (代入) - 1。代入だけにする
    if ((!need_value) && ((n->kind == ND_SUB) || (n->kind == ND_ADD)) &&
        (n->lhs != NULL) && (n->lhs->kind == ND_ASSIGN) && low_is_bf(n->lhs->lhs)) {
        return low_walk(c, n->lhs, false);
    }
    const bool last = (n->kind == ND_STMT_EXPR);
    n->lhs = low_walk(c, n->lhs, true);
    n->rhs = low_walk(c, n->rhs, true);
    n->cond = low_walk(c, n->cond, true);
    n->then_br = low_walk(c, n->then_br, true);
    n->else_br = low_walk(c, n->else_br, true);
    n->init = low_walk(c, n->init, true);
    n->inc = low_walk(c, n->inc, true);
    if (last) {
        for (sgcc_node_t *s = n->body; s != NULL; s = s->next) {
            // 最後の文は値になるので、代入でも値を残す
            if ((s->next == NULL) && (s->kind == ND_EXPR_STMT)) {
                s->lhs = low_walk(c, s->lhs, true);
            } else {
                (void)low_walk(c, s, false);
            }
        }
    } else {
        n->body = low_list(c, n->body);
    }
    n->args = low_list(c, n->args);
    if ((n->kind == ND_SWITCH) && (n->cond != NULL) && (n->cond->ty != NULL) &&
        (n->cond->ty->kind == TY_LLONG)) low_switch(c, n);
    if (low_is_bf(n)) return low_bf_read(c, n);
    return n;
}

void sgcc_lower(sgcc_unit_t *u, sgcc_diag_t *diag) {
    if ((u == NULL) || (u->target == NULL) || (u->target->name == NULL) ||
        (strcmp(u->target->name, "m33-sgx") == 0) || diag->has_error) return;
    low_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.u = u;
    c.diag = diag;
    c.uc = sgcc_ty_char(u, true);
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if ((!g->is_func) || (!g->is_defined) || (g->body == NULL)) continue;
        c.fn = g;
        sgcc_add_type(u, g->body);
        g->body = low_walk(&c, g->body, true);
    }
}
