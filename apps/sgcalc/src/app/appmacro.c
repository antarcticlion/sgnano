/* SGCALC — running macros (2026-11-15, SGX ABI 5.10).  The firmware runs the code (macro_run) and calls
 * the sheet callbacks below from the language's task while the SGCALC task waits inside macro_run, so the
 * callbacks touch only app.sheet (no screen, keys or files). */
#include "app.h"
#include "macro.h"
#include "appmacro.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char macro_last_error[512];
static char *src_buf; /* SC_MACRO_MAX_BYTES + 1, taken on first use */

/* ---- the sheet callbacks ---- */
static bool in_sheet(int row, int col) {
    return (((((row >= 0) && (col >= 0)) && (row < SC_MAX_ROWS)) &&
             (col < SC_MAX_COLS)));
}
static int cb_get(void *u, int row, int col, sgx_macro_value_t *o) {
    (void)u;
    if ((!in_sheet(row, col)))
        return -SGX_EINVAL;
    memset(o, 0, sizeof *o);
    const ScValue v = sc_cell_value((&app.sheet), row, col);
    switch (v.type) {
    case SC_V_NUMBER:
        o->kind = SGX_MCELL_NUMBER;
        o->num = v.num;
        break;
    case SC_V_TEXT:
        o->kind = SGX_MCELL_TEXT;
        snprintf(o->text, sizeof o->text, "%s", v.text);
        break;
    case SC_V_ERROR:
        o->kind = SGX_MCELL_ERROR;
        snprintf(o->text, sizeof o->text, "%s", sc_error_text(v.err));
        break;
    default:
        o->kind = SGX_MCELL_EMPTY;
        break;
    }
    return 0;
}
static int done(int e) {
    if ((e != SC_OK))
        return (((e == SC_ERR_NOMEM) ? -SGX_ENOMEM : -SGX_EINVAL));
    sc_recalc((
        &app.sheet)); /* formulas that depend on the cell are evaluated again */
    app.dirty = true;
    return 0;
}
static int cb_set_number(void *u, int row, int col, double v) {
    (void)u;
    return ((in_sheet(row, col) ? done(sc_set_number((&app.sheet), row, col, v))
                                : -SGX_EINVAL));
}
static int cb_set_text(void *u, int row, int col, const char *t) {
    (void)u;
    return ((in_sheet(row, col) ? done(sc_set_text((&app.sheet), row, col, t))
                                : -SGX_EINVAL));
}
static int cb_set_formula(void *u, int row, int col, const char *f) {
    (void)u;
    return ((in_sheet(row, col)
                 ? done(sc_set_formula((&app.sheet), row, col, f))
                 : -SGX_EINVAL));
}
static int cb_clear(void *u, int row, int col) {
    (void)u;
    if ((!in_sheet(row, col)))
        return -SGX_EINVAL;
    sc_clear_cell((&app.sheet), row, col);
    return done(SC_OK);
}
static int cb_formula(void *u, int row, int col, char *out, uint32_t n) {
    (void)u;
    if ((!in_sheet(row, col)))
        return -SGX_EINVAL;
    sc_cell_input(sc_get((&app.sheet), row, col), out, n);
    return 0;
}
static int cb_bounds(void *u, int *r0, int *c0, int *r1, int *c1) {
    (void)u;
    return ((sc_bounds((&app.sheet), r0, c0, r1, c1) ? 1 : 0));
}
static void cb_recalc(void *u) {
    (void)u;
    sc_recalc_all((&app.sheet));
}
static const char *cb_name(void *u) {
    (void)u;
    return app.sheet.name;
}

static const sgx_macro_sheet_t SHEET_OPS = {
    .size = sizeof(sgx_macro_sheet_t),
    .user = NULL,
    .get_cell = cb_get,
    .set_number = cb_set_number,
    .set_text = cb_set_text,
    .set_formula = cb_set_formula,
    .clear_cell = cb_clear,
    .get_formula = cb_formula,
    .bounds = cb_bounds,
    .recalc = cb_recalc,
    .name = cb_name,
    .max_rows = SC_MAX_ROWS,
    .max_cols = SC_MAX_COLS,
};

/* ---- running ---- */
bool macro_available(void) {
    const sgx_api_t *a = app.api;
    return (((a && (a->size >=
                    (offsetof(sgx_api_t, macro_run) + sizeof a->macro_run))) &&
             a->macro_run));
}

static bool take_buf(void) {
    if ((!src_buf))
        src_buf = malloc((SC_MACRO_MAX_BYTES + 1u));
    return ((src_buf != NULL));
}

static const char *macro_error_text(int e) {
    static char b[160];
    snprintf(b, sizeof b, "%s", app_tr(sc_macro_strerror(e)));
    return b;
}

/* Runs code of lang; ref names the block for the status line.  Returns true when it ran without errors. */
static bool run_code(int lang, const char *code, size_t len, const char *ref) {
    char where[80], wfmt[64];
    snprintf(wfmt, sizeof wfmt, "%s", app_tr("Macro: %s %s ..."));
    snprintf(where, sizeof where, wfmt, sc_macro_lang_name(lang), ref);
    app_status("%s", where);
    app_draw_all(); /* show the status before the macro runs (the screen stays as it is) */
    if ((!macro_available())) {
        char efmt[128];
        snprintf(
            efmt, sizeof efmt, "%s",
            app_tr(
                "%s: this firmware cannot run macros (SGX ABI 5.10 or later)"));
        snprintf(macro_last_error, sizeof macro_last_error, efmt, ref);
        app_status("Macro error: %s", macro_last_error);
        return false;
    }
    char err[400];
    err[0] = 0;
    const int e = app.api->macro_run((unsigned)lang, code, (uint32_t)len,
                                     (&SHEET_OPS), err, sizeof err);
    sc_recalc_all((&app.sheet));
    app.dirty = true;
    if ((e == 0)) {
        macro_last_error[0] = 0;
        app_status("Macro: %s done", ref);
        return true;
    }
    char whybuf[400];
    if (err[0])
        snprintf(whybuf, sizeof whybuf, "%s", err);
    else {
        const char *w =
            (((e == -SGX_EBUSY)
                  ? "a macro is already running"
                  : ((e == -SGX_ENOTSUP)
                         ? "this language is not available"
                         : ((e == -SGX_ENOMEM)
                                ? "not enough memory"
                                : "the macro stopped with an error"))));
        snprintf(whybuf, sizeof whybuf, "%s", app_tr(w));
    }
    const char *why = whybuf;
    /* the status line gets the last non-empty line (Python's "ZeroDivisionError: ..." comes after
     * "Traceback ..."); Last error shows it all */
    {
        char efmt[64], label[48];
        snprintf(efmt, sizeof efmt, "%s", app_tr("%s: %s"));
        snprintf(label, sizeof label, "%s (%s)", ref, sc_macro_lang_name(lang));
        snprintf(macro_last_error, sizeof macro_last_error, efmt, label, why);
    }
    char line[120] = "";
    for (const char *p = why; (*p);) {
        const char *end = strchr(p, '\n');
        const size_t n = ((end ? (size_t)(end - p) : strlen(p)));
        if (n) {
            snprintf(line, sizeof line, "%.*s",
                     (int)((n < (sizeof line - 1)) ? n : (sizeof line - 1)), p);
        }
        p += ((n + (end ? 1 : 0)));
    }
    app_status("Macro error %s: %s", ref, line);
    printf("[sgcalc] macro %s: %s\n", ref, why);
    return false;
}

static void ref_name(int row, int col, char *out, size_t n) {
    char c[8];
    sc_col_name(col, c, sizeof c);
    snprintf(out, n, "%s%d", c, (row + 1));
}

static bool run_block(int hrow, int col) {
    char ref[16];
    ref_name(hrow, col, ref, sizeof ref);
    if ((!take_buf())) {
        app_status("Macro: not enough memory");
        return false;
    }
    size_t len;
    int lang, last;
    const int e =
        sc_macro_build((&app.sheet), hrow, col, src_buf,
                       (SC_MACRO_MAX_BYTES + 1u), (&len), (&lang), (&last));
    if ((e != SC_MACRO_OK)) {
        const char *et = macro_error_text(e);
        char efmt[64];
        snprintf(efmt, sizeof efmt, "%s", app_tr("%s: %s"));
        snprintf(macro_last_error, sizeof macro_last_error, efmt, ref, et);
        app_status("Macro error %s: %s", ref, et);
        return false;
    }
    return run_code(lang, src_buf, len, ref);
}

void macro_run_current(void) {
    int h;
    if ((!sc_macro_find((&app.sheet), app.row, app.col, (&h)))) {
        app_status(
            "Macro: the cursor is not on a macro (a #!ruby / #!python / #!basic cell or the cells below it)");
        return;
    }
    (void)run_block(h, app.col);
}

void macro_run_selection(int r0, int c0, int r1, int c1) {
    char ref[16];
    ref_name(r0, c0, ref, sizeof ref);
    if ((!take_buf())) {
        app_status("Macro: not enough memory");
        return;
    }
    size_t len;
    int lang;
    const int e =
        sc_macro_build_range((&app.sheet), r0, c0, r1, c1, src_buf,
                             (SC_MACRO_MAX_BYTES + 1u), (&len), (&lang));
    if ((e != SC_MACRO_OK)) {
        const char *et = macro_error_text(e);
        char efmt[64];
        snprintf(efmt, sizeof efmt, "%s", app_tr("%s: %s"));
        snprintf(macro_last_error, sizeof macro_last_error, efmt, ref, et);
        app_status("Macro error %s: %s", ref, et);
        return;
    }
    (void)run_code(lang, src_buf, len, ref);
}

void macro_run_all(void) {
    int rows[SC_MACRO_MAX_BLOCKS], cols[SC_MACRO_MAX_BLOCKS];
    const int n = sc_macro_list((&app.sheet), rows, cols, SC_MACRO_MAX_BLOCKS);
    if ((!n)) {
        app_status("Macro: no macro in the sheet");
        return;
    }
    /* one format for any count, so that the firmware can translate it (an English plural "s" cannot be) */
    if ((!app_confirm(
            "Run all macros",
            "Macros: %d. Run them all, top-left to bottom-right? Changes cannot be undone.",
            n))) {
        app_status("Cancelled");
        return;
    }
    int ok = 0;
    for (int i = 0; (i < n); (i++)) {
        if (app.api->stop_requested())
            break;
        if ((!run_block(rows[i], cols[i])))
            return; /* stop at the first error (the status line has it) */
        ok++;
    }
    app_status("Macro: %d of %d done", ok, n);
}
