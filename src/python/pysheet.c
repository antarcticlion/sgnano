// MicroPython の _sheet モジュール（2026-11-15、sgnano）: 表計算（SGCALC）のマクロからセルを読み書きする。
// 中身は src/sgx/sgx_macro.h の sgx_macro_*。prelude.py の Sheet（インスタンス）がこれを包む。
// セルは "A1" か (row, col)（0 始まり）。値: 空 = None、数 = int（整数のとき）か float、文字 = str、誤りは "#DIV/0!" などの str
#include <math.h>
#include <string.h>
#include "py/runtime.h"
#include "py/objstr.h"
#include "sgx/sgx_macro.h"

static void need_macro(void) {
    if ((!sgx_macro_active()))
        mp_raise_msg(
            (&mp_type_RuntimeError),
            MP_ERROR_TEXT("Sheet: not running as a spreadsheet macro"));
}

// args[0] が "A1" なら 1 つ、int, int なら 2 つ読む
static size_t cell_arg(size_t n, const mp_obj_t *args, int *row, int *col) {
    if (((n >= 1) && mp_obj_is_str(args[0]))) {
        if (sgx_macro_parse_ref(mp_obj_str_get_str(args[0]), row, col))
            mp_raise_ValueError(MP_ERROR_TEXT("Sheet: bad cell reference"));
        return 1;
    }
    if ((((n >= 2) && mp_obj_is_int(args[0])) && mp_obj_is_int(args[1]))) {
        *row = mp_obj_get_int(args[0]);
        *col = mp_obj_get_int(args[1]);
        return 2;
    }
    mp_raise_ValueError(
        MP_ERROR_TEXT("Sheet: give a cell as \"A1\" or row, col"));
}

static void check(int e) {
    if (e)
        mp_raise_ValueError(
            MP_ERROR_TEXT("Sheet: bad cell reference or value"));
}

static mp_obj_t value_of(const sgx_macro_value_t *v) {
    switch (v->kind) {
    case SGX_MCELL_NUMBER:
        if (((v->num == floor(v->num)) && (fabs(v->num) < 1e15)))
            return mp_obj_new_int_from_ll((long long)v->num);
        return mp_obj_new_float(v->num);
    case SGX_MCELL_TEXT:
    case SGX_MCELL_ERROR:
        return mp_obj_new_str(v->text, strlen(v->text));
    default:
        return mp_const_none;
    }
}

static mp_obj_t sh_get(size_t n, const mp_obj_t *args) {
    need_macro();
    int row, col;
    (void)cell_arg(n, args, (&row), (&col));
    sgx_macro_value_t v;
    check(sgx_macro_get(row, col, (&v)));
    return value_of((&v));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sh_get_obj, 1, 2, sh_get);

static mp_obj_t sh_set(size_t n, const mp_obj_t *args) {
    need_macro();
    int row, col;
    const size_t k = cell_arg(n, args, (&row), (&col));
    if ((n != (k + 1)))
        mp_raise_ValueError(
            MP_ERROR_TEXT("Sheet.set: give the cell and one value"));
    const mp_obj_t v = args[k];
    int e;
    if ((v == mp_const_none))
        e = sgx_macro_clear(row, col);
    else if ((v == mp_const_true))
        e = sgx_macro_set_text(row, col, "TRUE");
    else if ((v == mp_const_false))
        e = sgx_macro_set_text(row, col, "FALSE");
    else if (mp_obj_is_int(v))
        e = sgx_macro_set_number(row, col, (double)mp_obj_get_int(v));
    else if (mp_obj_is_float(v))
        e = sgx_macro_set_number(row, col, mp_obj_get_float(v));
    else if (mp_obj_is_str(v))
        e = sgx_macro_set(row, col, mp_obj_str_get_str(v));
    else {
        vstr_t vs;
        mp_print_t pr;
        vstr_init_print((&vs), 32, (&pr));
        mp_obj_print_helper((&pr), v, PRINT_STR);
        e = sgx_macro_set(row, col, vstr_null_terminated_str((&vs)));
        vstr_clear((&vs));
    }
    check(e);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sh_set_obj, 2, 3, sh_set);

static mp_obj_t sh_set_formula(size_t n, const mp_obj_t *args) {
    need_macro();
    int row, col;
    const size_t k = cell_arg(n, args, (&row), (&col));
    if ((n != (k + 1)))
        mp_raise_ValueError(
            MP_ERROR_TEXT("Sheet.set_formula: give the cell and the formula"));
    check(sgx_macro_set_formula(row, col, mp_obj_str_get_str(args[k])));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sh_set_formula_obj, 2, 3,
                                           sh_set_formula);

static mp_obj_t sh_formula(size_t n, const mp_obj_t *args) {
    need_macro();
    int row, col;
    (void)cell_arg(n, args, (&row), (&col));
    char b[1100];
    check(sgx_macro_formula(row, col, b, sizeof b));
    return ((b[0] ? mp_obj_new_str(b, strlen(b)) : mp_const_none));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sh_formula_obj, 1, 2, sh_formula);

static mp_obj_t sh_clear(size_t n, const mp_obj_t *args) {
    need_macro();
    int row, col;
    (void)cell_arg(n, args, (&row), (&col));
    check(sgx_macro_clear(row, col));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sh_clear_obj, 1, 2, sh_clear);

// bounds(): (r0, c0, r1, c1)（0 始まり、両端を含む）か None
static mp_obj_t sh_bounds(void) {
    need_macro();
    int r0, c0, r1, c1;
    if ((sgx_macro_bounds((&r0), (&c0), (&r1), (&c1)) != 1))
        return mp_const_none;
    mp_obj_t t[4] = {MP_OBJ_NEW_SMALL_INT(r0), MP_OBJ_NEW_SMALL_INT(c0),
                     MP_OBJ_NEW_SMALL_INT(r1), MP_OBJ_NEW_SMALL_INT(c1)};
    return mp_obj_new_tuple(4, t);
}
static MP_DEFINE_CONST_FUN_OBJ_0(sh_bounds_obj, sh_bounds);

// cells(): [(ref, value), ...]（いま使っている範囲の空でないセル。上の行から左から）
static mp_obj_t sh_cells(void) {
    need_macro();
    mp_obj_t list = mp_obj_new_list(0, NULL);
    int r0, c0, r1, c1;
    if ((sgx_macro_bounds((&r0), (&c0), (&r1), (&c1)) != 1))
        return list;
    for (int r = r0; (r <= r1); (r++))
        for (int c = c0; (c <= c1); (c++)) {
            sgx_macro_value_t v;
            if ((sgx_macro_get(r, c, (&v)) || (v.kind == SGX_MCELL_EMPTY)))
                continue;
            char ref[24];
            sgx_macro_ref_name(r, c, ref, sizeof ref);
            mp_obj_t t[2] = {mp_obj_new_str(ref, strlen(ref)), value_of((&v))};
            mp_obj_list_append(list, mp_obj_new_tuple(2, t));
        }
    return list;
}
static MP_DEFINE_CONST_FUN_OBJ_0(sh_cells_obj, sh_cells);

static mp_obj_t sh_recalc(void) {
    need_macro();
    sgx_macro_recalc();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(sh_recalc_obj, sh_recalc);
static mp_obj_t sh_name(void) {
    need_macro();
    const char *s = sgx_macro_name();
    return mp_obj_new_str(s, strlen(s));
}
static MP_DEFINE_CONST_FUN_OBJ_0(sh_name_obj, sh_name);
static mp_obj_t sh_ref(mp_obj_t r, mp_obj_t c) {
    char ref[24];
    sgx_macro_ref_name(mp_obj_get_int(r), mp_obj_get_int(c), ref, sizeof ref);
    return mp_obj_new_str(ref, strlen(ref));
}
static MP_DEFINE_CONST_FUN_OBJ_2(sh_ref_obj, sh_ref);
static mp_obj_t sh_active(void) {
    return mp_obj_new_bool(sgx_macro_active());
}
static MP_DEFINE_CONST_FUN_OBJ_0(sh_active_obj, sh_active);

static const mp_rom_map_elem_t sheet_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR__sheet)},
    {MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR((&sh_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_set), MP_ROM_PTR((&sh_set_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_formula), MP_ROM_PTR((&sh_set_formula_obj))},
    {MP_ROM_QSTR(MP_QSTR_formula), MP_ROM_PTR((&sh_formula_obj))},
    {MP_ROM_QSTR(MP_QSTR_clear), MP_ROM_PTR((&sh_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_bounds), MP_ROM_PTR((&sh_bounds_obj))},
    {MP_ROM_QSTR(MP_QSTR_cells), MP_ROM_PTR((&sh_cells_obj))},
    {MP_ROM_QSTR(MP_QSTR_recalc), MP_ROM_PTR((&sh_recalc_obj))},
    {MP_ROM_QSTR(MP_QSTR_name), MP_ROM_PTR((&sh_name_obj))},
    {MP_ROM_QSTR(MP_QSTR_ref), MP_ROM_PTR((&sh_ref_obj))},
    {MP_ROM_QSTR(MP_QSTR_active), MP_ROM_PTR((&sh_active_obj))},
};
static MP_DEFINE_CONST_DICT(sheet_globals, sheet_globals_table);

const mp_obj_module_t mp_module_sheet = {
    .base = {(&mp_type_module)},
    .globals = (mp_obj_dict_t *)(&sheet_globals),
};

MP_REGISTER_MODULE(MP_QSTR__sheet, mp_module_sheet);
