/* SGCALC — sparse spreadsheet and formula engine.
 *
 * Rows and columns in this API are zero based.  A1 is (0,0).
 * Sheet size is 8192 rows x 256 columns (A..IV).
 */
#ifndef SGCALC_SHEET_H
#define SGCALC_SHEET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SC_MAX_ROWS 8192
#define SC_MAX_COLS 256
#define SC_MAX_TEXT 1024
#define SC_MAX_FORMULA 1024
#define SC_DEFAULT_WIDTH 8
#define SC_MIN_WIDTH 4
#define SC_MAX_WIDTH 30
#define SC_DEFAULT_HEIGHT 1
#define SC_MIN_HEIGHT 1
#define SC_MAX_HEIGHT 8
#define SC_DEFAULT_FG 15
#define SC_DEFAULT_BG 0

enum {
    SC_KIND_EMPTY = 0,
    SC_KIND_NUMBER,
    SC_KIND_TEXT,
    SC_KIND_FORMULA,
};

enum {
    SC_OK = 0,
    SC_ERR_NOMEM,
    SC_ERR_RANGE,
    SC_ERR_FORMAT,
    SC_ERR_IO,
    SC_ERR_ZIP,
    SC_ERR_XML,
    SC_ERR_UNSUPPORTED,
    SC_ERR_CRC,
};

enum {
    SC_VERR_NONE = 0,
    SC_VERR_DIV0,
    SC_VERR_VALUE,
    SC_VERR_REF,
    SC_VERR_NAME,
    SC_VERR_NUM,
    SC_VERR_CIRC,
    SC_VERR_NA,
};

enum { SC_V_EMPTY = 0, SC_V_NUMBER, SC_V_TEXT, SC_V_ERROR };

typedef struct {
    uint8_t type;
    uint8_t err;
    double num;
    char text[256]; /* also the display text for SC_V_TEXT */
} ScValue;

typedef struct ScCell {
    uint8_t kind;
    uint8_t state; /* 0 idle, 1 being evaluated, 2 cached */
    uint8_t err;
    uint8_t vtype;  /* cached ScValue type of a formula */
    uint8_t fg, bg; /* text-plane colour indices 0..15 */
    uint8_t has_style;
    uint32_t gen; /* generation of the cached value */
    double num;
    char *text;       /* literal text or formula source (without '=') */
    char *cache_text; /* cached string result of a formula */
} ScCell;

typedef struct ScSlot {
    uint32_t key; /* 0 = empty slot, 0xffffffff = tombstone */
    ScCell *cell;
} ScSlot;

struct ScEval;

typedef struct ScSheet {
    ScSlot *slots;
    uint32_t cap;
    uint32_t used;
    uint32_t tombs;
    uint32_t gen;
    char name[32];
    uint8_t width[SC_MAX_COLS];
    uint8_t height[SC_MAX_ROWS];
    bool has_row_styles;
    int row_style_min, row_style_max;
    int min_row, max_row, min_col, max_col;
    bool has_cells;
    struct ScEval *eval;
} ScSheet;

typedef struct {
    int rows, cols;
    uint8_t *kind;
    char **input;
} ScClipboard;

void sc_init(ScSheet *s);
void sc_free(ScSheet *s);
void sc_clear(ScSheet *s);

ScCell *sc_get(const ScSheet *s, int row, int col);
const char *sc_error_text(uint8_t err);

/* Editing.  Return SC_OK or an error.  text is copied. */
int sc_set_number(ScSheet *s, int row, int col, double v);
int sc_set_text(ScSheet *s, int row, int col, const char *text);
int sc_set_formula(ScSheet *s, int row, int col, const char *formula);
/* Interpret a typed cell: leading '=' formula, leading '\'' text, numeric, else text. */
int sc_set_input(ScSheet *s, int row, int col, const char *input);
void sc_clear_cell(ScSheet *s, int row, int col);
void sc_clear_range(ScSheet *s, int r0, int c0, int r1, int c1);

/* Cell colours and row heights.  Colours are text-plane indices 0..15. */
int sc_set_style_range(ScSheet *s, int r0, int c0, int r1, int c1, int fg,
                       int bg, bool set_fg, bool set_bg);
void sc_get_style(const ScSheet *s, int row, int col, uint8_t *fg, uint8_t *bg);
int sc_set_row_height(ScSheet *s, int row, int h);
int sc_get_row_height(const ScSheet *s, int row);
bool sc_row_style_bounds(const ScSheet *s, int *r0, int *r1);

/* Display-width helpers used by the UI's auto-fit. */
int sc_text_display_width(const char *s);
int sc_text_max_line_width(const char *s);
int sc_text_wrap_count(const char *s, int width);

/* Recalculation: bump the generation; formulas are evaluated lazily. */
void sc_recalc(ScSheet *s);
/* Evaluate every formula (used before saving). */
void sc_recalc_all(ScSheet *s);
ScValue sc_cell_value(ScSheet *s, int row, int col);
ScValue sc_formula_value(ScSheet *s, int row, int col);

/* Raw input for the edit line / saving.  Formula is returned with '='. */
void sc_cell_input(const ScCell *c, char *out, size_t n);
/* Value formatted for a cell of the given width (#### when it does not fit). */
void sc_cell_display(ScSheet *s, int row, int col, int width, char *out,
                     size_t n);
void sc_format_number(double v, int width, char *out, size_t n);
void sc_format_value(const ScValue *v, int width, char *out, size_t n);

/* Bounds of non-empty cells.  Returns false when the sheet is empty. */
bool sc_bounds(const ScSheet *s, int *r0, int *c0, int *r1, int *c1);

void sc_col_name(int col, char *out, size_t n);
bool sc_parse_ref(const char *s, size_t n, int *row, int *col, size_t *used);
/* Copy a formula while shifting relative references (for paste). */
int sc_formula_shift(const char *formula, int dr, int dc, char *out, size_t n);

/* Simple range clipboard. */
int sc_clip_copy(const ScSheet *s, int r0, int c0, int r1, int c1,
                 ScClipboard *cb);
int sc_clip_paste(ScSheet *s, const ScClipboard *cb, int row, int col);
void sc_clip_free(ScClipboard *cb);

#endif
