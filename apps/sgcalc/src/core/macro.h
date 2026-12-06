/* SGCALC — macro cells (2026-11-15).  A text cell that starts with "#!ruby", "#!python" or "#!basic"
 * (also "#!mruby", "#!micropython", "#!sgbasic"; any case) is a macro header.  The code is the rest of
 * the header cell (one-line macro) and the cells below it in the same column, up to an empty cell,
 * the next "#!" cell, or "#!end" (not part of the code).  Pure functions so the host tests can use them. */
#ifndef SGCALC_MACRO_H
#define SGCALC_MACRO_H

#include "sheet.h"
#include <stdbool.h>
#include <stddef.h>

#define SC_MACRO_MAX_BYTES (32u * 1024u)
#define SC_MACRO_MAX_LINES 512
#define SC_MACRO_MAX_BLOCKS 64

enum {
    SC_MACRO_NONE = 0,
    SC_MACRO_RUBY = 1,
    SC_MACRO_PYTHON = 2,
    SC_MACRO_BASIC = 3,
    SC_MACRO_UNKNOWN = -1
};
enum {
    SC_MACRO_OK = 0,
    SC_MACRO_ENOHEADER = -1,
    SC_MACRO_EEMPTY = -2,
    SC_MACRO_ETOOBIG = -3,
    SC_MACRO_ELANG = -4
};

/* The language of a header text, or SC_MACRO_NONE / SC_MACRO_UNKNOWN; *rest = the code after the name. */
int sc_macro_lang(const char *text, const char **rest);
const char *sc_macro_lang_name(int lang);
/* Is the cell a header ("#!" text, including "#!end")? */
bool sc_macro_is_header(const ScSheet *s, int row, int col);
/* The header at (row, col) or the nearest one above in the same column whose block covers row. */
bool sc_macro_find(const ScSheet *s, int row, int col, int *hrow);
/* Builds the code of the block at the header (hrow, col).  *lang = the language, *last = the last code row. */
int sc_macro_build(const ScSheet *s, int hrow, int col, char *out, size_t cap,
                   size_t *len, int *lang, int *last);
/* Builds the code of a selected range whose top-left cell is a header: rows top to bottom, the cells of a
 * row joined left to right with spaces, empty cells give empty lines. */
int sc_macro_build_range(const ScSheet *s, int r0, int c0, int r1, int c1,
                         char *out, size_t cap, size_t *len, int *lang);
/* Lists the headers of the used range, top-left to bottom-right (row-major).  Returns how many (<= max). */
int sc_macro_list(const ScSheet *s, int *rows, int *cols, int max);
const char *sc_macro_strerror(int e);

#endif
