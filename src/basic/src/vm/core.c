/*
 * core.c - VM lifecycle, output, errors and symbol helpers
 */
#include "sgbasic/vm.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifdef SGB_MULTI_INST
static volatile sig_atomic_t basic_interrupt_slots[SGB_MAX_INST];
volatile sig_atomic_t *sgb_interrupt_ptr(void) {
    return (&basic_interrupt_slots[sgb_slot()]);
}
void sgb_interrupt_reset(void) {
    basic_interrupt_slots[sgb_slot()] = 0;
}
#else
volatile sig_atomic_t basic_interrupt = 0;
#endif

Code *sg_code_new(void) {
    Code *c = calloc(1, sizeof(*c));
    return c;
}

void sg_code_free(Code *code) {
    if ((!code))
        return;
    free(code->ins);
    free(code->consts);
    for (int i = 0; (i < code->nfns); (i++))
        free(code->fns[i].code);
    free(code->fns);
    for (int i = 0; (i < code->ntypes); (i++)) {
        free(code->types[i].fields);
        free(code->types[i].methods);
    }
    free(code->types);
    for (int i = 0; (i < code->nprocs); (i++))
        free(code->procs[i].code);
    free(code->procs);
    free(code->callargs);
    free(code->callspecs);
    free(code->syms);
    free(code->lines);
    free(code->data);
    free(code->lvalues);
    free(code->inputs);
    for (int i = 0; (i < code->ntargets); (i++))
        free(code->targets[i].pc);
    free(code->targets);
    free(code);
}

void vm_init(VM *vm, SgTarget *target) {
    memset(vm, 0, sizeof(*vm));
    vm->target = target;
    vm->width = BASIC_WIDTH;
    vm->out_col = 0;
    vm->rnd_state = 0x12345678u;
    vm->rnd_last = 0.8116351573262364;
    vm->sound_master = 127;
    for (int i = 0; (i < 26); (i++))
        vm->def_type[i] = VT_FLOAT;
    vm->interactive = ((target ? target->is_tty(NULL) : false));
    vm->stmt_line = 0xffff;
    vm->stmt_pc = 0;
}

void vm_destroy(VM *vm) {
    for (int i = 0; (i < vm->nowned); (i++))
        sg_code_free(vm->owned[i]);
    free(vm->owned);
    vars_clear(vm);
    arrays_clear(vm);
    decls_clear(vm);
    common_clear(vm);
    vm_sound_clear(vm);
    vm_objects_clear(vm);
    free(vm->fnrt);
    sg_str_free_all();
    free(vm->symc_var);
    free(vm->symc_arr);
    free(vm->symc_type);
    free(vm->frames);
    free(vm->regs);
    free(vm->ctx);
    files_close_all(vm);
}

void vm_reset_runtime(VM *vm) {
    vars_clear(vm);
    arrays_clear(vm);
    decls_clear(vm);
    common_clear(vm);
    vm_sound_clear(vm);
    vm_objects_clear(vm);
    free(vm->fnrt);
    vm->fnrt = NULL;
    vm->nfnrt = 0;
    vm->fnrtcap = 0;
    vm->sp = 0;
    vm->array_base = 0;
    vm->trace = false;
    vm->trap_active = false;
    vm->handling_error = false;
    vm->trap_pc = -1;
    vm->data_cursor = 0;
    vm->data_line = 0;
    vm->cont_valid = false;
    vm->cont_code = NULL;
    vm->normal_end = false;
    vm->expr_depth = 0;
    vm->fn_depth = 0;
    for (int i = 0; (i < 26); (i++))
        vm->def_type[i] = VT_FLOAT;
    vm->sym_gen++;
    vm->nctx = 0;
    vm->reg_top = ((vm->code ? vm->code->max_regs : 0));
    vm->stmt_pc = 0;
    vm->stmt_line = 0xffff;
}

/* Keep every code object alive until VM shutdown.  CONT can point at an
 * older program, so aggressive freeing would create dangling references. */
void vm_set_code(VM *vm, Code *code) {
    if ((!code))
        return;
    if ((vm->nowned == vm->ocap)) {
        int cap = ((vm->ocap ? (vm->ocap * 2) : 8));
        Code **p = realloc(vm->owned, ((size_t)cap * sizeof(*p)));
        if ((!p))
            return;
        vm->owned = p;
        vm->ocap = cap;
    }
    vm->owned[(vm->nowned++)] = code;
    vm->code = code;
    vm->pc = code->entry;
}

void vm_putc(VM *vm, int c) {
    if (vm->redirect) {
        if (((c == '\n') || (c == '\r'))) {
            vm->target->file_putc(vm->target->ctx, vm->redirect, '\n');
            vm->out_col = 0;
            return;
        }
        if ((c >= 32)) {
            if (((vm->width > 0) && (vm->out_col >= vm->width))) {
                vm->target->file_putc(vm->target->ctx, vm->redirect, '\n');
                vm->out_col = 0;
            }
            vm->out_col++;
        }
        vm->target->file_putc(vm->target->ctx, vm->redirect, c);
        return;
    }
    if (((c == '\n') || (c == '\r'))) {
        vm->target->putc(vm->target->ctx, '\n');
        vm->out_col = 0;
        return;
    }
    if ((c >= 32)) {
        if (((vm->width > 0) && (vm->out_col >= vm->width))) {
            vm->target->putc(vm->target->ctx, '\n');
            vm->out_col = 0;
        }
        vm->out_col++;
    }
    vm->target->putc(vm->target->ctx, c);
}

void vm_write(VM *vm, const char *s, size_t len) {
    for (size_t i = 0; (i < len); (i++))
        vm_putc(vm, (unsigned char)s[i]);
}

void vm_puts(VM *vm, const char *s) {
    vm_write(vm, s, strlen(s));
}

void vm_newline(VM *vm) {
    vm_putc(vm, '\n');
}

void vm_printf(VM *vm, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if ((n <= 0))
        return;
    size_t len = (size_t)n;
    if ((len >= sizeof(buf)))
        len = ((sizeof(buf) - 1));
    vm_write(vm, buf, len);
}

void vm_show_error(VM *vm) {
    if ((vm->out_col != 0))
        vm_newline(vm);
    if ((vm->target && vm->target->write_err)) {
        /* the target separates stderr (sgnano: the shell's 2> and pipes). One line, then a newline */
        char buf[96];
        int n = snprintf(buf, sizeof(buf), "?%s ERROR",
                         (vm->long_errors ? error_long(vm->errcode)
                                          : error_short(vm->errcode)));
        if ((((n > 0) && vm->err_has_line) && ((size_t)n < sizeof(buf))))
            n += snprintf((buf + n), (sizeof(buf) - (size_t)n), " IN %u",
                          (unsigned)vm->err_line);
        if (((n > 0) && ((size_t)n >= (sizeof(buf) - 1))))
            n = (((int)sizeof(buf) - 2));
        if ((n > 0)) {
            buf[(n++)] = '\n';
            vm->target->write_err(vm->target->ctx, buf, (size_t)n);
        }
        vm->out_col = 0;
        return;
    }
    if (vm->long_errors)
        vm_printf(vm, "?%s ERROR", error_long(vm->errcode));
    else
        vm_printf(vm, "?%s ERROR", error_short(vm->errcode));
    if (vm->err_has_line)
        vm_printf(vm, " IN %u", (unsigned)vm->err_line);
    vm_newline(vm);
}

void vm_ready(VM *vm) {
    if (vm->quiet)
        return;
    if ((vm->out_col != 0))
        vm_newline(vm);
    vm_puts(vm, "OK");
    vm_newline(vm);
}

int vm_getline(VM *vm, char **line, size_t *cap) {
    vm->target->flush(vm->target->ctx);
    int n = vm->target->getline(vm->target->ctx, line, cap);
    if (((n == -1) && basic_interrupt))
        return -2;
    return n;
}

int vm_pollkey(VM *vm) {
    vm->target->flush(vm->target->ctx);
    return vm->target->pollkey(vm->target->ctx);
}

int vm_getkey(VM *vm) {
    vm->target->flush(vm->target->ctx);
    return vm->target->getkey(vm->target->ctx);
}

__attribute__((noreturn)) void vm_error_at(VM *vm, ErrCode code,
                                           uint16_t line) {
    vm->normal_end = false;
    vm->errcode = code;
    vm->err_line = line;
    vm->err_has_line = ((line != 0xffff));
    vm->expr_depth = 0;
    vm->fn_depth = 0;

    if (((vm->in_run && vm->trap_active) && (!vm->handling_error))) {
        vm->error_resume_pc = vm_stmt_pc(vm);
        vm->error_resume_line = vm->stmt_line;
        vm->handling_error = true;
        vm->nctx = 0;
        vm->reg_top = ((vm->code ? vm->code->max_regs : 0));
        longjmp(vm->run_jmp, 1);
    }
    longjmp(vm->error_jmp, 1);
}

__attribute__((noreturn)) void vm_error(VM *vm, ErrCode code) {
    vm_error_at(vm, code, vm->stmt_line);
}

/* --------------------------------------------------------------- symbols */

/* Make the per-symbol cache valid for the current code and generation. */
static void symc_check(VM *vm) {
    if ((((vm->symc_code == vm->code) && (vm->symc_gen == vm->sym_gen)) &&
         (vm->symc_n >= vm->code->nsyms)))
        return;
    int n = vm->code->nsyms;
    if ((n > vm->symc_n)) {
        int *v = realloc(vm->symc_var, ((size_t)(n ? n : 1) * sizeof(int)));
        if (v)
            vm->symc_var = v;
        int *a = realloc(vm->symc_arr, ((size_t)(n ? n : 1) * sizeof(int)));
        if (a)
            vm->symc_arr = a;
        signed char *t = realloc(vm->symc_type, (size_t)(n ? n : 1));
        if (t)
            vm->symc_type = t;
        if ((((!v) || (!a)) || (!t))) {
            vm->symc_n = 0;
            vm->symc_code = NULL;
            return;
        }
        vm->symc_n = n;
    }
    for (int i = 0; (i < vm->symc_n); (i++)) {
        vm->symc_var[i] = -1;
        vm->symc_arr[i] = -1;
        vm->symc_type[i] = -1;
    }
    vm->symc_code = vm->code;
    vm->symc_gen = vm->sym_gen;
}

static VarType symbol_type_uncached(VM *vm, const Sym *sym);

VarType vm_symbol_type(VM *vm, const Sym *sym) {
    if (((vm->code && (sym >= vm->code->syms)) &&
         (sym < (vm->code->syms + vm->code->nsyms)))) {
        symc_check(vm);
        int i = (int)(sym - vm->code->syms);
        if ((vm->symc_code && (i < vm->symc_n))) {
            if ((vm->symc_type[i] < 0))
                vm->symc_type[i] = (signed char)symbol_type_uncached(vm, sym);
            return (VarType)vm->symc_type[i];
        }
    }
    return symbol_type_uncached(vm, sym);
}

static VarType symbol_type_uncached(VM *vm, const Sym *sym) {
    if ((sym->type_id > 0))
        return VT_OBJECT;
    if ((sym->explicit_type >= 0))
        return (VarType)sym->explicit_type;
    int declared = var_declared_type(vm, sym->name);
    if ((declared >= 0))
        return (VarType)declared;
    if (((sym->name[0] >= 'A') && (sym->name[0] <= 'Z')))
        return vm->def_type[(sym->name[0] - 'A')];
    return VT_FLOAT;
}

Var *vm_symbol_var(VM *vm, int sym_index) {
    if ((((!vm->code) || (sym_index < 0)) || (sym_index >= vm->code->nsyms)))
        vm_error(vm, ERR_SN);
    const Sym *sym = (&vm->code->syms[sym_index]);
    symc_check(vm);
    if ((vm->symc_code && (sym_index < vm->symc_n))) {
        int k = vm->symc_var[sym_index];
        if (((k >= 0) && (k < vm->nvars))) {
            Var *v = (&vm->vars[k]);
            v->type_id = sym->type_id;
            return v;
        }
    }
    Var *v = var_find_or_create(vm, sym->name, vm_symbol_type(vm, sym));
    v->type_id = sym->type_id;
    if ((vm->symc_code && (sym_index < vm->symc_n)))
        vm->symc_var[sym_index] = (int)(v - vm->vars);
    return v;
}

Array *vm_symbol_array(VM *vm, int sym_index, int ndims, bool auto_create) {
    if ((((!vm->code) || (sym_index < 0)) || (sym_index >= vm->code->nsyms)))
        vm_error(vm, ERR_SN);
    const Sym *sym = (&vm->code->syms[sym_index]);
    symc_check(vm);
    if ((vm->symc_code && (sym_index < vm->symc_n))) {
        int k = vm->symc_arr[sym_index];
        if (((k >= 0) && (k < vm->narrays)))
            return (&vm->arrays[k]);
    }
    VarType type = vm_symbol_type(vm, sym);
    Array *a = array_find(vm, sym->name, type);
    if (((!a) && auto_create)) {
        uint16_t dims[BASIC_MAX_DIMS] = {0};
        for (int i = 0; (i < ndims); (i++))
            dims[i] = 10;
        a = array_create(vm, sym->name, type, ndims, dims, vm->array_base);
        if (a)
            a->type_id = sym->type_id;
    }
    if (((a && vm->symc_code) && (sym_index < vm->symc_n)))
        vm->symc_arr[sym_index] = (int)(a - vm->arrays);
    return a;
}

Value vm_symbol_read(VM *vm, int sym_index) {
    Var *v = vm_symbol_var(vm, sym_index);
    return value_copy((&v->v));
}

static void assign_value(VM *vm, VarType type, Value *dst, const Value *v) {
    if ((type == VT_VARIANT)) {
        value_set(dst, v);
        return;
    }
    if ((type == VT_OBJECT)) {
        if ((v->type != VT_OBJECT))
            vm_error(vm, ERR_TM);
        value_set(dst, v);
        dst->type = VT_OBJECT;
        return;
    }
    if ((v->type == VT_NULL))
        vm_error(vm, ERR_TM);
    if ((type == VT_STRING)) {
        if (((v->type != VT_STRING) && (v->type != VT_EMPTY)))
            vm_error(vm, ERR_TM);
        if ((v->type == VT_STRING)) {
            value_set(dst, v);
        } else { /* EMPTY: the empty string */
            dst->type = VT_STRING;
            dst->num = 0.0;
            dst->len = 0;
            dst->obj = 0;
            dst->s = sg_empty_str;
        }
        return;
    }
    if ((v->type == VT_STRING))
        vm_error(vm, ERR_TM);
    double x = v->num;
    if ((type == VT_INT)) {
        double q = round(x);
        if (((q < -32768.0) || (q > 32767.0)))
            vm_error(vm, ERR_FC);
        x = q;
    } else if ((type == VT_DOUBLE)) {
        if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
            vm_error(vm, ERR_OV);
    } else {
        if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
            vm_error(vm, ERR_OV);
        x = num_round(x);
    }
    dst->type = type;
    dst->num = x;
    dst->len = 0;
}

void vm_symbol_write(VM *vm, int sym_index, const Value *v) {
    Var *var = vm_symbol_var(vm, sym_index);
    const Sym *sym = (&vm->code->syms[sym_index]);
    assign_value(vm, vm_symbol_type(vm, sym), (&var->v), v);
}

size_t vm_lvalue_offset(VM *vm, const LValue *lv, int base, Array **out) {
    Array *a = vm_symbol_array(vm, lv->sym, lv->nidx, true);
    if ((!a))
        vm_error(vm, ERR_BS);
    if ((a->ndims != lv->nidx))
        vm_error(vm, ERR_BS);
    size_t off = 0;
    for (int i = 0; (i < lv->nidx); (i++)) {
        Value iv = vm->regs[((base + lv->idxbase) + i)];
        if (((iv.type == VT_STRING) || (iv.type == VT_NULL)))
            vm_error(vm, ERR_TM);
        double d = trunc(iv.num);
        if (((d < (double)a->base) || (d > (double)a->dims[i])))
            vm_error(vm, ERR_BS);
        uint16_t idx = (uint16_t)d;
        off = ((((off * (((size_t)a->dims[i] - (size_t)a->base) + 1)) +
                 (size_t)idx) -
                (size_t)a->base));
    }
    if (out)
        *out = a;
    return off;
}

Value vm_lvalue_read(VM *vm, const LValue *lv, int base) {
    if ((lv->field_const >= 0)) {
        Value ov = vm->regs[(base + lv->obj_reg)];
        if (((ov.type != VT_OBJECT) || (ov.obj == 0)))
            vm_error(vm, ERR_FC);
        SgObject *o = vm_object_at(vm, ov.obj);
        if ((!o))
            vm_error(vm, ERR_FC);
        const char *name = vm->code->consts[lv->field_const].s;
        if (vm_is_machine(vm, o->type_id)) {
            Value mv;
            if ((!vm_machine_get(vm, name, (&mv))))
                vm_error(vm, ERR_UF);
            return mv;
        }
        if (vm_is_sound(vm, o->type_id)) {
            Value sv;
            if ((!vm_sound_get(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            return sv;
        }
        if (vm_is_sheet(vm, o->type_id)) {
            Value sv;
            if ((!vm_sheet_get(vm, name, (&sv))))
                vm_error(vm, ERR_UF);
            return sv;
        }
        if (vm_is_socket(vm, o->type_id)) {
            Value sv;
            if ((!vm_socket_get(vm, o, name, (&sv))))
                vm_error(vm, ERR_UF);
            return sv;
        }
        int fi = vm_find_field(vm, o->type_id, name);
        if ((fi < 0))
            vm_error(vm, ERR_UF);
        return o->fields[fi];
    }
    if ((lv->nidx == 0)) {
        Var *v = vm_symbol_var(vm, lv->sym);
        return value_copy((&v->v));
    }
    Array *a = NULL;
    size_t off = vm_lvalue_offset(vm, lv, base, (&a));
    return value_copy((&a->v[off]));
}

void vm_lvalue_write(VM *vm, const LValue *lv, int base, const Value *v) {
    if ((lv->field_const >= 0)) {
        Value ov = vm->regs[(base + lv->obj_reg)];
        if (((ov.type != VT_OBJECT) || (ov.obj == 0)))
            vm_error(vm, ERR_FC);
        SgObject *o = vm_object_at(vm, ov.obj);
        if ((!o))
            vm_error(vm, ERR_FC);
        const char *name = vm->code->consts[lv->field_const].s;
        if (vm_is_machine(vm, o->type_id)) {
            if ((!vm_machine_set(vm, name, v)))
                vm_error(vm, ERR_UF);
            return;
        }
        if (vm_is_sound(vm, o->type_id)) {
            if ((!vm_sound_set(vm, name, v)))
                vm_error(vm, ERR_UF);
            return;
        }
        if (vm_is_sheet(vm, o->type_id)) {
            if ((!vm_sheet_set(vm, name, v)))
                vm_error(vm, ERR_UF);
            return;
        }
        if (vm_is_socket(vm, o->type_id)) {
            if ((!vm_socket_set(vm, o, name, v)))
                vm_error(vm, ERR_UF);
            return;
        }
        int fi = vm_find_field(vm, o->type_id, name);
        if ((fi < 0))
            vm_error(vm, ERR_UF);
        const FieldDef *fd = (&vm->code->types[o->type_id].fields[fi]);
        if ((fd->type == VT_VARIANT)) {
            o->fields[fi] = (*v);
        } else {
            Var tmp;
            memset((&tmp), 0, sizeof(tmp));
            tmp.type = fd->type;
            assign_value(vm, fd->type, (&tmp.v), v);
            o->fields[fi] = tmp.v;
        }
        return;
    }
    if ((lv->nidx == 0)) {
        vm_symbol_write(vm, lv->sym, v);
        return;
    }
    Array *a = NULL;
    size_t off = vm_lvalue_offset(vm, lv, base, (&a));
    const Sym *sym = (&vm->code->syms[lv->sym]);
    assign_value(vm, vm_symbol_type(vm, sym), (&a->v[off]), v);
}
