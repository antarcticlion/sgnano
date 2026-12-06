/*
 * vars.c - simple variables, arrays and user-defined functions
 *
 * The original tables are linear and tiny; a linear C table preserves that
 * behaviour and keeps the code close to the 6502 structure.
 */
#include "sgbasic/vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool grow(void **ptr, int *cap, int need, size_t elem) {
    if ((need <= (*cap)))
        return true;
    int c = (((*cap) ? ((*cap) * 2) : 16));
    while ((c < need))
        c *= 2;
    void *p = realloc((*ptr), ((size_t)c * elem));
    if ((!p))
        return false;
    *ptr = p;
    *cap = c;
    return true;
}

void vars_clear(VM *vm) {
    vm->sym_gen++; /* drops the per-symbol cache (core.c) */
    free(vm->vars);
    vm->vars = NULL;
    vm->nvars = 0;
    vm->vcap = 0;
}

void arrays_clear(VM *vm) {
    vm->sym_gen++; /* drops the per-symbol cache (core.c) */
    for (int i = 0; (i < vm->narrays); (i++))
        free(vm->arrays[i].v);
    free(vm->arrays);
    vm->arrays = NULL;
    vm->narrays = 0;
    vm->acap = 0;
}

void decls_clear(VM *vm) {
    vm->sym_gen++; /* drops the per-symbol cache (core.c) */
    free(vm->decls);
    vm->decls = NULL;
    vm->ndecls = 0;
    vm->dcap = 0;
}

void var_declare_type(VM *vm, const char *name, VarType type) {
    vm->sym_gen++; /* drops the per-symbol cache (core.c) */
    for (int i = 0; (i < vm->ndecls); (i++)) {
        if ((!strcmp(vm->decls[i].name, name))) {
            vm->decls[i].type = type;
            return;
        }
    }
    if ((!grow((void **)(&vm->decls), (&vm->dcap), (vm->ndecls + 1),
               sizeof(DeclType))))
        vm_error(vm, ERR_OM);
    snprintf(vm->decls[vm->ndecls].name, sizeof(vm->decls[vm->ndecls].name),
             "%s", name);
    vm->decls[vm->ndecls].type = type;
    vm->ndecls++;
}

int var_declared_type(VM *vm, const char *name) {
    for (int i = 0; (i < vm->ndecls); (i++))
        if ((!strcmp(vm->decls[i].name, name)))
            return (int)vm->decls[i].type;
    return -1;
}

void common_clear(VM *vm) {
    free(vm->common);
    vm->common = NULL;
    vm->ncommon = 0;
    vm->ccap = 0;
}

void common_add(VM *vm, const char *name, VarType type) {
    for (int i = 0; (i < vm->ncommon); (i++))
        if (((!strcmp(vm->common[i].name, name)) &&
             (vm->common[i].type == type)))
            return;
    if ((!grow((void **)(&vm->common), (&vm->ccap), (vm->ncommon + 1),
               sizeof(CommonVar))))
        vm_error(vm, ERR_OM);
    snprintf(vm->common[vm->ncommon].name, sizeof(vm->common[vm->ncommon].name),
             "%s", name);
    vm->common[vm->ncommon].type = type;
    vm->ncommon++;
}

bool common_contains(const VM *vm, const char *name, VarType type) {
    for (int i = 0; (i < vm->ncommon); (i++))
        if (((!strcmp(vm->common[i].name, name)) &&
             (vm->common[i].type == type)))
            return true;
    return false;
}

Var *var_find(VM *vm, const char *name, VarType type) {
    for (int i = 0; (i < vm->nvars); (i++))
        if (((!strcmp(vm->vars[i].name, name)) && (vm->vars[i].type == type)))
            return (&vm->vars[i]);
    return NULL;
}

Var *var_find_or_create(VM *vm, const char *name, VarType type) {
    Var *v = var_find(vm, name, type);
    if (v)
        return v;
    if ((vm->nvars > 65535))
        vm_error(vm, ERR_OM);
    if ((!grow((void **)(&vm->vars), (&vm->vcap), (vm->nvars + 1),
               sizeof(Var))))
        vm_error(vm, ERR_OM);
    v = (&vm->vars[(vm->nvars++)]);
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "%s", name);
    v->type = type;
    v->type_id = 0;
    v->v.type = (((type == VT_VARIANT) ? VT_EMPTY : type));
    v->v.s = sg_empty_str; /* strings are pointers now (strheap.c) */
    return v;
}

Array *array_find(VM *vm, const char *name, VarType type) {
    for (int i = 0; (i < vm->narrays); (i++))
        if (((!strcmp(vm->arrays[i].name, name)) &&
             (vm->arrays[i].type == type)))
            return (&vm->arrays[i]);
    return NULL;
}

Array *array_create(VM *vm, const char *name, VarType type, int ndims,
                    const uint16_t *dims, int base) {
    if (((ndims <= 0) || (ndims > BASIC_MAX_DIMS)))
        vm_error(vm, ERR_BS);
    if (((base != 0) && (base != 1)))
        vm_error(vm, ERR_BS);
    if ((vm->narrays > 65535))
        vm_error(vm, ERR_OM);

    size_t total = 1;
    for (int i = 0; (i < ndims); (i++)) {
        if ((dims[i] < (uint16_t)base))
            vm_error(vm, ERR_BS);
        size_t count = ((((size_t)dims[i] - (size_t)base) + 1));
        if ((total > (50000u / count)))
            vm_error(vm, ERR_OM);
        total *= count;
    }

    if ((!grow((void **)(&vm->arrays), (&vm->acap), (vm->narrays + 1),
               sizeof(Array))))
        vm_error(vm, ERR_OM);

    Array *a = (&vm->arrays[(vm->narrays++)]);
    memset(a, 0, sizeof(*a));
    snprintf(a->name, sizeof(a->name), "%s", name);
    a->type = type;
    a->type_id = 0;
    a->base = base;
    a->ndims = ndims;
    for (int i = 0; (i < ndims); (i++))
        a->dims[i] = dims[i];
    a->total = total;
    a->v = calloc(total, sizeof(Value));
    if ((!a->v)) {
        vm->narrays--;
        vm_error(vm, ERR_OM);
    }
    for (size_t i = 0; (i < total); (i++)) {
        a->v[i].type = (((type == VT_VARIANT) ? VT_EMPTY : type));
        a->v[i].s = sg_empty_str; /* strings are pointers now (strheap.c) */
    }
    return a;
}

void arrays_erase(VM *vm, int index) {
    vm->sym_gen++; /* drops the per-symbol cache (core.c) */
    if (((index < 0) || (index >= vm->narrays)))
        return;
    free(vm->arrays[index].v);
    memmove((&vm->arrays[index]), (&vm->arrays[(index + 1)]),
            ((size_t)((vm->narrays - index) - 1) * sizeof(Array)));
    vm->narrays--;
}

size_t basic_used_memory(VM *vm) {
    size_t used = 4096;
    if (vm->code)
        used += ((((size_t)vm->code->nins * sizeof(Instr)) +
                  ((size_t)vm->code->nconsts * sizeof(Value))));
    used += (((size_t)vm->nvars * sizeof(Var)));
    for (int i = 0; (i < vm->narrays); (i++))
        used += ((vm->arrays[i].total * sizeof(Value)));
    return used;
}

Array *array_redim(VM *vm, const char *name, VarType type, int type_id,
                   int ndims, const uint16_t *dims, int base, bool preserve) {
    Array *old = array_find(vm, name, type);
    if ((!old))
        return array_create(vm, name, type, ndims, dims, base);
    if (((old->ndims != ndims) || (!preserve))) {
        for (int i = 0; (i < vm->narrays); (i++))
            if (((&vm->arrays[i]) == old)) {
                arrays_erase(vm, i);
                break;
            }
        Array *a = array_create(vm, name, type, ndims, dims, base);
        a->type_id = type_id;
        return a;
    }
    size_t total = 1;
    for (int i = 0; (i < ndims); (i++)) {
        if ((dims[i] < (uint16_t)base))
            vm_error(vm, ERR_BS);
        size_t count = ((((size_t)dims[i] - (size_t)base) + 1));
        if ((total > (50000u / count)))
            vm_error(vm, ERR_OM);
        total *= count;
    }
    Value *nv = calloc(total, sizeof(Value));
    if ((!nv))
        vm_error(vm, ERR_OM);
    size_t oldtotal = old->total;
    Value *oldv = old->v;
    for (size_t i = 0; (i < total); (i++)) {
        if ((i < oldtotal))
            nv[i] = oldv[i];
        else if ((type == VT_VARIANT))
            nv[i] = value_empty();
        else if ((type == VT_STRING))
            nv[i] = value_str("", 0);
        else if ((type == VT_OBJECT))
            nv[i] = value_object(0);
        else
            nv[i] = value_num(0.0);
    }
    old->v = nv;
    old->total = total;
    old->base = base;
    old->ndims = ndims;
    old->type_id = type_id;
    for (int i = 0; (i < ndims); (i++))
        old->dims[i] = dims[i];
    free(oldv);
    return old;
}
