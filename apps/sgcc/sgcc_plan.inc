// sgcc_plan.inc — 局所変数を固定の番地に置くための下調べ（MIT License）
// 2026-12-19。sgcc_type.c の末尾から取り込む。Z80 と 6502 の -O1 / -Os が使う。
//   8 ビットの CPU は、スタックの上の変数を読むのに番地の計算が要り、大きく遅い。
//   自分へ戻ってこない関数は、同時に 2 つ動くことが無いので、変数を決まった番地に置ける。
//   呼び合わない関数どうしは同じ場所を使い回す（呼び出しの木に沿って重ねる）。
//   関数へのポインタ越しの呼び出しは「番地を取られた関数のどれか」、オブジェクト出力の
//   外の関数は「こちらの外へ見える関数も呼ぶかもしれない」と、広いほうに見る。

static int plan_index(const sgcc_plan_t *p, const char *name) {
    if (name == NULL) return -1;
    for (int i = 0; i < p->n; i++) {
        if (strcmp(p->f[i].fn->name, name) == 0) return i;
    }
    return -1;
}

sgcc_sfn_t *sgcc_plan_find(const sgcc_plan_t *p, const char *name) {
    const int i = ((p != NULL) ? plan_index(p, name) : -1);
    return ((i >= 0) ? &p->f[i] : NULL);
}

static void plan_set(const sgcc_plan_t *p, uint8_t *m, int i, int j) {
    m[((size_t)i * p->row) + ((size_t)j >> 3)] |= (uint8_t)(1u << (j & 7));
}
static bool plan_get(const sgcc_plan_t *p, const uint8_t *m, int i, int j) {
    return ((m[((size_t)i * p->row) + ((size_t)j >> 3)] >> (j & 7)) & 1u);
}

typedef struct {
    sgcc_plan_t *p;
    int me;         // いま見ている関数
    bool ptr_call;  // ポインタ越しに呼ぶ
    bool ext_call;  // 外の関数を呼ぶ
    bool asm_text;
} plan_walk_t;

static void plan_taken(sgcc_plan_t *p, const char *name) {
    const int i = plan_index(p, name);
    if (i >= 0) p->f[i].taken = true;
}

// 外の関数のうち、こちらの関数を呼び返さないと分かっているもの
static bool plan_leaf(const char *name) {
    static const char *const k_leaf[] = {
        "putchar", "puts", "putint", "printf", "strlen", "strcmp", "strcpy", "strncpy",
        "memcpy", "memset", "memcmp", "exit", "_exit", "abort",
    };
    if ((strncmp(name, "__sgcc_", 7) == 0) || (strncmp(name, "gfx_", 4) == 0)) return true;
    for (size_t i = 0; i < (sizeof(k_leaf) / sizeof(k_leaf[0])); i++) {
        if (strcmp(name, k_leaf[i]) == 0) return true;
    }
    return false;
}

static void plan_walk(plan_walk_t *w, const sgcc_node_t *n) {
    for (; n != NULL; n = n->next) {
        if (n->kind == ND_ASM) w->asm_text = true;
        if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_func) {
            plan_taken(w->p, n->var->name);
        }
        if ((n->kind == ND_CALL) && (n->func_name != NULL)) {
            const int j = plan_index(w->p, n->func_name);
            if (j >= 0) {
                plan_set(w->p, w->p->edge, w->me, j);
                // rec・old はまだ分からない（どちらもあとで abi になる）
                if (sgcc_plan_fast(&w->p->f[j], n)) w->p->f[j].fast = true;
                else w->p->f[j].abi = true;
            }
            // 補助の関数と組み込みは、こちらの関数を呼び返さない
            else if (!plan_leaf(n->func_name)) w->ext_call = true;
            if ((strcmp(n->func_name, "setjmp") == 0) ||
                (strcmp(n->func_name, "_setjmp") == 0)) w->p->has_setjmp = true;
            plan_walk(w, n->args);
            continue;
        }
        if (n->kind == ND_CALL) w->ptr_call = true;
        plan_walk(w, n->lhs);
        plan_walk(w, n->rhs);
        plan_walk(w, n->cond);
        plan_walk(w, n->then_br);
        plan_walk(w, n->else_br);
        plan_walk(w, n->init);
        plan_walk(w, n->inc);
        plan_walk(w, n->body);
        plan_walk(w, n->args);
    }
}

void sgcc_plan_free(sgcc_plan_t *p) {
    if (p == NULL) return;
    free(p->f);
    free(p->edge);
    free(p->path);
    free(p);
}

sgcc_plan_t *sgcc_plan_new(const sgcc_unit_t *u, const char *const *names, int n_names,
                           bool object_mode, const char *entry) {
    sgcc_plan_t *p = (sgcc_plan_t *)calloc(1, sizeof(*p));
    if (p == NULL) return NULL;
    p->f = (sgcc_sfn_t *)calloc((size_t)n_names + 1u, sizeof(*p->f));
    if (p->f == NULL) {
        sgcc_plan_free(p);
        return NULL;
    }
    for (sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        if ((!g->is_func) || (!g->is_defined)) continue;
        bool live = false;
        for (int i = 0; (i < n_names) && (!live); i++) live = (strcmp(names[i], g->name) == 0);
        if (live && (p->n < n_names)) p->f[p->n++].fn = g;
    }
    const int n = p->n;
    p->row = (((size_t)n + 8u) / 8u);
    p->edge = (uint8_t *)calloc(((size_t)n + 1u), p->row);
    p->path = (uint8_t *)calloc(((size_t)n + 1u), p->row);
    plan_walk_t *w = (plan_walk_t *)calloc((size_t)n + 1u, sizeof(*w));
    if ((p->edge == NULL) || (p->path == NULL) || (w == NULL)) {
        free(w);
        sgcc_plan_free(p);
        return NULL;
    }
    for (int i = 0; i < n; i++) {
        w[i].p = p;
        w[i].me = i;
        plan_walk(&w[i], p->f[i].fn->body);
        if (w[i].asm_text) p->has_asm = true;
    }
    for (const sgcc_obj_t *g = u->globals; g != NULL; g = g->next) {
        for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
            plan_taken(p, r->sym_name);
        }
    }
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            const bool open = (p->f[j].taken || (object_mode && (!p->f[j].fn->is_static)));
            if ((w[i].asm_text && (i != j)) || (w[i].ptr_call && open) ||
                (w[i].ext_call && object_mode && open)) plan_set(p, p->edge, i, j);
        }
    }
    memcpy(p->path, p->edge, ((size_t)n * p->row));
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < n; i++) {
            if (!plan_get(p, p->path, i, k)) continue;
            for (size_t b = 0; b < p->row; b++) {
                p->path[((size_t)i * p->row) + b] |= p->path[((size_t)k * p->row) + b];
            }
        }
    }
    for (int i = 0; i < n; i++) {
        sgcc_sfn_t *f = &p->f[i];
        sgcc_scan_t sc;
        sgcc_scan_locals(f->fn, &sc);
        f->rec = plan_get(p, p->path, i, i);
        f->old = (sc.has_asm || sc.jumps || (f->rec && p->has_setjmp));
        if (f->rec || f->old) f->fast = false;
        f->abi = (f->abi || f->taken || f->rec || f->old || p->has_asm ||
                  ((entry != NULL) && (strcmp(f->fn->name, entry) == 0)) ||
                  (object_mode && (!f->fn->is_static)));
    }
    for (int i = 0; i < n; i++) { // 元の生成器で出す関数は、積んで渡す口で呼ぶ
        if (!p->f[i].old) continue;
        for (int j = 0; j < n; j++) {
            if (plan_get(p, p->edge, i, j)) p->f[j].abi = true;
        }
    }
    free(w);
    return p;
}

// 大きさ（size）が決まったあとで置き場所（base）を決め、全体の大きさを返す
int sgcc_plan_layout(sgcc_plan_t *p) {
    const int n = p->n;
    int total = 0;
    // 互いに呼び合う関数の組は、並べて 1 つのかたまりにする
    for (int i = 0; i < n; i++) {
        p->f[i].comp = i;
        p->f[i].base = 0;
        for (int j = 0; j < i; j++) {
            if (plan_get(p, p->path, i, j) && plan_get(p, p->path, j, i)) {
                p->f[i].comp = p->f[j].comp;
                break;
            }
        }
    }
    for (bool again = true; again;) { // base はかたまりの始まり（頭の関数が持つ）
        again = false;
        for (int i = 0; i < n; i++) {
            int end = p->f[p->f[i].comp].base;
            for (int k = 0; k < n; k++) {
                if (p->f[k].comp == p->f[i].comp) end += p->f[k].size;
            }
            for (int j = 0; j < n; j++) {
                sgcc_sfn_t *t = &p->f[p->f[j].comp];
                if ((!plan_get(p, p->edge, i, j)) || (p->f[j].comp == p->f[i].comp)) continue;
                if (t->base < end) {
                    t->base = end;
                    again = true;
                }
            }
        }
    }
    for (int i = (n - 1); i >= 0; i--) { // 頭（番号がいちばん若い）は最後
        int at = p->f[p->f[i].comp].base;
        for (int k = 0; k < i; k++) {
            if (p->f[k].comp == p->f[i].comp) at += p->f[k].size;
        }
        p->f[i].base = at;
        if ((at + p->f[i].size) > total) total = (at + p->f[i].size);
    }
    return total;
}

// ---- 式の見分け（Z80・6502 で共用）----
bool sgcc_is_int(const sgcc_type_t *t) { // 4 バイト以下の整数・ポインタ
    if (t == NULL) return false;
    switch (t->kind) {
    case TY_VOID: case TY_STRUCT: case TY_UNION: case TY_ARRAY: case TY_FUNC:
    case TY_LLONG: case TY_FLOAT: case TY_DOUBLE: case TY_COMPLEX:
        return false;
    default:
        return ((t->size > 0) && (t->size <= 4));
    }
}

bool sgcc_is_uns(const sgcc_type_t *t) {
    return ((t != NULL) && ((t->kind == TY_PTR) || (t->kind == TY_ARRAY) ||
                            (t->kind == TY_FUNC) || (t->kind == TY_BOOL) || t->is_unsigned));
}

bool sgcc_is_num(const sgcc_node_t *n) { return ((n->kind == ND_NUM) && sgcc_is_int(n->ty)); }

// 下の size バイトだけが要るときに、変換を外す
const sgcc_node_t *sgcc_narrow(const sgcc_node_t *n, int size) {
    while ((n->kind == ND_CAST) && sgcc_is_int(n->ty) && sgcc_is_int(n->lhs->ty) &&
           (n->ty->kind != TY_BOOL) && (n->ty->size >= size) && (n->lhs->ty->size >= size)) {
        n = n->lhs;
    }
    return n;
}

bool sgcc_same(const sgcc_node_t *a, const sgcc_node_t *b) { // 副作用の無い、同じ式
    if ((a == NULL) || (b == NULL) || (a->kind != b->kind)) return false;
    switch (a->kind) {
    case ND_NUM: return (a->ival == b->ival);
    case ND_VAR: return (a->var == b->var);
    case ND_MEMBER: return ((a->member == b->member) && sgcc_same(a->lhs, b->lhs));
    case ND_DEREF: case ND_ADDR: return sgcc_same(a->lhs, b->lhs);
    case ND_CAST:
        return ((a->ty != NULL) && (b->ty != NULL) && (a->ty->size == b->ty->size) &&
                (a->ty->kind == b->ty->kind) &&
                (a->ty->is_unsigned == b->ty->is_unsigned) && sgcc_same(a->lhs, b->lhs));
    case ND_ADD: case ND_SUB: case ND_SHL: case ND_MUL:
        return (sgcc_same(a->lhs, b->lhs) && sgcc_same(a->rhs, b->rhs));
    default: return false;
    }
}

bool sgcc_has_call(const sgcc_node_t *n) { // 呼び出しを含むか
    if (n == NULL) return false;
    if (n->kind == ND_CALL) return true;
    if (n->kind == ND_STMT_EXPR) return true; // 中までは見ない
    return (sgcc_has_call(n->lhs) || sgcc_has_call(n->rhs) || sgcc_has_call(n->cond) ||
            sgcc_has_call(n->then_br) || sgcc_has_call(n->else_br));
}

// 値がいつも 0..255 か（下の 1 バイトだけ計算して 0 で広げてよい）
bool sgcc_fits8(const sgcc_node_t *n) {
    if (!sgcc_is_int(n->ty)) return false;
    if ((n->ty->size == 1) && sgcc_is_uns(n->ty)) return true;
    switch (n->kind) {
    case ND_NUM:
        return ((n->ival >= 0) && (n->ival <= 255));
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_LOGAND: case ND_LOGOR:
    case ND_LOGNOT:
        return true;
    case ND_CAST:
        return (sgcc_is_int(n->lhs->ty) && (n->ty->size > 1) && sgcc_fits8(n->lhs));
    case ND_BITAND:
        return (sgcc_fits8(n->lhs) || sgcc_fits8(n->rhs));
    case ND_BITOR: case ND_BITXOR:
        return (sgcc_fits8(n->lhs) && sgcc_fits8(n->rhs));
    case ND_SHR:
        return ((n->ty->size > 1) && sgcc_fits8(n->lhs));
    case ND_DIV:
        return ((n->ty->size > 1) && sgcc_fits8(n->lhs) && sgcc_fits8(n->rhs));
    case ND_MOD:
        return ((n->ty->size > 1) && (sgcc_is_uns(n->ty) || sgcc_fits8(n->lhs)) &&
                sgcc_fits8(n->rhs));
    case ND_COND:
        return (sgcc_fits8(n->then_br) && sgcc_fits8(n->else_br));
    case ND_COMMA:
        return sgcc_fits8(n->rhs);
    default:
        return false;
    }
}

int sgcc_nparams(const sgcc_obj_t *fn) {
    int n = 0;
    for (const sgcc_obj_t *p = fn->params; p != NULL; p = p->next) n++;
    return n;
}

// この呼び出しは、引数を相手の置き場へ直に入れる形にできるか
bool sgcc_plan_fast(const sgcc_sfn_t *f, const sgcc_node_t *call) {
    if ((f == NULL) || f->rec || f->old) return false;
    if ((f->fn->ty != NULL) && f->fn->ty->is_variadic) return false;
    int n = ((sgcc_is_int(call->ty) || (call->ty == NULL) || (call->ty->kind == TY_VOID))
                 ? 0 : 1); // 戻り値の置き場の番地
    for (const sgcc_node_t *a = call->args; a != NULL; a = a->next) n++;
    return (n == sgcc_nparams(f->fn));
}
