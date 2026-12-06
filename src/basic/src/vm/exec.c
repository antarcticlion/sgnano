/*
 * exec.c - register bytecode executor
 */
#include "sgbasic/vm.h"
#include "vm_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* vm_symbol_var with the cache check inline (the hot loop). */
static inline Var *sym_var_fast(VM *vm, int i) {
    if (((((vm->symc_code == vm->code) && (vm->symc_gen == vm->sym_gen)) &&
          (i >= 0)) &&
         (i < vm->symc_n))) {
        int k = vm->symc_var[i];
        if (((k >= 0) && (k < vm->nvars))) {
            Var *v = (&vm->vars[k]);
            v->type_id = vm->code->syms[i].type_id;
            return v;
        }
    }
    return vm_symbol_var(vm, i);
}

static Value mknum(VM *vm, double x) {
    if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
        vm_error(vm, ERR_OV);
    return value_num(x);
}

static Value mknum_typed(VM *vm, double x, const Value *a, const Value *b) {
    if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
        vm_error(vm, ERR_OV);
    if (((a->type == VT_DOUBLE) || (b->type == VT_DOUBLE)))
        return value_double(x);
    return value_num(x);
}

static Value binary_op(VM *vm, int op, Value *lv, Value *rv) {
    if (((lv->type == VT_NULL) || (rv->type == VT_NULL)))
        return value_null();
    if ((lv->type == VT_EMPTY)) {
        if ((((op == OP_ADD) || (op >= OP_EQ)) && (rv->type == VT_STRING)))
            *lv = value_str("", 0);
        else
            *lv = value_num(0.0);
    }
    if ((rv->type == VT_EMPTY)) {
        if ((((op == OP_ADD) || (op >= OP_EQ)) && (lv->type == VT_STRING)))
            *rv = value_str("", 0);
        else
            *rv = value_num(0.0);
    }

    if (((op == OP_ADD) &&
         ((lv->type == VT_STRING) || (rv->type == VT_STRING)))) {
        if (((lv->type != VT_STRING) || (rv->type != VT_STRING)))
            vm_error(vm, ERR_TM);
        if (((lv->len + rv->len) > BASIC_MAX_STR))
            vm_error(vm, ERR_LS);
        Value out = value_str(NULL, (lv->len + rv->len));
        if (((out.len == (lv->len + rv->len)) && (out.len > 0))) {
            char *p = (char *)out.s; /* freshly made, not yet shared */
            memcpy(p, lv->s, (size_t)lv->len);
            memcpy((p + lv->len), rv->s, (size_t)rv->len);
            p[out.len] = 0;
        }
        return out;
    }

    if ((op >= OP_EQ)) {
        if (((lv->type == VT_STRING) || (rv->type == VT_STRING))) {
            if (((lv->type != VT_STRING) || (rv->type != VT_STRING)))
                vm_error(vm, ERR_TM);
            int n = (((lv->len < rv->len) ? lv->len : rv->len));
            int cmp = memcmp(lv->s, rv->s, (size_t)n);
            if ((cmp == 0))
                cmp = (((lv->len < rv->len) ? -1
                                            : ((lv->len > rv->len) ? 1 : 0)));
            bool res = false;
            switch (op) {
            case OP_GT:
                res = ((cmp > 0));
                break;
            case OP_GE:
                res = ((cmp >= 0));
                break;
            case OP_EQ:
                res = ((cmp == 0));
                break;
            case OP_LE:
                res = ((cmp <= 0));
                break;
            case OP_LT:
                res = ((cmp < 0));
                break;
            case OP_NE:
                res = ((cmp != 0));
                break;
            default:
                break;
            }
            return value_int((res ? -1 : 0));
        }
        if (((((lv->type == VT_STRING) || (rv->type == VT_STRING)) ||
              (lv->type == VT_NULL)) ||
             (rv->type == VT_NULL)))
            vm_error(vm, ERR_TM);
        double a = lv->num, b = rv->num;
        bool res = false;
        switch (op) {
        case OP_GT:
            res = ((a > b));
            break;
        case OP_GE:
            res = ((a >= b));
            break;
        case OP_EQ:
            res = ((a == b));
            break;
        case OP_LE:
            res = ((a <= b));
            break;
        case OP_LT:
            res = ((a < b));
            break;
        case OP_NE:
            res = ((a != b));
            break;
        default:
            break;
        }
        return value_int((res ? -1 : 0));
    }

    if (((((lv->type == VT_STRING) || (rv->type == VT_STRING)) ||
          (lv->type == VT_NULL)) ||
         (rv->type == VT_NULL)))
        vm_error(vm, ERR_TM);

    if ((((((op == OP_AND) || (op == OP_OR)) || (op == OP_XOR)) ||
          (op == OP_EQV)) ||
         (op == OP_IMP))) {
        int16_t a, b;
        value_to_int16(vm, lv, (&a));
        value_to_int16(vm, rv, (&b));
        int16_t r;
        switch (op) {
        case OP_AND:
            r = (int16_t)(a & b);
            break;
        case OP_OR:
            r = (int16_t)(a | b);
            break;
        case OP_XOR:
            r = (int16_t)(a ^ b);
            break;
        case OP_EQV:
            r = (int16_t)(~(a ^ b));
            break;
        default:
            r = (int16_t)((~a) | b);
            break;
        }
        return value_int(r);
    }

    if (((op == OP_IDIV) || (op == OP_MOD))) {
        int16_t a, b;
        value_to_int16(vm, lv, (&a));
        value_to_int16(vm, rv, (&b));
        if ((b == 0))
            vm_error(vm, ERR_DV0);
        if ((op == OP_IDIV))
            return value_int((a / b));
        return value_int((a % b));
    }

    double a = lv->num, b = rv->num;
    switch (op) {
    case OP_ADD:
        return mknum_typed(vm, (a + b), lv, rv);
    case OP_SUB:
        return mknum_typed(vm, (a - b), lv, rv);
    case OP_MUL:
        return mknum_typed(vm, (a * b), lv, rv);
    case OP_DIV:
        if ((b == 0.0))
            vm_error(vm, ERR_DV0);
        return mknum_typed(vm, (a / b), lv, rv);
    case OP_POW:
        if ((a == 0.0)) {
            if (((lv->type == VT_DOUBLE) || (rv->type == VT_DOUBLE)))
                return value_double(((b == 0.0) ? 1.0 : 0.0));
            return value_num(((b == 0.0) ? 1.0 : 0.0));
        }
        if (((a < 0.0) && (floor(b) != b)))
            vm_error(vm, ERR_FC);
        return mknum_typed(vm, pow(a, b), lv, rv);
    default:
        break;
    }
    vm_error(vm, ERR_SN);
    return value_num(0);
}

int code_find_pc(const Code *code, uint16_t number) {
    for (int i = 0; (i < code->nlines); (i++))
        if ((code->lines[i].source == number))
            return code->lines[i].pc;
    for (int i = 0; (i < code->nlines); (i++))
        if ((code->lines[i].internal == number))
            return code->lines[i].pc;
    return -1;
}

static int line_pc_for_internal(const Code *code, uint16_t line) {
    for (int i = 0; (i < code->nlines); (i++))
        if ((code->lines[i].internal == line))
            return code->lines[i].pc;
    return -1;
}

/* The pc to RESUME at for the current statement (found lazily). */
int vm_stmt_pc(VM *vm) {
    if (((vm->stmt_pc < 0) && vm->code)) {
        vm->stmt_pc = line_pc_for_internal(vm->code, vm->stmt_line);
        if ((vm->stmt_pc < 0))
            vm->stmt_pc = vm->stmt_hint;
    }
    return (((vm->stmt_pc < 0) ? 0 : vm->stmt_pc));
}

int code_line_pc_after(const Code *code, uint16_t line) {
    for (int i = 0; (i < code->nlines); (i++))
        if ((code->lines[i].internal > line))
            return code->lines[i].pc;
    return -1;
}

static void ensure_regs(VM *vm, int need) {
    if ((need <= vm->reg_cap))
        return;
    int cap = ((vm->reg_cap ? (vm->reg_cap * 2) : 256));
    while ((cap < need))
        cap *= 2;
    Value *p = realloc(vm->regs, ((size_t)cap * sizeof(*p)));
    if ((!p))
        vm_error(vm, ERR_OM);
    memset((p + vm->reg_cap), 0,
           ((size_t)(cap - vm->reg_cap) *
            sizeof(*p))); /* numbers, not stale strings */
    vm->regs = p;
    vm->reg_cap = cap;
}

static void push_frame(VM *vm, const CtrlFrame *f) {
    if ((vm->sp >= vm->stkcap)) {
        int cap = ((vm->stkcap ? (vm->stkcap * 2) : 32));
        CtrlFrame *p = realloc(vm->frames, ((size_t)cap * sizeof(*p)));
        if ((!p))
            vm_error(vm, ERR_OM);
        vm->frames = p;
        vm->stkcap = cap;
    }
    vm->frames[(vm->sp++)] = (*f);
}

static void ensure_ctx(VM *vm, int need) {
    if ((need <= vm->ctxcap))
        return;
    int cap = ((vm->ctxcap ? (vm->ctxcap * 2) : 8));
    while ((cap < need))
        cap *= 2;
    ExecCtx *p = realloc(vm->ctx, ((size_t)cap * sizeof(*p)));
    if ((!p))
        vm_error(vm, ERR_OM);
    memset((p + vm->ctxcap), 0,
           ((size_t)(cap - vm->ctxcap) *
            sizeof(*p))); /* the string collector reads these */
    vm->ctx = p;
    vm->ctxcap = cap;
}

static void fnrt_define(VM *vm, int fn_index) {
    if ((((!vm->code) || (fn_index < 0)) || (fn_index >= vm->code->nfns)))
        vm_error(vm, ERR_UF);
    const char *name = vm->code->fns[fn_index].name;
    for (int i = 0; (i < vm->nfnrt); (i++)) {
        if ((!strcmp(vm->fnrt[i].name, name))) {
            vm->fnrt[i].fn = fn_index;
            return;
        }
    }
    if ((vm->nfnrt >= vm->fnrtcap)) {
        int cap = ((vm->fnrtcap ? (vm->fnrtcap * 2) : 16));
        void *p = realloc(vm->fnrt, ((size_t)cap * sizeof(*vm->fnrt)));
        if ((!p))
            vm_error(vm, ERR_OM);
        vm->fnrt = p;
        vm->fnrtcap = cap;
    }
    snprintf(vm->fnrt[vm->nfnrt].name, sizeof(vm->fnrt[0].name), "%s", name);
    vm->fnrt[vm->nfnrt].fn = fn_index;
    vm->nfnrt++;
}

static int fnrt_find(VM *vm, const char *name) {
    for (int i = 0; (i < vm->nfnrt); (i++))
        if ((!strcmp(vm->fnrt[i].name, name)))
            return vm->fnrt[i].fn;
    return -1;
}

static void assign_typed(VM *vm, VarType type, Value *dst, const Value *v) {
    if ((type == VT_VARIANT)) {
        *dst = (*v);
        return;
    }
    if ((type == VT_OBJECT)) {
        if ((v->type != VT_OBJECT))
            vm_error(vm, ERR_TM);
        *dst = (*v);
        dst->type = VT_OBJECT;
        return;
    }
    if ((v->type == VT_NULL))
        vm_error(vm, ERR_TM);
    if ((type == VT_STRING)) {
        if (((v->type != VT_STRING) && (v->type != VT_EMPTY)))
            vm_error(vm, ERR_TM);
        if ((v->type == VT_STRING))
            *dst = (*v); /* strings are immutable and shared */
        else
            *dst = value_str("", 0);
        return;
    }
    if (((v->type == VT_STRING) || (v->type == VT_OBJECT)))
        vm_error(vm, ERR_TM);
    double x = v->num;
    if ((type == VT_INT)) {
        double q = round(x);
        if (((q < -32768.0) || (q > 32767.0)))
            vm_error(vm, ERR_FC);
        x = q;
    } else if ((type != VT_DOUBLE)) {
        x = num_round(x);
    }
    dst->type = type;
    dst->num = x;
    dst->len = 0;
    dst->obj = 0;
}

static void push_proc_call(VM *vm, ExecCtx *caller, int proc, int spec_index,
                           int me_handle, int ret_dst) {
    if ((((!vm->code) || (proc < 0)) || (proc >= vm->code->nprocs)))
        vm_error(vm, ERR_UF);
    ProcDef *pr = (&vm->code->procs[proc]);
    CallSpec *spec =
        (((spec_index >= 0) ? (&vm->code->callspecs[spec_index]) : NULL));
    int nargs = ((spec ? spec->nargs : 0));
    if ((nargs != pr->nparams))
        vm_error(vm, ERR_SN);
    if ((vm->fn_depth >= BASIC_MAX_FN_DEPTH))
        vm_error(vm, ERR_ST);
    int newbase = vm->reg_top;
    ensure_regs(vm, (newbase + pr->max_regs));
    vm->reg_top = ((newbase + pr->max_regs));
    ensure_ctx(vm, (vm->nctx + 1));
    ExecCtx *cx = (&vm->ctx[(vm->nctx++)]);
    memset(cx, 0, sizeof(*cx));
    cx->ins = pr->code;
    cx->nins = pr->ncode;
    cx->pc = 0;
    cx->base = newbase;
    cx->ret_pc = caller->pc;
    cx->ret_dst = ret_dst;
    cx->ret_line = caller->ins[(caller->pc - 1)].line;
    cx->me_sym = pr->me_sym;
    cx->is_sub = (!pr->is_function);
    if (pr->is_function) {
        if ((pr->ret_type == VT_STRING))
            cx->ret_value = value_str("", 0);
        else if ((pr->ret_type == VT_OBJECT))
            cx->ret_value = value_object(0);
        else
            cx->ret_value = value_num(0.0);
    } else {
        cx->ret_value = value_empty();
    }
    cx->nparams = pr->nparams;
    for (int i = 0; (i < pr->nparams); (i++)) {
        int sym = pr->params[i].sym;
        Var *v = vm_symbol_var(vm, sym);
        cx->param_syms[i] = sym;
        cx->param_old[i] = v->v;
        cx->param_lv[i] = -1;
        Value arg;
        if ((spec && (i < spec->nargs))) {
            const CallArg *ca = (&vm->code->callargs[(spec->arg_start + i)]);
            if ((ca->kind == 1)) {
                const LValue *lv = (&vm->code->lvalues[ca->lv]);
                arg = vm_lvalue_read(vm, lv, caller->base);
                cx->param_lv[i] = ca->lv;
                cx->param_argbase[i] = caller->base;
                cx->param_lvalue[i] = (*lv);
            } else {
                arg = vm->regs[(caller->base + ca->reg)];
            }
        } else {
            arg = value_num(0.0);
        }
        VarType pt = vm_symbol_type(vm, (&vm->code->syms[sym]));
        assign_typed(vm, pt, (&v->v), (&arg));
    }
    if ((pr->me_sym >= 0)) {
        Var *m = vm_symbol_var(vm, pr->me_sym);
        cx->me_old = m->v;
        cx->has_me = true;
        Value mv = value_object(me_handle);
        assign_typed(vm, VT_OBJECT, (&m->v), (&mv));
    }
    vm->fn_depth++;
}

static void save_cont(VM *vm, ExecCtx *cx) {
    vm->cont_valid = true;
    vm->cont_code = vm->code;
    vm->cont_pc = cx->pc;
    vm->cont_line = cx->ins[(cx->pc - 1)].line;
}

static void do_gosub(VM *vm, ExecCtx *cx, int target) {
    if (((target < 0) || (target >= cx->nins)))
        vm_error(vm, ERR_US);
    CtrlFrame f;
    memset((&f), 0, sizeof(f));
    f.kind = 1;
    f.ret_pc = cx->pc;
    f.line = cx->ins[(cx->pc - 1)].line;
    push_frame(vm, (&f));
    cx->pc = target;
}

static void do_for(VM *vm, const ExecCtx *cx, const Instr *in) {
    int sym = in->a;
    Value start = vm->regs[(cx->base + in->b)];
    Value limit = vm->regs[(cx->base + in->dst)];
    Value step = vm->regs[(cx->base + in->imm)];
    if ((((start.type == VT_STRING) || (limit.type == VT_STRING)) ||
         (step.type == VT_STRING)))
        vm_error(vm, ERR_TM);

    for (int i = (vm->sp - 1); (i >= 0); (i--)) {
        if ((vm->frames[i].kind == 1))
            break;
        if (((vm->frames[i].kind == 0) && (vm->frames[i].sym == sym))) {
            vm->sp = i;
            break;
        }
    }

    vm_symbol_write(vm, sym, (&start));

    CtrlFrame f;
    memset((&f), 0, sizeof(f));
    f.kind = 0;
    f.sym = sym;
    f.limit = limit;
    f.step = step;
    f.body_pc = cx->pc;
    f.line = in->line;
    push_frame(vm, (&f));
}

static void do_next(VM *vm, ExecCtx *cx, int sym) {
    int fi = -1;
    for (int i = (vm->sp - 1); (i >= 0); (i--)) {
        if ((vm->frames[i].kind == 1))
            break;
        if (((vm->frames[i].kind == 0) &&
             ((sym < 0) || (vm->frames[i].sym == sym)))) {
            fi = i;
            break;
        }
    }
    if ((fi < 0))
        vm_error(vm, ERR_NF);

    vm->sp = ((fi + 1));
    CtrlFrame *f = (&vm->frames[fi]);
    Var *lv = sym_var_fast(vm, f->sym);
    double nv = ((lv->v.num + f->step.num)), actual;
    int si = f->sym;
    if ((((((((vm->symc_code == vm->code) && (vm->symc_gen == vm->sym_gen)) &&
             (si >= 0)) &&
            (si < vm->symc_n)) &&
           (vm->symc_type[si] == VT_FLOAT)) &&
          isfinite(nv)) &&
         (fabs(nv) <= SG_MBF_MAX))) {
        /* fast path: a single-precision loop variable (same result as below) */
        lv->v.type = VT_FLOAT;
        lv->v.num = ((actual = num_round_inline(nv)));
        lv->v.len = 0;
    } else {
        Value nvv = value_num(nv);
        vm_symbol_write(vm, f->sym, (&nvv));
        actual = vm_symbol_var(vm, f->sym)->v.num;
    }

    bool go;
    if ((f->step.num > 0))
        go = ((actual <= f->limit.num));
    else if ((f->step.num < 0))
        go = ((actual >= f->limit.num));
    else
        go = ((actual != f->limit.num));

    if (go) {
        cx->pc = f->body_pc;
    } else {
        vm->sp = fi;
    }
}

static void do_open(VM *vm, const ExecCtx *cx, const Instr *in) {
    Value path = vm->regs[(cx->base + in->a)];
    if ((path.type != VT_STRING))
        vm_error(vm, ERR_TM);
    char name[BASIC_MAX_STR + 1];
    int plen = (((path.len < BASIC_MAX_STR) ? path.len : BASIC_MAX_STR));
    memcpy(name, path.s, (size_t)plen);
    name[plen] = 0;

    Value fv = vm->regs[(cx->base + in->b)];
    if (((fv.type == VT_STRING) || (fv.type == VT_NULL)))
        vm_error(vm, ERR_TM);
    int n = (int)trunc(fv.num);
    if (((n < 1) || (n > BASIC_MAX_FILES)))
        vm_error(vm, ERR_FC);

    int len = 128;
    if ((in->dst >= 0)) {
        Value lv = vm->regs[(cx->base + in->dst)];
        if (((lv.type == VT_STRING) || (lv.type == VT_NULL)))
            vm_error(vm, ERR_TM);
        len = (int)trunc(lv.num);
    }
    bool ok = (((in->imm == 0) ? file_open_random(vm, n, name, len)
                               : file_open_sequential(vm, n, name, in->imm)));
    if ((!ok)) {
        vm_puts(vm, "?FILE ERROR");
        vm_newline(vm);
    }
}

static void do_chain(VM *vm, const ExecCtx *cx, const Instr *in) {
    Value pv = vm->regs[(cx->base + in->a)];
    if ((pv.type != VT_STRING))
        vm_error(vm, ERR_TM);
    char path[BASIC_MAX_STR + 1];
    int n = (((pv.len < BASIC_MAX_STR) ? pv.len : BASIC_MAX_STR));
    memcpy(path, pv.s, (size_t)n);
    path[n] = 0;

    bool share_all = (((in->imm & 1) != 0));
    bool has_delete = (((in->imm & 2) != 0));
    int line = in->dst;
    int del_start = (int)((uint32_t)in->b >> 16);
    int del_end = (int)((uint32_t)in->b & 0xFFFF);

    int nsaved = ((share_all ? 0 : vm->ncommon));
    CommonVar *names = NULL;
    Value *vals = NULL;
    if ((nsaved > 0)) {
        names = malloc(((size_t)nsaved * sizeof(*names)));
        vals = malloc(((size_t)nsaved * sizeof(*vals)));
        if (((!names) || (!vals)))
            vm_error(vm, ERR_OM);
        for (int i = 0; (i < nsaved); (i++)) {
            names[i] = vm->common[i];
            const Var *v = var_find(vm, names[i].name, names[i].type);
            if (v)
                vals[i] = v->v;
            else if ((names[i].type == VT_VARIANT))
                vals[i] = value_empty();
            else if ((names[i].type == VT_STRING))
                vals[i] = value_str("", 0);
            else
                vals[i] = value_num(0.0);
        }
    }

    if (((!vm->host.load_replace) ||
         (!vm->host.load_replace(vm->host.ctx, path)))) {
        free(names);
        free(vals);
        vm_puts(vm, "?FILE ERROR");
        vm_newline(vm);
        return;
    }
    if ((has_delete && vm->host.delete_range))
        vm->host.delete_range(vm->host.ctx, del_start, del_end);

    free(vm->fnrt);
    vm->fnrt = NULL;
    vm->nfnrt = 0;
    vm->fnrtcap = 0;

    if ((!share_all)) {
        vars_clear(vm);
        arrays_clear(vm);
        decls_clear(vm);
        vm_objects_clear(vm);
        for (int i = 0; (i < 26); (i++))
            vm->def_type[i] = VT_FLOAT;
        vm->sym_gen++;
        for (int i = 0; (i < nsaved); (i++)) {
            Var *v = var_find_or_create(vm, names[i].name, names[i].type);
            v->v = vals[i];
            var_declare_type(vm, names[i].name, names[i].type);
        }
    }
    free(names);
    free(vals);

    vm->sp = 0;
    vm->data_cursor = 0;
    vm->cont_valid = false;
    vm->trap_active = false;
    vm->handling_error = false;
    vm->array_base = 0;
    vm->trace = false;
    vm->nctx = 0;
    vm->reg_top = vm->code->max_regs;
    ensure_regs(vm, vm->code->max_regs);

    int pc = 0;
    if ((line >= 0)) {
        pc = code_find_pc(vm->code, (uint16_t)line);
        if ((pc < 0))
            vm_error(vm, ERR_UL);
    }
    vm->ctx[0].ins = vm->code->ins;
    vm->ctx[0].nins = vm->code->nins;
    vm->ctx[0].pc = pc;
    vm->ctx[0].base = 0;
    vm->ctx[0].ret_pc = -1;
    vm->ctx[0].param_sym = -1;
    vm->ctx[0].has_param = false;
    vm->nctx = 1;
}

static void do_platform(VM *vm, const ExecCtx *cx, const Instr *in) {
    switch (in->op) {
    case OP_FILES: {
        const char *dir = ".";
        char path[BASIC_MAX_STR + 1];
        if ((in->a >= 0)) {
            Value *v = (&vm->regs[(cx->base + in->a)]);
            if ((v->type != VT_STRING))
                vm_error(vm, ERR_TM);
            int n = (((v->len < BASIC_MAX_STR) ? v->len : BASIC_MAX_STR));
            memcpy(path, v->s, (size_t)n);
            path[n] = 0;
            dir = path;
        }
        void *d = vm->target->dir_open(vm->target->ctx, dir);
        if ((!d)) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
            return;
        }
        const char *name;
        while (((name = vm->target->dir_next(vm->target->ctx, d)) != NULL)) {
            vm_puts(vm, name);
            vm_newline(vm);
        }
        vm->target->dir_close(vm->target->ctx, d);
        return;
    }
    case OP_KILL:
    case OP_MKDIR:
    case OP_RMDIR:
    case OP_CHDIR:
    case OP_SHELL: {
        Value *v = (&vm->regs[(cx->base + in->a)]);
        if ((v->type != VT_STRING))
            vm_error(vm, ERR_TM);
        char path[BASIC_MAX_STR + 1];
        int n = (((v->len < BASIC_MAX_STR) ? v->len : BASIC_MAX_STR));
        memcpy(path, v->s, (size_t)n);
        path[n] = 0;
        int rc = -1;
        if ((in->op == OP_KILL))
            rc = vm->target->remove_file(vm->target->ctx, path);
        else if ((in->op == OP_MKDIR))
            rc = vm->target->make_dir(vm->target->ctx, path);
        else if ((in->op == OP_RMDIR))
            rc = vm->target->remove_dir(vm->target->ctx, path);
        else if ((in->op == OP_CHDIR))
            rc = vm->target->change_dir(vm->target->ctx, path);
        else if ((in->op == OP_SHELL)) {
            vm->target->flush(vm->target->ctx);
            rc = vm->target->run_shell(vm->target->ctx, path);
        }
        if (((rc != 0) && (in->op != OP_SHELL))) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
        }
        return;
    }
    case OP_NAME: {
        Value *a = (&vm->regs[(cx->base + in->a)]);
        Value *b = (&vm->regs[(cx->base + in->b)]);
        if (((a->type != VT_STRING) || (b->type != VT_STRING)))
            vm_error(vm, ERR_TM);
        char from[BASIC_MAX_STR + 1], to[BASIC_MAX_STR + 1];
        int n = (((a->len < BASIC_MAX_STR) ? a->len : BASIC_MAX_STR));
        memcpy(from, a->s, (size_t)n);
        from[n] = 0;
        n = (((b->len < BASIC_MAX_STR) ? b->len : BASIC_MAX_STR));
        memcpy(to, b->s, (size_t)n);
        to[n] = 0;
        if ((vm->target->rename_file(vm->target->ctx, from, to) != 0)) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
        }
        return;
    }
    case OP_SYSTEM: {
        int code = 0;
        if ((in->a >= 0))
            code = (int)trunc(vm->regs[(cx->base + in->a)].num); // SYSTEM n
        vm->target->flush(vm->target->ctx);
        vm->target->exit_process(vm->target->ctx, code);
        return;
    }
    case OP_CLS:
        if (vm->target->clear_screen)
            vm->target->clear_screen(vm->target->ctx);
        else
            vm_puts(vm, "\033[2J\033[H");
        return;
    case OP_LOCATE: {
        const Value *rv = (&vm->regs[(cx->base + in->a)]);
        int row = (int)trunc(rv->num);
        int col = 1;
        if ((in->b >= 0))
            col = (int)trunc(vm->regs[(cx->base + in->b)].num);
        if ((row < 1))
            row = 1;
        if ((col < 1))
            col = 1;
        vm_printf(vm, "\033[%d;%dH", row, col);
        return;
    }
    case OP_COLOR: {
        const Value *fv = (&vm->regs[(cx->base + in->a)]);
        int f = (int)trunc(fv->num);
        int bg = -1;
        if ((in->b >= 0))
            bg = (int)trunc(vm->regs[(cx->base + in->b)].num);
        if ((vm->target->set_color &&
             (vm->target->set_color(vm->target->ctx, f, bg) == 0)))
            return;
        if ((bg >= 0))
            vm_printf(vm, "\033[%d;%dm", (30 + (f & 7)), (40 + (bg & 7)));
        else
            vm_printf(vm, "\033[%dm", (30 + (f & 7)));
        return;
    }
    case OP_TEXTATTR: {
        const Value *a = (&vm->regs[(cx->base + in->a)]);
        if (((a->type == VT_STRING) || (a->type == VT_OBJECT)))
            vm_error(vm, ERR_TM);
        if (vm->target->set_text_attr)
            vm->target->set_text_attr(vm->target->ctx, (unsigned)trunc(a->num));
        return;
    }
    case OP_WIDTH: {
        const Value *v = (&vm->regs[(cx->base + in->a)]);
        int w = (int)trunc(v->num);
        if (((w < 16) || (w > 4096)))
            vm_error(vm, ERR_FC);
        vm->width = w;
        return;
    }
    case OP_BEEP:
        vm_putc(vm, '\a');
        return;
    case OP_SOUND:
    case OP_PLAY:
        vm_putc(vm, '\a');
        return;
    case OP_OUT:
        return;
    case OP_SCREEN: {
        const Value *v = (&vm->regs[(cx->base + in->a)]);
        int mode = (int)trunc(v->num);
        if ((in->b >= 0))
            mode |= (int)trunc(vm->regs[(cx->base + in->b)].num);
        if ((((mode & 0xFF) > 9) ||
             (vm->target->set_screen_mode &&
              (vm->target->set_screen_mode(vm->target->ctx, mode) != 0))))
            vm_error(vm, ERR_FC);
        return;
    }
    case OP_PSET: {
        int x = (int)trunc(vm->regs[(cx->base + in->a)].num);
        int y = (int)trunc(vm->regs[(cx->base + in->b)].num);
        int color =
            (((in->imm >= 0) ? (int)trunc(vm->regs[(cx->base + in->imm)].num)
                             : 15));
        if (((!vm->target->pset) ||
             (vm->target->pset(vm->target->ctx, x, y, color) != 0)))
            vm_error(vm, ERR_FC);
        return;
    }
    case OP_ENVIRON: {
        Value *v = (&vm->regs[(cx->base + in->a)]);
        if ((v->type != VT_STRING))
            vm_error(vm, ERR_TM);
        char s[BASIC_MAX_STR + 1];
        int n = (((v->len < BASIC_MAX_STR) ? v->len : BASIC_MAX_STR));
        memcpy(s, v->s, (size_t)n);
        s[n] = 0;
        char *eq = strchr(s, '=');
        if (eq) {
            *eq = 0;
            vm->target->setenv(vm->target->ctx, s, (eq + 1));
        } else {
            vm->target->unsetenv(vm->target->ctx, s);
        }
        return;
    }
    default:
        return;
    }
}

/* The rarer instructions (sgnano, 2026-11-01): split out of exec_loop so that the
 * hot loop is small and stays in the XIP cache with the data.  Returns 1 when
 * exec_loop must return. */
static __attribute__((noinline)) int exec_op(VM *vm, ExecCtx *cx, Instr *in) {
    /* a call or return changes vm->ctx; the loop in exec_loop takes the
     * current context again after this returns, so cx is not updated here */
#define R(i) (vm->regs[cx->base + (i)])
    switch (in->op) {
    case OP_HALT:
        vm->normal_end = ((in->imm != 0));
        vm->in_run = false;
        return 1;
    case OP_NOP:
        break;
    case OP_LOADK:
        if (((in->imm < 0) || (in->imm >= vm->code->nconsts)))
            vm_error(vm, ERR_SN);
        value_set((&R(in->dst)), (&vm->code->consts[in->imm]));
        break;
    case OP_LOADVAR:
        value_set((&R(in->dst)), (&vm_symbol_var(vm, in->a)->v));
        break;
    case OP_STOREVAR:
        vm_symbol_write(vm, in->a, (&R(in->b)));
        break;
    case OP_DECLARE:
        if (((in->a >= 0) && (in->a < vm->code->nsyms))) {
            const Sym *sym = (&vm->code->syms[in->a]);
            var_declare_type(vm, sym->name, (VarType)in->imm);
            if ((in->dst > 0)) {
                Var *v = vm_symbol_var(vm, in->a);
                v->type_id = in->dst;
                if ((in->imm == VT_OBJECT))
                    v->v = value_object(0);
            }
        }
        break;
    case OP_DEF_TYPE: {
        uint32_t mask = (uint32_t)in->a;
        for (int i = 0; (i < 26); (i++))
            if ((mask & (1u << i)))
                vm->def_type[i] = (VarType)in->imm;
        vm->sym_gen++;
        break;
    }
    case OP_MOV:
        value_set((&R(in->dst)), (&R(in->a)));
        break;
    case OP_ADD:
    case OP_SUB:
    case OP_MUL:
    case OP_DIV:
    case OP_IDIV:
    case OP_MOD:
    case OP_POW:
    case OP_AND:
    case OP_OR:
    case OP_XOR:
    case OP_EQV:
    case OP_IMP:
    case OP_EQ:
    case OP_NE:
    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE: {
        /* binary_op only changes its operands when one is EMPTY; copy
             * them (header-sized) only then.  Values are ~280 bytes. */
        Value *lp = (&R(in->a)), *rp = (&R(in->b));
        Value lt, rt;
        if (((lp->type == VT_EMPTY) || (rp->type == VT_EMPTY))) {
            value_set((&lt), lp);
            value_set((&rt), rp);
            lp = (&lt);
            rp = (&rt);
        }
        Value res = binary_op(vm, in->op, lp, rp);
        value_set((&R(in->dst)), (&res));
        break;
    }
    case OP_NEG: {
        Value v = R(in->a);
        if (((v.type == VT_STRING) || (v.type == VT_NULL)))
            vm_error(vm, ERR_TM);
        R(in->dst) = (((v.type == VT_DOUBLE) ? value_double((-v.num))
                                             : mknum(vm, (-v.num))));
        break;
    }
    case OP_NOT: {
        int16_t i;
        value_to_int16(vm, (&R(in->a)), (&i));
        R(in->dst) = value_int((int16_t)(~i));
        break;
    }
    case OP_JMP:
        if (((in->imm < 0) || (in->imm >= cx->nins)))
            vm_error(vm, ERR_US);
        cx->pc = in->imm;
        break;
    case OP_JZ:
        if ((!value_truth((&R(in->a)))))
            cx->pc = in->imm;
        break;
    case OP_JNZ:
        if (value_truth((&R(in->a))))
            cx->pc = in->imm;
        break;
    case OP_CALL: {
        Value args[8];
        int argc = in->imm;
        if (((argc < 0) || (argc > 8)))
            vm_error(vm, ERR_SN);
        for (int i = 0; (i < argc); (i++))
            value_set((&args[i]), (&R((in->b + i))));
        Value res = vm_builtin(vm, (BuiltinId)in->a, args, argc);
        value_set((&R(in->dst)), (&res));
        break;
    }
    case OP_CALL_USER: {
        int fn = in->imm;
        if (((fn < 0) || (fn >= vm->code->nfns)))
            vm_error(vm, ERR_UF);
        FnDef *fd = (&vm->code->fns[fn]);
        if ((fnrt_find(vm, fd->name) != fn))
            vm_error(vm, ERR_UF);
        if ((vm->fn_depth >= BASIC_MAX_FN_DEPTH))
            vm_error(vm, ERR_ST);
        if ((in->b < 1))
            vm_error(vm, ERR_SN);
        Value arg = R(in->a);
        int newbase = vm->reg_top;
        ensure_regs(vm, (newbase + fd->max_regs));
        vm->reg_top = ((newbase + fd->max_regs));
        ensure_ctx(vm, (vm->nctx + 1));
        ExecCtx *cx2 = (&vm->ctx[(vm->nctx++)]);
        memset(cx2, 0,
               sizeof(*cx2)); /* the string collector reads the saved values */
        cx2->ins = fd->code;
        cx2->nins = fd->ncode;
        cx2->pc = 0;
        cx2->base = newbase;
        cx2->ret_pc = cx->pc;
        cx2->ret_dst = in->dst;
        cx2->ret_line = in->line;
        cx2->param_sym = fd->param_sym;
        cx2->has_param = ((fd->param_sym >= 0));
        if (cx2->has_param) {
            const Var *pv = vm_symbol_var(vm, fd->param_sym);
            cx2->old_param = pv->v;
            vm_symbol_write(vm, fd->param_sym, (&arg));
        }
        vm->fn_depth++;
        break;
    }
    case OP_RET_VALUE: {
        if ((vm->nctx <= 1))
            vm_error(vm, ERR_UF);
        const ExecCtx *cx2 = (&vm->ctx[(vm->nctx - 1)]);
        Value out = R(in->a);
        if (cx2->has_param) {
            Var *pv = vm_symbol_var(vm, cx2->param_sym);
            pv->v = cx2->old_param;
        }
        int parent_dst = cx2->ret_dst;
        vm->reg_top = cx2->base;
        vm->nctx--;
        if ((vm->fn_depth > 0))
            vm->fn_depth--;
        const ExecCtx *parent = (&vm->ctx[(vm->nctx - 1)]);
        vm->regs[(parent->base + parent_dst)] = out;
        break;
    }
    case OP_ARRAY_GET: {
        LValue lv;
        lv.sym = in->a;
        lv.nidx = in->imm;
        lv.idxbase = in->b;
        lv.obj_reg = -1;
        lv.field_const = -1;
        R(in->dst) = vm_lvalue_read(vm, (&lv), cx->base);
        break;
    }
    case OP_ARRAY_SET: {
        LValue lv;
        lv.sym = in->a;
        lv.nidx = in->imm;
        lv.idxbase = in->b;
        lv.obj_reg = -1;
        lv.field_const = -1;
        Value v = R(in->dst);
        vm_lvalue_write(vm, (&lv), cx->base, (&v));
        break;
    }
    case OP_DIM: {
        const Sym *sym = (&vm->code->syms[in->a]);
        VarType type =
            in->dst >= 0 ? (VarType)in->dst : vm_symbol_type(vm, sym);
        const Array *old = array_find(vm, sym->name, type);
        if (old)
            vm_error(vm, ERR_DD);
        uint16_t dims[BASIC_MAX_DIMS] = {0};
        int nd = in->imm;
        if (((nd <= 0) || (nd > BASIC_MAX_DIMS)))
            vm_error(vm, ERR_BS);
        for (int i = 0; (i < nd); (i++)) {
            Value v = R((in->b + i));
            if (((v.type == VT_STRING) || (v.type == VT_NULL)))
                vm_error(vm, ERR_TM);
            double d = trunc(v.num);
            if (((d < (double)vm->array_base) || (d > 32767.0)))
                vm_error(vm, ERR_FC);
            dims[i] = (uint16_t)d;
        }
        Array *a = array_create(vm, sym->name, type, nd, dims, vm->array_base);
        if (a)
            a->type_id = sym->type_id;
        if ((in->dst >= 0))
            var_declare_type(vm, sym->name, type);
        break;
    }
    case OP_ERASE: {
        const Sym *sym = (&vm->code->syms[in->a]);
        VarType type = vm_symbol_type(vm, sym);
        for (int i = (vm->narrays - 1); (i >= 0); (i--)) {
            if (((!strcmp(vm->arrays[i].name, sym->name)) &&
                 (vm->arrays[i].type == type))) {
                arrays_erase(vm, i);
                break;
            }
        }
        break;
    }
    case OP_OPTION: {
        double d = trunc(R(in->a).num);
        if (((d != 0.0) && (d != 1.0)))
            vm_error(vm, ERR_FC);
        vm->array_base = (int)d;
        break;
    }
    case OP_VARPTR: {
        const Sym *sym = (&vm->code->syms[in->a]);
        int index;
        if ((in->imm & 0x10000)) {
            /* array pointer form: return the array descriptor index */
            const Array *a =
                vm_symbol_array(vm, in->a, (in->imm & 0xFFFF), true);
            index = (int)(a - vm->arrays);
        } else {
            const Var *v = vm_symbol_var(vm, in->a);
            index = (int)(v - vm->vars);
        }
        if ((in->imm & 0x20000)) {
            const char s[3] = {(char)vm_symbol_type(vm, sym),
                               (char)(index & 0xFF),
                               (char)((index >> 8) & 0xFF)};
            R(in->dst) = value_str(s, 3);
        } else {
            R(in->dst) = value_num((double)index);
        }
        break;
    }
    case OP_NEWOBJ: {
        int handle = vm_new_object(vm, in->imm);
        R(in->dst) = value_object(handle);
        const TypeDef *td = (&vm->code->types[in->imm]);
        if ((td->init_proc >= 0))
            push_proc_call(vm, cx, td->init_proc, -1, handle, -1);
        break;
    }
    case OP_MACHINE: {
        SgObject *o = vm_object_at(vm, vm->machine_obj);
        if (((!o) || (!vm_is_machine(vm, o->type_id)))) {
            vm->machine_obj = vm_new_object(vm, in->imm);
            o = vm_object_at(vm, vm->machine_obj);
        }
        (void)o;
        R(in->dst) = value_object(vm->machine_obj);
        break;
    }
    case OP_SOUNDOBJ: {
        SgObject *o = vm_object_at(vm, vm->sound_obj);
        if (((!o) || (!vm_is_sound(vm, o->type_id)))) {
            vm->sound_obj = vm_new_object(vm, in->imm);
            o = vm_object_at(vm, vm->sound_obj);
        }
        (void)o;
        R(in->dst) = value_object(vm->sound_obj);
        break;
    }
    case OP_SHEETOBJ: {
        SgObject *o = vm_object_at(vm, vm->sheet_obj);
        if (((!o) || (!vm_is_sheet(vm, o->type_id)))) {
            vm->sheet_obj = vm_new_object(vm, in->imm);
            o = vm_object_at(vm, vm->sheet_obj);
        }
        (void)o;
        R(in->dst) = value_object(vm->sheet_obj);
        break;
    }
    case OP_SOCKETOBJ: {
        SgObject *o = vm_object_at(vm, vm->socket_obj);
        if (((!o) || (!vm_is_socket(vm, o->type_id)))) {
            vm->socket_obj = vm_new_object(vm, in->imm);
            o = vm_object_at(vm, vm->socket_obj);
        }
        (void)o;
        R(in->dst) = value_object(vm->socket_obj);
        break;
    }
    case OP_GETFIELD: {
        Value ov = R(in->a);
        if (((ov.type != VT_OBJECT) || (ov.obj == 0)))
            vm_error(vm, ERR_FC);
        SgObject *o = vm_object_at(vm, ov.obj);
        if ((!o))
            vm_error(vm, ERR_FC);
        const char *name = vm->code->consts[in->imm].s;
        if (vm_is_machine(vm, o->type_id)) {
            Value mv;
            if ((!vm_machine_get(vm, name, (&mv))))
                vm_error(vm, ERR_UF);
            R(in->dst) = mv;
            break;
        }
        if (vm_is_sound(vm, o->type_id)) {
            Value sv;
            if ((!vm_sound_get(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            R(in->dst) = sv;
            break;
        }
        if (vm_is_sheet(vm, o->type_id)) {
            Value sv;
            if ((!vm_sheet_get(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            R(in->dst) = sv;
            break;
        }
        if (vm_is_socket(vm, o->type_id)) {
            Value sv;
            if ((!vm_socket_get(vm, o, name, (&sv))))
                vm_error(vm, ERR_UF);
            R(in->dst) = sv;
            break;
        }
        int fi = vm_find_field(vm, o->type_id, name);
        if ((fi < 0))
            vm_error(vm, ERR_UF);
        R(in->dst) = o->fields[fi];
        break;
    }
    case OP_SETFIELD: {
        Value ov = R(in->a);
        if (((ov.type != VT_OBJECT) || (ov.obj == 0)))
            vm_error(vm, ERR_FC);
        SgObject *o = vm_object_at(vm, ov.obj);
        if ((!o))
            vm_error(vm, ERR_FC);
        const char *name = vm->code->consts[in->imm].s;
        if (vm_is_machine(vm, o->type_id)) {
            Value mv = R(in->b);
            if ((!vm_machine_set(vm, name, (&mv))))
                vm_error(vm, ERR_UF);
            break;
        }
        if (vm_is_sound(vm, o->type_id)) {
            Value sv = R(in->b);
            if ((!vm_sound_set(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            break;
        }
        if (vm_is_sheet(vm, o->type_id)) {
            Value sv = R(in->b);
            if ((!vm_sheet_set(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            break;
        }
        if (vm_is_socket(vm, o->type_id)) {
            Value sv = R(in->b);
            if ((!vm_socket_set(vm, o, name, (&sv))))
                vm_error(vm, ERR_UF);
            break;
        }
        int fi = vm_find_field(vm, o->type_id, name);
        if ((fi < 0))
            vm_error(vm, ERR_UF);
        const FieldDef *fd = (&vm->code->types[o->type_id].fields[fi]);
        Value v = R(in->b);
        assign_typed(vm, fd->type, (&o->fields[fi]), (&v));
        o->fields[fi].obj = v.obj;
        break;
    }
    case OP_CALL_PROC: {
        CallSpec *spec = (&vm->code->callspecs[in->a]);
        push_proc_call(vm, cx, in->imm, in->a, 0, in->dst);
        (void)spec;
        break;
    }
    case OP_CALL_METHOD: {
        const CallSpec *spec = (&vm->code->callspecs[in->imm]);
        Value ov = vm->regs[(cx->base + spec->obj_reg)];
        if (((ov.type != VT_OBJECT) || (ov.obj == 0)))
            vm_error(vm, ERR_FC);
        SgObject *o = vm_object_at(vm, ov.obj);
        if ((!o))
            vm_error(vm, ERR_FC);
        const char *name = vm->code->consts[spec->name_const].s;
        if (vm_is_machine(vm, o->type_id)) {
            Value result;
            if ((!vm_machine_call(vm, name, spec, cx, (&result))))
                vm_error(vm, ERR_UF);
            if ((in->dst >= 0))
                vm->regs[(cx->base + in->dst)] = result;
            break;
        }
        if (vm_is_sound(vm, o->type_id)) {
            Value result;
            if ((!vm_sound_call(vm, name, spec, cx, (&result))))
                vm_error(vm, ERR_UF);
            if ((in->dst >= 0))
                vm->regs[(cx->base + in->dst)] = result;
            break;
        }
        if (vm_is_sheet(vm, o->type_id)) {
            Value result;
            if ((!vm_sheet_call(vm, name, spec, cx, (&result))))
                vm_error(vm, ERR_UF);
            if ((in->dst >= 0))
                vm->regs[(cx->base + in->dst)] = result;
            break;
        }
        if (vm_is_socket(vm, o->type_id)) {
            Value result;
            if ((!vm_socket_call(vm, o, name, spec, cx, (&result))))
                vm_error(vm, ERR_UF);
            if ((in->dst >= 0))
                vm->regs[(cx->base + in->dst)] = result;
            break;
        }
        int proc = vm_find_method(vm, o->type_id, name);
        if ((proc < 0))
            vm_error(vm, ERR_UF);
        push_proc_call(vm, cx, proc, in->imm, ov.obj, in->dst);
        break;
    }
    case OP_SETRET:
        vm->ctx[(vm->nctx - 1)].ret_value = R(in->a);
        break;
    case OP_PROC_EXIT: {
        ExecCtx *cx2 = (&vm->ctx[(vm->nctx - 1)]);
        if ((in->a >= 0))
            cx2->ret_value = R(in->a);
        for (int i = 0; (i < cx2->nparams); (i++)) {
            Var *v = vm_symbol_var(vm, cx2->param_syms[i]);
            if ((cx2->param_lv[i] >= 0))
                vm_lvalue_write(vm, (&cx2->param_lvalue[i]),
                                cx2->param_argbase[i], (&v->v));
            v->v = cx2->param_old[i];
        }
        if (cx2->has_me) {
            Var *m = vm_symbol_var(vm, cx2->me_sym);
            m->v = cx2->me_old;
        }
        Value result = cx2->ret_value;
        int dst = cx2->ret_dst;
        vm->reg_top = cx2->base;
        vm->nctx--;
        if ((vm->fn_depth > 0))
            vm->fn_depth--;
        const ExecCtx *parent = (&vm->ctx[(vm->nctx - 1)]);
        if ((dst >= 0))
            vm->regs[(parent->base + dst)] = result;
        break;
    }
    case OP_REDIM: {
        const Sym *sym = (&vm->code->syms[in->a]);
        VarType type =
            in->dst >= 0 ? (VarType)in->dst : vm_symbol_type(vm, sym);
        int nd = ((in->imm & 0xFF));
        bool preserve = (((in->imm & 0x100) != 0));
        uint16_t dims[BASIC_MAX_DIMS] = {0};
        if (((nd < 0) || (nd > BASIC_MAX_DIMS)))
            vm_error(vm, ERR_BS);
        for (int i = 0; (i < nd); (i++)) {
            Value v = R((in->b + i));
            if (((v.type == VT_STRING) || (v.type == VT_OBJECT)))
                vm_error(vm, ERR_TM);
            double d = trunc(v.num);
            if (((d < (double)vm->array_base) || (d > 32767.0)))
                vm_error(vm, ERR_FC);
            dims[i] = (uint16_t)d;
        }
        array_redim(vm, sym->name, type, sym->type_id, nd, dims, vm->array_base,
                    preserve);
        break;
    }
    case OP_LBOUND:
    case OP_UBOUND: {
        Sym *sym = (&vm->code->syms[in->a]);
        const Array *a = vm_symbol_array(vm, in->a, 0, false);
        if ((!a))
            vm_error(vm, ERR_BS);
        int dim = 0;
        if ((in->imm >= 0)) {
            double d = trunc(R(in->imm).num);
            if (((d < 1) || (d > a->ndims)))
                vm_error(vm, ERR_BS);
            dim = (((int)d - 1));
        }
        R(in->dst) =
            value_int(((in->op == OP_LBOUND) ? a->base : a->dims[dim]));
        (void)sym;
        break;
    }
    case OP_PRINT_BEGIN:
        vm_print_begin(vm, in->a, in->imm, in->b, cx->base);
        break;
    case OP_PRINT_ITEM:
        vm_print_item(vm, in->imm, in->a, cx->base);
        break;
    case OP_PRINT_END:
        vm_print_end(vm);
        break;
    case OP_INPUT:
        vm_input_exec(vm, in->imm, in->dst, cx->base);
        break;
    case OP_READ:
        vm_read_exec(vm, in->imm, in->a, cx->base);
        break;
    case OP_RESTORE:
        vm->data_cursor = (((in->imm >= 0) ? in->imm : 0));
        vm->data_line = 0;
        break;
    case OP_FOR:
        do_for(vm, cx, in);
        break;
    case OP_NEXT:
        do_next(vm, cx, in->a);
        break;
    case OP_GOSUB:
        do_gosub(vm, cx, in->imm);
        break;
    case OP_RETURN: {
        int i = ((vm->sp - 1));
        while (((i >= 0) && (vm->frames[i].kind != 1)))
            i--;
        if ((i < 0))
            vm_error(vm, ERR_RG);
        int ret = (((in->imm >= 0) ? in->imm : vm->frames[i].ret_pc));
        vm->sp = i;
        cx->pc = ret;
        break;
    }
    case OP_ON: {
        if (((in->imm < 0) || (in->imm >= vm->code->ntargets)))
            vm_error(vm, ERR_SN);
        TargetList *tl = (&vm->code->targets[in->imm]);
        Value iv = R(in->a);
        if (((iv.type == VT_STRING) || (iv.type == VT_NULL)))
            vm_error(vm, ERR_TM);
        double d = trunc(iv.num);
        if (((d < 0.0) || (d > 255.0)))
            vm_error(vm, ERR_FC);
        int which = (int)d;
        if (((which >= 1) && (which <= tl->n))) {
            int target = tl->pc[(which - 1)];
            if ((target < 0))
                vm_error(vm, ERR_US);
            if ((in->b == 1))
                do_gosub(vm, cx, target);
            else
                cx->pc = target;
        }
        break;
    }
    case OP_END:
        save_cont(vm, cx);
        vm->normal_end = true;
        vm->in_run = false;
        return 1;
    case OP_STOP:
        save_cont(vm, cx);
        vm->normal_end = false;
        if ((vm->out_col != 0))
            vm_newline(vm);
        if ((in->line != 0xffff))
            vm_printf(vm, "BREAK IN %u\n", (unsigned)in->line);
        else
            vm_puts(vm, "BREAK\n");
        vm->in_run = false;
        return 1;
    case OP_CONT:
        if ((!vm->cont_valid))
            vm_error(vm, ERR_CN);
        vm->code = vm->cont_code;
        vm->ctx[0].ins = vm->code->ins;
        vm->ctx[0].nins = vm->code->nins;
        vm->ctx[0].pc = vm->cont_pc;
        vm->ctx[0].base = 0;
        vm->nctx = 1;
        vm->reg_top = vm->code->max_regs;
        ensure_regs(vm, vm->code->max_regs);
        vm->cont_valid = false;
        vm->in_run = true;
        vm->normal_end = false;
        break;
    case OP_ON_ERROR:
        vm->trap_active = ((in->imm >= 0));
        vm->trap_pc = in->imm;
        break;
    case OP_RESUME: {
        if ((!vm->handling_error))
            vm_error(vm, ERR_RW);
        vm->nctx = 1;
        vm->ctx[0].ins = vm->code->ins;
        vm->ctx[0].nins = vm->code->nins;
        vm->ctx[0].base = 0;
        vm->ctx[0].param_sym = -1;
        vm->ctx[0].has_param = false;
        vm->reg_top = vm->code->max_regs;
        if ((in->dst == 2))
            vm->ctx[0].pc = in->imm;
        else if ((in->dst == 1)) {
            int pc = code_line_pc_after(vm->code, vm->error_resume_line);
            if ((pc < 0))
                vm_error(vm, ERR_NR);
            vm->ctx[0].pc = pc;
        } else {
            vm->ctx[0].pc = vm->error_resume_pc;
        }
        vm->handling_error = false;
        vm->sp = 0;
        vm->nctx = 1;
        break;
    }
    case OP_ERROR: {
        int code;
        if ((in->a >= 0)) {
            Value v = R(in->a);
            if (((v.type == VT_STRING) || (v.type == VT_NULL)))
                vm_error(vm, ERR_TM);
            code = (int)trunc(v.num);
        } else {
            code = in->imm;
        }
        vm_error_at(vm, (ErrCode)code, in->line);
    }
    case OP_DEF_FN:
        fnrt_define(vm, in->a);
        break;
    case OP_COMMON: {
        const Sym *sym = (&vm->code->syms[in->a]);
        common_add(vm, sym->name, vm_symbol_type(vm, sym));
        break;
    }
    case OP_OPEN:
        do_open(vm, cx, in);
        break;
    case OP_CLOSE: {
        Value v = R(in->a);
        int n = (int)trunc(v.num);
        if (((n < 1) || (n > BASIC_MAX_FILES)))
            vm_error(vm, ERR_FC);
        file_close(vm, n);
        break;
    }
    case OP_CLOSE_ALL:
        files_close_all(vm);
        break;
    case OP_FIELD_BEGIN: {
        Value v = R(in->a);
        int n = (int)trunc(v.num);
        if (((n < 1) || (n > BASIC_MAX_FILES)))
            vm_error(vm, ERR_FC);
        vm->files[(n - 1)].nfields = 0;
        vm->field_file = n;
        break;
    }
    case OP_FIELD_ADD:
        vm_field_add(vm, vm->field_file, in->a, in->imm, cx->base);
        break;
    case OP_FIELD_END:
        break;
    case OP_LSET:
        vm_lset(vm, in->imm, in->a, (in->b != 0), cx->base);
        break;
    case OP_PUT:
    case OP_GET: {
        Value fv = R(in->a);
        int n = (int)trunc(fv.num);
        if (((n < 1) || (n > BASIC_MAX_FILES)))
            vm_error(vm, ERR_FC);
        long rec = -1;
        if ((in->b >= 0)) {
            Value rv = R(in->b);
            rec = (long)trunc(rv.num);
        }
        bool ok = (((in->op == OP_PUT) ? file_put_record(vm, n, rec)
                                       : file_get_record(vm, n, rec)));
        if ((!ok))
            vm_error(vm, ERR_FC);
        break;
    }
    case OP_SWAP: {
        const LValue *a = (&vm->code->lvalues[in->a]);
        const LValue *b = (&vm->code->lvalues[in->b]);
        Value va = vm_lvalue_read(vm, a, cx->base);
        Value vb = vm_lvalue_read(vm, b, cx->base);
        vm_lvalue_write(vm, a, cx->base, (&vb));
        vm_lvalue_write(vm, b, cx->base, (&va));
        break;
    }
    case OP_RUN_FILE: {
        Value v = R(in->a);
        if ((v.type != VT_STRING))
            vm_error(vm, ERR_TM);
        char path[BASIC_MAX_STR + 1];
        int n = (((v.len < BASIC_MAX_STR) ? v.len : BASIC_MAX_STR));
        memcpy(path, v.s, (size_t)n);
        path[n] = 0;
        if (((!vm->host.load_replace) ||
             (!vm->host.load_replace(vm->host.ctx, path)))) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
            break;
        }
        vm_reset_runtime(vm);
        vm->nctx = 1;
        vm->ctx[0].ins = vm->code->ins;
        vm->ctx[0].nins = vm->code->nins;
        vm->ctx[0].pc = vm->code->entry;
        vm->ctx[0].base = 0;
        vm->reg_top = vm->code->max_regs;
        ensure_regs(vm, vm->code->max_regs);
        break;
    }
    case OP_RUN_LINE: {
        vm_reset_runtime(vm);
        vm->nctx = 1;
        vm->ctx[0].ins = vm->code->ins;
        vm->ctx[0].nins = vm->code->nins;
        vm->ctx[0].pc = in->imm;
        vm->ctx[0].base = 0;
        vm->reg_top = vm->code->max_regs;
        ensure_regs(vm, vm->code->max_regs);
        break;
    }
    case OP_LOAD: {
        Value v = R(in->a);
        if ((v.type != VT_STRING))
            vm_error(vm, ERR_TM);
        char path[BASIC_MAX_STR + 1];
        int n = (((v.len < BASIC_MAX_STR) ? v.len : BASIC_MAX_STR));
        memcpy(path, v.s, (size_t)n);
        path[n] = 0;
        if (((!vm->host.load_replace) ||
             (!vm->host.load_replace(vm->host.ctx, path)))) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
            break;
        }
        vm_reset_runtime(vm);
        vm->in_run = false;
        vm->normal_end = false;
        return 1;
    }
    case OP_SAVE: {
        Value v = R(in->a);
        if ((v.type != VT_STRING))
            vm_error(vm, ERR_TM);
        char path[BASIC_MAX_STR + 1];
        int n = (((v.len < BASIC_MAX_STR) ? v.len : BASIC_MAX_STR));
        memcpy(path, v.s, (size_t)n);
        path[n] = 0;
        if (((!vm->host.save) || (!vm->host.save(vm->host.ctx, path)))) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
        }
        break;
    }
    case OP_LIST:
        if (vm->host.list)
            vm->host.list(vm->host.ctx, in->a, in->b);
        break;
    case OP_NEW:
        if (vm->host.new_program)
            vm->host.new_program(vm->host.ctx);
        vm_reset_runtime(vm);
        vm->normal_end = false;
        vm->in_run = false;
        return 1;
    case OP_CHAIN:
        do_chain(vm, cx, in);
        break;
    case OP_POKE: {
        uint16_t addr = (uint16_t)(int)trunc(R(in->a).num);
        int val = (int)trunc(R(in->b).num);
        if (((val < 0) || (val > 255)))
            vm_error(vm, ERR_FC);
        vm->mem[addr] = (byte)val;
        break;
    }
    case OP_WAIT: {
        uint16_t addr = (uint16_t)(int)trunc(R(in->a).num);
        int mask = (int)trunc(R(in->b).num);
        int xorm = (((in->imm >= 0) ? (int)trunc(R(in->imm).num) : 0));
        while (((vm->mem[addr] ^ (byte)xorm) & (byte)mask) == 0) {
            if (basic_interrupt)
                break;
            if (vm->target->yield)
                vm->target->yield(vm->target->ctx);
        }
        break;
    }
    case OP_NULL:
        vm->nulls = (int)trunc(R(in->a).num);
        break;
    case OP_RANDOMIZE: {
        uint32_t seed;
        if ((in->a < 0)) {
            seed = (((uint32_t)vm->target->wall_time(vm->target->ctx) ^
                     (uint32_t)(uintptr_t)vm));
        } else {
            Value v = R(in->a);
            union {
                double d;
                uint32_t u[2];
            } u;
            u.d = v.num;
            seed = ((u.u[0] ^ (u.u[1] * 2654435761u)));
        }
        vm->rnd_state = ((seed ? seed : 1));
        vm->rnd_last = 0.5;
        break;
    }
    case OP_TRON:
        vm->trace = true;
        break;
    case OP_TROFF:
        vm->trace = false;
        break;
    case OP_CLEAR:
        vars_clear(vm);
        arrays_clear(vm);
        vm->sp = 0;
        vm->data_cursor = 0;
        vm->cont_valid = false;
        for (int i = 0; (i < 26); (i++))
            vm->def_type[i] = VT_FLOAT;
        vm->sym_gen++;
        break;
    case OP_FILES:
    case OP_KILL:
    case OP_NAME:
    case OP_MKDIR:
    case OP_RMDIR:
    case OP_CHDIR:
    case OP_SHELL:
    case OP_SYSTEM:
    case OP_CLS:
    case OP_LOCATE:
    case OP_COLOR:
    case OP_WIDTH:
    case OP_BEEP:
    case OP_SOUND:
    case OP_PLAY:
    case OP_OUT:
    case OP_SCREEN:
    case OP_ENVIRON:
    case OP_PSET:
    case OP_TEXTATTR:
        do_platform(vm, cx, in);
        break;
    case OP_LLIST: {
        SgFile *fp = vm->target->file_open(vm->target->ctx, "LPT1.TXT", "a");
        if ((!fp)) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
            break;
        }
        SgFile *old = vm->redirect;
        int oldcol = vm->out_col;
        vm->redirect = fp;
        vm->out_col = 0;
        if (vm->host.list)
            vm->host.list(vm->host.ctx, 0, BASIC_MAX_LINENO);
        vm->redirect = old;
        vm->out_col = oldcol;
        vm->target->file_close(vm->target->ctx, fp);
        break;
    }
    case OP_LPRINT:
        break;
    default:
        vm_error(vm, ERR_SN);
    }
#undef R
    return 0;
}

/* Where a binary operation's result goes: register dst, or variable dst
 * (BOP_D_VAR: the compiler folded the STOREVAR that followed). */
static inline void bop_store(VM *vm, const ExecCtx *cx, const Instr *in,
                             const Value *v) {
    if (((in->imm > 0) && (in->imm & BOP_D_VAR))) {
        int si = in->dst;
        if (((((((vm->symc_code == vm->code) &&
                 (vm->symc_gen == vm->sym_gen)) &&
                (si >= 0)) &&
               (si < vm->symc_n)) &&
              (vm->symc_type[si] == VT_FLOAT)) &&
             (v->type == VT_FLOAT))) {
            Var *var = sym_var_fast(vm, si); /* already rounded and in range */
            var->v.type = VT_FLOAT;
            var->v.num = v->num;
            var->v.len = 0;
            return;
        }
        vm_symbol_write(vm, si, v);
        return;
    }
    vm->regs[(cx->base + in->dst)] = (*v);
}

static void exec_loop(VM *vm) {
    vm->in_run = true;
    ensure_ctx(vm, 1);
    vm->nctx = 1;
    vm->ctx[0].ins = vm->code->ins;
    vm->ctx[0].nins = vm->code->nins;
    vm->ctx[0].pc = vm->code->entry;
    vm->ctx[0].base = 0;
    vm->ctx[0].ret_pc = -1;
    vm->ctx[0].param_sym = -1;
    vm->ctx[0].has_param = false;
    vm->reg_top = vm->code->max_regs;
    ensure_regs(vm, vm->code->max_regs);

    jmp_buf *old_run = NULL;
    (void)old_run;
    int sig = setjmp(vm->run_jmp);
    if ((sig == 1)) {
        vm->nctx = 1;
        vm->ctx[0].ins = vm->code->ins;
        vm->ctx[0].nins = vm->code->nins;
        vm->ctx[0].base = 0;
        vm->ctx[0].param_sym = -1;
        vm->ctx[0].has_param = false;
        vm->reg_top = vm->code->max_regs;
        ensure_regs(vm, vm->code->max_regs);
        vm->ctx[0].pc = (((vm->trap_pc >= 0) ? vm->trap_pc : 0));
        vm->fn_depth = 0;
    } else if ((sig == 2)) {
        vm->normal_end = false;
        vm->in_run = false;
        return;
    }

    for (;;) {
        if ((sg_str_since_gc > SG_STR_GC_BYTES))
            sg_str_gc(vm); /* a safe point: no C code holds a string here */
        if (basic_interrupt) {
            basic_interrupt = 0;
            ExecCtx *cx = (&vm->ctx[(vm->nctx - 1)]);
            save_cont(vm, cx);
            vm->normal_end = false;
            vm_puts(vm, "BREAK");
            vm_newline(vm);
            vm->in_run = false;
            return;
        }

        if ((vm->nctx <= 0))
            break;
        ExecCtx *cx = (&vm->ctx[(vm->nctx - 1)]);
        if (((cx->pc < 0) || (cx->pc >= cx->nins))) {
            if ((vm->nctx > 1))
                vm_error(vm, ERR_UF);
            vm->normal_end = true;
            break;
        }
        Instr *in = (&cx->ins[(cx->pc++)]);
        if (((in->line != 0xffff) && (in->line != vm->stmt_line))) {
            vm->stmt_line = in->line;
            vm->stmt_pc =
                -1; /* looked up only on an error (vm_stmt_pc): a linear search per line was hot */
            vm->stmt_hint = ((cx->pc - 1));
            if (vm->trace) {
                char buf[32];
                snprintf(buf, sizeof(buf), "[%u]", (unsigned)in->line);
                vm_puts(vm, buf);
            }
        }
        if ((in->line != 0xffff))
            vm->stmt_line = in->line;

#define R(i) (vm->regs[cx->base + (i)])
        switch (in->op) {
        case OP_LOADK:
            if (((in->imm < 0) || (in->imm >= vm->code->nconsts)))
                vm_error(vm, ERR_SN);
            value_set((&R(in->dst)), (&vm->code->consts[in->imm]));
            break;
        case OP_LOADVAR:
            value_set((&R(in->dst)), (&sym_var_fast(vm, in->a)->v));
            break;
        case OP_STOREVAR: {
            /* Fast path: a cached single-precision variable and a number
             * (assign_value does the same rounding and range check). */
            const Value *src = (&R(in->b));
            int si = in->a;
            if (((((((vm->symc_code == vm->code) &&
                     (vm->symc_gen == vm->sym_gen)) &&
                    (si >= 0)) &&
                   (si < vm->symc_n)) &&
                  (vm->symc_type[si] == VT_FLOAT)) &&
                 ((src->type == VT_FLOAT) || (src->type == VT_INT)))) {
                double x = src->num;
                if ((isfinite(x) && (fabs(x) <= SG_MBF_MAX))) {
                    Var *v = sym_var_fast(vm, si);
                    v->v.type = VT_FLOAT;
                    v->v.num = num_round_inline(x);
                    v->v.len = 0;
                    break;
                }
            }
            vm_symbol_write(vm, in->a, src);
            break;
        }
        case OP_MOV:
            value_set((&R(in->dst)), (&R(in->a)));
            break;
        case OP_ADD:
        case OP_SUB:
        case OP_MUL:
        case OP_DIV:
        case OP_IDIV:
        case OP_MOD:
        case OP_POW:
        case OP_AND:
        case OP_OR:
        case OP_XOR:
        case OP_EQV:
        case OP_IMP:
        case OP_EQ:
        case OP_NE:
        case OP_LT:
        case OP_LE:
        case OP_GT:
        case OP_GE: {
            Value *lp, *rp;
            if ((in->imm > 0)) { /* folded operands (BOP_*) */
                int fl = in->imm;
                if ((fl & BOP_A_VAR))
                    lp = (&sym_var_fast(vm, in->a)->v);
                else if ((fl & BOP_A_CONST))
                    lp = (&vm->code->consts[in->a]);
                else
                    lp = (&R(in->a));
                if ((fl & BOP_B_VAR))
                    rp = (&sym_var_fast(vm, in->b)->v);
                else if ((fl & BOP_B_CONST))
                    rp = (&vm->code->consts[in->b]);
                else
                    rp = (&R(in->b));
            } else {
                lp = (&R(in->a));
                rp = (&R(in->b));
            }
            /* Fast path: two single / integer numbers (no DOUBLE, string,
             * EMPTY): +, -, *, / and the comparisons right here.  Same
             * results as binary_op; errors (divide by zero, overflow) go
             * through binary_op so they are raised exactly as before. */
            if ((((lp->type == VT_FLOAT) || (lp->type == VT_INT)) &&
                 ((rp->type == VT_FLOAT) || (rp->type == VT_INT)))) {
                double a = lp->num, b = rp->num, x;
                int cmp = -1;
                switch (in->op) {
                case OP_ADD:
                    x = ((a + b));
                    goto num;
                case OP_SUB:
                    x = ((a - b));
                    goto num;
                case OP_MUL:
                    x = ((a * b));
                    goto num;
                case OP_DIV:
                    if ((b == 0.0))
                        goto slow;
                    x = ((a / b));
                    goto num;
                case OP_EQ:
                    cmp = ((a == b));
                    break;
                case OP_NE:
                    cmp = ((a != b));
                    break;
                case OP_LT:
                    cmp = ((a < b));
                    break;
                case OP_LE:
                    cmp = ((a <= b));
                    break;
                case OP_GT:
                    cmp = ((a > b));
                    break;
                case OP_GE:
                    cmp = ((a >= b));
                    break;
                default:
                    goto slow;
                }
                {
                    Value t = {((cmp ? -1.0 : 0.0)), sg_empty_str, VT_INT, 0,
                               0};
                    bop_store(vm, cx, in, (&t));
                    break;
                }
            num:
                if (((!isfinite(x)) || (fabs(x) > SG_MBF_MAX)))
                    goto slow;
                {
                    Value t = {num_round_inline(x), sg_empty_str, VT_FLOAT, 0,
                               0};
                    bop_store(vm, cx, in, (&t));
                    break;
                }
            }
        slow:;
            /* binary_op only changes its operands when one is EMPTY; copy
             * them (header-sized) only then. */
            Value lt, rt;
            if (((lp->type == VT_EMPTY) || (rp->type == VT_EMPTY))) {
                value_set((&lt), lp);
                value_set((&rt), rp);
                lp = (&lt);
                rp = (&rt);
            }
            Value res = binary_op(vm, in->op, lp, rp);
            bop_store(vm, cx, in, (&res));
            break;
        }
        case OP_NEG: {
            Value v = R(in->a);
            if (((v.type == VT_STRING) || (v.type == VT_NULL)))
                vm_error(vm, ERR_TM);
            R(in->dst) = (((v.type == VT_DOUBLE) ? value_double((-v.num))
                                                 : mknum(vm, (-v.num))));
            break;
        }
        case OP_NOT: {
            int16_t i;
            value_to_int16(vm, (&R(in->a)), (&i));
            R(in->dst) = value_int((int16_t)(~i));
            break;
        }
        case OP_JMP:
            if (((in->imm < 0) || (in->imm >= cx->nins)))
                vm_error(vm, ERR_US);
            cx->pc = in->imm;
            break;
        case OP_JZ:
            if ((!value_truth((&R(in->a)))))
                cx->pc = in->imm;
            break;
        case OP_JNZ:
            if (value_truth((&R(in->a))))
                cx->pc = in->imm;
            break;
        case OP_CALL: {
            Value args[8];
            int argc = in->imm;
            if (((argc < 0) || (argc > 8)))
                vm_error(vm, ERR_SN);
            for (int i = 0; (i < argc); (i++))
                value_set((&args[i]), (&R((in->b + i))));
            Value res = vm_builtin(vm, (BuiltinId)in->a, args, argc);
            value_set((&R(in->dst)), (&res));
            break;
        }
        case OP_ARRAY_GET: {
            LValue lv;
            lv.sym = in->a;
            lv.nidx = in->imm;
            lv.idxbase = in->b;
            lv.obj_reg = -1;
            lv.field_const = -1;
            R(in->dst) = vm_lvalue_read(vm, (&lv), cx->base);
            break;
        }
        case OP_ARRAY_SET: {
            LValue lv;
            lv.sym = in->a;
            lv.nidx = in->imm;
            lv.idxbase = in->b;
            lv.obj_reg = -1;
            lv.field_const = -1;
            Value v = R(in->dst);
            vm_lvalue_write(vm, (&lv), cx->base, (&v));
            break;
        }
        case OP_FOR:
            do_for(vm, cx, in);
            break;
        case OP_NEXT:
            do_next(vm, cx, in->a);
            break;
        case OP_GOSUB:
            do_gosub(vm, cx, in->imm);
            break;
        case OP_RETURN: {
            int i = ((vm->sp - 1));
            while (((i >= 0) && (vm->frames[i].kind != 1)))
                i--;
            if ((i < 0))
                vm_error(vm, ERR_RG);
            int ret = (((in->imm >= 0) ? in->imm : vm->frames[i].ret_pc));
            vm->sp = i;
            cx->pc = ret;
            break;
        }
        case OP_FILES:
        case OP_KILL:
        case OP_NAME:
        case OP_MKDIR:
        case OP_RMDIR:
        case OP_CHDIR:
        case OP_SHELL:
        case OP_SYSTEM:
        case OP_CLS:
        case OP_LOCATE:
        case OP_COLOR:
        case OP_WIDTH:
        case OP_BEEP:
        case OP_SOUND:
        case OP_PLAY:
        case OP_OUT:
        case OP_SCREEN:
        case OP_ENVIRON:
        case OP_PSET:
        case OP_TEXTATTR:
            do_platform(vm, cx, in);
            break;
        default: /* everything else: exec_op (kept out of the hot loop so it stays small in the XIP cache) */
            if (exec_op(vm, cx, in))
                return;
            break;
        }
#undef R
    }
    vm->in_run = false;
}

bool vm_run(VM *vm, bool reset_runtime) {
    if ((!vm->code))
        return false;
    if (reset_runtime)
        vm_reset_runtime(vm);
    exec_loop(vm);
    return vm->normal_end;
}

bool vm_run_direct(VM *vm, Code *code) {
    if ((!code))
        return false;
    vm_set_code(vm, code);
    vm->normal_end = false;
    vm->stmt_line = 0xffff;
    vm->stmt_pc = 0;
    exec_loop(vm);
    return vm->normal_end;
}

bool vm_continue(VM *vm) {
    if ((!vm->cont_valid))
        return false;
    Code *code = vm->cont_code;
    int pc = vm->cont_pc;
    vm->code = code;
    vm->code->entry = pc;
    vm->cont_valid = false;
    exec_loop(vm);
    return vm->normal_end;
}

Value vm_call_user(VM *vm, int fn_index, Value *args, int argc) {
    (void)args;
    (void)argc;
    if ((((!vm->code) || (fn_index < 0)) || (fn_index >= vm->code->nfns)))
        vm_error(vm, ERR_UF);
    vm_error(vm, ERR_UF);
    return value_num(0);
}
