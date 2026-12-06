/* SGCALC — macro cells (2026-11-15).  See macro.h. */
#include "macro.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool word_is(const char *s, size_t n, const char *w) {
    if ((strlen(w) != n))
        return false;
    for (size_t i = 0; (i < n); (i++))
        if ((tolower((unsigned char)s[i]) != w[i]))
            return false;
    return true;
}

int sc_macro_lang(const char *text, const char **rest) {
    if (rest)
        *rest = "";
    if ((((!text) || (text[0] != '#')) || (text[1] != '!')))
        return SC_MACRO_NONE;
    const char *p = ((text + 2));
    const char *w = p;
    while (((*p) && (!isspace((unsigned char)(*p)))))
        p++;
    const size_t n = (size_t)(p - w);
    if ((*p))
        p++; /* one separator is dropped */
    if (rest)
        *rest = p;
    if ((word_is(w, n, "ruby") || word_is(w, n, "mruby")))
        return SC_MACRO_RUBY;
    if ((word_is(w, n, "python") || word_is(w, n, "micropython")))
        return SC_MACRO_PYTHON;
    if ((word_is(w, n, "basic") || word_is(w, n, "sgbasic")))
        return SC_MACRO_BASIC;
    return SC_MACRO_UNKNOWN; /* "#!end" too: a header, but not a language */
}

const char *sc_macro_lang_name(int lang) {
    return (((lang == SC_MACRO_RUBY)
                 ? "ruby"
                 : ((lang == SC_MACRO_PYTHON)
                        ? "python"
                        : ((lang == SC_MACRO_BASIC) ? "basic" : "?"))));
}

static const char *cell_text(const ScSheet *s, int row, int col) {
    const ScCell *c = sc_get(s, row, col);
    return ((((c && (c->kind == SC_KIND_TEXT)) && c->text) ? c->text : NULL));
}

bool sc_macro_is_header(const ScSheet *s, int row, int col) {
    const char *t = cell_text(s, row, col);
    return (((t && (t[0] == '#')) && (t[1] == '!')));
}

static bool is_end(const ScSheet *s, int row, int col) {
    const char *t = cell_text(s, row, col);
    return (((t && (sc_macro_lang(t, NULL) == SC_MACRO_UNKNOWN)) &&
             word_is((t + 2), strlen((t + 2)), "end")));
}

bool sc_macro_find(const ScSheet *s, int row, int col, int *hrow) {
    for (int r = row; (r >= 0); (r--)) {
        if (sc_macro_is_header(s, r, col)) {
            if (is_end(s, r, col))
                return false; /* on or below an "#!end": not in a block */
            *hrow = r;
            return true;
        }
        const ScCell *c = sc_get(s, r, col);
        if (((!c) || (c->kind == SC_KIND_EMPTY)))
            return false; /* an empty cell is not code, and ends a block */
    }
    return false;
}

static int put_line(char *out, size_t cap, size_t *len, const char *t,
                    int *lines) {
    const size_t n = strlen(t);
    if ((((((*len) + n) + 2u) > cap) ||
         ((((*len) + n) + 1u) > SC_MACRO_MAX_BYTES)))
        return SC_MACRO_ETOOBIG;
    if (((++(*lines)) > SC_MACRO_MAX_LINES))
        return SC_MACRO_ETOOBIG;
    memcpy((out + (*len)), t, n);
    *len += n;
    out[((*len)++)] = '\n';
    out[(*len)] = 0;
    return SC_MACRO_OK;
}

int sc_macro_build(const ScSheet *s, int hrow, int col, char *out, size_t cap,
                   size_t *len, int *lang, int *last) {
    *len = 0;
    if (cap)
        out[0] = 0;
    *last = hrow;
    const char *h = cell_text(s, hrow, col);
    const char *rest = "";
    *lang = ((h ? sc_macro_lang(h, (&rest)) : SC_MACRO_NONE));
    if (((*lang) == SC_MACRO_NONE))
        return SC_MACRO_ENOHEADER;
    if (((*lang) == SC_MACRO_UNKNOWN))
        return SC_MACRO_ELANG;
    int lines = 0, e;
    if (((*rest) &&
         ((e = put_line(out, cap, len, rest, (&lines))) != SC_MACRO_OK)))
        return e;
    char b[SC_MAX_FORMULA + 2];
    for (int r = (hrow + 1); (r < SC_MAX_ROWS); (r++)) {
        const ScCell *c = sc_get(s, r, col);
        if (((!c) || (c->kind == SC_KIND_EMPTY)))
            break;
        if (sc_macro_is_header(s, r, col))
            break; /* the next macro, or "#!end" */
        sc_cell_input(c, b, sizeof b);
        if (((e = put_line(out, cap, len, b, (&lines))) != SC_MACRO_OK))
            return e;
        *last = r;
    }
    return (((*len) ? SC_MACRO_OK : SC_MACRO_EEMPTY));
}

int sc_macro_build_range(const ScSheet *s, int r0, int c0, int r1, int c1,
                         char *out, size_t cap, size_t *len, int *lang) {
    *len = 0;
    if (cap)
        out[0] = 0;
    const char *h = cell_text(s, r0, c0);
    const char *rest = "";
    *lang = ((h ? sc_macro_lang(h, (&rest)) : SC_MACRO_NONE));
    if (((*lang) == SC_MACRO_NONE))
        return SC_MACRO_ENOHEADER;
    if (((*lang) == SC_MACRO_UNKNOWN))
        return SC_MACRO_ELANG;
    int lines = 0, e;
    char b[SC_MAX_FORMULA + 2], line[SC_MAX_FORMULA * 2 + 4];
    for (int r = r0; (r <= r1); (r++)) {
        size_t ln = 0;
        line[0] = 0;
        for (int c = c0; (c <= c1); (c++)) {
            if (((r == r0) && (c == c0)))
                snprintf(b, sizeof b, "%s", rest);
            else
                sc_cell_input(sc_get(s, r, c), b, sizeof b);
            if ((!b[0]))
                continue;
            const size_t n = strlen(b);
            if ((((ln + n) + 2u) > sizeof line))
                return SC_MACRO_ETOOBIG;
            if (ln)
                line[(ln++)] = ' ';
            memcpy((line + ln), b, n);
            ln += n;
            line[ln] = 0;
        }
        if (((r == r0) && (!ln)))
            continue; /* a header without code on its own line */
        if (((e = put_line(out, cap, len, line, (&lines))) != SC_MACRO_OK))
            return e;
    }
    return (((*len) ? SC_MACRO_OK : SC_MACRO_EEMPTY));
}

int sc_macro_list(const ScSheet *s, int *rows, int *cols, int max) {
    int r0, c0, r1, c1, n = 0;
    if ((!sc_bounds(s, (&r0), (&c0), (&r1), (&c1))))
        return 0;
    for (int r = r0; ((r <= r1) && (n < max)); (r++))
        for (int c = c0; ((c <= c1) && (n < max)); (c++)) {
            const char *t = cell_text(s, r, c);
            if (((((!t) || (t[0] != '#')) || (t[1] != '!')) || is_end(s, r, c)))
                continue;
            rows[n] = r;
            cols[n] = c;
            n++;
        }
    return n;
}

const char *sc_macro_strerror(int e) {
    switch (e) {
    case SC_MACRO_ENOHEADER:
        return "not a macro (no #!ruby / #!python / #!basic header)";
    case SC_MACRO_EEMPTY:
        return "the macro is empty";
    case SC_MACRO_ETOOBIG:
        return "the macro is too long (32 KB / 512 lines at most)";
    case SC_MACRO_ELANG:
        return "unknown macro language (use #!ruby, #!python or #!basic)";
    default:
        return "";
    }
}
