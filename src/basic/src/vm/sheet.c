/*
 * sheet.c - the built-in Sheet object (2026-11-15)
 *
 * Sheet reads and writes the cells of the spreadsheet (SGCALC) while SG BASIC
 * runs as one of its macros (SGX ABI 5.10).  The target provides the cells
 * through the sgb_sheet_* hooks below; the sgnano firmware overrides them
 * (src/basic/fw/sgb_fw.c -> src/sgx/sgx.c).  Outside a macro every call is an
 * "Illegal function call".
 *
 * Cells are "A1" strings, or row, col numbers counted from 0 (the same as
 * Ruby's and Python's Sheet).  Values: an empty cell is 0 (IsEmpty tells),
 * a number is a number, text is a string, a formula gives its value and a
 * formula error gives its name ("#DIV/0!") as a string.
 */
#include "sgbasic/vm.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SHEET_NAME "SHEET"

/* ---- target hooks (weak: no spreadsheet) ---- */
__attribute__((weak)) bool sgb_sheet_active(void) {
    return false;
}
__attribute__((weak)) int sgb_sheet_parse(const char *ref, int *row, int *col) {
    (void)ref;
    (void)row;
    (void)col;
    return -1;
}
__attribute__((weak)) void sgb_sheet_refname(int row, int col, char *out,
                                             unsigned n) {
    (void)row;
    (void)col;
    if (n)
        out[0] = 0;
}
/* kind: 0 empty, 1 number, 2 text, 3 error */
__attribute__((weak)) int sgb_sheet_get(int row, int col, int *kind,
                                        double *num, char *text, unsigned n) {
    (void)row;
    (void)col;
    (void)kind;
    (void)num;
    (void)text;
    (void)n;
    return -1;
}
__attribute__((weak)) int sgb_sheet_set_number(int row, int col, double v) {
    (void)row;
    (void)col;
    (void)v;
    return -1;
}
__attribute__((weak)) int sgb_sheet_set(int row, int col, const char *s) {
    (void)row;
    (void)col;
    (void)s;
    return -1;
}
__attribute__((weak)) int sgb_sheet_set_formula(int row, int col,
                                                const char *f) {
    (void)row;
    (void)col;
    (void)f;
    return -1;
}
__attribute__((weak)) int sgb_sheet_clear(int row, int col) {
    (void)row;
    (void)col;
    return -1;
}
__attribute__((weak)) int sgb_sheet_formula(int row, int col, char *out,
                                            unsigned n) {
    (void)row;
    (void)col;
    if (n)
        out[0] = 0;
    return -1;
}
__attribute__((weak)) int sgb_sheet_bounds(int *r0, int *c0, int *r1, int *c1) {
    (void)r0;
    (void)c0;
    (void)r1;
    (void)c1;
    return -1;
}
__attribute__((weak)) void sgb_sheet_recalc(void) {
}
__attribute__((weak)) const char *sgb_sheet_name(void) {
    return "";
}

static bool name_is(const char *name, const char *want) {
    for (;;) {
        while (((*name) == '_'))
            name++;
        while (((*want) == '_'))
            want++;
        if (((!(*name)) || (!(*want))))
            return (((!(*name)) && (!(*want))));
        if ((toupper((unsigned char)(*name)) !=
             toupper((unsigned char)(*want))))
            return false;
        name++;
        want++;
    }
}

bool vm_is_sheet(const VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return false;
    return (!strcmp(vm->code->types[type_id].name, SHEET_NAME));
}

static const Value *arg_at(VM *vm, const CallSpec *spec, const ExecCtx *cx,
                           int index) {
    if ((((!spec) || (index < 0)) || (index >= spec->nargs)))
        return NULL;
    const CallArg *ca = (&vm->code->callargs[(spec->arg_start + index)]);
    if ((ca->kind == 1)) {
        const LValue *lv = (&vm->code->lvalues[ca->lv]);
        vm->arg_tmp = vm_lvalue_read(vm, lv, cx->base);
        return (&vm->arg_tmp);
    }
    return (&vm->regs[(cx->base + ca->reg)]);
}

static void need_macro(VM *vm) {
    // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
    if ((!sgb_sheet_active()))
        vm_error(vm, ERR_FC);
}

static int arg_int(VM *vm, const Value *v) {
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((v->type == VT_EMPTY))
        return 0;
    double d = trunc(v->num);
    if (((d < 0.0) || (d > 2147483647.0)))
        vm_error(vm, ERR_FC);
    return (int)d;
}

/* The cell at args[at]: "A1" uses one argument, row, col use two.  Returns how many it used. */
static int cell_args(VM *vm, const Value *args, int argc, int at, int *row,
                     int *col) {
    if ((at >= argc))
        vm_error(vm, ERR_FC);
    if ((args[at].type == VT_STRING)) {
        // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        if (sgb_sheet_parse(args[at].s, row, col))
            vm_error(vm, ERR_FC);
        return 1;
    }
    if (((at + 1) >= argc))
        vm_error(vm, ERR_FC);
    *row = arg_int(vm, (&args[at]));
    *col = arg_int(vm, (&args[(at + 1)]));
    return 2;
}

static Value cell_value(VM *vm, int row, int col) {
    int kind = 0;
    double num = 0;
    char text[256];
    text[0] = 0;
    // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
    if (sgb_sheet_get(row, col, (&kind), (&num), text, sizeof text))
        vm_error(vm, ERR_FC);
    if ((kind == 1))
        return value_num(num);
    if (((kind == 2) || (kind == 3)))
        return value_str_cstr(text);
    return value_int(0);
}

static Value used_range(void) {
    int r0, c0, r1, c1;
    // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
    if ((sgb_sheet_bounds((&r0), (&c0), (&r1), (&c1)) != 1))
        return value_str_cstr("");
    char a[24], b[24], s[56];
    sgb_sheet_refname(r0, c0, a, sizeof a);
    sgb_sheet_refname(r1, c1, b, sizeof b);
    snprintf(s, sizeof s, "%s:%s", a, b);
    return value_str_cstr(s);
}

static bool bounds_part(const char *name, Value *out) {
    int r0, c0, r1, c1;
    // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
    const bool used = ((sgb_sheet_bounds((&r0), (&c0), (&r1), (&c1)) == 1));
    if (name_is(name, "FIRSTROW"))
        // cppcheck-suppress [knownConditionTrueFalse,knownArgument] ; 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        *out = value_int((used ? r0 : 0));
    else if (name_is(name, "FIRSTCOL"))
        // cppcheck-suppress [knownConditionTrueFalse,knownArgument] ; 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        *out = value_int((used ? c0 : 0));
    else if (name_is(name, "LASTROW"))
        // cppcheck-suppress [knownConditionTrueFalse,knownArgument] ; 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        *out = value_int((used ? r1 : -1));
    else if (name_is(name, "LASTCOL"))
        // cppcheck-suppress [knownConditionTrueFalse,knownArgument] ; 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        *out = value_int((used ? c1 : -1));
    else
        return false;
    return true;
}

static bool sheet_dispatch(VM *vm, const char *name, const Value *args,
                           int argc, Value *out) {
    int row = 0, col = 0;
    if (name_is(name, "ACTIVE")) {
        *out = value_int((sgb_sheet_active() ? -1 : 0));
        return true;
    }
    need_macro(vm);
    if ((name_is(name, "CELL") || name_is(name, "VALUE"))) {
        (void)cell_args(vm, args, argc, 0, (&row), (&col));
        *out = cell_value(vm, row, col);
    } else if (name_is(name, "ISEMPTY")) {
        (void)cell_args(vm, args, argc, 0, (&row), (&col));
        int kind = 0;
        double num = 0;
        char text[8];
        // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        if (sgb_sheet_get(row, col, (&kind), (&num), text, sizeof text))
            vm_error(vm, ERR_FC);
        *out = value_int(((kind == 0) ? -1 : 0));
    } else if (name_is(name, "SET")) {
        int k = cell_args(vm, args, argc, 0, (&row), (&col));
        if ((k >= argc))
            vm_error(vm, ERR_FC);
        const Value *v = (&args[k]);
        int e;
        if ((v->type == VT_STRING))
            e = sgb_sheet_set(row, col, v->s);
        else if ((v->type == VT_EMPTY))
            e = sgb_sheet_clear(row, col);
        else if (((v->type == VT_OBJECT) || (v->type == VT_NULL)))
            vm_error(vm, ERR_TM);
        else
            e = sgb_sheet_set_number(row, col, v->num);
        if (e)
            vm_error(vm, ERR_FC);
        *out = value_empty();
    } else if (name_is(name, "SETFORMULA")) {
        int k = cell_args(vm, args, argc, 0, (&row), (&col));
        if (((k >= argc) || (args[k].type != VT_STRING)))
            vm_error(vm, ERR_TM);
        // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        if (sgb_sheet_set_formula(row, col, args[k].s))
            vm_error(vm, ERR_FC);
        *out = value_empty();
    } else if (name_is(name, "FORMULA")) {
        (void)cell_args(vm, args, argc, 0, (&row), (&col));
        char b[1100];
        // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        if (sgb_sheet_formula(row, col, b, sizeof b))
            vm_error(vm, ERR_FC);
        *out = value_str_cstr(b);
    } else if (name_is(name, "CLEAR")) {
        (void)cell_args(vm, args, argc, 0, (&row), (&col));
        // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_sheet_* がリンク時に差し替わる
        if (sgb_sheet_clear(row, col))
            vm_error(vm, ERR_FC);
        *out = value_empty();
    } else if (name_is(name, "RECALC")) {
        sgb_sheet_recalc();
        *out = value_empty();
    } else if (name_is(name, "NAME")) {
        *out = value_str_cstr(sgb_sheet_name());
    } else if (name_is(name, "USEDRANGE")) {
        *out = used_range();
    } else if (name_is(name, "REF")) {
        if ((argc < 2))
            vm_error(vm, ERR_FC);
        char b[24];
        sgb_sheet_refname(arg_int(vm, (&args[0])), arg_int(vm, (&args[1])), b,
                          sizeof b);
        *out = value_str_cstr(b);
    } else if ((!bounds_part(name, out))) {
        return false;
    }
    return true;
}

bool vm_sheet_get(VM *vm, const char *name, Value *out) {
    Value args[1] = {
        value_empty()}; // プロパティだけ。引数を取る名前は cell_args が ERR_FC で断る
    return sheet_dispatch(vm, name, args, 0, out);
}

bool vm_sheet_set(VM *vm, const char *name, const Value *v) {
    (void)vm;
    (void)name;
    (void)v;
    return false; /* no writable properties: use Sheet.Set */
}

bool vm_sheet_call(VM *vm, const char *name, const CallSpec *spec,
                   const ExecCtx *cx, Value *out) {
    Value args[8];
    int argc = ((spec ? spec->nargs : 0));
    if ((argc < 0))
        argc = 0;
    if ((argc > 8))
        argc = 8;
    for (int i = 0; (i < argc); (i++)) {
        const Value *v = arg_at(vm, spec, cx, i);
        args[i] = ((v ? (*v) : value_empty()));
    }
    Value tmp;
    return sheet_dispatch(vm, name, args, argc, (out ? out : (&tmp)));
}
