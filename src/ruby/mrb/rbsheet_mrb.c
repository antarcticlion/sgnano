// Sheet（2026-11-15）: 表計算（SGCALC）のマクロからセルを読み書きする。中身は src/sgx/sgx_macro.h の sgx_macro_*。
// マクロとして走っている間だけ使える（ほかのときは RuntimeError）。セルは "A1" か (row, col)（0 始まり）で指す。
// 値: 空 = nil、数 = Integer（整数のとき）か Float、文字 = String、数式は計算した値（誤りは "#DIV/0!" などの文字）
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include <mruby/hash.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "sgx/sgx_macro.h"

static void need_macro(mrb_state *mrb) {
    if ((!sgx_macro_active()))
        mrb_raise(mrb, E_RUNTIME_ERROR,
                  "Sheet: not running as a spreadsheet macro");
}

// 引数の頭から 1 つのセルを読む（"A1" か row, col）。読んだ引数の数を返す
static int cell_arg(mrb_state *mrb, const mrb_value *a, mrb_int n, int *row,
                    int *col) {
    if (((n >= 1) && mrb_string_p(a[0]))) {
        char ref[24];
        const mrb_int l = RSTRING_LEN(a[0]);
        if (((l <= 0) || (l >= (mrb_int)sizeof ref)))
            mrb_raisef(mrb, E_ARGUMENT_ERROR, "Sheet: bad cell reference");
        memcpy(ref, RSTRING_PTR(a[0]), (size_t)l);
        ref[l] = 0;
        if (sgx_macro_parse_ref(ref, row, col))
            mrb_raisef(mrb, E_ARGUMENT_ERROR, "Sheet: bad cell reference %s",
                       ref);
        return 1;
    }
    if ((((n >= 2) && mrb_integer_p(a[0])) && mrb_integer_p(a[1]))) {
        *row = (int)mrb_integer(a[0]);
        *col = (int)mrb_integer(a[1]);
        return 2;
    }
    mrb_raise(mrb, E_ARGUMENT_ERROR,
              "Sheet: give a cell as \"A1\" or row, col");
    return 0;
}

static mrb_value value_of(mrb_state *mrb, const sgx_macro_value_t *v) {
    switch (v->kind) {
    case SGX_MCELL_NUMBER:
        if (((v->num == floor(v->num)) && (fabs(v->num) < 1e15)))
            return mrb_int_value(mrb, (mrb_int)v->num);
        return mrb_float_value(mrb, v->num);
    case SGX_MCELL_TEXT:
    case SGX_MCELL_ERROR:
        return mrb_str_new_cstr(mrb, v->text);
    default:
        return mrb_nil_value();
    }
}

static void check(mrb_state *mrb, int e, int row, int col) {
    if ((!e))
        return;
    char ref[24];
    sgx_macro_ref_name(row, col, ref, sizeof ref);
    mrb_raisef(mrb, E_ARGUMENT_ERROR, "Sheet: %s: %s", ref,
               sgx_macro_strerror(e));
}

static mrb_value get_at(mrb_state *mrb, int row, int col) {
    sgx_macro_value_t v;
    check(mrb, sgx_macro_get(row, col, (&v)), row, col);
    return value_of(mrb, (&v));
}

// Sheet.cell("A1") / Sheet["A1"] / Sheet.cell(row, col)
static mrb_value s_cell(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    const mrb_value *a;
    mrb_int n;
    mrb_get_args(mrb, "*", (&a), (&n));
    int row, col;
    (void)cell_arg(mrb, a, n, (&row), (&col));
    return get_at(mrb, row, col);
}

static void set_value(mrb_state *mrb, int row, int col, mrb_value v) {
    int e;
    if (mrb_nil_p(v))
        e = sgx_macro_clear(row, col);
    else if (mrb_integer_p(v))
        e = sgx_macro_set_number(row, col, (double)mrb_integer(v));
    else if (mrb_float_p(v))
        e = sgx_macro_set_number(row, col, mrb_float(v));
    else if (mrb_true_p(v))
        e = sgx_macro_set_text(row, col, "TRUE");
    else if (mrb_false_p(v))
        e = sgx_macro_set_text(row, col, "FALSE");
    else {
        mrb_value s = mrb_obj_as_string(mrb, v);
        e = sgx_macro_set(row, col, mrb_str_to_cstr(mrb, s));
    }
    check(mrb, e, row, col);
}

// Sheet.set("A1", v) / Sheet["A1"] = v / Sheet.set(row, col, v)。文字の先頭が "=" なら数式、nil か "" は消す
static mrb_value s_set(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    const mrb_value *a;
    mrb_int n;
    mrb_get_args(mrb, "*", (&a), (&n));
    int row, col;
    const int k = cell_arg(mrb, a, n, (&row), (&col));
    if ((n != (k + 1)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "Sheet.set: give the cell and one value");
    set_value(mrb, row, col, a[k]);
    return a[k];
}

static mrb_value s_set_formula(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    const mrb_value *a;
    mrb_int n;
    mrb_get_args(mrb, "*", (&a), (&n));
    int row, col;
    const int k = cell_arg(mrb, a, n, (&row), (&col));
    if ((n != (k + 1)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "Sheet.set_formula: give the cell and the formula");
    mrb_value s = mrb_obj_as_string(mrb, a[k]);
    check(mrb, sgx_macro_set_formula(row, col, mrb_str_to_cstr(mrb, s)), row,
          col);
    return a[k];
}

// Sheet.formula("A1"): セルの生の入力（数式は "=" 付き、空は nil）
static mrb_value s_formula(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    const mrb_value *a;
    mrb_int n;
    mrb_get_args(mrb, "*", (&a), (&n));
    int row, col;
    (void)cell_arg(mrb, a, n, (&row), (&col));
    char b[1100];
    check(mrb, sgx_macro_formula(row, col, b, sizeof b), row, col);
    return ((b[0] ? mrb_str_new_cstr(mrb, b) : mrb_nil_value()));
}

static mrb_value s_clear(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    const mrb_value *a;
    mrb_int n;
    mrb_get_args(mrb, "*", (&a), (&n));
    int row, col;
    (void)cell_arg(mrb, a, n, (&row), (&col));
    check(mrb, sgx_macro_clear(row, col), row, col);
    return mrb_nil_value();
}

// Sheet.bounds: [r0, c0, r1, c1]（0 始まり、両端を含む）か、空なら nil
static mrb_value s_bounds(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    int r0, c0, r1, c1;
    if ((sgx_macro_bounds((&r0), (&c0), (&r1), (&c1)) != 1))
        return mrb_nil_value();
    const mrb_value v[4] = {mrb_int_value(mrb, r0), mrb_int_value(mrb, c0),
                            mrb_int_value(mrb, r1), mrb_int_value(mrb, c1)};
    return mrb_ary_new_from_values(mrb, 4, v);
}

// Sheet.each { |ref, value| ... }: いま使っている範囲の空でないセルを、上の行から左から（呼んだときの範囲）
static mrb_value s_each(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    mrb_value blk;
    mrb_get_args(mrb, "&", (&blk));
    int r0, c0, r1, c1;
    if ((sgx_macro_bounds((&r0), (&c0), (&r1), (&c1)) != 1))
        return mrb_nil_value();
    for (int r = r0; (r <= r1); (r++))
        for (int c = c0; (c <= c1); (c++)) {
            sgx_macro_value_t v;
            if ((sgx_macro_get(r, c, (&v)) || (v.kind == SGX_MCELL_EMPTY)))
                continue;
            char ref[24];
            sgx_macro_ref_name(r, c, ref, sizeof ref);
            const int ai = mrb_gc_arena_save(mrb);
            const mrb_value args[2] = {mrb_str_new_cstr(mrb, ref),
                                       value_of(mrb, (&v))};
            if ((!mrb_nil_p(blk)))
                mrb_yield_argv(mrb, blk, 2, args);
            mrb_gc_arena_restore(mrb, ai);
        }
    return mrb_nil_value();
}

static mrb_value s_recalc(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    sgx_macro_recalc();
    return mrb_nil_value();
}
static mrb_value s_name(mrb_state *mrb, mrb_value self) {
    (void)self;
    need_macro(mrb);
    return mrb_str_new_cstr(mrb, sgx_macro_name());
}
// Sheet.ref(row, col) -> "A1"
static mrb_value s_ref(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int r, c;
    mrb_get_args(mrb, "ii", (&r), (&c));
    char ref[24];
    sgx_macro_ref_name((int)r, (int)c, ref, sizeof ref);
    return mrb_str_new_cstr(mrb, ref);
}
static mrb_value s_active(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(sgx_macro_active());
}

bool rbsheet_mrb_init(mrb_state *mrb) {
    struct RClass *c = mrb_define_class(mrb, "Sheet", mrb->object_class);
    mrb_define_class_method(mrb, c, "cell", s_cell, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "[]", s_cell, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "set", s_set, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "[]=", s_set, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "set_formula", s_set_formula,
                            MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "formula", s_formula, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "clear", s_clear, MRB_ARGS_ANY());
    mrb_define_class_method(mrb, c, "bounds", s_bounds, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "each", s_each, MRB_ARGS_BLOCK());
    mrb_define_class_method(mrb, c, "recalc", s_recalc, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "name", s_name, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "ref", s_ref, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, c, "active?", s_active, MRB_ARGS_NONE());
    return true;
}
