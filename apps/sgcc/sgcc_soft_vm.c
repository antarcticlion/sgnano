/* sgcc_soft_vm.c — Z80/6502 向けの小型スタック型バイトコードへのコンパイル
 * 2026-12-16 (MIT License)
 * sgcc_soft.c の末尾から include される。実行時ソースの関数を 1 バイト命令列へ下ろし、
 * 各 CPU のバックエンドがコンパイル時にネイティブ命令へ展開する（実行時解釈器は使わない）。
 * Z80 は target_z80_vm.inc が展開する。6502 は未対応（通常の C としてコンパイル中）。
 */
#include "sgcc_vm_ops.h"

typedef struct {
    uint32_t off;
    char *sym;
    int32_t addend;
} vm_fix_t;

typedef struct {
    const sgcc_obj_t *fn;
    char *name;
    char *sym;
    uint32_t desc_off;
    uint32_t code_off;
    uint32_t code_size;
    uint32_t frame_off;
    uint32_t frame_size;
    int ret_size;
    unsigned char *params;
    int nparams;
    int variadic;
} vm_fn_t;

typedef struct sgcc_vm_impl {
    sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    unsigned char *code;
    uint32_t len, cap;
    vm_fix_t *fix;
    int nfix, capfix;
    vm_fn_t *fns;
    int nfns, capfns;
    uint32_t bss_size;
} vm_impl_t;

typedef struct {
    vm_impl_t *vm;
    const sgcc_obj_t *fn;
    const sgcc_type_t *ret_ty;
    int labels[512];
    int nlabels;
    struct { uint32_t off; int label; } patches[2048];
    int npatch;
    int brk[16], cont[16];
    int loop_depth;
    int bad;
} vm_c_t;

static bool vm_ty_is_mem_t(const sgcc_type_t *t) {
    return t && (t->kind == TY_LLONG || t->kind == TY_FLOAT ||
                 t->kind == TY_DOUBLE || t->kind == TY_COMPLEX);
}
static bool vm_ty_is_agg_t(const sgcc_type_t *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_UNION ||
                 t->kind == TY_ARRAY || t->kind == TY_FUNC ||
                 vm_ty_is_mem_t(t));
}
static int vm_val_size_t(const sgcc_type_t *t) {
    if (!t) return 2;
    if (vm_ty_is_agg_t(t)) return 2;
    if (t->size <= 1) return 1;
    if (t->size <= 2) return 2;
    if (t->size <= 4) return 4;
    return 2;
}
static bool vm_ty_unsigned_t(const sgcc_type_t *t) {
    if (!t) return false;
    if (vm_ty_is_agg_t(t)) return true;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC ||
        t->kind == TY_BOOL)
        return true;
    return t->is_unsigned;
}
static bool vm_is_ptr_val(const sgcc_type_t *t) {
    return t && (t->kind == TY_PTR || t->kind == TY_ARRAY ||
                 t->kind == TY_FUNC || vm_ty_is_agg_t(t));
}
static bool vm_is_copy_ty(const sgcc_type_t *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_UNION ||
                 t->kind == TY_ARRAY || vm_ty_is_mem_t(t));
}

static void vm_diag(vm_c_t *c, int line, const char *msg) {
    if (!c->bad)
        sgcc_error(c->vm->diag, NULL, line, "Z80/6502 VM: %s", msg);
    c->bad = 1;
}
static void vm_b8(vm_impl_t *v, unsigned x) {
    if (v->len >= v->cap) {
        uint32_t nc = v->cap ? v->cap * 2 : 1024;
        while (nc < v->len + 1) nc *= 2;
        unsigned char *nd = (unsigned char *)realloc(v->code, nc);
        if (!nd) return;
        v->code = nd; v->cap = nc;
    }
    v->code[v->len++] = (unsigned char)x;
}
static void vm_b16(vm_impl_t *v, unsigned x) {
    vm_b8(v, x & 0xFFu); vm_b8(v, (x >> 8) & 0xFFu);
}
static void vm_b32(vm_impl_t *v, uint32_t x) {
    vm_b16(v, x & 0xFFFFu); vm_b16(v, (x >> 16) & 0xFFFFu);
}
static void vm_put16(vm_impl_t *v, uint32_t off, unsigned x) {
    if (off + 1 < v->len) {
        v->code[off] = (unsigned char)(x & 0xFFu);
        v->code[off + 1] = (unsigned char)((x >> 8) & 0xFFu);
    }
}
static char *vm_dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static void vm_add_fix(vm_impl_t *v, uint32_t off, const char *sym, int32_t add) {
    if (v->nfix >= v->capfix) {
        int nc = v->capfix ? v->capfix * 2 : 64;
        vm_fix_t *nf = (vm_fix_t *)realloc(v->fix, (size_t)nc * sizeof(vm_fix_t));
        if (!nf) return;
        v->fix = nf; v->capfix = nc;
    }
    v->fix[v->nfix].off = off;
    v->fix[v->nfix].sym = vm_dup(sym);
    v->fix[v->nfix].addend = add;
    v->nfix++;
}
static void vm_emit_sym16(vm_impl_t *v, const char *sym, int32_t add) {
    uint32_t off = v->len;
    vm_b16(v, 0);
    vm_add_fix(v, off, sym, add);
}
static vm_fn_t *vm_find_fn(vm_impl_t *v, const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < v->nfns; i++)
        if (strcmp(v->fns[i].name, name) == 0) return &v->fns[i];
    return NULL;
}
static int vm_label(vm_c_t *c) {
    if (c->nlabels >= 512) { vm_diag(c, 0, "too many labels"); return 0; }
    int id = c->nlabels++;
    c->labels[id] = -1;
    return id;
}
static void vm_define(vm_c_t *c, int id) {
    if (id >= 0 && id < c->nlabels) c->labels[id] = (int)c->vm->len;
}
static void vm_jump(vm_c_t *c, int op, int label) {
    vm_b8(c->vm, (unsigned)op);
    uint32_t off = c->vm->len;
    vm_b16(c->vm, 0);
    if (c->npatch >= 2048) { vm_diag(c, 0, "too many jumps"); return; }
    c->patches[c->npatch].off = off;
    c->patches[c->npatch].label = label;
    c->npatch++;
}
static void vm_patch_jumps(vm_c_t *c) {
    for (int i = 0; i < c->npatch; i++) {
        int id = c->patches[i].label;
        int to = (id >= 0 && id < c->nlabels) ? c->labels[id] : -1;
        if (to < 0) { vm_diag(c, 0, "unresolved label"); continue; }
        int rel = to - (int)(c->patches[i].off + 2);
        vm_put16(c->vm, c->patches[i].off, (unsigned)(uint16_t)(int16_t)rel);
    }
    c->npatch = 0;
}

static uint32_t vm_norm_host(uint32_t v, const sgcc_type_t *t) {
    if (!t) return v;
    if (t->kind == TY_BOOL) return v ? 1u : 0u;
    if (vm_is_ptr_val(t)) return v & 0xFFFFu;
    int sz = vm_val_size_t(t);
    if (sz == 1) {
        v &= 0xFFu;
        if (!vm_ty_unsigned_t(t) && (v & 0x80u)) v |= 0xFFFFFF00u;
        return v;
    }
    if (sz == 2) {
        v &= 0xFFFFu;
        if (!vm_ty_unsigned_t(t) && (v & 0x8000u)) v |= 0xFFFF0000u;
        return v;
    }
    return v;
}
static void vm_push_const(vm_c_t *c, uint32_t v) {
    vm_impl_t *b = c->vm;
    if (v == 0u) { vm_b8(b, VM_OP_PUSH0); return; }
    if (v == 1u) { vm_b8(b, VM_OP_PUSH1); return; }
    if (v >= 0xFFFFFF80u) { vm_b8(b, VM_OP_IMM8S); vm_b8(b, v & 0xFFu); return; }
    if (v <= 0xFFu) { vm_b8(b, VM_OP_IMM8U); vm_b8(b, v & 0xFFu); return; }
    if (v >= 0xFFFF8000u) { vm_b8(b, VM_OP_IMM16S); vm_b16(b, v & 0xFFFFu); return; }
    if (v <= 0xFFFFu) { vm_b8(b, VM_OP_IMM16U); vm_b16(b, v); return; }
    vm_b8(b, VM_OP_IMM32); vm_b32(b, v);
}
static void vm_norm_type(vm_c_t *c, const sgcc_type_t *t) {
    if (!t || t->kind == TY_VOID) return;
    vm_impl_t *b = c->vm;
    if (t->kind == TY_BOOL) { vm_b8(b, VM_OP_BOOL); return; }
    if (vm_is_ptr_val(t)) { vm_b8(b, VM_OP_ZEXT16); return; }
    int sz = vm_val_size_t(t);
    if (sz == 1)
        vm_b8(b, vm_ty_unsigned_t(t) ? VM_OP_ZEXT8 : VM_OP_SEXT8);
    else if (sz == 2)
        vm_b8(b, vm_ty_unsigned_t(t) ? VM_OP_ZEXT16 : VM_OP_SEXT16);
}
static bool vm_conv_identity(const sgcc_type_t *from, const sgcc_type_t *to) {
    if (!from || !to || to->kind == TY_VOID) return true;
    bool pf = vm_is_ptr_val(from), pt = vm_is_ptr_val(to);
    if (pf && pt) return true;
    if (to->kind == TY_BOOL) return from->kind == TY_BOOL;
    if (pf && !pt) {
        if (to->size >= 4) return true;
        if (to->size == 2) return vm_ty_unsigned_t(to);
        return false;
    }
    if (!pf && pt) {
        return vm_ty_unsigned_t(from) && from->size <= 2;
    }
    if (from->kind == TY_BOOL) return true;
    int fs = vm_val_size_t(from), ts = vm_val_size_t(to);
    bool fu = vm_ty_unsigned_t(from), tu = vm_ty_unsigned_t(to);
    if (ts >= 4) return true;
    if (tu) {
        if (ts == 2) return fu && fs <= 2;
        return fu && fs <= 1;
    } else {
        if (ts == 2) {
            if (!fu && fs <= 2) return true;
            if (fu && fs < 2) return true;
            return false;
        }
        return (!fu && fs <= 1);
    }
}
static void vm_conv(vm_c_t *c, const sgcc_type_t *from, const sgcc_type_t *to) {
    if (!to || to->kind == TY_VOID) return;
    if (vm_conv_identity(from, to)) return;
    vm_norm_type(c, to);
}
static const sgcc_type_t *vm_common_ct(bool is_u, int width) {
    static const sgcc_type_t ti16 = { .kind = TY_INT, .size = 2, .align = 2 };
    static const sgcc_type_t tu16 = { .kind = TY_INT, .size = 2, .align = 2, .is_unsigned = true };
    static const sgcc_type_t ti32 = { .kind = TY_LONG, .size = 4, .align = 2 };
    static const sgcc_type_t tu32 = { .kind = TY_LONG, .size = 4, .align = 2, .is_unsigned = true };
    if (width >= 4) return is_u ? &tu32 : &ti32;
    return is_u ? &tu16 : &ti16;
}
static int vm_load_op(const sgcc_type_t *t) {
    int sz = vm_val_size_t(t);
    bool u = vm_ty_unsigned_t(t);
    if (sz == 1) return u ? VM_OP_LOAD8U : VM_OP_LOAD8S;
    if (sz == 2) return u ? VM_OP_LOAD16U : VM_OP_LOAD16S;
    return VM_OP_LOAD32;
}
static int vm_lload_op(const sgcc_type_t *t) {
    int sz = vm_val_size_t(t);
    bool u = vm_ty_unsigned_t(t);
    if (sz == 1) return u ? VM_OP_LLOAD8U : VM_OP_LLOAD8S;
    if (sz == 2) return u ? VM_OP_LLOAD16U : VM_OP_LLOAD16S;
    return VM_OP_LLOAD32;
}
static int vm_store_op(const sgcc_type_t *t) {
    int sz = vm_val_size_t(t);
    if (sz == 1) return VM_OP_STORE8;
    if (sz == 2) return VM_OP_STORE16;
    return VM_OP_STORE32;
}
static int vm_lstore_op(const sgcc_type_t *t) {
    int sz = vm_val_size_t(t);
    if (sz == 1) return VM_OP_LSTORE8;
    if (sz == 2) return VM_OP_LSTORE16;
    return VM_OP_LSTORE32;
}

static void vm_expr(vm_c_t *c, const sgcc_node_t *n);
static void vm_addr(vm_c_t *c, const sgcc_node_t *n);
static void vm_stmt(vm_c_t *c, const sgcc_node_t *n);

static void vm_local_addr(vm_c_t *c, int off) {
    vm_impl_t *b = c->vm;
    if (off >= 0 && off <= 255) {
        vm_b8(b, VM_OP_LADDR8); vm_b8(b, (unsigned)off);
    } else {
        vm_b8(b, VM_OP_LADDR16); vm_b16(b, (unsigned)off);
    }
}
static void vm_global_addr(vm_c_t *c, const char *sym) {
    vm_b8(c->vm, VM_OP_GADDR);
    vm_emit_sym16(c->vm, sym, 0);
}
static void vm_addr(vm_c_t *c, const sgcc_node_t *n) {
    if (!n) { vm_diag(c, 0, "empty lvalue"); return; }
    vm_impl_t *b = c->vm;
    switch (n->kind) {
    case ND_VAR:
        if (!n->var) { vm_diag(c, n->line, "bad variable"); return; }
        if (n->var->is_local) vm_local_addr(c, n->var->offset);
        else vm_global_addr(c, n->var->name);
        return;
    case ND_DEREF:
        vm_expr(c, n->lhs);
        return;
    case ND_MEMBER:
        vm_addr(c, n->lhs);
        if (n->member && n->member->offset > 0) {
            vm_push_const(c, (uint32_t)n->member->offset);
            vm_b8(b, VM_OP_ADD32);
            vm_b8(b, VM_OP_ZEXT16);
        }
        return;
    case ND_CPART: {
        vm_addr(c, n->lhs);
        if (n->ival != 0) {
            int sz = (n->lhs && n->lhs->ty && n->lhs->ty->base) ?
                     n->lhs->ty->base->size : 8;
            vm_push_const(c, (uint32_t)sz);
            vm_b8(b, VM_OP_ADD32);
            vm_b8(b, VM_OP_ZEXT16);
        }
        return;
    }
    case ND_COMMA:
        vm_expr(c, n->lhs);
        vm_b8(b, VM_OP_DROP);
        vm_addr(c, n->rhs);
        return;
    case ND_CALL:
    case ND_COND:
    case ND_STMT_EXPR:
        vm_expr(c, n);
        return;
    default:
        vm_diag(c, n->line, "not an lvalue");
        return;
    }
}

static const sgcc_type_t *vm_call_fty(const sgcc_node_t *n) {
    const sgcc_type_t *t = NULL;
    if (n->var && n->var->ty) t = n->var->ty;
    else if (n->lhs && n->lhs->ty) t = n->lhs->ty;
    if (t && t->kind == TY_PTR) t = t->base;
    return (t && t->kind == TY_FUNC) ? t : NULL;
}
static const sgcc_type_t *vm_common_op_type(const sgcc_type_t *a,
                                            const sgcc_type_t *b,
                                            bool *is_u, int *width) {
    static const sgcc_type_t t_i16 = { .kind = TY_INT, .size = 2, .align = 2 };
    static const sgcc_type_t t_u16 = { .kind = TY_INT, .size = 2, .align = 2, .is_unsigned = true };
    static const sgcc_type_t t_i32 = { .kind = TY_LONG, .size = 4, .align = 2 };
    static const sgcc_type_t t_u32 = { .kind = TY_LONG, .size = 4, .align = 2, .is_unsigned = true };
    bool ua = vm_ty_unsigned_t(a), ub = vm_ty_unsigned_t(b);
    int sa = vm_val_size_t(a), sb = vm_val_size_t(b);
    if (sa < 2) { sa = 2; ua = false; }
    if (sb < 2) { sb = 2; ub = false; }
    if (sa >= 4 || sb >= 4) {
        bool u = (sa > sb) ? ua : (sb > sa) ? ub : (ua || ub);
        *is_u = u;
        *width = 4;
        return u ? &t_u32 : &t_i32;
    }
    *is_u = ua || ub;
    *width = 2;
    return *is_u ? &t_u16 : &t_i16;
}
static void vm_call(vm_c_t *c, const sgcc_node_t *n) {
    vm_impl_t *b = c->vm;
    if (!n->func_name) {
        vm_diag(c, n->line, "indirect call is not supported in VM runtime");
        return;
    }
    if (strcmp(n->func_name, "__sgcc_va_start") == 0) {
        vm_b8(b, VM_OP_VASTART);
        return;
    }
    const sgcc_node_t *argv[16];
    int argc = 0;
    for (const sgcc_node_t *a = n->args; a && argc < 16; a = a->next) argv[argc++] = a;
    if (strcmp(n->func_name, "putchar") == 0) {
        if (argc > 0) {
            vm_expr(c, argv[0]);
            static const sgcc_type_t t_i16 = { .kind = TY_INT, .size = 2, .align = 2 };
            vm_conv(c, argv[0]->ty, &t_i16);
        } else {
            vm_push_const(c, 0);
        }
        vm_b8(b, VM_OP_PUTCHAR);
        vm_norm_type(c, n->ty);
        return;
    }
    const sgcc_type_t *fty = vm_call_fty(n);
    const sgcc_type_t *aty[16];
    for (int i = 0; i < argc; i++) {
        const sgcc_type_t *t = argv[i]->ty;
        if (fty && fty->has_proto && i < fty->n_params && fty->param_tys && fty->param_tys[i]) {
            t = fty->param_tys[i];
        } else if (t && t->kind == TY_ARRAY) {
            t = NULL; /* ポインタ 2 バイトとして扱う */
        } else if (t && t->size < 2 && !vm_ty_is_agg_t(t)) {
            static const sgcc_type_t t_i16 = { .kind = TY_INT, .size = 2, .align = 2 };
            t = &t_i16;
        }
        if (!t) t = NULL;
        aty[i] = t;
    }
    for (int i = argc - 1; i >= 0; i--) {
        vm_expr(c, argv[i]);
        if (aty[i] && !vm_ty_is_mem_t(aty[i]))
            vm_conv(c, argv[i]->ty, aty[i]);
    }
    bool ret_mem = n->ty && vm_ty_is_mem_t(n->ty);
    if (ret_mem) {
        if (!n->ret_var) {
            vm_diag(c, n->line, "missing hidden return storage");
            return;
        }
        vm_local_addr(c, n->ret_var->offset);
    }
    if (!vm_find_fn(b, n->func_name)) {
        vm_diag(c, n->line, "runtime function was not compiled");
        return;
    }
    vm_b8(b, VM_OP_CALL);
    char sym[256];
    snprintf(sym, sizeof sym, "__sgcc_vmd_%s", n->func_name);
    vm_emit_sym16(b, sym, 0);
    if (ret_mem) {
        vm_b8(b, VM_OP_DROP);
        vm_local_addr(c, n->ret_var->offset);
    } else if (n->ty && n->ty->kind == TY_VOID) {
        /* 値は使わない。式文側で捨てる。 */
    } else {
        vm_norm_type(c, n->ty);
    }
}

static void vm_expr(vm_c_t *c, const sgcc_node_t *n) {
    if (!n) { vm_diag(c, 0, "empty expression"); return; }
    vm_impl_t *b = c->vm;
    switch (n->kind) {
    case ND_NUM: {
        uint32_t v = (uint32_t)n->ival;
        v = vm_norm_host(v, n->ty);
        vm_push_const(c, v);
        return;
    }
    case ND_VAR:
        if (!n->var) { vm_diag(c, n->line, "bad variable"); return; }
        if (n->var->is_local) {
            int off = n->var->offset;
            if (!vm_ty_is_agg_t(n->ty) && off >= 0 && off <= 255) {
                vm_b8(b, vm_lload_op(n->ty));
                vm_b8(b, (unsigned)off);
            } else {
                vm_local_addr(c, off);
                if (!vm_ty_is_agg_t(n->ty)) vm_b8(b, vm_load_op(n->ty));
            }
        } else {
            vm_global_addr(c, n->var->name);
            if (!vm_ty_is_agg_t(n->ty)) vm_b8(b, vm_load_op(n->ty));
        }
        return;
    case ND_DEREF:
    case ND_MEMBER:
    case ND_CPART:
        vm_addr(c, n);
        if (!vm_ty_is_agg_t(n->ty)) vm_b8(b, vm_load_op(n->ty));
        return;
    case ND_ADDR:
        vm_addr(c, n->lhs);
        return;
    case ND_STMT_EXPR: {
        const sgcc_node_t *s = n->body;
        if (!s) { vm_push_const(c, 0); return; }
        while (s) {
            if (!s->next) {
                if (s->kind == ND_EXPR_STMT) vm_expr(c, s->lhs);
                else { vm_stmt(c, s); vm_push_const(c, 0); }
            } else {
                vm_stmt(c, s);
            }
            s = s->next;
        }
        return;
    }
    case ND_CAST:
        vm_expr(c, n->lhs);
        if (n->ty && n->ty->kind != TY_VOID) vm_conv(c, n->lhs ? n->lhs->ty : NULL, n->ty);
        else if (!n->ty) vm_diag(c, n->line, "cast has no type");
        return;
    case ND_NEG:
        vm_expr(c, n->lhs);
        vm_conv(c, n->lhs ? n->lhs->ty : NULL, n->ty);
        vm_b8(b, VM_OP_NEG32);
        vm_norm_type(c, n->ty);
        return;
    case ND_BITNOT:
        vm_expr(c, n->lhs);
        vm_conv(c, n->lhs ? n->lhs->ty : NULL, n->ty);
        vm_b8(b, VM_OP_NOT32);
        vm_norm_type(c, n->ty);
        return;
    case ND_LOGNOT:
        vm_expr(c, n->lhs);
        vm_b8(b, VM_OP_LNOT);
        vm_norm_type(c, n->ty);
        return;
    case ND_COMMA:
        vm_expr(c, n->lhs);
        vm_b8(b, VM_OP_DROP);
        vm_expr(c, n->rhs);
        return;
    case ND_COND: {
        int le = vm_label(c), lx = vm_label(c);
        vm_expr(c, n->cond);
        vm_jump(c, VM_OP_JZ, le);
        vm_expr(c, n->then_br);
        vm_conv(c, n->then_br ? n->then_br->ty : NULL, n->ty);
        vm_jump(c, VM_OP_JMP, lx);
        vm_define(c, le);
        vm_expr(c, n->else_br);
        vm_conv(c, n->else_br ? n->else_br->ty : NULL, n->ty);
        vm_define(c, lx);
        return;
    }
    case ND_LOGAND:
    case ND_LOGOR: {
        bool is_and = (n->kind == ND_LOGAND);
        int lshort = vm_label(c), lend = vm_label(c);
        vm_expr(c, n->lhs);
        vm_jump(c, is_and ? VM_OP_JZ : VM_OP_JNZ, lshort);
        vm_expr(c, n->rhs);
        vm_jump(c, is_and ? VM_OP_JZ : VM_OP_JNZ, lshort);
        vm_push_const(c, is_and ? 1u : 0u);
        vm_jump(c, VM_OP_JMP, lend);
        vm_define(c, lshort);
        vm_push_const(c, is_and ? 0u : 1u);
        vm_define(c, lend);
        vm_norm_type(c, n->ty);
        return;
    }
    case ND_ASSIGN: {
        const sgcc_type_t *lty = n->lhs ? n->lhs->ty : NULL;
        if (vm_is_copy_ty(lty)) {
            vm_expr(c, n->rhs);
            vm_addr(c, n->lhs);
            vm_b8(b, VM_OP_MEMCOPY);
            vm_b16(b, lty && lty->size > 0 ? (unsigned)lty->size : 1u);
            return;
        }
        vm_expr(c, n->rhs);
        vm_conv(c, n->rhs ? n->rhs->ty : NULL, lty);
        if (n->lhs && n->lhs->kind == ND_VAR && n->lhs->var &&
            n->lhs->var->is_local && n->lhs->var->offset >= 0 &&
            n->lhs->var->offset <= 255) {
            vm_b8(b, vm_lstore_op(lty));
            vm_b8(b, (unsigned)n->lhs->var->offset);
            return;
        }
        vm_addr(c, n->lhs);
        vm_b8(b, vm_store_op(lty));
        return;
    }
    case ND_CALL:
        vm_call(c, n);
        return;
    case ND_SHL:
    case ND_SHR:
    case ND_ADD:
    case ND_SUB:
    case ND_MUL:
    case ND_DIV:
    case ND_MOD:
    case ND_BITAND:
    case ND_BITOR:
    case ND_BITXOR: {
        const sgcc_type_t *opty = n->ty;
        if (n->kind == ND_SHL || n->kind == ND_SHR) {
            static const sgcc_type_t t_i16 = { .kind = TY_INT, .size = 2, .align = 2 };
            vm_expr(c, n->lhs);
            vm_conv(c, n->lhs ? n->lhs->ty : NULL, opty);
            vm_expr(c, n->rhs);
            vm_conv(c, n->rhs ? n->rhs->ty : NULL, &t_i16);
            bool u = vm_ty_unsigned_t(opty);
            if (n->kind == ND_SHL) vm_b8(b, VM_OP_SHL32);
            else if (u) vm_b8(b, VM_OP_SHR32U);
            else vm_b8(b, VM_OP_SAR32S);
        } else {
            vm_expr(c, n->lhs);
            vm_conv(c, n->lhs ? n->lhs->ty : NULL, opty);
            vm_expr(c, n->rhs);
            vm_conv(c, n->rhs ? n->rhs->ty : NULL, opty);
            bool u = vm_ty_unsigned_t(opty);
            switch (n->kind) {
            case ND_ADD: vm_b8(b, VM_OP_ADD32); break;
            case ND_SUB: vm_b8(b, VM_OP_SUB32); break;
            case ND_MUL: vm_b8(b, VM_OP_MUL32); break;
            case ND_DIV: vm_b8(b, u ? VM_OP_DIV32U : VM_OP_DIV32S); break;
            case ND_MOD: vm_b8(b, u ? VM_OP_MOD32U : VM_OP_MOD32S); break;
            case ND_BITAND: vm_b8(b, VM_OP_AND32); break;
            case ND_BITOR: vm_b8(b, VM_OP_OR32); break;
            default: vm_b8(b, VM_OP_XOR32); break;
            }
        }
        vm_norm_type(c, opty);
        return;
    }
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE: {
        bool is_u = false;
        int width = 2;
        vm_common_op_type(n->lhs->ty, n->rhs->ty, &is_u, &width);
        vm_expr(c, n->lhs);
        vm_conv(c, n->lhs ? n->lhs->ty : NULL, vm_common_ct(is_u, width));
        vm_expr(c, n->rhs);
        vm_conv(c, n->rhs ? n->rhs->ty : NULL, vm_common_ct(is_u, width));
        bool signed_lt = !is_u;
        if (n->kind == ND_EQ) vm_b8(b, VM_OP_EQ32);
        else if (n->kind == ND_NE) vm_b8(b, VM_OP_NE32);
        else if (n->kind == ND_LT) vm_b8(b, signed_lt ? VM_OP_LT32S : VM_OP_LT32U);
        else vm_b8(b, signed_lt ? VM_OP_LE32S : VM_OP_LE32U);
        vm_norm_type(c, n->ty);
        return;
    }
    default:
        vm_diag(c, n->line, "unsupported expression");
        return;
    }
}

static void vm_stmt(vm_c_t *c, const sgcc_node_t *n) {
    if (!n) return;
    vm_impl_t *b = c->vm;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s; s = s->next) vm_stmt(c, s);
        return;
    case ND_EXPR_STMT:
        vm_expr(c, n->lhs);
        vm_b8(b, VM_OP_DROP);
        return;
    case ND_RETURN:
        if (n->lhs) {
            vm_expr(c, n->lhs);
            if (c->ret_ty && c->ret_ty->kind != TY_VOID)
                vm_conv(c, n->lhs ? n->lhs->ty : NULL, c->ret_ty);
        } else {
            vm_push_const(c, 0);
        }
        vm_b8(b, VM_OP_RET);
        return;
    case ND_IF: {
        int le = vm_label(c), lx = vm_label(c);
        vm_expr(c, n->cond);
        vm_jump(c, VM_OP_JZ, le);
        vm_stmt(c, n->then_br);
        if (n->else_br) {
            vm_jump(c, VM_OP_JMP, lx);
            vm_define(c, le);
            vm_stmt(c, n->else_br);
            vm_define(c, lx);
        } else {
            vm_define(c, le);
        }
        return;
    }
    case ND_WHILE: {
        int lt = vm_label(c), le = vm_label(c);
        vm_define(c, lt);
        vm_expr(c, n->cond);
        vm_jump(c, VM_OP_JZ, le);
        if (c->loop_depth < 16) {
            c->brk[c->loop_depth] = le;
            c->cont[c->loop_depth] = lt;
            c->loop_depth++;
        }
        vm_stmt(c, n->then_br);
        if (c->loop_depth > 0) c->loop_depth--;
        vm_jump(c, VM_OP_JMP, lt);
        vm_define(c, le);
        return;
    }
    case ND_DO: {
        int lt = vm_label(c), lc = vm_label(c), le = vm_label(c);
        vm_define(c, lt);
        if (c->loop_depth < 16) {
            c->brk[c->loop_depth] = le;
            c->cont[c->loop_depth] = lc;
            c->loop_depth++;
        }
        vm_stmt(c, n->then_br);
        if (c->loop_depth > 0) c->loop_depth--;
        vm_define(c, lc);
        vm_expr(c, n->cond);
        vm_jump(c, VM_OP_JNZ, lt);
        vm_define(c, le);
        return;
    }
    case ND_FOR: {
        int lcond = vm_label(c), linc = vm_label(c), le = vm_label(c);
        if (n->init) vm_stmt(c, n->init);
        vm_define(c, lcond);
        if (n->cond) {
            vm_expr(c, n->cond);
            vm_jump(c, VM_OP_JZ, le);
        }
        if (c->loop_depth < 16) {
            c->brk[c->loop_depth] = le;
            c->cont[c->loop_depth] = linc;
            c->loop_depth++;
        }
        vm_stmt(c, n->then_br);
        if (c->loop_depth > 0) c->loop_depth--;
        vm_define(c, linc);
        if (n->inc) { vm_expr(c, n->inc); vm_b8(b, VM_OP_DROP); }
        vm_jump(c, VM_OP_JMP, lcond);
        vm_define(c, le);
        return;
    }
    case ND_BREAK:
        if (c->loop_depth > 0) vm_jump(c, VM_OP_JMP, c->brk[c->loop_depth - 1]);
        else vm_diag(c, n->line, "break outside loop");
        return;
    case ND_CONTINUE:
        if (c->loop_depth > 0) vm_jump(c, VM_OP_JMP, c->cont[c->loop_depth - 1]);
        else vm_diag(c, n->line, "continue outside loop");
        return;
    case ND_COMMA:
        vm_expr(c, n->lhs);
        vm_b8(b, VM_OP_DROP);
        vm_stmt(c, n->rhs);
        return;
    default:
        vm_diag(c, n->line, "unsupported statement");
        return;
    }
}

static bool vm_reach_has(const char *const *reach, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (strcmp(reach[i], name) == 0) return true;
    return false;
}

sgcc_vm_t *sgcc_vm_build(sgcc_unit_t *u, const char *const *reach, int nreach,
                         sgcc_diag_t *diag) {
    vm_impl_t v;
    memset(&v, 0, sizeof v);
    v.unit = u;
    v.diag = diag;
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (!g->is_func || !g->is_defined || !g->is_soft_rt) continue;
        if (strncmp(g->name, "__sgcc_vm_", 10) == 0) continue;
        if (!vm_reach_has(reach, nreach, g->name)) continue;
        if (v.nfns >= v.capfns) {
            int nc = v.capfns ? v.capfns * 2 : 64;
            vm_fn_t *nf = (vm_fn_t *)realloc(v.fns, (size_t)nc * sizeof(vm_fn_t));
            if (!nf) break;
            v.fns = nf; v.capfns = nc;
        }
        vm_fn_t *vf = &v.fns[v.nfns++];
        memset(vf, 0, sizeof *vf);
        vf->fn = g;
        vf->name = vm_dup(g->name);
        char sb[256];
        snprintf(sb, sizeof sb, "__sgcc_vmd_%s", g->name);
        vf->sym = vm_dup(sb);
        vf->variadic = (g->ty && g->ty->is_variadic) ? 1 : 0;
        vf->ret_size = 0;
        if (g->ty && g->ty->ret_ty && g->ty->ret_ty->kind != TY_VOID &&
            !vm_ty_is_mem_t(g->ty->ret_ty)) {
            vf->ret_size = vm_val_size_t(g->ty->ret_ty);
            if (vf->ret_size > 4) vf->ret_size = 4;
        }
        /* 仮引数の大きさ（宣言順 = params リストの逆順） */
        sgcc_obj_t *plist[64];
        int np = 0;
        for (sgcc_obj_t *p = g->params; p && np < 64; p = p->next) plist[np++] = p;
        vf->params = (unsigned char *)calloc((size_t)(np > 0 ? np : 1), 1);
        vf->nparams = np;
        for (int i = 0; i < np; i++) {
            sgcc_obj_t *po = plist[np - 1 - i];
            int sz = 2;
            if (po->ty) {
                if (po->ty->kind == TY_ARRAY || po->ty->kind == TY_FUNC) sz = 2;
                else if (vm_ty_is_agg_t(po->ty)) sz = 2;
                else sz = vm_val_size_t(po->ty);
            }
            if (sz < 1 || sz > 4) sz = 2;
            if (i < 64) vf->params[i] = (unsigned char)sz;
        }
        /* 局所変数のフレーム配置 */
        uint32_t off = 0;
        for (sgcc_obj_t *l = g->locals; l; l = l->next) {
            int al = (l->ty && l->ty->align > 0) ? l->ty->align : 1;
            if (al > 2) al = 2;
            if (al < 1) al = 1;
            off = (off + (uint32_t)al - 1u) & ~((uint32_t)al - 1u);
            l->offset = (int)off;
            int sz;
            if (vm_ty_is_agg_t(l->ty) && l->ty->kind != TY_ARRAY)
                sz = l->ty->size > 0 ? l->ty->size : 1;
            else if (l->ty && l->ty->kind == TY_ARRAY)
                sz = l->ty->size > 0 ? l->ty->size : 1;
            else
                sz = l->ty ? vm_val_size_t(l->ty) : 2;
            if (sz < 1) sz = 1;
            off += (uint32_t)sz;
        }
        off = (off + 1u) & ~1u;
        vf->frame_size = off;
        v.bss_size = (v.bss_size + 1u) & ~1u;
        vf->frame_off = v.bss_size;
        v.bss_size += off;
    }
    if (v.nfns == 0) {
        vm_impl_t *vp = (vm_impl_t *)malloc(sizeof *vp);
        if (!vp) return NULL;
        memset(vp, 0, sizeof *vp);
        return (sgcc_vm_t *)vp;
    }
    /* 説明代置き（デスクリプタ）を並べる */
    for (int i = 0; i < v.nfns; i++) {
        vm_fn_t *vf = &v.fns[i];
        vf->desc_off = v.len;
        vm_b16(&v, 0);                  /* frame base (fixup) */
        uint32_t fixoff = v.len - 2;
        vm_add_fix(&v, fixoff, "__sgcc_vm_bss", (int32_t)vf->frame_off);
        vm_b16(&v, 0);                  /* code_rel (later) */
        vm_b8(&v, (unsigned)vf->nparams);
        vm_b8(&v, (unsigned)vf->variadic);
        for (int k = 0; k < vf->nparams; k++) vm_b8(&v, vf->params[k]);
    }
    /* 各関数の本体 */
    for (int i = 0; i < v.nfns && !diag->has_error; i++) {
        vm_fn_t *vf = &v.fns[i];
        vm_c_t c;
        memset(&c, 0, sizeof c);
        c.vm = &v;
        c.fn = vf->fn;
        c.ret_ty = vf->fn->ty ? vf->fn->ty->ret_ty : NULL;
        vf->code_off = v.len;
        /* プロローグ: 仮引数を宣言順に pop して局所へ保存 */
        sgcc_obj_t *plist[64];
        int np = 0;
        for (sgcc_obj_t *p = vf->fn->params; p && np < 64; p = p->next) plist[np++] = p;
        for (int k = 0; k < np; k++) {
            sgcc_obj_t *po = plist[np - 1 - k];
            if (po->offset >= 0 && po->offset <= 255) {
                vm_b8(&v, vm_lstore_op(po->ty));
                vm_b8(&v, (unsigned)po->offset);
            } else {
                vm_b8(&v, VM_OP_LADDR16);
                vm_b16(&v, (unsigned)po->offset);
                vm_b8(&v, vm_store_op(po->ty));
            }
            vm_b8(&v, VM_OP_DROP);
        }
        vm_stmt(&c, vf->fn->body);
        /* 落ちてきた場合の既定 return */
        vm_push_const(&c, 0);
        vm_b8(&v, VM_OP_RET);
        vm_patch_jumps(&c);
        uint32_t rel = vf->code_off - vf->desc_off;
        vm_put16(&v, vf->desc_off + 2, rel & 0xFFFFu);
        vf->code_size = v.len - vf->code_off;
        if (diag->has_error) break;
    }
    if (diag->has_error) {
        for (int i = 0; i < v.nfns; i++) { free(v.fns[i].name); free(v.fns[i].sym); free(v.fns[i].params); }
        free(v.code); free(v.fix); free(v.fns);
        return NULL;
    }
    sgcc_vm_t *out = (sgcc_vm_t *)calloc(1, sizeof *out);
    if (!out) {
        for (int i = 0; i < v.nfns; i++) { free(v.fns[i].name); free(v.fns[i].sym); free(v.fns[i].params); }
        free(v.code); free(v.fix); free(v.fns);
        return NULL;
    }
    out->code = v.code;
    out->code_size = v.len;
    out->fixups = (sgcc_vm_fixup_t *)calloc((size_t)(v.nfix > 0 ? v.nfix : 1),
                                             sizeof(sgcc_vm_fixup_t));
    out->nfixups = v.nfix;
    for (int i = 0; i < v.nfix; i++) {
        out->fixups[i].off = v.fix[i].off;
        out->fixups[i].sym = v.fix[i].sym; /* 所有権を移す */
        out->fixups[i].addend = v.fix[i].addend;
    }
    free(v.fix);
    out->descs = (sgcc_vm_desc_t *)calloc((size_t)(v.nfns > 0 ? v.nfns : 1),
                                           sizeof(sgcc_vm_desc_t));
    out->ndescs = v.nfns;
    for (int i = 0; i < v.nfns; i++) {
        out->descs[i].name = v.fns[i].name;
        out->descs[i].sym = v.fns[i].sym;
        out->descs[i].desc_off = v.fns[i].desc_off;
        out->descs[i].code_off = v.fns[i].code_off;
        out->descs[i].code_size = v.fns[i].code_size;
        out->descs[i].frame_off = v.fns[i].frame_off;
        out->descs[i].frame_size = v.fns[i].frame_size;
        out->descs[i].nparams = v.fns[i].nparams;
        out->descs[i].variadic = v.fns[i].variadic;
        out->descs[i].ret_size = v.fns[i].ret_size;
        memset(out->descs[i].param_sizes, 0, sizeof out->descs[i].param_sizes);
        for (int k = 0; k < v.fns[i].nparams && k < 16; k++)
            out->descs[i].param_sizes[k] = v.fns[i].params[k];
        free(v.fns[i].params);
    }
    out->bss_size = v.bss_size;
    free(v.fns);
    return out;
}

void sgcc_vm_free(sgcc_vm_t *vm) {
    if (!vm) return;
    free((void *)vm->code);
    for (int i = 0; i < vm->nfixups; i++) free((void *)vm->fixups[i].sym);
    free(vm->fixups);
    for (int i = 0; i < vm->ndescs; i++) {
        free((void *)vm->descs[i].name);
        free((void *)vm->descs[i].sym);
    }
    free(vm->descs);
    free(vm);
}

bool sgcc_vm_is_func(const sgcc_obj_t *g) {
    return g && g->is_func && g->is_defined && g->is_soft_rt &&
           strncmp(g->name, "__sgcc_vm_", 10) != 0;
}
bool sgcc_vm_is_interp(const sgcc_obj_t *g) {
    return g && g->is_func && g->is_defined && g->is_soft_rt &&
           strncmp(g->name, "__sgcc_vm_", 10) == 0;
}
