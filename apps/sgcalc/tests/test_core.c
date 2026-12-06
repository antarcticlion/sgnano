/* SGCALC core tests (host). */
#include "csv.h"
#include "filefmt.h"
#include "inflate.h"
#include "ods.h"
#include "macro.h"
#include "sheet.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                \
            fails++;                                                           \
        }                                                                      \
    } while (0)
#define CHECK_NEAR(a, b)                                                       \
    do {                                                                       \
        double aa_ = (a), bb_ = (b);                                           \
        if (fabs(aa_ - bb_) > 1e-9) {                                          \
            printf("FAIL %s:%d: %g != %g\n", __FILE__, __LINE__, aa_, bb_);    \
            fails++;                                                           \
        }                                                                      \
    } while (0)

static void set(ScSheet *s, int r, int c, const char *v) {
    int e = sc_set_input(s, r, c, v);
    if (e)
        printf("set error %d at %d,%d\n", e, r, c);
    sc_recalc(s);
}

static double num(ScSheet *s, int r, int c) {
    ScValue v = sc_cell_value(s, r, c);
    if ((v.type != SC_V_NUMBER)) {
        printf("not number at %d,%d type=%d err=%d\n", r, c, v.type, v.err);
        return NAN;
    }
    return v.num;
}

static const char *text(ScSheet *s, int r, int c) {
    static char b[256];
    ScValue v = sc_cell_value(s, r, c);
    if ((v.type == SC_V_TEXT))
        snprintf(b, sizeof b, "%s", v.text);
    else if ((v.type == SC_V_ERROR))
        snprintf(b, sizeof b, "%s", sc_error_text(v.err));
    else
        b[0] = 0;
    return b;
}

static void test_sheet(void) {
    ScSheet s;
    sc_init((&s));
    set((&s), 0, 0, "1");
    set((&s), 1, 0, "2");
    set((&s), 2, 0, "3");
    set((&s), 0, 1, "=SUM(A1:A3)");
    CHECK_NEAR(num((&s), 0, 1), 6);
    set((&s), 1, 1, "=AVERAGE(A1:A3)");
    CHECK_NEAR(num((&s), 1, 1), 2);
    set((&s), 2, 1, "=MIN(A1:A3)+MAX(A1:A3)");
    CHECK_NEAR(num((&s), 2, 1), 4);
    set((&s), 3, 1, "=COUNT(A1:A3)");
    CHECK_NEAR(num((&s), 3, 1), 3);
    set((&s), 4, 1, "=COUNTA(A1:A3)");
    CHECK_NEAR(num((&s), 4, 1), 3);
    set((&s), 5, 1, "=PRODUCT(A1:A3)");
    CHECK_NEAR(num((&s), 5, 1), 6);
    set((&s), 6, 1, "=IF(A1>0,\"yes\",\"no\")");
    CHECK((strcmp(text((&s), 6, 1), "yes") == 0));
    set((&s), 7, 1, "=IFERROR(1/0,42)");
    CHECK_NEAR(num((&s), 7, 1), 42);
    set((&s), 8, 1, "=ROUND(1.2345,2)");
    CHECK_NEAR(num((&s), 8, 1), 1.23);
    set((&s), 9, 1, "=MOD(-3,2)");
    CHECK_NEAR(num((&s), 9, 1), 1);
    set((&s), 10, 1, "=2^3^2");
    CHECK_NEAR(num((&s), 10, 1), 512);
    set((&s), 11, 1, "=A1&A2");
    CHECK((strcmp(text((&s), 11, 1), "12") == 0));
    set((&s), 12, 1, "=AND(TRUE,1,2)");
    CHECK_NEAR(num((&s), 12, 1), 1);
    set((&s), 13, 1, "=OR(FALSE,0,2)");
    CHECK_NEAR(num((&s), 13, 1), 1);
    set((&s), 14, 1, "=NOT(0)");
    CHECK_NEAR(num((&s), 14, 1), 1);
    set((&s), 15, 1, "=LEN(\"hello\")");
    CHECK_NEAR(num((&s), 15, 1), 5);
    set((&s), 16, 1, "=LEFT(\"hello\",3)");
    CHECK((strcmp(text((&s), 16, 1), "hel") == 0));
    set((&s), 17, 1, "=RIGHT(\"hello\",2)");
    CHECK((strcmp(text((&s), 17, 1), "lo") == 0));
    set((&s), 18, 1, "=MID(\"hello\",2,3)");
    CHECK((strcmp(text((&s), 18, 1), "ell") == 0));
    set((&s), 19, 1, "=UPPER(\"abc\")&LOWER(\"DEF\")");
    CHECK((strcmp(text((&s), 19, 1), "ABCdef") == 0));
    set((&s), 20, 1, "=TRIM(\"  a   b  \")");
    CHECK((strcmp(text((&s), 20, 1), "a b") == 0));
    set((&s), 21, 1, "=CONCATENATE(\"a\",1,\"b\")");
    CHECK((strcmp(text((&s), 21, 1), "a1b") == 0));
    set((&s), 22, 1, "=SUM(A1;A2)");
    CHECK_NEAR(num((&s), 22, 1), 3);
    set((&s), 23, 1, "=ABS(-5)+SQRT(9)+INT(2.9)");
    CHECK_NEAR(num((&s), 23, 1), 10);
    set((&s), 24, 1, "=PI()");
    CHECK((fabs((num((&s), 24, 1) - 3.14159265)) < 1e-6));
    set((&s), 25, 1, "=LEN(\"あいう\")");
    CHECK_NEAR(num((&s), 25, 1), 3);
    set((&s), 26, 1, "=LEFT(\"あいう\",2)");
    CHECK((strcmp(text((&s), 26, 1), "あい") == 0));
    set((&s), 27, 1, "=1/0");
    CHECK((strcmp(text((&s), 27, 1), "#DIV/0!") == 0));
    set((&s), 29, 1, "=B30"); /* self-reference */
    CHECK((strcmp(text((&s), 29, 1), "#CIRC!") == 0));
    set((&s), 30, 1, "=IF(0,1,)");
    CHECK((sc_cell_value((&s), 30, 1).type == SC_V_EMPTY));

    /* recalc and delete */
    set((&s), 0, 2, "=A1+1");
    CHECK_NEAR(num((&s), 0, 2), 2);
    set((&s), 0, 0, "5");
    CHECK_NEAR(num((&s), 0, 2), 6);
    sc_clear_cell((&s), 0, 0);
    sc_recalc((&s));
    CHECK_NEAR(num((&s), 0, 2), 1);

    /* bounds */
    int r0, c0, r1, c1;
    CHECK(sc_bounds((&s), (&r0), (&c0), (&r1), (&c1)));

    /* formula copy */
    char out[256];
    CHECK(
        (sc_formula_shift("SUM(A1:B2)+$C$3", 2, 1, out, sizeof out) == SC_OK));
    CHECK((strcmp(out, "SUM(B3:C4)+$C$3") == 0));

    /* clipboard */
    ScClipboard cb;
    CHECK((sc_clip_copy((&s), 0, 1, 0, 1, (&cb)) == SC_OK));
    CHECK((sc_clip_paste((&s), (&cb), 40, 2) == SC_OK));
    CHECK((strcmp(text((&s), 40, 2), text((&s), 0, 1)) == 0));
    sc_clip_free((&cb));

    /* display width / wrapping helpers */
    CHECK((sc_text_display_width("abc") == 3));
    CHECK((sc_text_display_width("あいう") == 6));
    CHECK((sc_text_max_line_width("ab\nabcd") == 4));
    CHECK((sc_text_wrap_count("abcdef", 3) == 2));
    CHECK((sc_text_wrap_count("ab\ncd", 8) == 2));
    CHECK((sc_text_wrap_count("あいう", 4) == 2));

    /* delete all */
    sc_clear((&s));
    CHECK((!sc_bounds((&s), (&r0), (&c0), (&r1), (&c1))));
    sc_free((&s));
}

static void test_csv(void) {
    ScSheet a, b;
    sc_init((&a));
    sc_init((&b));
    set((&a), 0, 0, "1");
    set((&a), 0, 1, "=SUM(A1,2)");
    set((&a), 1, 0, "text, with \"quotes\"");
    set((&a), 1, 1, "line1\nline2");
    sc_set_text((&a), 2, 1, "456");
    sc_set_text((&a), 2, 2, "=not a formula");
    set((&a), 3, 0, "=IF(1>0,\"OK\",\"NG\")");
    Buf out;
    buf_init((&out));
    CHECK((csv_save((&a), (&out)) == SC_OK));
    CHECK((out.len > 0));
    CHECK((csv_load((&b), out.p, out.len) == SC_OK));
    CHECK_NEAR(num((&b), 0, 1), 3);
    CHECK((strcmp(text((&b), 1, 0), "text, with \"quotes\"") == 0));
    CHECK((strcmp(text((&b), 1, 1), "line1\nline2") == 0));
    CHECK((strcmp(text((&b), 2, 1), "456") == 0));
    CHECK((strcmp(text((&b), 2, 2), "=not a formula") == 0));
    CHECK((strcmp(text((&b), 3, 0), "OK") == 0));

    const char *semi = "a;b\n\"=1+2\";3\n";
    CHECK((csv_load((&b), semi, strlen(semi)) == SC_OK));
    CHECK((strcmp(text((&b), 0, 0), "a") == 0));
    CHECK_NEAR(num((&b), 1, 0), 3);
    CHECK_NEAR(num((&b), 1, 1), 3);
    buf_free((&out));
    sc_free((&a));
    sc_free((&b));
}

static void build_ods_sheet(ScSheet *a) {
    sc_init(a);
    snprintf(a->name, sizeof a->name, "SGCALC Test");
    a->width[0] = 12;
    a->width[2] = 15;
    set(a, 0, 0, "Item");
    set(a, 0, 1, "Qty");
    set(a, 0, 2, "Price");
    set(a, 0, 3, "Total");
    set(a, 1, 0, "Apple");
    set(a, 1, 1, "3");
    set(a, 1, 2, "1.25");
    set(a, 1, 3, "=B2*C2");
    set(a, 2, 0, "Orange");
    set(a, 2, 1, "5");
    set(a, 2, 2, "0.8");
    set(a, 2, 3, "=B3*C3");
    set(a, 3, 0, "Total");
    set(a, 3, 3, "=SUM(D2:D3)");
    set(a, 4, 0, "Text with <&> \"quotes\"");
    set(a, 4, 1, "multi\nline");
    set(a, 4, 2, "=IF(D4>5,\"OK\",\"NG\")");
    sc_set_text(a, 5, 0, "=not a formula");
    set(a, 6, 0, "=1/0");
}

static void test_ods(const char *out_ods, const char *out_fods) {
    ScSheet a, b;
    build_ods_sheet((&a));
    sc_init((
        &b)); /* ods_load clears the target first (it was left uninitialised; 2026-11-15) */
    CHECK((sc_set_style_range((&a), 1, 1, 1, 1, 10, 4, true, true) == SC_OK));
    CHECK((sc_set_style_range((&a), 8, 8, 8, 8, 14, 1, true, true) == SC_OK));
    CHECK(
        (sc_set_style_range((&a), 10, 10, 10, 10, 8, 8, true, true) == SC_OK));
    CHECK(
        (sc_set_style_range((&a), 11, 11, 11, 11, 8, 0, true, true) == SC_OK));
    CHECK((sc_set_row_height((&a), 1, 3) == SC_OK));
    CHECK((sc_set_row_height((&a), 9, 2) == SC_OK));
    Buf ods, fods;
    buf_init((&ods));
    buf_init((&fods));
    CHECK((ods_save((&a), (&ods), false) == SC_OK));
    CHECK((ods_save((&a), (&fods), true) == SC_OK));
    CHECK((((ods.len > 100) && ((unsigned char)ods.p[0] == 'P')) &&
           ((unsigned char)ods.p[1] == 'K')));
    CHECK(((fods.len > 100) && (!strncmp(fods.p, "<?xml", 5))));
    if (out_ods) {
        FILE *f = fopen(out_ods, "wb");
        CHECK((f != NULL));
        if (f) {
            CHECK((fwrite(ods.p, 1, ods.len, f) == ods.len));
            fclose(f);
        }
    }
    if (out_fods) {
        FILE *f = fopen(out_fods, "wb");
        CHECK((f != NULL));
        if (f) {
            CHECK((fwrite(fods.p, 1, fods.len, f) == fods.len));
            fclose(f);
        }
    }
    CHECK((ods_load((&b), (const uint8_t *)ods.p, ods.len) == SC_OK));
    CHECK((strcmp(b.name, "SGCALC Test") == 0));
    CHECK((b.width[0] == 12));
    CHECK((b.width[2] == 15));
    CHECK((strcmp(text((&b), 0, 0), "Item") == 0));
    CHECK_NEAR(num((&b), 1, 3), 3.75);
    CHECK_NEAR(num((&b), 3, 3), 7.75);
    CHECK((strcmp(text((&b), 4, 0), "Text with <&> \"quotes\"") == 0));
    CHECK((strcmp(text((&b), 4, 1), "multi\nline") == 0));
    CHECK((strcmp(text((&b), 4, 2), "OK") == 0));
    CHECK((strcmp(text((&b), 5, 0), "=not a formula") == 0));
    CHECK((strcmp(text((&b), 6, 0), "#DIV/0!") == 0));
    uint8_t fg, bg;
    sc_get_style((&b), 1, 1, (&fg), (&bg));
    CHECK(((fg == 10) && (bg == 4)));
    sc_get_style((&b), 8, 8, (&fg), (&bg));
    CHECK(((fg == 14) && (bg == 1)));
    CHECK(((sc_get((&b), 8, 8) != NULL) &&
           (sc_get((&b), 8, 8)->kind == SC_KIND_EMPTY)));
    sc_get_style((&b), 10, 10, (&fg), (&bg));
    CHECK(((fg == 8) && (bg == 8)));
    sc_get_style((&b), 11, 11, (&fg), (&bg));
    CHECK(((fg == 8) && (bg == 0)));
    CHECK((sc_get_row_height((&b), 1) == 3));
    CHECK((sc_get_row_height((&b), 9) == 2));
    sc_clear_cell((&b), 1, 1);
    sc_get_style((&b), 1, 1, (&fg), (&bg));
    CHECK(((fg == 10) && (bg == 4)));
    sc_clear((&b));
    CHECK((ods_load((&b), (const uint8_t *)fods.p, fods.len) == SC_OK));
    CHECK_NEAR(num((&b), 3, 3), 7.75);
    CHECK((strcmp(text((&b), 4, 1), "multi\nline") == 0));
    buf_free((&ods));
    buf_free((&fods));
    sc_free((&a));
    sc_free((&b));
}

static int read_ext(const char *path) {
    FILE *f = fopen(path, "rb");
    if ((!f)) {
        printf("cannot open %s\n", path);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)n);
    if ((!d)) {
        fclose(f);
        return 1;
    }
    size_t got = fread(d, 1, (size_t)n, f);
    fclose(f);
    ScSheet s;
    sc_init((&s));
    int e = ods_load((&s), d, got);
    free(d);
    if ((e != SC_OK)) {
        printf("ods_load failed %d\n", e);
        sc_free((&s));
        return 1;
    }
    CHECK((strcmp(text((&s), 0, 0), "Name") == 0));
    CHECK_NEAR(num((&s), 1, 1), 10);
    CHECK_NEAR(num((&s), 2, 1), 20);
    CHECK_NEAR(num((&s), 3, 1), 30);
    CHECK((strcmp(text((&s), 3, 0), "sum") == 0));
    sc_free((&s));
    return ((fails ? 1 : 0));
}

/* Macro cells (2026-11-15): headers, blocks, "#!end", ranges, the list for Run all, limits. */
static void test_macro(void) {
    ScSheet s;
    sc_init((&s));
    const char *rest;
    CHECK(((sc_macro_lang("#!ruby", (&rest)) == SC_MACRO_RUBY) && (!(*rest))));
    CHECK(((sc_macro_lang("#!MicroPython x = 1", (&rest)) == SC_MACRO_PYTHON) &&
           (!strcmp(rest, "x = 1"))));
    CHECK((sc_macro_lang("#!sgbasic", NULL) == SC_MACRO_BASIC));
    CHECK((sc_macro_lang("#!lua", NULL) == SC_MACRO_UNKNOWN));
    CHECK((sc_macro_lang("# ruby", NULL) == SC_MACRO_NONE));
    sc_set_input((&s), 0, 0, "#!basic");
    sc_set_input((&s), 1, 0, "X = 2");
    sc_set_input((&s), 2, 0, "Sheet.Set \"B1\", X * 21");
    sc_set_input((&s), 4, 0, "#!ruby Sheet[\"C1\"] = 1");
    sc_set_input((&s), 5, 0, "Sheet[\"C2\"] = 2");
    sc_set_input((&s), 6, 0, "#!end");
    sc_set_input((&s), 7, 0, "not code");
    sc_set_input((&s), 9, 0, "#!python");
    sc_set_input((&s), 10, 0, "42");
    sc_set_input((&s), 11, 0, "#!lua");
    sc_set_input((&s), 11, 1, "#!basic");
    char b[256];
    size_t n;
    int lang, last, h;
    CHECK((sc_macro_build((&s), 0, 0, b, sizeof b, (&n), (&lang), (&last)) ==
           SC_MACRO_OK));
    CHECK((((lang == SC_MACRO_BASIC) && (last == 2)) &&
           (!strcmp(b, "X = 2\nSheet.Set \"B1\", X * 21\n"))));
    CHECK((sc_macro_build((&s), 4, 0, b, sizeof b, (&n), (&lang), (&last)) ==
           SC_MACRO_OK));
    CHECK((((lang == SC_MACRO_RUBY) && (last == 5)) &&
           (!strcmp(b, "Sheet[\"C1\"] = 1\nSheet[\"C2\"] = 2\n"))));
    CHECK(((sc_macro_build((&s), 9, 0, b, sizeof b, (&n), (&lang), (&last)) ==
            SC_MACRO_OK) &&
           (!strcmp(b, "42\n")))); /* the next "#!" ends it */
    CHECK((sc_macro_build((&s), 11, 1, b, sizeof b, (&n), (&lang), (&last)) ==
           SC_MACRO_EEMPTY));
    CHECK((sc_macro_build((&s), 11, 0, b, sizeof b, (&n), (&lang), (&last)) ==
           SC_MACRO_ELANG));
    CHECK((sc_macro_build((&s), 1, 0, b, sizeof b, (&n), (&lang), (&last)) ==
           SC_MACRO_ENOHEADER));
    CHECK((sc_macro_find((&s), 2, 0, (&h)) && (h == 0)));
    CHECK((sc_macro_find((&s), 5, 0, (&h)) && (h == 4)));
    CHECK((!sc_macro_find((&s), 7, 0, (&h)))); /* below "#!end" */
    CHECK((!sc_macro_find((&s), 3, 0, (&h)))); /* an empty cell */
    int rows[8], cols[8];
    const int k = sc_macro_list((&s), rows, cols, 8);
    CHECK((((((((k == 5) && (rows[0] == 0)) && (rows[1] == 4)) &&
              (rows[2] == 9)) &&
             (rows[3] == 11)) &&
            (cols[3] == 0)) &&
           (cols[4] == 1)));
    sc_set_input((&s), 20, 2, "#!python");
    sc_set_input((&s), 20, 3, "a = 1");
    sc_set_input((&s), 21, 2, "b =");
    sc_set_input((&s), 21, 3, "2");
    CHECK((sc_macro_build_range((&s), 20, 2, 22, 3, b, sizeof b, (&n),
                                (&lang)) == SC_MACRO_OK));
    CHECK(((lang == SC_MACRO_PYTHON) && (!strcmp(b, "a = 1\nb = 2\n\n"))));
    char *big = malloc((SC_MACRO_MAX_BYTES + 4096u));
    for (int r = 0; (r < 600); (r++))
        sc_set_input((&s), (100 + r), 5, (r ? "x = 1" : "#!ruby"));
    CHECK(
        (sc_macro_build((&s), 100, 5, big, (SC_MACRO_MAX_BYTES + 4096u), (&n),
                        (&lang), (&last)) == SC_MACRO_ETOOBIG)); /* 599 lines */
    free(big);
    sc_free((&s));
}

int main(int argc, char **argv) {
    if (((argc == 3) && (!strcmp(argv[1], "--read-ext"))))
        return read_ext(argv[2]);
    test_sheet();
    test_csv();
    test_macro();
    test_ods(((argc > 1) ? argv[1] : NULL), ((argc > 2) ? argv[2] : NULL));
    printf((fails ? "FAIL %d\n" : "OK\n"), fails);
    return ((fails ? 1 : 0));
}
