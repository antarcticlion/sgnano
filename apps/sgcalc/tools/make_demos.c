/* SGCALC demo-sheet generator (host).
 *
 *   make demos
 *
 * Writes demo/01_basic, 02_formulas, 03_formatting, 04_graphs, 05_files.
 * The files are generated through the same core used by SGCALC, so colours,
 * row heights and formulas are saved exactly as the application saves them.
 */
#include "buf.h"
#include "csv.h"
#include "ods.h"
#include "sheet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;

static void mkdir_ok(const char *p) {
    (void)mkdir(p, 0777); /* an existing directory is fine */
}

static ScSheet *new_sheet(const char *name) {
    ScSheet *s = (ScSheet *)calloc(1, sizeof *s);
    if ((!s)) {
        failures++;
        return NULL;
    }
    sc_init(s);
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

static void input(ScSheet *s, int r, int c, const char *v) {
    int e = sc_set_input(s, r, c, v);
    if (e) {
        printf("input error %d at %d,%d\n", e, r, c);
        failures++;
    }
}

static void text(ScSheet *s, int r, int c, const char *v) {
    int e = sc_set_text(s, r, c, v);
    if (e) {
        printf("text error %d at %d,%d\n", e, r, c);
        failures++;
    }
}

static void formula(ScSheet *s, int r, int c, const char *v) {
    int e = sc_set_formula(s, r, c, v);
    if (e) {
        printf("formula error %d at %d,%d\n", e, r, c);
        failures++;
    }
}

static void width(ScSheet *s, int c, int w) {
    if (((c < 0) || (c >= SC_MAX_COLS)))
        return;
    if ((w < SC_MIN_WIDTH))
        w = SC_MIN_WIDTH;
    if ((w > SC_MAX_WIDTH))
        w = SC_MAX_WIDTH;
    s->width[c] = (uint8_t)w;
}

static void height(ScSheet *s, int r, int h) {
    if (sc_set_row_height(s, r, h)) {
        printf("height error at %d\n", r);
        failures++;
    }
}

static void style(ScSheet *s, int r, int c, int fg, int bg) {
    int e = sc_set_style_range(s, r, c, r, c, fg, bg, true, true);
    if (e) {
        printf("style error %d at %d,%d\n", e, r, c);
        failures++;
    }
}

static void style_range(ScSheet *s, int r0, int c0, int r1, int c1, int fg,
                        int bg) {
    int e = sc_set_style_range(s, r0, c0, r1, c1, fg, bg, true, true);
    if (e) {
        printf("style error %d at %d,%d-%d,%d\n", e, r0, c0, r1, c1);
        failures++;
    }
}

static void fit_row_to_text(ScSheet *s, int row, int col);

static void save_ods(ScSheet *s, const char *path, bool flat) {
    fit_row_to_text(s, 0, 0); /* the demo title */
    Buf b;
    buf_init((&b));
    int e = ods_save(s, (&b), flat);
    if ((e != SC_OK)) {
        printf("save %s failed: %d\n", path, e);
        failures++;
        buf_free((&b));
        return;
    }
    FILE *f = fopen(path, "wb");
    if ((!f)) {
        printf("cannot write %s\n", path);
        failures++;
        buf_free((&b));
        return;
    }
    if ((fwrite(b.p, 1, b.len, f) != b.len)) {
        printf("short write %s\n", path);
        failures++;
    }
    fclose(f);
    ScSheet check;
    sc_init((&check));
    e = ods_load((&check), (const uint8_t *)b.p, b.len);
    if ((e != SC_OK)) {
        printf("verify %s failed: %d\n", path, e);
        failures++;
    }
    sc_free((&check));
    printf("%s (%lu bytes)\n", path, (unsigned long)b.len);
    buf_free((&b));
}

static void save_csv(ScSheet *s, const char *path) {
    Buf b;
    buf_init((&b));
    int e = csv_save(s, (&b));
    if ((e != SC_OK)) {
        printf("save %s failed: %d\n", path, e);
        failures++;
        buf_free((&b));
        return;
    }
    FILE *f = fopen(path, "wb");
    if ((!f)) {
        printf("cannot write %s\n", path);
        failures++;
        buf_free((&b));
        return;
    }
    if ((fwrite(b.p, 1, b.len, f) != b.len)) {
        printf("short write %s\n", path);
        failures++;
    }
    fclose(f);
    ScSheet check;
    sc_init((&check));
    e = csv_load((&check), b.p, b.len);
    if ((e != SC_OK)) {
        printf("verify %s failed: %d\n", path, e);
        failures++;
    }
    sc_free((&check));
    printf("%s (%lu bytes)\n", path, (unsigned long)b.len);
    buf_free((&b));
}

static void header(ScSheet *s, int row, int col, const char *label) {
    text(s, row, col, label);
    style(s, row, col, 15, 1);
}

static void title(ScSheet *s, int row, const char *label) {
    text(s, row, 0, label);
    style(s, row, 0, 14, 0);
}

/* Set a row's height to the number of text lines its cell needs at the
 * current column width.  Used for titles and notes, never for demo data. */
static void fit_row_to_text(ScSheet *s, int row, int col) {
    const ScCell *c = sc_get(s, row, col);
    if (((!c) || (!c->text)))
        return;
    const int w = ((s->width[col] ? s->width[col] : SC_DEFAULT_WIDTH));
    int lines = sc_text_wrap_count(c->text, w);
    if ((lines < SC_MIN_HEIGHT))
        lines = SC_MIN_HEIGHT;
    if ((lines > SC_MAX_HEIGHT))
        lines = SC_MAX_HEIGHT;
    height(s, row, lines);
}

/* ---------------------------------------------------------------- 01 basic */

static void basic_grid(void) {
    ScSheet *s = new_sheet("Basic grid");
    if ((!s))
        return;
    title(s, 0, "Basic grid");
    text(s, 1, 0, "Edit with Enter or F2.  Delete clears.  Ctrl+C/V copies.");
    style(s, 1, 0, 7, 0);
    header(s, 3, 0, "Item");
    header(s, 3, 1, "Qty");
    header(s, 3, 2, "Price");
    header(s, 3, 3, "Total");
    static const char *items[] = {"Apple", "Orange", "Bread", "Milk", "Coffee"};
    const double qty[] = {3, 5, 2, 1, 2};
    const double price[] = {1.25, 0.80, 2.40, 1.60, 4.50};
    for (int i = 0; (i < 5); (i++)) {
        text(s, (4 + i), 0, items[i]);
        char b[32];
        snprintf(b, sizeof b, "%.2f", qty[i]);
        input(s, (4 + i), 1, b);
        snprintf(b, sizeof b, "%.2f", price[i]);
        input(s, (4 + i), 2, b);
        snprintf(b, sizeof b, "=B%d*C%d", (5 + i), (5 + i));
        formula(s, (4 + i), 3, b);
    }
    text(s, 9, 0, "Total");
    formula(s, 9, 3, "=SUM(D5:D9)");
    style_range(s, 9, 0, 9, 3, 15, 4);
    width(s, 0, 14);
    width(s, 1, 6);
    width(s, 2, 9);
    width(s, 3, 11);
    fit_row_to_text(s, 1, 0);
    save_ods(s, "demo/01_basic/grid_basics.ods", false);
    sc_free(s);
    free(s);
}

static void basic_edit(void) {
    ScSheet *s = new_sheet("Edit practice");
    if ((!s))
        return;
    title(s, 0, "Edit / delete");
    text(s, 1, 0, "Change a name, delete a row, then press F7 on A4:C9.");
    style(s, 1, 0, 7, 0);
    header(s, 3, 0, "Task");
    header(s, 3, 1, "Owner");
    header(s, 3, 2, "Status");
    static const char *task[] = {"Design screen", "Write manual", "Test ODS",
                                 "Test CSV", "Release"};
    static const char *owner[] = {"Aki", "Ben", "Chika", "Dai", ""};
    static const char *state[] = {"done", "wip", "todo", "todo", ""};
    for (int i = 0; (i < 5); (i++)) {
        text(s, (4 + i), 0, task[i]);
        text(s, (4 + i), 1, owner[i]);
        text(s, (4 + i), 2, state[i]);
        if (((i % 2) == 0))
            style_range(s, (4 + i), 0, (4 + i), 2, 15, 8);
    }
    width(s, 0, 22);
    width(s, 1, 10);
    width(s, 2, 10);
    fit_row_to_text(s, 1, 0);
    height(s, 4, 2);
    save_ods(s, "demo/01_basic/edit_and_delete.ods", false);
    sc_free(s);
    free(s);
}

static void basic_copy(void) {
    ScSheet *s = new_sheet("Copy paste");
    if ((!s))
        return;
    header(s, 0, 0, "A");
    header(s, 0, 1, "B");
    header(s, 0, 2, "A+B");
    header(s, 0, 3, "A*B");
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        snprintf(b, sizeof b, "%d", (3 + (i * 2)));
        input(s, (1 + i), 0, b);
        snprintf(b, sizeof b, "%d", (2 + i));
        input(s, (1 + i), 1, b);
        snprintf(b, sizeof b, "=A%d+B%d", (2 + i), (2 + i));
        formula(s, (1 + i), 2, b);
        snprintf(b, sizeof b, "=A%d*B%d", (2 + i), (2 + i));
        formula(s, (1 + i), 3, b);
    }

    /* A second table with the same shape: paste the formulas here and the
     * relative cell references move from rows 2..5 to rows 7..10. */
    header(s, 6, 0, "A");
    header(s, 6, 1, "B");
    header(s, 6, 2, "A+B");
    header(s, 6, 3, "A*B");
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        snprintf(b, sizeof b, "%d", (10 * (i + 1)));
        input(s, (7 + i), 0, b);
        snprintf(b, sizeof b, "%d", (i + 1));
        input(s, (7 + i), 1, b);
    }
    text(s, 11, 0, "Copy");
    text(s, 11, 1, "C2:D5");
    text(s, 11, 2, "to C8");
    style_range(s, 11, 0, 11, 2, 14, 0);
    width(s, 0, 8);
    width(s, 1, 8);
    width(s, 2, 10);
    width(s, 3, 10);
    save_csv(s, "demo/01_basic/copy_paste.csv");
    sc_free(s);
    free(s);
}

/* ------------------------------------------------------------ 02 formulas */

static void formula_arithmetic(void) {
    ScSheet *s = new_sheet("Arithmetic");
    if ((!s))
        return;
    title(s, 0, "Arithmetic");
    header(s, 2, 0, "A");
    header(s, 2, 1, "B");
    header(s, 2, 2, "A+B");
    header(s, 2, 3, "A-B");
    header(s, 2, 4, "A*B");
    header(s, 2, 5, "A/B");
    header(s, 2, 6, "A^B");
    header(s, 2, 7, "MOD");
    const int av[] = {12, 7, -3, 9};
    const int bv[] = {4, 2, 2, 4};
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        snprintf(b, sizeof b, "%d", av[i]);
        input(s, (3 + i), 0, b);
        snprintf(b, sizeof b, "%d", bv[i]);
        input(s, (3 + i), 1, b);
        snprintf(b, sizeof b, "=A%d+B%d", (4 + i), (4 + i));
        formula(s, (3 + i), 2, b);
        snprintf(b, sizeof b, "=A%d-B%d", (4 + i), (4 + i));
        formula(s, (3 + i), 3, b);
        snprintf(b, sizeof b, "=A%d*B%d", (4 + i), (4 + i));
        formula(s, (3 + i), 4, b);
        snprintf(b, sizeof b, "=A%d/B%d", (4 + i), (4 + i));
        formula(s, (3 + i), 5, b);
        snprintf(b, sizeof b, "=A%d^B%d", (4 + i), (4 + i));
        formula(s, (3 + i), 6, b);
        snprintf(b, sizeof b, "=MOD(A%d,B%d)", (4 + i), (4 + i));
        formula(s, (3 + i), 7, b);
    }
    text(s, 8, 0, "Absolute reference example:");
    text(s, 9, 0, "Rate");
    input(s, 9, 1, "0.08");
    input(s, 10, 0, "100");
    formula(s, 10, 1, "=A11*$B$10");
    text(s, 12, 0, "Comparison");
    formula(s, 12, 1, "=A4>B4");
    formula(s, 12, 2, "=A4=B4");
    formula(s, 12, 3, "=A4<B4");
    formula(s, 12, 4, "=A4<>B4");
    width(s, 0, 8);
    width(s, 1, 8);
    width(s, 2, 8);
    width(s, 3, 8);
    width(s, 4, 8);
    width(s, 5, 8);
    width(s, 6, 8);
    width(s, 7, 8);
    save_ods(s, "demo/02_formulas/arithmetic.ods", false);
    sc_free(s);
    free(s);
}

static void formula_aggregate(void) {
    ScSheet *s = new_sheet("Aggregates");
    if ((!s))
        return;
    title(s, 0, "Aggregate functions");
    header(s, 2, 0, "Value");
    header(s, 2, 1, "Note");
    const double vals[] = {10, 25, 5, 40};
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        snprintf(b, sizeof b, "%.0f", vals[i]);
        input(s, (3 + i), 0, b);
        text(s, (3 + i), 1, "number");
    }
    text(s, 7, 1, "blank row below");
    text(s, 8, 0, "text");
    text(s, 8, 1, "not counted by COUNT");
    header(s, 10, 3, "Function");
    header(s, 10, 4, "Result");
    static const char *names[] = {"SUM",   "AVERAGE", "MIN",     "MAX",
                                  "COUNT", "COUNTA",  "PRODUCT", "SUM (;)"};
    static const char *forms[] = {"=SUM(A4:A9)",     "=AVERAGE(A4:A9)",
                                  "=MIN(A4:A9)",     "=MAX(A4:A9)",
                                  "=COUNT(A4:A9)",   "=COUNTA(A4:B9)",
                                  "=PRODUCT(A4:A8)", "=SUM(A4;A5;A6)"};
    for (int i = 0; (i < 8); (i++)) {
        text(s, (11 + i), 3, names[i]);
        formula(s, (11 + i), 4, forms[i]);
        style(s, (11 + i), 4, 14, 0);
    }
    width(s, 0, 8);
    width(s, 1, 26);
    width(s, 3, 14);
    width(s, 4, 12);
    save_ods(s, "demo/02_formulas/aggregate.ods", false);
    sc_free(s);
    free(s);
}

static void formula_logic(void) {
    ScSheet *s = new_sheet("Logic and text");
    if ((!s))
        return;
    title(s, 0, "Logic and text");
    header(s, 2, 0, "Name");
    header(s, 2, 1, "Score");
    header(s, 2, 2, "Result");
    header(s, 2, 3, "Upper");
    header(s, 2, 4, "Length");
    const char *names[] = {"Alice", "Bob", "Chika", "Dai"};
    const int scores[] = {85, 72, 91, 45};
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        text(s, (3 + i), 0, names[i]);
        snprintf(b, sizeof b, "%d", scores[i]);
        input(s, (3 + i), 1, b);
        snprintf(b, sizeof b, "=IF(B%d>=80,\"Pass\",\"Fail\")", (4 + i));
        formula(s, (3 + i), 2, b);
        snprintf(b, sizeof b, "=UPPER(A%d)", (4 + i));
        formula(s, (3 + i), 3, b);
        snprintf(b, sizeof b, "=LEN(A%d)", (4 + i));
        formula(s, (3 + i), 4, b);
    }
    text(s, 8, 0, "AND/OR/NOT");
    formula(s, 8, 1, "=AND(B4>0,B5>0)");
    formula(s, 8, 2, "=OR(B4>90,B5>90)");
    formula(s, 8, 3, "=NOT(B6>90)");
    text(s, 9, 0, "IFERROR");
    formula(s, 9, 1, "=IFERROR(1/0,\"safe\")");
    text(s, 10, 0, "Text");
    formula(s, 10, 1, "=LEFT(\"SGCALC\",2)");
    formula(s, 10, 2, "=MID(\"SGCALC\",3,3)");
    formula(s, 10, 3, "=TRIM(\"  a   b  \")");
    formula(s, 10, 4, "=CONCATENATE(\"A\",1,\"B\")");
    text(s, 11, 0, "RIGHT/LOWER/&");
    formula(s, 11, 1, "=RIGHT(\"SGCALC\",3)");
    formula(s, 11, 2, "=LOWER(\"MiXeD\")");
    formula(s, 11, 3, "=A4&\"-\"&B4");
    width(s, 0, 12);
    width(s, 1, 10);
    width(s, 2, 14);
    width(s, 3, 12);
    width(s, 4, 10);
    save_ods(s, "demo/02_formulas/logic_text.ods", false);
    sc_free(s);
    free(s);
}

static void formula_math(void) {
    ScSheet *s = new_sheet("Math");
    if ((!s))
        return;
    title(s, 0, "Math functions");
    header(s, 2, 0, "Function");
    header(s, 2, 1, "Formula source");
    header(s, 2, 2, "Result");
    static const char *names[] = {
        "ABS(-12.5)",       "SQRT(81)",    "INT(7.9)",
        "ROUND(3.14159,2)", "POWER(2,10)", "PI()",
        "ROUND(PI(),3)",    "MOD(17,5)",   "SUM(1;2;3)"};
    static const char *forms[] = {
        "=ABS(-12.5)",       "=SQRT(81)",    "=INT(7.9)",
        "=ROUND(3.14159,2)", "=POWER(2,10)", "=PI()",
        "=ROUND(PI(),3)",    "=MOD(17,5)",   "=SUM(1;2;3)"};
    for (int i = 0; (i < 9); (i++)) {
        text(s, (3 + i), 0, names[i]);
        text(s, (3 + i), 1, forms[i]);    /* show the source as text */
        formula(s, (3 + i), 2, forms[i]); /* and evaluate it here */
        style(s, (3 + i), 2, 14, 0);
    }
    width(s, 0, 22);
    width(s, 1, 20);
    width(s, 2, 12);
    save_ods(s, "demo/02_formulas/math_functions.ods", false);
    sc_free(s);
    free(s);
}

static void formula_errors(void) {
    ScSheet *s = new_sheet("Errors");
    if ((!s))
        return;
    title(s, 0, "Formula errors");
    header(s, 2, 0, "Formula");
    header(s, 2, 1, "Shown as");
    header(s, 2, 2, "Why");
    formula(s, 3, 0, "=1/0");
    text(s, 3, 2, "division by zero");
    formula(s, 4, 0, "=SQRT(-1)");
    text(s, 4, 2, "square root of a negative number");
    formula(s, 5, 0, "=UNKNOWN(1)");
    text(s, 5, 2, "unknown function");
    formula(s, 6, 0, "=1+\"text\"");
    text(s, 6, 2, "text is not a number");
    formula(s, 7, 0, "=A9");
    formula(s, 8, 0, "=A8");
    text(s, 8, 2, "circular reference");
    formula(s, 9, 0, "=SUM(\"text\")");
    text(s, 9, 1, "0 (no error)");
    text(s, 9, 2, "SUM ignores text");
    width(s, 0, 20);
    width(s, 1, 12);
    width(s, 2, 34);
    height(s, 3, 2);
    style_range(s, 3, 0, 8, 2, 15, 0);
    save_ods(s, "demo/02_formulas/errors.ods", false);
    sc_free(s);
    free(s);
}

/* ---------------------------------------------------------- 03 formatting */

static const char *COLOUR_NAME[16] = {
    "Black",        "Blue",        "Red",           "Magenta",
    "Green",        "Cyan",        "Yellow",        "White",
    "Gray",         "Bright blue", "Bright red",    "Bright magenta",
    "Bright green", "Bright cyan", "Bright yellow", "Bright white"};

static void formatting_palette(void) {
    ScSheet *s = new_sheet("Palette");
    if ((!s))
        return;
    title(s, 0, "16-colour palette");
    header(s, 2, 0, "No.");
    header(s, 2, 1, "Name");
    header(s, 2, 2, "Text sample");
    header(s, 2, 3, "Background");
    for (int i = 0; (i < 16); (i++)) {
        char b[16];
        snprintf(b, sizeof b, "%d", i);
        input(s, (3 + i), 0, b);
        text(s, (3 + i), 1, COLOUR_NAME[i]);
        /* Put dark text on white and light text on black so every sample
         * stays visible, including black and white. */
        const int cbg = ((((i <= 6) || (i == 8)) ? 7 : 0));
        const int dfg = ((((i >= 6) && (i != 8)) ? 0 : 15));
        text(s, (3 + i), 2, "Aa 123 SGCALC");
        style(s, (3 + i), 2, i, cbg);
        text(s, (3 + i), 3, "background");
        style(s, (3 + i), 3, dfg, i);
    }
    width(s, 0, 6);
    width(s, 1, 18);
    width(s, 2, 22);
    width(s, 3, 16);
    save_ods(s, "demo/03_formatting/palette.ods", false);
    sc_free(s);
    free(s);
}

static void formatting_heights(void) {
    ScSheet *s = new_sheet("Borders and heights");
    if ((!s))
        return;
    title(s, 0, "Borders / heights");
    text(s, 1, 1, "Rows 5-9: heights 1,2,3,4,2. Colours change per row.");
    style(s, 1, 1, 7, 0);
    header(s, 3, 0, "Item");
    header(s, 3, 1, "Description");
    header(s, 3, 2, "Qty");
    header(s, 3, 3, "Price");
    header(s, 3, 4, "Total");
    text(s, 4, 0, "A");
    text(s, 4, 1, "one line");
    input(s, 4, 2, "1");
    input(s, 4, 3, "10");
    formula(s, 4, 4, "=C5*D5");
    text(s, 5, 0, "B");
    text(s, 5, 1, "two lines: this text wraps when the row is tall enough");
    input(s, 5, 2, "2");
    input(s, 5, 3, "20");
    formula(s, 5, 4, "=C6*D6");
    text(s, 6, 0, "C");
    text(
        s, 6, 1,
        "three lines: the row height is three text rows, so this sentence wraps across multiple lines.");
    input(s, 6, 2, "3");
    input(s, 6, 3, "30");
    formula(s, 6, 4, "=C7*D7");
    text(s, 7, 0, "D");
    text(s, 7, 1, "four lines: a tall row for long descriptions and notes.");
    input(s, 7, 2, "4");
    input(s, 7, 3, "40");
    formula(s, 7, 4, "=C8*D8");
    text(s, 8, 0, "E");
    text(s, 8, 1, "two lines again");
    input(s, 8, 2, "5");
    input(s, 8, 3, "50");
    formula(s, 8, 4, "=C9*D9");
    height(s, 4, 1);
    height(s, 5, 2);
    height(s, 6, 3);
    height(s, 7, 4);
    height(s, 8, 2);
    style_range(s, 4, 0, 4, 4, 15, 0);
    style_range(s, 5, 0, 5, 4, 14, 1);
    style_range(s, 6, 0, 6, 4, 15, 4);
    style_range(s, 7, 0, 7, 4, 0, 14);
    style_range(s, 8, 0, 8, 4, 0, 11);
    width(s, 0, 8);
    width(s, 1, 34);
    width(s, 2, 6);
    width(s, 3, 8);
    width(s, 4, 10);
    fit_row_to_text(s, 1, 1);
    save_ods(s, "demo/03_formatting/borders_and_heights.ods", false);
    sc_free(s);
    free(s);
}

static void formatting_row_heights(void) {
    ScSheet *s = new_sheet("Row heights");
    if ((!s))
        return;
    title(s, 0, "Row heights 1-8");
    header(s, 2, 0, "Height");
    header(s, 2, 1, "Text");
    for (int i = 0; (i < 8); (i++)) {
        char b[40];
        snprintf(b, sizeof b, "%d", (i + 1));
        input(s, (3 + i), 0, b);
        snprintf(b, sizeof b, "This row is %d text row%s tall.", (i + 1),
                 (i ? "s" : ""));
        text(s, (3 + i), 1, b);
        height(s, (3 + i), (i + 1));
        style_range(s, (3 + i), 0, (3 + i), 1, 15, ((i % 2) ? 1 : 4));
    }
    width(s, 0, 10);
    width(s, 1, 30);
    save_ods(s, "demo/03_formatting/row_heights.ods", false);
    sc_free(s);
    free(s);
}

static void formatting_column_widths(void) {
    ScSheet *s = new_sheet("Column widths");
    if ((!s))
        return;
    title(s, 0, "Widths");
    static const int widths[] = {4, 6, 8, 12, 20, 30};
    for (int i = 0; (i < 6); (i++)) {
        char b[8];
        snprintf(b, sizeof b, "%d", widths[i]);
        header(s, 2, i, b);
        text(s, 3, i, "123456789012345678901234567890");
        text(s, 4, i, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        width(s, i, widths[i]);
    }
    text(s, 5, 5, "Sheet > Column width...");
    style(s, 5, 5, 7, 0);
    save_ods(s, "demo/03_formatting/column_widths.ods", false);
    sc_free(s);
    free(s);
}

static void formatting_autofit(void) {
    ScSheet *s = new_sheet("Auto fit");
    if ((!s))
        return;
    title(s, 0, "Auto fit F7: A3:C6");
    header(s, 2, 0, "Long text");
    header(s, 2, 1, "Multi-line");
    header(s, 2, 2, "Number");
    text(
        s, 3, 0,
        "This is a long line of text that is intentionally wider than the column.");
    text(s, 3, 1, "first line\nsecond line\nthird line");
    input(s, 3, 2, "12345");
    text(s, 4, 0, "Another long cell for the auto-fit demo.");
    text(s, 4, 1, "short");
    input(s, 4, 2, "0.125");
    text(s, 5, 0, "Short");
    text(s, 5, 1, "a\nb\nc\nd\ne");
    input(s, 5, 2, "999999");
    width(s, 0, 8);
    width(s, 1, 8);
    width(s, 2, 8);
    height(s, 3, 1);
    height(s, 4, 1);
    height(s, 5, 1);
    save_ods(s, "demo/03_formatting/auto_fit.ods", false);
    sc_free(s);
    free(s);
}

static void formatting_flat(void) {
    ScSheet *s = new_sheet("Flat format");
    if ((!s))
        return;
    title(s, 0, "Flat ODF (FODS)");
    text(s, 1, 0, "Same cells as ODS, saved as one flat XML file.");
    style(s, 1, 0, 7, 0);
    header(s, 3, 0, "Name");
    header(s, 3, 1, "Value");
    header(s, 3, 2, "Note");
    text(s, 4, 0, "Alpha");
    input(s, 4, 1, "10");
    text(s, 4, 2, "green row");
    text(s, 5, 0, "Beta");
    input(s, 5, 1, "20");
    text(s, 5, 2, "tall row");
    text(s, 6, 0, "Gamma");
    input(s, 6, 1, "30");
    text(s, 6, 2, "blue row");
    style_range(s, 4, 0, 4, 2, 15, 4);
    style_range(s, 5, 0, 5, 2, 14, 1);
    style_range(s, 6, 0, 6, 2, 0, 14);
    height(s, 4, 2);
    height(s, 5, 3);
    height(s, 6, 2);
    width(s, 0, 12);
    width(s, 1, 10);
    width(s, 2, 30);
    fit_row_to_text(s, 1, 0);
    save_ods(s, "demo/03_formatting/formatting.fods", true);
    sc_free(s);
    free(s);
}

/* ------------------------------------------------------------- 04 graphs */

static void graph_line(void) {
    ScSheet *s = new_sheet("Line graph");
    if ((!s))
        return;
    title(s, 0, "Line: A3:C9, F10");
    text(s, 2, 0, "Month");
    text(s, 2, 1, "Sales");
    text(s, 2, 2, "Cost");
    for (int i = 0; (i < 6); (i++)) {
        char b[32], c[32];
        snprintf(b, sizeof b, "%d", (i + 1));
        text(s, (3 + i), 0, b);
        snprintf(b, sizeof b, "%d", (80 + (i * 25)));
        input(s, (3 + i), 1, b);
        snprintf(c, sizeof c, "%d", (50 + (i * 12)));
        input(s, (3 + i), 2, c);
    }
    style_range(s, 2, 0, 2, 2, 15, 4);
    width(s, 0, 10);
    width(s, 1, 10);
    width(s, 2, 10);
    save_ods(s, "demo/04_graphs/graph_line.ods", false);
    sc_free(s);
    free(s);
}

static void graph_bar(void) {
    ScSheet *s = new_sheet("Bar graph");
    if ((!s))
        return;
    title(s, 0, "Bar: A3:C7, F10");
    text(s, 2, 0, "Region");
    text(s, 2, 1, "2025");
    text(s, 2, 2, "2026");
    const char *regions[] = {"East", "West", "North", "South"};
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        text(s, (3 + i), 0, regions[i]);
        snprintf(b, sizeof b, "%d", (30 + (i * 10)));
        input(s, (3 + i), 1, b);
        snprintf(b, sizeof b, "%d", (35 + (i * 12)));
        input(s, (3 + i), 2, b);
    }
    style_range(s, 2, 0, 2, 2, 15, 1);
    width(s, 0, 12);
    width(s, 1, 10);
    width(s, 2, 10);
    save_ods(s, "demo/04_graphs/graph_bar.ods", false);
    sc_free(s);
    free(s);
}

static void graph_pie(void) {
    ScSheet *s = new_sheet("Pie graph");
    if ((!s))
        return;
    title(s, 0, "Pie: A3:B9, F10");
    text(s, 2, 0, "Category");
    text(s, 2, 1, "Amount");
    const char *cat[] = {"Rent", "Food",    "Transport",
                         "Fun",  "Savings", "Other"};
    const int val[] = {45, 20, 10, 8, 12, 5};
    for (int i = 0; (i < 6); (i++)) {
        text(s, (3 + i), 0, cat[i]);
        char b[16];
        snprintf(b, sizeof b, "%d", val[i]);
        input(s, (3 + i), 1, b);
    }
    style_range(s, 2, 0, 2, 1, 15, 1);
    width(s, 0, 14);
    width(s, 1, 10);
    save_ods(s, "demo/04_graphs/graph_pie.ods", false);
    sc_free(s);
    free(s);
}

static void graph_mixed(void) {
    ScSheet *s = new_sheet("Mixed graph");
    if ((!s))
        return;
    title(s, 0, "Mixed A3:C10, F10");
    text(s, 2, 0, "Month");
    text(s, 2, 1, "Profit");
    text(s, 2, 2, "Target");
    for (int i = 0; (i < 7); (i++)) {
        char b[32];
        snprintf(b, sizeof b, "%d", (i + 1));
        text(s, (3 + i), 0, b);
        snprintf(b, sizeof b, "%d", (((i % 2) ? -1 : 1) * (10 + (i * 6))));
        input(s, (3 + i), 1, b);
        snprintf(b, sizeof b, "%d", (15 + (i * 5)));
        input(s, (3 + i), 2, b);
    }
    text(s, 11, 0, "Bar=Profit, line=Target.");
    style(s, 11, 0, 7, 0);
    width(s, 0, 10);
    width(s, 1, 10);
    width(s, 2, 10);
    fit_row_to_text(s, 11, 0);
    save_ods(s, "demo/04_graphs/graph_mixed.ods", false);
    sc_free(s);
    free(s);
}

/* -------------------------------------------------------------- 05 files */

static void file_csv_import(void) {
    ScSheet *s = new_sheet("CSV import");
    if ((!s))
        return;
    header(s, 0, 0, "項目");
    header(s, 0, 1, "数量");
    header(s, 0, 2, "単価");
    header(s, 0, 3, "金額");
    const char *name[] = {"ノート", "ペン", "消しゴム", "コーヒー"};
    const int qty[] = {2, 5, 3, 1};
    const double price[] = {120, 80, 50, 300};
    for (int i = 0; (i < 4); (i++)) {
        char b[32];
        text(s, (1 + i), 0, name[i]);
        snprintf(b, sizeof b, "%d", qty[i]);
        input(s, (1 + i), 1, b);
        snprintf(b, sizeof b, "%.2f", price[i]);
        input(s, (1 + i), 2, b);
        snprintf(b, sizeof b, "=B%d*C%d", (2 + i), (2 + i));
        formula(s, (1 + i), 3, b);
    }
    text(s, 6, 0, "合計");
    formula(s, 6, 3, "=SUM(D2:D5)");
    text(s, 8, 0, "A quoted cell with a comma, and \"quotes\".");
    text(s, 9, 0, "multi\nline");
    sc_set_text(s, 10, 0, "=this is text, not a formula");
    width(s, 0, 30);
    width(s, 1, 8);
    width(s, 2, 8);
    width(s, 3, 12);
    save_csv(s, "demo/05_files/csv_import.csv");
    sc_free(s);
    free(s);
}

static void file_csv_formulas(void) {
    ScSheet *s = new_sheet("CSV formulas");
    if ((!s))
        return;
    header(s, 0, 0, "A");
    header(s, 0, 1, "B");
    header(s, 0, 2, "Formula");
    input(s, 1, 0, "7");
    input(s, 1, 1, "3");
    formula(s, 1, 2, "=SUM(A2,B2)");
    input(s, 2, 0, "2.5");
    input(s, 2, 1, "4");
    formula(s, 2, 2, "=A3*B3");
    text(s, 4, 0, "text with, comma");
    sc_set_text(s, 4, 1, "=not a formula");
    text(s, 4, 2, "multi\nline");
    save_csv(s, "demo/05_files/formulas_export.csv");
    sc_free(s);
    free(s);
}

static void file_libreoffice(void) {
    ScSheet *s = new_sheet("LibreOffice format");
    if ((!s))
        return;
    title(s, 0, "LibreOffice format");
    text(s, 1, 0, "Change a value and save.");
    style(s, 1, 0, 7, 0);
    header(s, 3, 0, "Item");
    header(s, 3, 1, "Qty");
    header(s, 3, 2, "Price");
    header(s, 3, 3, "Total");
    text(s, 4, 0, "Keyboard");
    input(s, 4, 1, "2");
    input(s, 4, 2, "45.00");
    formula(s, 4, 3, "=B5*C5");
    text(s, 5, 0, "Mouse");
    input(s, 5, 1, "1");
    input(s, 5, 2, "18.50");
    formula(s, 5, 3, "=B6*C6");
    text(s, 6, 0, "Cable");
    input(s, 6, 1, "3");
    input(s, 6, 2, "7.20");
    formula(s, 6, 3, "=B7*C7");
    text(s, 7, 0, "Total");
    formula(s, 7, 3, "=SUM(D5:D7)");
    style_range(s, 4, 0, 4, 3, 15, 4);
    style_range(s, 5, 0, 5, 3, 14, 1);
    style_range(s, 6, 0, 6, 3, 0, 14);
    style_range(s, 7, 0, 7, 3, 15, 8);
    height(s, 4, 2);
    height(s, 5, 2);
    height(s, 6, 2);
    height(s, 7, 1);
    width(s, 0, 14);
    width(s, 1, 6);
    width(s, 2, 10);
    width(s, 3, 12);
    fit_row_to_text(s, 1, 0);
    save_ods(s, "demo/05_files/libreoffice_format.ods", false);
    save_ods(s, "demo/05_files/flat_format.fods", true);
    sc_free(s);
    free(s);
}

int main(void) {
    mkdir_ok("demo");
    mkdir_ok("demo/01_basic");
    mkdir_ok("demo/02_formulas");
    mkdir_ok("demo/03_formatting");
    mkdir_ok("demo/04_graphs");
    mkdir_ok("demo/05_files");

    basic_grid();
    basic_edit();
    basic_copy();
    formula_arithmetic();
    formula_aggregate();
    formula_logic();
    formula_math();
    formula_errors();
    formatting_palette();
    formatting_heights();
    formatting_row_heights();
    formatting_column_widths();
    formatting_autofit();
    formatting_flat();
    graph_line();
    graph_bar();
    graph_pie();
    graph_mixed();
    file_csv_import();
    file_csv_formulas();
    file_libreoffice();

    if (failures) {
        printf("make_demos: %d failure(s)\n", failures);
        return 1;
    }
    printf("make_demos: all demo files written\n");
    return 0;
}
