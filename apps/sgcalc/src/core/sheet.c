/* SGCALC — sparse spreadsheet and formula engine.
 *
 * The formula language is deliberately small and Excel-ish:
 *   numbers, "strings", cell refs A1/$A$1, ranges A1:B3,
 *   + - * / ^ % &, comparisons, parentheses,
 *   SUM AVERAGE MIN MAX COUNT COUNTA PRODUCT ABS SQRT INT ROUND
 *   MOD POWER IF AND OR NOT IFERROR LEN LEFT RIGHT MID UPPER LOWER
 *   TRIM CONCATENATE PI CEILING FLOOR.
 * Arguments may be separated by ',' or ';'.
 */
#include "sheet.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------------------------------------------------------------- helpers */

static char *dupstr(const char *s) {
    if ((!s))
        return NULL;
    size_t n = strlen(s);
    char *p = (char *)malloc((n + 1u));
    if (p)
        memcpy(p, s, (n + 1u));
    return p;
}

static char *dupstr_n(const char *s, size_t n) {
    char *p = (char *)malloc((n + 1u));
    if ((!p))
        return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static uint32_t key_of(int row, int col) {
    return (((((uint32_t)row << 8) | (uint32_t)col) + 1u));
}

static uint32_t hash_u32(uint32_t x) {
    x ^= ((x >> 16));
    x *= 0x7feb352du;
    x ^= ((x >> 15));
    x *= 0x846ca68bu;
    x ^= ((x >> 16));
    return x;
}

static bool in_sheet(int row, int col) {
    return (((((row >= 0) && (row < SC_MAX_ROWS)) && (col >= 0)) &&
             (col < SC_MAX_COLS)));
}

bool sc_parse_ref(const char *s, size_t n, int *row, int *col, size_t *used) {
    size_t i = 0;
    if (((i < n) && (s[i] == '$')))
        i++;
    int letters = 0, c = 0;
    while ((((i < n) && (letters < 3)) && (((s[i] >= 'A') && (s[i] <= 'Z')) ||
                                           ((s[i] >= 'a') && (s[i] <= 'z'))))) {
        const int ch =
            ((((s[i] >= 'a') && (s[i] <= 'z')) ? ((s[i] - 'a') + 'A') : s[i]));
        c = (((c * 26) + ((ch - 'A') + 1)));
        i++;
        letters++;
    }
    if ((!letters))
        return false;
    if (((i < n) && (((s[i] >= 'A') && (s[i] <= 'Z')) ||
                     ((s[i] >= 'a') && (s[i] <= 'z')))))
        return false;
    if (((i < n) && (s[i] == '$')))
        i++;
    int digits = 0, r = 0;
    while (((((i < n) && (digits < 5)) && (s[i] >= '0')) && (s[i] <= '9'))) {
        r = (((r * 10) + (s[i] - '0')));
        i++;
        digits++;
    }
    if ((!digits))
        return false;
    if (((i < n) && (((((((s[i] >= '0') && (s[i] <= '9')) ||
                         ((s[i] >= 'A') && (s[i] <= 'Z'))) ||
                        ((s[i] >= 'a') && (s[i] <= 'z'))) ||
                       (s[i] == '_')) ||
                      (s[i] == '.')) ||
                     (s[i] == '$'))))
        return false;
    if (((((c < 1) || (c > SC_MAX_COLS)) || (r < 1)) || (r > SC_MAX_ROWS)))
        return false;
    if (row)
        *row = ((r - 1));
    if (col)
        *col = ((c - 1));
    if (used)
        *used = i;
    return true;
}

void sc_col_name(int col, char *out, size_t n) {
    char b[8];
    int k = 0;
    if ((col < 0))
        col = 0;
    int v = ((col + 1));
    while (((v > 0) && (k < ((int)sizeof b - 1)))) {
        v--;
        b[(k++)] = (char)('A' + (v % 26));
        v /= 26;
    }
    if ((n == 0))
        return;
    size_t j = 0;
    while (((k > 0) && ((j + 1u) < n)))
        out[(j++)] = b[(--k)];
    out[j] = 0;
}

const char *sc_error_text(uint8_t err) {
    switch (err) {
    case SC_VERR_DIV0:
        return "#DIV/0!";
    case SC_VERR_VALUE:
        return "#VALUE!";
    case SC_VERR_REF:
        return "#REF!";
    case SC_VERR_NAME:
        return "#NAME?";
    case SC_VERR_NUM:
        return "#NUM!";
    case SC_VERR_CIRC:
        return "#CIRC!";
    case SC_VERR_NA:
        return "#N/A";
    default:
        return "";
    }
}

/* ---------------------------------------------------------------- storage */

static void cell_clear_value(ScCell *c) {
    if ((!c))
        return;
    free(c->text);
    free(c->cache_text);
    c->text = NULL;
    c->cache_text = NULL;
    c->kind = SC_KIND_EMPTY;
    c->state = 0;
    c->err = 0;
    c->vtype = 0;
    c->gen = 0;
    c->num = 0.0;
    /* fg / bg / has_style stay (Delete clears contents, not formatting). */
}

static void cell_free(ScCell *c) {
    if ((!c))
        return;
    free(c->text);
    free(c->cache_text);
    free(c);
}

static void free_slots(ScSlot *slots, uint32_t cap) {
    if ((!slots))
        return;
    for (uint32_t i = 0; (i < cap); (i++)) {
        if (((slots[i].key != 0) && (slots[i].key != 0xffffffffu))) {
            cell_free(slots[i].cell);
            slots[i].cell = NULL;
        }
    }
    free(slots);
}

static bool rehash(ScSheet *s, uint32_t newcap) {
    ScSlot *ns = (ScSlot *)calloc(newcap, sizeof *ns);
    if ((!ns))
        return false;
    for (uint32_t i = 0; (i < s->cap); (i++)) {
        const ScSlot *o = (&s->slots[i]);
        if ((((o->key == 0) || (o->key == 0xffffffffu)) || (!o->cell)))
            continue;
        uint32_t j = ((hash_u32(o->key) & (newcap - 1u)));
        while ((ns[j].key != 0))
            j = (((j + 1u) & (newcap - 1u)));
        ns[j] = (*o);
    }
    free(s->slots);
    s->slots = ns;
    s->cap = newcap;
    s->tombs = 0;
    return true;
}

ScCell *sc_get(const ScSheet *s, int row, int col) {
    if ((((!s) || (!s->slots)) || (!in_sheet(row, col))))
        return NULL;
    const uint32_t key = key_of(row, col);
    uint32_t i = ((hash_u32(key) & (s->cap - 1u)));
    for (uint32_t n = 0; (n < s->cap); (n++)) {
        const ScSlot *sl = (&s->slots[i]);
        if ((sl->key == 0))
            return NULL;
        if ((sl->key == key))
            return sl->cell;
        i = (((i + 1u) & (s->cap - 1u)));
    }
    return NULL;
}

static ScCell *ensure_cell(ScSheet *s, int row, int col) {
    if ((!in_sheet(row, col)))
        return NULL;
    if ((!s->slots)) {
        s->cap = 256;
        s->slots = (ScSlot *)calloc(s->cap, sizeof *s->slots);
        if ((!s->slots))
            return NULL;
    }
    if (((((s->used + s->tombs) + 1u) * 10u) >= (s->cap * 7u))) {
        uint32_t nc = ((s->cap * 2u));
        if (((nc < s->cap) || (!rehash(s, nc))))
            return NULL;
    }
    const uint32_t key = key_of(row, col);
    uint32_t i = ((hash_u32(key) & (s->cap - 1u)));
    uint32_t tomb = 0xffffffffu;
    for (uint32_t n = 0; (n < s->cap); (n++)) {
        ScSlot *sl = (&s->slots[i]);
        if ((sl->key == 0)) {
            if ((tomb != 0xffffffffu)) {
                sl = (&s->slots[tomb]);
                s->tombs--;
            }
            sl->key = key;
            if ((!sl->cell)) {
                sl->cell = (ScCell *)calloc(1, sizeof *sl->cell);
                if (sl->cell) {
                    sl->cell->fg = SC_DEFAULT_FG;
                    sl->cell->bg = SC_DEFAULT_BG;
                }
            }
            if ((!sl->cell)) {
                sl->key = 0xffffffffu;
                s->tombs++;
                return NULL;
            }
            s->used++;
            return sl->cell;
        }
        if (((sl->key == 0xffffffffu) && (tomb == 0xffffffffu)))
            tomb = i;
        if ((sl->key == key))
            return sl->cell;
        i = (((i + 1u) & (s->cap - 1u)));
    }
    return NULL;
}

static void recompute_bounds(ScSheet *s) {
    s->has_cells = false;
    s->min_row = SC_MAX_ROWS;
    s->min_col = SC_MAX_COLS;
    s->max_row = -1;
    s->max_col = -1;
    for (uint32_t i = 0; (i < s->cap); (i++)) {
        const ScSlot *sl = (&s->slots[i]);
        if ((((sl->key == 0) || (sl->key == 0xffffffffu)) || (!sl->cell)))
            continue;
        if (((sl->cell->kind == SC_KIND_EMPTY) && (!sl->cell->has_style)))
            continue;
        const uint32_t k = ((sl->key - 1u));
        const int c = (int)(k & 0xffu);
        const int r = (int)(k >> 8);
        if ((r < s->min_row))
            s->min_row = r;
        if ((r > s->max_row))
            s->max_row = r;
        if ((c < s->min_col))
            s->min_col = c;
        if ((c > s->max_col))
            s->max_col = c;
        s->has_cells = true;
    }
}

static void touch(ScSheet *s, int row, int col) {
    if ((!s->has_cells)) {
        s->has_cells = true;
        s->min_row = ((s->max_row = row));
        s->min_col = ((s->max_col = col));
        return;
    }
    if ((row < s->min_row))
        s->min_row = row;
    if ((row > s->max_row))
        s->max_row = row;
    if ((col < s->min_col))
        s->min_col = col;
    if ((col > s->max_col))
        s->max_col = col;
}

void sc_init(ScSheet *s) {
    memset(s, 0, sizeof *s);
    s->cap = 256;
    s->slots = (ScSlot *)calloc(s->cap, sizeof *s->slots);
    for (int i = 0; (i < SC_MAX_COLS); (i++))
        s->width[i] = SC_DEFAULT_WIDTH;
    for (int i = 0; (i < SC_MAX_ROWS); (i++))
        s->height[i] = SC_DEFAULT_HEIGHT;
    s->row_style_min = SC_MAX_ROWS;
    s->row_style_max = -1;
    strcpy(s->name, "Sheet1");
    s->gen = 1;
    /* The evaluator is allocated lazily by ev_get(). */
}

void sc_free(ScSheet *s) {
    if ((!s))
        return;
    free_slots(s->slots, s->cap);
    s->slots = NULL;
    s->cap = 0;
    if (s->eval) {
        /* declared and freed in the evaluator section below */
        extern void sc_eval_free(struct ScEval *);
        sc_eval_free(s->eval);
        s->eval = NULL;
    }
}

void sc_clear(ScSheet *s) {
    if ((!s))
        return;
    free_slots(s->slots, s->cap);
    s->cap = 256;
    s->used = 0;
    s->tombs = 0;
    s->slots = (ScSlot *)calloc(s->cap, sizeof *s->slots);
    s->gen++;
    s->has_cells = false;
    s->min_row = ((s->min_col = SC_MAX_ROWS));
    s->max_row = ((s->max_col = -1));
    for (int i = 0; (i < SC_MAX_COLS); (i++))
        s->width[i] = SC_DEFAULT_WIDTH;
    for (int i = 0; (i < SC_MAX_ROWS); (i++))
        s->height[i] = SC_DEFAULT_HEIGHT;
    s->has_row_styles = false;
    s->row_style_min = SC_MAX_ROWS;
    s->row_style_max = -1;
    snprintf(s->name, sizeof s->name, "Sheet1");
}

int sc_set_number(ScSheet *s, int row, int col, double v) {
    if ((!in_sheet(row, col)))
        return SC_ERR_RANGE;
    ScCell *c = ensure_cell(s, row, col);
    if ((!c))
        return SC_ERR_NOMEM;
    cell_clear_value(c);
    c->kind = SC_KIND_NUMBER;
    c->num = v;
    touch(s, row, col);
    return SC_OK;
}

int sc_set_text(ScSheet *s, int row, int col, const char *text) {
    if ((!in_sheet(row, col)))
        return SC_ERR_RANGE;
    if (((!text) || (!(*text)))) {
        sc_clear_cell(s, row, col);
        return SC_OK;
    }
    size_t n = strlen(text);
    if ((n > SC_MAX_TEXT))
        n = SC_MAX_TEXT;
    char *cp = dupstr_n(text, n);
    if ((!cp))
        return SC_ERR_NOMEM;
    ScCell *c = ensure_cell(s, row, col);
    if ((!c)) {
        free(cp);
        return SC_ERR_NOMEM;
    }
    cell_clear_value(c);
    c->kind = SC_KIND_TEXT;
    c->text = cp;
    touch(s, row, col);
    return SC_OK;
}

int sc_set_formula(ScSheet *s, int row, int col, const char *formula) {
    if ((!in_sheet(row, col)))
        return SC_ERR_RANGE;
    if ((formula && (formula[0] == '=')))
        formula++;
    if (((!formula) || (!(*formula)))) {
        sc_clear_cell(s, row, col);
        return SC_OK;
    }
    size_t n = strlen(formula);
    if ((n > SC_MAX_FORMULA))
        n = SC_MAX_FORMULA;
    char *cp = dupstr_n(formula, n);
    if ((!cp))
        return SC_ERR_NOMEM;
    ScCell *c = ensure_cell(s, row, col);
    if ((!c)) {
        free(cp);
        return SC_ERR_NOMEM;
    }
    cell_clear_value(c);
    c->kind = SC_KIND_FORMULA;
    c->text = cp;
    c->gen = 0;
    touch(s, row, col);
    return SC_OK;
}

static bool parse_number_full(const char *s, double *out) {
    while ((((*s) == ' ') || ((*s) == '\t')))
        s++;
    if ((!(*s)))
        return false;
    char *end = NULL;
    double v = strtod(s, (&end));
    if ((end == s))
        return false;
    while ((((((*end) == ' ') || ((*end) == '\t')) || ((*end) == '\r')) ||
            ((*end) == '\n')))
        end++;
    if ((*end))
        return false;
    if ((!isfinite(v)))
        return false;
    *out = v;
    return true;
}

int sc_set_input(ScSheet *s, int row, int col, const char *input) {
    if ((!in_sheet(row, col)))
        return SC_ERR_RANGE;
    if ((!input)) {
        sc_clear_cell(s, row, col);
        return SC_OK;
    }
    const char *p = input;
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    if ((!(*p))) {
        sc_clear_cell(s, row, col);
        return SC_OK;
    }
    if (((*p) == '='))
        return sc_set_formula(s, row, col, (p + 1));
    if (((*p) == '\''))
        return sc_set_text(s, row, col, (p + 1));
    double v;
    if (parse_number_full(input, (&v)))
        return sc_set_number(s, row, col, v);
    return sc_set_text(s, row, col, input);
}

void sc_clear_cell(ScSheet *s, int row, int col) {
    if ((((!s) || (!s->slots)) || (!in_sheet(row, col))))
        return;
    const uint32_t key = key_of(row, col);
    uint32_t i = ((hash_u32(key) & (s->cap - 1u)));
    for (uint32_t n = 0; (n < s->cap); (n++)) {
        ScSlot *sl = (&s->slots[i]);
        if ((sl->key == 0))
            return;
        if ((sl->key == key)) {
            if (sl->cell) {
                cell_clear_value(sl->cell);
                if ((!sl->cell->has_style)) {
                    cell_free(sl->cell);
                    sl->cell = NULL;
                    sl->key = 0xffffffffu;
                    s->used--;
                    s->tombs++;
                }
            }
            if ((s->has_cells &&
                 ((((row == s->min_row) || (row == s->max_row)) ||
                   (col == s->min_col)) ||
                  (col == s->max_col))))
                recompute_bounds(s);
            return;
        }
        i = (((i + 1u) & (s->cap - 1u)));
    }
}

void sc_clear_range(ScSheet *s, int r0, int c0, int r1, int c1) {
    if ((r0 > r1)) {
        int t = r0;
        r0 = r1;
        r1 = t;
    }
    if ((c0 > c1)) {
        int t = c0;
        c0 = c1;
        c1 = t;
    }
    if ((r0 < 0))
        r0 = 0;
    if ((c0 < 0))
        c0 = 0;
    if ((r1 >= SC_MAX_ROWS))
        r1 = ((SC_MAX_ROWS - 1));
    if ((c1 >= SC_MAX_COLS))
        c1 = ((SC_MAX_COLS - 1));
    for (int r = r0; (r <= r1); (r++))
        for (int c = c0; (c <= c1); (c++))
            sc_clear_cell(s, r, c);
}

bool sc_bounds(const ScSheet *s, int *r0, int *c0, int *r1, int *c1) {
    if (((!s) || (!s->has_cells)))
        return false;
    if (r0)
        *r0 = s->min_row;
    if (c0)
        *c0 = s->min_col;
    if (r1)
        *r1 = s->max_row;
    if (c1)
        *c1 = s->max_col;
    return true;
}

int sc_set_style_range(ScSheet *s, int r0, int c0, int r1, int c1, int fg,
                       int bg, bool set_fg, bool set_bg) {
    if ((!s))
        return SC_ERR_RANGE;
    if ((r0 > r1)) {
        int t = r0;
        r0 = r1;
        r1 = t;
    }
    if ((c0 > c1)) {
        int t = c0;
        c0 = c1;
        c1 = t;
    }
    if ((r0 < 0))
        r0 = 0;
    if ((c0 < 0))
        c0 = 0;
    if ((r1 >= SC_MAX_ROWS))
        r1 = ((SC_MAX_ROWS - 1));
    if ((c1 >= SC_MAX_COLS))
        c1 = ((SC_MAX_COLS - 1));
    if ((fg < 0))
        fg = 0;
    if ((fg > 15))
        fg = 15;
    if ((bg < 0))
        bg = 0;
    if ((bg > 15))
        bg = 15;
    for (int r = r0; (r <= r1); (r++)) {
        for (int c = c0; (c <= c1); (c++)) {
            ScCell *cell = ensure_cell(s, r, c);
            if ((!cell))
                return SC_ERR_NOMEM;
            if (set_fg)
                cell->fg = (uint8_t)fg;
            if (set_bg)
                cell->bg = (uint8_t)bg;
            cell->has_style =
                (((cell->fg != SC_DEFAULT_FG) || (cell->bg != SC_DEFAULT_BG)));
            if (((cell->kind == SC_KIND_EMPTY) && (!cell->has_style))) {
                sc_clear_cell(s, r, c);
                continue;
            }
            touch(s, r, c);
        }
    }
    return SC_OK;
}

void sc_get_style(const ScSheet *s, int row, int col, uint8_t *fg,
                  uint8_t *bg) {
    const ScCell *c = sc_get(s, row, col);
    if (fg)
        *fg = (((c && c->has_style) ? c->fg : SC_DEFAULT_FG));
    if (bg)
        *bg = (((c && c->has_style) ? c->bg : SC_DEFAULT_BG));
}

int sc_set_row_height(ScSheet *s, int row, int h) {
    if (((!s) || (!in_sheet(row, 0))))
        return SC_ERR_RANGE;
    if ((h < SC_MIN_HEIGHT))
        h = SC_MIN_HEIGHT;
    if ((h > SC_MAX_HEIGHT))
        h = SC_MAX_HEIGHT;
    s->height[row] = (uint8_t)h;
    if ((h != SC_DEFAULT_HEIGHT)) {
        s->has_row_styles = true;
        if ((row < s->row_style_min))
            s->row_style_min = row;
        if ((row > s->row_style_max))
            s->row_style_max = row;
    } else if ((s->has_row_styles &&
                ((row == s->row_style_min) || (row == s->row_style_max)))) {
        int lo = SC_MAX_ROWS, hi = -1;
        for (int r = 0; (r < SC_MAX_ROWS); (r++)) {
            if ((s->height[r] != SC_DEFAULT_HEIGHT)) {
                if ((r < lo))
                    lo = r;
                hi = r;
            }
        }
        s->row_style_min = lo;
        s->row_style_max = hi;
        s->has_row_styles = ((hi >= 0));
    }
    return SC_OK;
}

int sc_get_row_height(const ScSheet *s, int row) {
    if (((!s) || (!in_sheet(row, 0))))
        return SC_DEFAULT_HEIGHT;
    return ((s->height[row] ? s->height[row] : SC_DEFAULT_HEIGHT));
}

bool sc_row_style_bounds(const ScSheet *s, int *r0, int *r1) {
    if (((!s) || (!s->has_row_styles)))
        return false;
    if (r0)
        *r0 = s->row_style_min;
    if (r1)
        *r1 = s->row_style_max;
    return true;
}

/* ---- display width / wrapping (auto-fit and tall cells) ---- */

static int utf8_cp_width(const unsigned char *p, int *len) {
    if ((p[0] < 0x80u)) {
        *len = 1;
        return (((p[0] < 0x20u) ? 0 : 1));
    }
    if ((((p[0] & 0xe0u) == 0xc0u) && p[1])) {
        *len = 2;
        return 1;
    }
    if (((((p[0] & 0xf0u) == 0xe0u) && p[1]) && p[2])) {
        *len = 3;
        return 2;
    }
    if ((((((p[0] & 0xf8u) == 0xf0u) && p[1]) && p[2]) && p[3])) {
        *len = 4;
        return 2;
    }
    *len = 1;
    return 1;
}

int sc_text_display_width(const char *s) {
    int w = 0;
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    while ((*p)) {
        int n = 0;
        const int cw = utf8_cp_width(p, (&n));
        if ((((*p) == '\n') || ((*p) == '\r'))) {
            p += n;
            continue;
        }
        w += cw;
        p += n;
    }
    return w;
}

int sc_text_max_line_width(const char *s) {
    int maxw = 0, w = 0;
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    while ((*p)) {
        int n = 0;
        const int cw = utf8_cp_width(p, (&n));
        if ((((*p) == '\n') || ((*p) == '\r'))) {
            if ((w > maxw))
                maxw = w;
            w = 0;
            p += n;
            continue;
        }
        w += cw;
        p += n;
    }
    return (((w > maxw) ? w : maxw));
}

int sc_text_wrap_count(const char *s, int width) {
    if (((!s) || (!(*s))))
        return 1;
    if ((width < 1))
        width = 1;
    int lines = 1, col = 0;
    const unsigned char *p = (const unsigned char *)s;
    while ((*p)) {
        int n = 0;
        const int cw = utf8_cp_width(p, (&n));
        if ((((*p) == '\n') || ((*p) == '\r'))) {
            lines++;
            col = 0;
            p += n;
            continue;
        }
        if ((cw > 0)) {
            if (((col > 0) && ((col + cw) > width))) {
                lines++;
                col = 0;
            }
            col += cw;
            while ((col > width)) {
                lines++;
                col -= width;
            }
        }
        p += n;
    }
    return lines;
}

/* ---------------------------------------------------------------- values */

static ScValue v_empty(void) {
    ScValue v;
    memset((&v), 0, sizeof v);
    v.type = SC_V_EMPTY;
    return v;
}

static ScValue v_num(double x) {
    ScValue v;
    memset((&v), 0, sizeof v);
    v.type = SC_V_NUMBER;
    v.num = x;
    return v;
}

static ScValue v_err(uint8_t e) {
    ScValue v;
    memset((&v), 0, sizeof v);
    v.type = SC_V_ERROR;
    v.err = e;
    return v;
}

static ScValue v_text(const char *s) {
    ScValue v;
    memset((&v), 0, sizeof v);
    v.type = SC_V_TEXT;
    if (s) {
        size_t n = strlen(s);
        if ((n >= sizeof v.text))
            n = ((sizeof v.text - 1u));
        memcpy(v.text, s, n);
        v.text[n] = 0;
    }
    return v;
}

static void general_number(double v, char *out, size_t n) {
    if ((!isfinite(v))) {
        snprintf(out, n, "#NUM!");
        return;
    }
    if ((v == 0.0)) {
        snprintf(out, n, "0");
        return;
    }
    const double av = fabs(v);
    if (((v == floor(v)) && (av < 1e15))) {
        snprintf(out, n, "%.0f", v);
        return;
    }
    if (((av >= 1e12) || (av < 1e-9))) {
        snprintf(out, n, "%.10g", v);
        return;
    }
    snprintf(out, n, "%.15g", v);
}

void sc_format_number(double v, int width, char *out, size_t n) {
    if ((n == 0))
        return;
    if ((!isfinite(v))) {
        snprintf(out, n, "#NUM!");
        return;
    }
    if ((width < 1))
        width = 20;
    char b[64];
    general_number(v, b, sizeof b);
    if (((int)strlen(b) <= width)) {
        snprintf(out, n, "%s", b);
        return;
    }
    static const char *const fmts[] = {"%.10g", "%.9g", "%.8g", "%.7g", "%.6g",
                                       "%.5g",  "%.4g", "%.3g", "%.2g"};
    for (size_t i = 0; (i < (sizeof fmts / sizeof fmts[0])); (i++)) {
        snprintf(b, sizeof b, fmts[i], v);
        if (((int)strlen(b) <= width)) {
            snprintf(out, n, "%s", b);
            return;
        }
    }
    snprintf(out, n, "####");
}

void sc_format_value(const ScValue *v, int width, char *out, size_t n) {
    if ((!v)) {
        if (n)
            out[0] = 0;
        return;
    }
    switch (v->type) {
    case SC_V_NUMBER:
        sc_format_number(v->num, width, out, n);
        break;
    case SC_V_TEXT:
        snprintf(out, n, "%s", v->text);
        break;
    case SC_V_ERROR:
        snprintf(out, n, "%s", sc_error_text(v->err));
        break;
    default:
        if (n)
            out[0] = 0;
        break;
    }
}

void sc_cell_input(const ScCell *c, char *out, size_t n) {
    if (((!out) || (n == 0)))
        return;
    out[0] = 0;
    if (((!c) || (c->kind == SC_KIND_EMPTY)))
        return;
    if ((c->kind == SC_KIND_NUMBER)) {
        general_number(c->num, out, n);
        return;
    }
    if ((c->kind == SC_KIND_TEXT)) {
        snprintf(out, n, "%s", (c->text ? c->text : ""));
        return;
    }
    if ((c->kind == SC_KIND_FORMULA)) {
        if ((n < 2))
            return;
        out[0] = '=';
        snprintf((out + 1), (n - 1u), "%s", (c->text ? c->text : ""));
    }
}

/* ---------------------------------------------------------------- parser */

enum {
    A_EMPTY = 0,
    A_NUM,
    A_STR,
    A_REF,
    A_RANGE,
    A_FUNC,
    A_BIN,
    A_UN,
};

enum {
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_POW,
    OP_NEG,
    OP_POS,
    OP_PCT,
    OP_CONCAT,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_GT,
    OP_LE,
    OP_GE,
};

enum {
    F_UNKNOWN = 0,
    F_SUM,
    F_AVERAGE,
    F_MIN,
    F_MAX,
    F_COUNT,
    F_COUNTA,
    F_PRODUCT,
    F_ABS,
    F_SQRT,
    F_INT,
    F_ROUND,
    F_MOD,
    F_POWER,
    F_CEILING,
    F_FLOOR,
    F_IF,
    F_AND,
    F_OR,
    F_NOT,
    F_IFERROR,
    F_LEN,
    F_LEFT,
    F_RIGHT,
    F_MID,
    F_UPPER,
    F_LOWER,
    F_TRIM,
    F_CONCATENATE,
    F_PI,
};

typedef struct Ast {
    uint8_t kind, op, nargs;
    uint8_t abs_row, abs_col;
    uint16_t func;
    int32_t row, col, row2, col2;
    double num;
    const char *s;
    struct Ast *a, *b, *c;
    struct Ast *args;
    struct Ast *next;
} Ast;

typedef struct ScEval {
    ScSheet *sh;
    Ast *nodes;
    int nnodes, node_cap;
    char *pool;
    size_t pool_used, pool_cap;
    int depth;
} ScEval;

struct ScEval *sc_eval_new(ScSheet *s);
void sc_eval_free(struct ScEval *e);

static ScEval *ev_get(ScSheet *s) {
    if ((!s->eval))
        s->eval = sc_eval_new(s);
    return s->eval;
}

struct ScEval *sc_eval_new(ScSheet *s) {
    ScEval *e = (ScEval *)calloc(1, sizeof *e);
    if ((!e))
        return NULL;
    e->sh = s;
    e->node_cap = 512;
    e->pool_cap = 16384;
    e->nodes = (Ast *)calloc((size_t)e->node_cap, sizeof *e->nodes);
    e->pool = (char *)malloc(e->pool_cap);
    if (((!e->nodes) || (!e->pool))) {
        free(e->nodes);
        free(e->pool);
        free(e);
        return NULL;
    }
    return e;
}

void sc_eval_free(struct ScEval *e) {
    if ((!e))
        return;
    free(e->nodes);
    free(e->pool);
    free(e);
}

typedef struct {
    const char *p, *end;
    ScEval *ev;
    bool err;
} Parser;

static Ast *p_new(Parser *p, uint8_t kind) {
    if ((p->ev->nnodes >= p->ev->node_cap)) {
        p->err = true;
        return NULL;
    }
    Ast *a = (&p->ev->nodes[(p->ev->nnodes++)]);
    memset(a, 0, sizeof *a);
    a->kind = kind;
    return a;
}

static char *p_pool(Parser *p, size_t n) {
    if (((n + 1u) > (p->ev->pool_cap - p->ev->pool_used))) {
        p->err = true;
        return NULL;
    }
    char *q = ((p->ev->pool + p->ev->pool_used));
    p->ev->pool_used += ((n + 1u));
    q[n] = 0;
    return q;
}

static void p_skip(Parser *p) {
    while (((p->p < p->end) &&
            (((((*p->p) == ' ') || ((*p->p) == '\t')) || ((*p->p) == '\r')) ||
             ((*p->p) == '\n'))))
        p->p++;
}

static bool p_take(Parser *p, char c) {
    p_skip(p);
    if (((p->p < p->end) && ((*p->p) == c))) {
        p->p++;
        return true;
    }
    return false;
}

static bool p_cellref(Parser *p, Ast **out) {
    p_skip(p);
    const char *q = p->p;
    bool ac = false, ar = false;
    if (((q < p->end) && ((*q) == '$'))) {
        ac = true;
        q++;
    }
    const char *ls = q;
    while (((q < p->end) && ((((*q) >= 'A') && ((*q) <= 'Z')) ||
                             (((*q) >= 'a') && ((*q) <= 'z')))))
        q++;
    const size_t llen = (size_t)(q - ls);
    if (((!llen) || (llen > 3u)))
        return false;
    if (((q < p->end) && ((*q) == '$'))) {
        ar = true;
        q++;
    }
    const char *ds = q;
    while ((((q < p->end) && ((*q) >= '0')) && ((*q) <= '9')))
        q++;
    const size_t dlen = (size_t)(q - ds);
    if (((!dlen) || (dlen > 5u)))
        return false;
    if ((q < p->end)) {
        const char c = (*q);
        if (((((((((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z'))) ||
                 ((c >= '0') && (c <= '9'))) ||
                (c == '_')) ||
               (c == '.')) ||
              (c == '$')) ||
             (c == '(')))
            return false;
    }
    int col = 0, row = 0;
    for (size_t i = 0; (i < llen); (i++)) {
        const int ch =
            ((((ls[i] >= 'a') && (ls[i] <= 'z')) ? ((ls[i] - 'a') + 'A')
                                                 : ls[i]));
        col = (((col * 26) + ((ch - 'A') + 1)));
    }
    for (size_t i = 0; (i < dlen); (i++))
        row = (((row * 10) + (ds[i] - '0')));
    if (((((col < 1) || (col > SC_MAX_COLS)) || (row < 1)) ||
         (row > SC_MAX_ROWS)))
        return false;
    Ast *a = p_new(p, A_REF);
    if ((!a))
        return false;
    a->row = ((row - 1));
    a->col = ((col - 1));
    a->abs_col = ac;
    a->abs_row = ar;
    p->p = q;
    *out = a;
    return true;
}

static Ast *p_expr(Parser *p);

static Ast *p_primary(Parser *p) {
    p_skip(p);
    if (((p->p >= p->end) || p->err)) {
        p->err = true;
        return NULL;
    }
    const char c = (*p->p);
    if ((c == '(')) {
        p->p++;
        Ast *a = p_expr(p);
        if (((!a) || (!p_take(p, ')')))) {
            p->err = true;
            return NULL;
        }
        return a;
    }
    if ((c == '"')) {
        p->p++;
        const char *start = p->p;
        char *buf = p_pool(p, (size_t)(p->end - start));
        if (p->err)
            return NULL;
        size_t n = 0;
        while ((p->p < p->end)) {
            if (((*p->p) == '"')) {
                if ((((p->p + 1) < p->end) && (p->p[1] == '"'))) {
                    p->p += 2;
                    buf[(n++)] = '"';
                    continue;
                }
                p->p++;
                buf[n] = 0;
                Ast *a = p_new(p, A_STR);
                if ((!a))
                    return NULL;
                a->s = buf;
                return a;
            }
            buf[(n++)] = (*(p->p++));
        }
        p->err = true;
        return NULL;
    }
    if ((((c >= '0') && (c <= '9')) ||
         ((((c == '.') && ((p->p + 1) < p->end)) && (p->p[1] >= '0')) &&
          (p->p[1] <= '9')))) {
        char *end = NULL;
        const double v = strtod(p->p, (&end));
        if ((((end == p->p) || (end > p->end)) || (!isfinite(v)))) {
            p->err = true;
            return NULL;
        }
        Ast *a = p_new(p, A_NUM);
        if ((!a))
            return NULL;
        a->num = v;
        p->p = end;
        return a;
    }
    if ((((c == '$') || ((c >= 'A') && (c <= 'Z'))) ||
         ((c >= 'a') && (c <= 'z')))) {
        Ast *ref = NULL;
        if (p_cellref(p, (&ref))) {
            p_skip(p);
            if (((p->p < p->end) && ((*p->p) == ':'))) {
                p->p++;
                Ast *ref2 = NULL;
                if ((!p_cellref(p, (&ref2)))) {
                    p->err = true;
                    return NULL;
                }
                Ast *r = p_new(p, A_RANGE);
                if ((!r))
                    return NULL;
                r->row = ref->row;
                r->col = ref->col;
                r->row2 = ref2->row;
                r->col2 = ref2->col;
                return r;
            }
            return ref;
        }
        const char *ids = p->p;
        p->p++;
        while (((p->p < p->end) &&
                ((isalnum((unsigned char)(*p->p)) || ((*p->p) == '_')) ||
                 ((*p->p) == '.'))))
            p->p++;
        const size_t ilen = (size_t)(p->p - ids);
        p_skip(p);
        if (((p->p < p->end) && ((*p->p) == '('))) {
            p->p++;
            Ast *f = p_new(p, A_FUNC);
            if ((!f))
                return NULL;
            if (((((ilen == 3) && ((ids[0] | 32) == 's')) &&
                  ((ids[1] | 32) == 'u')) &&
                 ((ids[2] | 32) == 'm')))
                f->func = F_SUM;
            else if ((((((ilen == 3) && ((ids[0] | 32) == 'a')) &&
                        ((ids[1] | 32) == 'v')) &&
                       ((ids[2] | 32) == 'g')) ||
                      ((ilen == 7) && (strncasecmp(ids, "average", 7) == 0))))
                f->func = F_AVERAGE;
            else if (((ilen == 3) && (strncasecmp(ids, "min", 3) == 0)))
                f->func = F_MIN;
            else if (((ilen == 3) && (strncasecmp(ids, "max", 3) == 0)))
                f->func = F_MAX;
            else if (((ilen == 5) && (strncasecmp(ids, "count", 5) == 0)))
                f->func = F_COUNT;
            else if (((ilen == 6) && (strncasecmp(ids, "counta", 6) == 0)))
                f->func = F_COUNTA;
            else if (((ilen == 7) && (strncasecmp(ids, "product", 7) == 0)))
                f->func = F_PRODUCT;
            else if (((ilen == 3) && (strncasecmp(ids, "abs", 3) == 0)))
                f->func = F_ABS;
            else if (((ilen == 4) && (strncasecmp(ids, "sqrt", 4) == 0)))
                f->func = F_SQRT;
            else if (((ilen == 3) && (strncasecmp(ids, "int", 3) == 0)))
                f->func = F_INT;
            else if (((ilen == 5) && (strncasecmp(ids, "round", 5) == 0)))
                f->func = F_ROUND;
            else if (((ilen == 3) && (strncasecmp(ids, "mod", 3) == 0)))
                f->func = F_MOD;
            else if (((ilen == 5) && (strncasecmp(ids, "power", 5) == 0)))
                f->func = F_POWER;
            else if (((ilen == 7) && (strncasecmp(ids, "ceiling", 7) == 0)))
                f->func = F_CEILING;
            else if (((ilen == 5) && (strncasecmp(ids, "floor", 5) == 0)))
                f->func = F_FLOOR;
            else if ((((ilen == 2) && ((ids[0] | 32) == 'i')) &&
                      ((ids[1] | 32) == 'f')))
                f->func = F_IF;
            else if (((ilen == 3) && (strncasecmp(ids, "and", 3) == 0)))
                f->func = F_AND;
            else if ((((ilen == 2) && ((ids[0] | 32) == 'o')) &&
                      ((ids[1] | 32) == 'r')))
                f->func = F_OR;
            else if (((ilen == 3) && (strncasecmp(ids, "not", 3) == 0)))
                f->func = F_NOT;
            else if (((ilen == 7) && (strncasecmp(ids, "iferror", 7) == 0)))
                f->func = F_IFERROR;
            else if (((ilen == 3) && (strncasecmp(ids, "len", 3) == 0)))
                f->func = F_LEN;
            else if (((ilen == 4) && (strncasecmp(ids, "left", 4) == 0)))
                f->func = F_LEFT;
            else if (((ilen == 5) && (strncasecmp(ids, "right", 5) == 0)))
                f->func = F_RIGHT;
            else if (((ilen == 3) && (strncasecmp(ids, "mid", 3) == 0)))
                f->func = F_MID;
            else if (((ilen == 5) && (strncasecmp(ids, "upper", 5) == 0)))
                f->func = F_UPPER;
            else if (((ilen == 5) && (strncasecmp(ids, "lower", 5) == 0)))
                f->func = F_LOWER;
            else if (((ilen == 4) && (strncasecmp(ids, "trim", 4) == 0)))
                f->func = F_TRIM;
            else if (((ilen == 11) &&
                      (strncasecmp(ids, "concatenate", 11) == 0)))
                f->func = F_CONCATENATE;
            else if ((((ilen == 2) && ((ids[0] | 32) == 'p')) &&
                      ((ids[1] | 32) == 'i')))
                f->func = F_PI;
            else
                f->func = F_UNKNOWN;

            Ast **tail = (&f->args);
            if ((!p_take(p, ')'))) {
                for (int argn = 0; (argn < 64); (argn++)) {
                    p_skip(p);
                    Ast *a;
                    if (((p->p < p->end) &&
                         ((((*p->p) == ',') || ((*p->p) == ';')) ||
                          ((*p->p) == ')'))))
                        a = p_new(p, A_EMPTY);
                    else
                        a = p_expr(p);
                    if ((!a)) {
                        p->err = true;
                        return NULL;
                    }
                    *tail = a;
                    tail = (&a->next);
                    f->nargs++;
                    if (p_take(p, ')'))
                        break;
                    if (((!p_take(p, ',')) && (!p_take(p, ';')))) {
                        p->err = true;
                        return NULL;
                    }
                }
            }
            return f;
        }
        if (((ilen == 4) && (strncasecmp(ids, "true", 4) == 0))) {
            Ast *a = p_new(p, A_NUM);
            if ((!a))
                return NULL;
            a->num = 1;
            return a;
        }
        if (((ilen == 5) && (strncasecmp(ids, "false", 5) == 0))) {
            Ast *a = p_new(p, A_NUM);
            if ((!a))
                return NULL;
            a->num = 0;
            return a;
        }
        p->err = true;
        return NULL;
    }
    p->err = true;
    return NULL;
}

static Ast *p_unary(Parser *p);

static Ast *p_power(Parser *p) {
    Ast *a = p_unary(p);
    if ((!a))
        return NULL;
    p_skip(p);
    if (((p->p < p->end) && ((*p->p) == '^'))) {
        p->p++;
        Ast *b = p_power(p);
        if ((!b)) {
            p->err = true;
            return NULL;
        }
        Ast *n = p_new(p, A_BIN);
        if ((!n))
            return NULL;
        n->op = OP_POW;
        n->a = a;
        n->b = b;
        return n;
    }
    return a;
}

static Ast *p_unary(Parser *p) {
    p_skip(p);
    if (((p->p < p->end) && (((*p->p) == '+') || ((*p->p) == '-')))) {
        const char op = (*(p->p++));
        Ast *a = p_unary(p);
        if ((!a)) {
            p->err = true;
            return NULL;
        }
        Ast *n = p_new(p, A_UN);
        if ((!n))
            return NULL;
        n->op = (((op == '-') ? OP_NEG : OP_POS));
        n->a = a;
        return n;
    }
    Ast *a = p_primary(p);
    if ((!a))
        return NULL;
    for (;;) {
        p_skip(p);
        if (((p->p < p->end) && ((*p->p) == '%'))) {
            p->p++;
            Ast *n = p_new(p, A_UN);
            if ((!n))
                return NULL;
            n->op = OP_PCT;
            n->a = a;
            a = n;
        } else
            break;
    }
    return a;
}

static Ast *p_mul(Parser *p) {
    Ast *a = p_power(p);
    if ((!a))
        return NULL;
    for (;;) {
        p_skip(p);
        if (((p->p >= p->end) || (((*p->p) != '*') && ((*p->p) != '/'))))
            break;
        const char op = (*(p->p++));
        Ast *b = p_power(p);
        if ((!b)) {
            p->err = true;
            return NULL;
        }
        Ast *n = p_new(p, A_BIN);
        if ((!n))
            return NULL;
        n->op = (((op == '*') ? OP_MUL : OP_DIV));
        n->a = a;
        n->b = b;
        a = n;
    }
    return a;
}

static Ast *p_add(Parser *p) {
    Ast *a = p_mul(p);
    if ((!a))
        return NULL;
    for (;;) {
        p_skip(p);
        if (((p->p >= p->end) || (((*p->p) != '+') && ((*p->p) != '-'))))
            break;
        const char op = (*(p->p++));
        Ast *b = p_mul(p);
        if ((!b)) {
            p->err = true;
            return NULL;
        }
        Ast *n = p_new(p, A_BIN);
        if ((!n))
            return NULL;
        n->op = (((op == '+') ? OP_ADD : OP_SUB));
        n->a = a;
        n->b = b;
        a = n;
    }
    return a;
}

static Ast *p_concat(Parser *p) {
    Ast *a = p_add(p);
    if ((!a))
        return NULL;
    for (;;) {
        p_skip(p);
        if (((p->p >= p->end) || ((*p->p) != '&')))
            break;
        p->p++;
        Ast *b = p_add(p);
        if ((!b)) {
            p->err = true;
            return NULL;
        }
        Ast *n = p_new(p, A_BIN);
        if ((!n))
            return NULL;
        n->op = OP_CONCAT;
        n->a = a;
        n->b = b;
        a = n;
    }
    return a;
}

static Ast *p_compare(Parser *p) {
    Ast *a = p_concat(p);
    if ((!a))
        return NULL;
    p_skip(p);
    if ((p->p >= p->end))
        return a;
    int op = -1;
    if (((*p->p) == '=')) {
        op = OP_EQ;
        p->p++;
    } else if (((((*p->p) == '<') && ((p->p + 1) < p->end)) &&
                (p->p[1] == '>'))) {
        op = OP_NE;
        p->p += 2;
    } else if (((((*p->p) == '<') && ((p->p + 1) < p->end)) &&
                (p->p[1] == '='))) {
        op = OP_LE;
        p->p += 2;
    } else if (((((*p->p) == '>') && ((p->p + 1) < p->end)) &&
                (p->p[1] == '='))) {
        op = OP_GE;
        p->p += 2;
    } else if (((*p->p) == '<')) {
        op = OP_LT;
        p->p++;
    } else if (((*p->p) == '>')) {
        op = OP_GT;
        p->p++;
    } else
        return a;
    Ast *b = p_concat(p);
    if ((!b)) {
        p->err = true;
        return NULL;
    }
    Ast *n = p_new(p, A_BIN);
    if ((!n))
        return NULL;
    n->op = (uint8_t)op;
    n->a = a;
    n->b = b;
    return n;
}

static Ast *p_expr(Parser *p) {
    return p_compare(p);
}

/* ---------------------------------------------------------------- evaluation */

static ScValue eval_ast(ScEval *ev, Ast *a, int depth);

static ScValue eval_cell(ScSheet *s, ScCell *c, int depth);

static ScValue cell_at(ScEval *ev, int row, int col, int depth) {
    ScCell *c = sc_get(ev->sh, row, col);
    if (((!c) || (c->kind == SC_KIND_EMPTY)))
        return v_empty();
    return eval_cell(ev->sh, c, (depth + 1));
}

static int value_num(const ScValue *v, double *out) {
    if ((v->type == SC_V_NUMBER)) {
        *out = v->num;
        return 1;
    }
    if ((v->type == SC_V_EMPTY)) {
        *out = 0.0;
        return 1;
    }
    if ((v->type == SC_V_TEXT)) {
        double d;
        if (parse_number_full(v->text, (&d))) {
            *out = d;
            return 1;
        }
        return 0;
    }
    return 0;
}

static int value_truth(const ScValue *v) {
    if ((v->type == SC_V_NUMBER))
        return ((v->num != 0.0));
    if ((v->type == SC_V_TEXT))
        return ((v->text[0] != 0));
    return 0;
}

static void value_as_text(const ScValue *v, char *out, size_t n) {
    if ((!v)) {
        if (n)
            out[0] = 0;
        return;
    }
    if ((v->type == SC_V_NUMBER)) {
        general_number(v->num, out, n);
        return;
    }
    if ((v->type == SC_V_TEXT)) {
        snprintf(out, n, "%s", v->text);
        return;
    }
    if ((v->type == SC_V_ERROR)) {
        snprintf(out, n, "%s", sc_error_text(v->err));
        return;
    }
    if (n)
        out[0] = 0;
}

static int cmp_values(const ScValue *a, const ScValue *b) {
    if ((a->type == SC_V_ERROR))
        return 0;
    if ((b->type == SC_V_ERROR))
        return 0;
    const bool an = (((a->type == SC_V_NUMBER) || (a->type == SC_V_EMPTY)));
    const bool bn = (((b->type == SC_V_NUMBER) || (b->type == SC_V_EMPTY)));
    if ((an && bn)) {
        const double x = (((a->type == SC_V_EMPTY) ? 0.0 : a->num));
        const double y = (((b->type == SC_V_EMPTY) ? 0.0 : b->num));
        return (((x < y) ? -1 : ((x > y) ? 1 : 0)));
    }
    if (((a->type == SC_V_TEXT) && (b->type == SC_V_TEXT)))
        return strcmp(a->text, b->text);
    /* Numbers sort before text. */
    return ((an ? -1 : (bn ? 1 : 0)));
}

static ScValue eval_bin(ScEval *ev, Ast *n, int depth) {
    ScValue a = eval_ast(ev, n->a, (depth + 1));
    if ((a.type == SC_V_ERROR))
        return a;
    ScValue b = eval_ast(ev, n->b, (depth + 1));
    if ((b.type == SC_V_ERROR))
        return b;
    if ((n->op == OP_CONCAT)) {
        char x[128], y[128], z[256];
        value_as_text((&a), x, sizeof x);
        value_as_text((&b), y, sizeof y);
        snprintf(z, sizeof z, "%s%s", x, y);
        return v_text(z);
    }
    if ((n->op >= OP_EQ)) {
        const int c = cmp_values((&a), (&b));
        int r = 0;
        switch (n->op) {
        case OP_EQ:
            r = ((c == 0));
            break;
        case OP_NE:
            r = ((c != 0));
            break;
        case OP_LT:
            r = ((c < 0));
            break;
        case OP_GT:
            r = ((c > 0));
            break;
        case OP_LE:
            r = ((c <= 0));
            break;
        case OP_GE:
            r = ((c >= 0));
            break;
        }
        return v_num((r ? 1.0 : 0.0));
    }
    double x, y;
    if ((!value_num((&a), (&x))))
        return v_err(SC_VERR_VALUE);
    if ((!value_num((&b), (&y))))
        return v_err(SC_VERR_VALUE);
    switch (n->op) {
    case OP_ADD:
        return v_num((x + y));
    case OP_SUB:
        return v_num((x - y));
    case OP_MUL:
        return v_num((x * y));
    case OP_DIV:
        if ((y == 0.0))
            return v_err(SC_VERR_DIV0);
        return v_num((x / y));
    case OP_POW: {
        const double r = pow(x, y);
        if ((!isfinite(r)))
            return v_err(SC_VERR_NUM);
        return v_num(r);
    }
    }
    return v_err(SC_VERR_VALUE);
}

typedef struct {
    double sum, prod, min, max;
    uint32_t n, nonempty;
    bool has;
    uint8_t err;
    bool truth, truth_has;
} Agg;

static void agg_add(Agg *a, const ScValue *v) {
    if ((v->type == SC_V_ERROR)) {
        if ((!a->err))
            a->err = v->err;
        return;
    }
    if ((v->type == SC_V_EMPTY))
        return;
    a->nonempty++;
    double d;
    if (value_num(v, (&d))) {
        a->n++;
        a->sum += d;
        a->prod *= d;
        if ((!a->has)) {
            a->min = ((a->max = d));
            a->has = true;
        }
        if ((d < a->min))
            a->min = d;
        if ((d > a->max))
            a->max = d;
        if ((!a->truth_has)) {
            a->truth = ((d != 0.0));
            a->truth_has = true;
        } else
            a->truth = ((a->truth && (d != 0.0)));
    } else if ((v->type == SC_V_TEXT)) {
        if ((!a->truth_has)) {
            a->truth = ((v->text[0] != 0));
            a->truth_has = true;
        } else
            a->truth = ((a->truth && (v->text[0] != 0)));
    }
}

static void agg_ast(ScEval *ev, Ast *arg, Agg *a, int depth) {
    if (((!arg) || a->err))
        return;
    if ((arg->kind == A_RANGE)) {
        int r0 = arg->row, r1 = arg->row2, c0 = arg->col, c1 = arg->col2;
        if ((r0 > r1)) {
            int t = r0;
            r0 = r1;
            r1 = t;
        }
        if ((c0 > c1)) {
            int t = c0;
            c0 = c1;
            c1 = t;
        }
        if ((r0 < 0))
            r0 = 0;
        if ((c0 < 0))
            c0 = 0;
        if ((r1 >= SC_MAX_ROWS))
            r1 = ((SC_MAX_ROWS - 1));
        if ((c1 >= SC_MAX_COLS))
            c1 = ((SC_MAX_COLS - 1));
        for (int r = r0; ((r <= r1) && (!a->err)); (r++))
            for (int c = c0; ((c <= c1) && (!a->err)); (c++)) {
                ScValue v = cell_at(ev, r, c, depth);
                agg_add(a, (&v));
            }
        return;
    }
    ScValue v = eval_ast(ev, arg, (depth + 1));
    agg_add(a, (&v));
}

static void bool_ast(ScEval *ev, Ast *arg, bool *any, bool *andv, bool *orv,
                     uint8_t *err, int depth) {
    if (((!arg) || (*err)))
        return;
    if ((arg->kind == A_RANGE)) {
        int r0 = arg->row, r1 = arg->row2, c0 = arg->col, c1 = arg->col2;
        if ((r0 > r1)) {
            int t = r0;
            r0 = r1;
            r1 = t;
        }
        if ((c0 > c1)) {
            int t = c0;
            c0 = c1;
            c1 = t;
        }
        if ((r0 < 0))
            r0 = 0;
        if ((c0 < 0))
            c0 = 0;
        if ((r1 >= SC_MAX_ROWS))
            r1 = ((SC_MAX_ROWS - 1));
        if ((c1 >= SC_MAX_COLS))
            c1 = ((SC_MAX_COLS - 1));
        for (int r = r0; ((r <= r1) && (!(*err))); (r++))
            for (int c = c0; ((c <= c1) && (!(*err))); (c++)) {
                ScValue v = cell_at(ev, r, c, depth);
                if ((v.type == SC_V_EMPTY))
                    continue;
                if ((v.type == SC_V_ERROR)) {
                    *err = v.err;
                    return;
                }
                const bool b = value_truth((&v));
                *any = true;
                *andv = (((*andv) && b));
                *orv = (((*orv) || b));
            }
        return;
    }
    ScValue v = eval_ast(ev, arg, (depth + 1));
    if ((v.type == SC_V_EMPTY))
        return;
    if ((v.type == SC_V_ERROR)) {
        *err = v.err;
        return;
    }
    const bool b = value_truth((&v));
    *any = true;
    *andv = (((*andv) && b));
    *orv = (((*orv) || b));
}

static int utf8_len(const char *s) {
    int n = 0;
    for (; (*s); (s++))
        if ((((unsigned char)(*s) & 0xc0u) != 0x80u))
            n++;
    return n;
}

static void utf8_slice(const char *s, int start, int count, char *out,
                       size_t n) {
    int i = 0;
    const char *p = s;
    while (((*p) && (i < start))) {
        p++;
        if (((((unsigned char)(*p) & 0xc0u) != 0x80u) || (p == s)))
            i++;
    }
    const char *b = p;
    int taken = 0;
    while (((*p) && (taken < count))) {
        p++;
        if (((*p) && (((unsigned char)(*p) & 0xc0u) != 0x80u)))
            taken++;
    }
    size_t len = (size_t)(p - b);
    if ((len >= n))
        len = ((n ? (n - 1u) : 0));
    memcpy(out, b, len);
    if (n)
        out[len] = 0;
}

static ScValue eval_func(ScEval *ev, Ast *f, int depth, int *errflag) {
    (void)errflag;
    Ast *a0 = f->args;
    Ast *a1 = ((a0 ? a0->next : NULL));
    Ast *a2 = ((a1 ? a1->next : NULL));

    switch (f->func) {
    case F_IF: {
        if ((!a0))
            return v_err(SC_VERR_VALUE);
        ScValue c = eval_ast(ev, a0, (depth + 1));
        if ((c.type == SC_V_ERROR))
            return c;
        if ((c.type == SC_V_TEXT))
            return v_err(SC_VERR_VALUE);
        const bool t = (((c.type == SC_V_NUMBER) ? (c.num != 0.0) : false));
        if (t)
            return ((a1 ? eval_ast(ev, a1, (depth + 1)) : v_empty()));
        return ((a2 ? eval_ast(ev, a2, (depth + 1)) : v_empty()));
    }
    case F_IFERROR: {
        if ((!a0))
            return v_err(SC_VERR_VALUE);
        ScValue v = eval_ast(ev, a0, (depth + 1));
        if ((v.type == SC_V_ERROR))
            return ((a1 ? eval_ast(ev, a1, (depth + 1)) : v_empty()));
        return v;
    }
    case F_AND:
    case F_OR: {
        bool any = false, andv = true, orv = false;
        uint8_t err = 0;
        for (Ast *q = f->args; q; (q = q->next))
            bool_ast(ev, q, (&any), (&andv), (&orv), (&err), depth);
        if (err)
            return v_err(err);
        if ((!any))
            return v_err(SC_VERR_VALUE);
        return v_num(
            ((f->func == F_AND) ? (andv ? 1.0 : 0.0) : (orv ? 1.0 : 0.0)));
    }
    case F_NOT: {
        if ((!a0))
            return v_err(SC_VERR_VALUE);
        ScValue v = eval_ast(ev, a0, (depth + 1));
        if ((v.type == SC_V_ERROR))
            return v;
        return v_num((value_truth((&v)) ? 0.0 : 1.0));
    }
    case F_PI:
        return v_num(3.14159265358979323846);
    default:
        break;
    }

    if (((((((((((((((((f->func == F_ABS) || (f->func == F_SQRT)) ||
                      (f->func == F_INT)) ||
                     (f->func == F_ROUND)) ||
                    (f->func == F_MOD)) ||
                   (f->func == F_POWER)) ||
                  (f->func == F_CEILING)) ||
                 (f->func == F_FLOOR)) ||
                (f->func == F_LEN)) ||
               (f->func == F_LEFT)) ||
              (f->func == F_RIGHT)) ||
             (f->func == F_MID)) ||
            (f->func == F_UPPER)) ||
           (f->func == F_LOWER)) ||
          (f->func == F_TRIM)) ||
         (f->func == F_CONCATENATE))) {
        if ((!a0))
            return v_err(SC_VERR_VALUE);
        if ((f->func == F_CONCATENATE)) {
            char out[256];
            size_t used = 0;
            out[0] = 0;
            for (Ast *q = f->args; q; (q = q->next)) {
                ScValue v = eval_ast(ev, q, (depth + 1));
                if ((v.type == SC_V_ERROR))
                    return v;
                char t[256];
                value_as_text((&v), t, sizeof t);
                const size_t tl = strlen(t);
                if (((used + tl) >= sizeof out)) {
                    const size_t room = (((sizeof out - 1u) - used));
                    memcpy((out + used), t, room);
                    used += room;
                    out[used] = 0;
                    break;
                }
                memcpy((out + used), t, tl);
                used += tl;
                out[used] = 0;
            }
            return v_text(out);
        }
        if ((((((((f->func == F_LEN) || (f->func == F_LEFT)) ||
                 (f->func == F_RIGHT)) ||
                (f->func == F_MID)) ||
               (f->func == F_UPPER)) ||
              (f->func == F_LOWER)) ||
             (f->func == F_TRIM))) {
            ScValue v = eval_ast(ev, a0, (depth + 1));
            if ((v.type == SC_V_ERROR))
                return v;
            char s[256];
            value_as_text((&v), s, sizeof s);
            if ((f->func == F_LEN))
                return v_num(utf8_len(s));
            if ((f->func == F_UPPER)) {
                for (char *p = s; (*p); (p++))
                    if ((((*p) >= 'a') && ((*p) <= 'z')))
                        *p = (char)((*p) - 32);
                return v_text(s);
            }
            if ((f->func == F_LOWER)) {
                for (char *p = s; (*p); (p++))
                    if ((((*p) >= 'A') && ((*p) <= 'Z')))
                        *p = (char)((*p) + 32);
                return v_text(s);
            }
            if ((f->func == F_TRIM)) {
                char out[256];
                size_t o = 0;
                bool sp = false;
                for (const char *p = s; ((*p) && ((o + 1) < sizeof out));
                     (p++)) {
                    if ((((*p) == ' ') || ((*p) == '\t'))) {
                        sp = ((o != 0));
                        continue;
                    }
                    if ((sp && ((o + 1) < sizeof out)))
                        out[(o++)] = ' ';
                    sp = false;
                    out[(o++)] = (*p);
                }
                out[o] = 0;
                return v_text(out);
            }
            int start = 0, count = 0;
            if ((f->func == F_LEFT)) {
                count = 1;
                if (a1) {
                    ScValue n = eval_ast(ev, a1, (depth + 1));
                    if ((n.type == SC_V_ERROR))
                        return n;
                    double d;
                    if ((!value_num((&n), (&d))))
                        return v_err(SC_VERR_VALUE);
                    count = (int)d;
                }
                start = 0;
            } else if ((f->func == F_RIGHT)) {
                count = 1;
                if (a1) {
                    ScValue n = eval_ast(ev, a1, (depth + 1));
                    if ((n.type == SC_V_ERROR))
                        return n;
                    double d;
                    if ((!value_num((&n), (&d))))
                        return v_err(SC_VERR_VALUE);
                    count = (int)d;
                }
                const int total = utf8_len(s);
                start = ((total - count));
                if ((start < 0))
                    start = 0;
            } else {
                if (((!a1) || (!a2)))
                    return v_err(SC_VERR_VALUE);
                ScValue n1 = eval_ast(ev, a1, (depth + 1));
                ScValue n2 = eval_ast(ev, a2, (depth + 1));
                if ((n1.type == SC_V_ERROR))
                    return n1;
                if ((n2.type == SC_V_ERROR))
                    return n2;
                double d1, d2;
                if (((!value_num((&n1), (&d1))) || (!value_num((&n2), (&d2)))))
                    return v_err(SC_VERR_VALUE);
                start = (((int)d1 - 1));
                count = (int)d2;
            }
            if ((count < 0))
                count = 0;
            if ((start < 0)) {
                count += start;
                start = 0;
                if ((count < 0))
                    count = 0;
            }
            char out[256];
            utf8_slice(s, start, count, out, sizeof out);
            return v_text(out);
        }
        ScValue v = eval_ast(ev, a0, (depth + 1));
        if ((v.type == SC_V_ERROR))
            return v;
        double x;
        if ((!value_num((&v), (&x))))
            return v_err(SC_VERR_VALUE);
        if ((f->func == F_ABS))
            return v_num(fabs(x));
        if ((f->func == F_SQRT))
            return (((x < 0.0) ? v_err(SC_VERR_NUM) : v_num(sqrt(x))));
        if ((f->func == F_INT))
            return v_num(floor(x));
        if ((f->func == F_CEILING))
            return v_num(ceil(x));
        if ((f->func == F_FLOOR))
            return v_num(floor(x));
        if ((f->func == F_ROUND)) {
            int digits = 0;
            if (a1) {
                ScValue d = eval_ast(ev, a1, (depth + 1));
                if ((d.type == SC_V_ERROR))
                    return d;
                double dd;
                if ((!value_num((&d), (&dd))))
                    return v_err(SC_VERR_VALUE);
                digits = (int)dd;
            }
            if ((digits > 15))
                digits = 15;
            if ((digits < -15))
                digits = -15;
            const double p = pow(10.0, digits);
            return v_num((round((x * p)) / p));
        }
        if ((f->func == F_MOD)) {
            if ((!a1))
                return v_err(SC_VERR_VALUE);
            ScValue b = eval_ast(ev, a1, (depth + 1));
            if ((b.type == SC_V_ERROR))
                return b;
            double y;
            if ((!value_num((&b), (&y))))
                return v_err(SC_VERR_VALUE);
            if ((y == 0.0))
                return v_err(SC_VERR_DIV0);
            double r = fmod(x, y);
            if (((r != 0.0) && ((r < 0.0) != (y < 0.0))))
                r += y;
            return v_num(r);
        }
        if ((f->func == F_POWER)) {
            if ((!a1))
                return v_err(SC_VERR_VALUE);
            ScValue b = eval_ast(ev, a1, (depth + 1));
            if ((b.type == SC_V_ERROR))
                return b;
            double y;
            if ((!value_num((&b), (&y))))
                return v_err(SC_VERR_VALUE);
            const double r = pow(x, y);
            return ((isfinite(r) ? v_num(r) : v_err(SC_VERR_NUM)));
        }
    }

    Agg agg;
    memset((&agg), 0, sizeof agg);
    agg.prod = 1.0;
    for (Ast *q = f->args; q; (q = q->next))
        agg_ast(ev, q, (&agg), depth);
    if (agg.err)
        return v_err(agg.err);
    switch (f->func) {
    case F_SUM:
        return v_num(agg.sum);
    case F_AVERAGE:
        return (
            (agg.n ? v_num((agg.sum / (double)agg.n)) : v_err(SC_VERR_DIV0)));
    case F_MIN:
        return ((agg.has ? v_num(agg.min) : v_num(0.0)));
    case F_MAX:
        return ((agg.has ? v_num(agg.max) : v_num(0.0)));
    case F_COUNT:
        return v_num((double)agg.n);
    case F_COUNTA:
        return v_num((double)agg.nonempty);
    case F_PRODUCT:
        return v_num((agg.n ? agg.prod : 0.0));
    default:
        return v_err(SC_VERR_NAME);
    }
}

static ScValue eval_ast(ScEval *ev, Ast *a, int depth) {
    if ((!a))
        return v_empty();
    if ((depth > 64))
        return v_err(SC_VERR_CIRC);
    switch (a->kind) {
    case A_EMPTY:
        return v_empty();
    case A_NUM:
        return v_num(a->num);
    case A_STR:
        return v_text(a->s);
    case A_REF: {
        ScCell *c = sc_get(ev->sh, a->row, a->col);
        if (((!c) || (c->kind == SC_KIND_EMPTY)))
            return v_empty();
        return eval_cell(ev->sh, c, (depth + 1));
    }
    case A_RANGE:
        return v_err(SC_VERR_VALUE);
    case A_UN: {
        ScValue v = eval_ast(ev, a->a, (depth + 1));
        if ((v.type == SC_V_ERROR))
            return v;
        double x;
        if ((!value_num((&v), (&x))))
            return v_err(SC_VERR_VALUE);
        if ((a->op == OP_NEG))
            return v_num((-x));
        if ((a->op == OP_PCT))
            return v_num((x / 100.0));
        return v_num(x);
    }
    case A_BIN:
        return eval_bin(ev, a, depth);
    case A_FUNC:
        return eval_func(ev, a, depth, NULL);
    default:
        return v_err(SC_VERR_VALUE);
    }
}

static ScValue eval_cell(ScSheet *s, ScCell *c, int depth) {
    if ((c->kind == SC_KIND_NUMBER))
        return v_num(c->num);
    if ((c->kind == SC_KIND_TEXT))
        return v_text((c->text ? c->text : ""));
    if ((c->kind != SC_KIND_FORMULA))
        return v_empty();
    if (((c->state == 2) && (c->gen == s->gen))) {
        if ((c->vtype == SC_V_ERROR))
            return v_err(c->err);
        if ((c->vtype == SC_V_TEXT))
            return v_text((c->cache_text ? c->cache_text : ""));
        if ((c->vtype == SC_V_EMPTY))
            return v_empty();
        return v_num(c->num);
    }
    if (((c->state == 1) && (c->gen == s->gen)))
        return v_err(SC_VERR_CIRC);
    if ((depth > 64))
        return v_err(SC_VERR_CIRC);

    ScEval *ev = ev_get(s);
    if ((!ev))
        return v_err(SC_VERR_NUM);

    c->gen = s->gen;
    c->state = 1;
    c->err = 0;
    free(c->cache_text);
    c->cache_text = NULL;

    const int save_nodes = ev->nnodes;
    const size_t save_pool = ev->pool_used;
    Parser p;
    p.p = ((c->text ? c->text : ""));
    p.end = ((p.p + strlen(p.p)));
    p.ev = ev;
    p.err = false;
    Ast *root = p_expr((&p));
    p_skip((&p));
    ScValue v;
    if ((((!root) || p.err) || (p.p != p.end))) {
        v = v_err(SC_VERR_NAME);
    } else {
        ev->depth = depth;
        v = eval_ast(ev, root, depth);
    }
    ev->nnodes = save_nodes;
    ev->pool_used = save_pool;

    c->state = 2;
    c->vtype = v.type;
    if ((v.type == SC_V_ERROR)) {
        c->err = v.err;
        c->num = 0.0;
    } else if ((v.type == SC_V_TEXT)) {
        c->cache_text = dupstr(v.text);
        c->num = 0.0;
    } else if ((v.type == SC_V_NUMBER)) {
        c->num = v.num;
    } else {
        c->num = 0.0;
    }
    return v;
}

ScValue sc_cell_value(ScSheet *s, int row, int col) {
    if (((!s) || (!in_sheet(row, col))))
        return v_empty();
    ScCell *c = sc_get(s, row, col);
    if (((!c) || (c->kind == SC_KIND_EMPTY)))
        return v_empty();
    if ((c->kind == SC_KIND_FORMULA))
        return eval_cell(s, c, 0);
    return eval_cell(s, c, 0);
}

ScValue sc_formula_value(ScSheet *s, int row, int col) {
    ScCell *c = sc_get(s, row, col);
    if (((!c) || (c->kind != SC_KIND_FORMULA)))
        return v_empty();
    return eval_cell(s, c, 0);
}

void sc_recalc(ScSheet *s) {
    if ((!s))
        return;
    s->gen++;
    if ((s->gen == 0)) {
        s->gen = 1;
        for (uint32_t i = 0; (i < s->cap); (i++)) {
            ScSlot *sl = (&s->slots[i]);
            if (((sl->cell && (sl->key != 0)) && (sl->key != 0xffffffffu)))
                sl->cell->gen = 0;
        }
    }
}

void sc_recalc_all(ScSheet *s) {
    if ((!s))
        return;
    sc_recalc(s);
    for (uint32_t i = 0; (i < s->cap); (i++)) {
        const ScSlot *sl = (&s->slots[i]);
        if ((((sl->key == 0) || (sl->key == 0xffffffffu)) || (!sl->cell)))
            continue;
        if ((sl->cell->kind == SC_KIND_FORMULA))
            (void)sc_cell_value(s, (int)((sl->key - 1u) >> 8),
                                (int)((sl->key - 1u) & 0xffu));
    }
}

void sc_cell_display(ScSheet *s, int row, int col, int width, char *out,
                     size_t n) {
    if (((!out) || (!n)))
        return;
    ScValue v = sc_cell_value(s, row, col);
    if ((v.type == SC_V_TEXT)) {
        snprintf(out, n, "%s", v.text);
        return;
    }
    sc_format_value((&v), width, out, n);
}

/* ---------------------------------------------------------------- formula copy */

int sc_formula_shift(const char *formula, int dr, int dc, char *out, size_t n) {
    if ((((!formula) || (!out)) || (!n)))
        return SC_ERR_RANGE;
    const char *p = formula;
    size_t o = 0;
    bool in_str = false;
    while ((*p)) {
        if (in_str) {
            if (((o + 1u) >= n))
                return SC_ERR_RANGE;
            out[(o++)] = (*p);
            if (((*p) == '"')) {
                if ((p[1] == '"')) {
                    if (((o + 1u) >= n))
                        return SC_ERR_RANGE;
                    out[(o++)] = (*(++p));
                } else
                    in_str = false;
            }
            p++;
            continue;
        }
        if (((*p) == '"')) {
            in_str = true;
            if (((o + 1u) >= n))
                return SC_ERR_RANGE;
            out[(o++)] = (*(p++));
            continue;
        }
        if (((((*p) == '$') || (((*p) >= 'A') && ((*p) <= 'Z'))) ||
             (((*p) >= 'a') && ((*p) <= 'z')))) {
            size_t used = 0;
            int row, col;
            if (sc_parse_ref(p, strlen(p), (&row), (&col), (&used))) {
                int nrow = row, ncol = col;
                bool abs_c = false, abs_r = false;
                size_t k = 0;
                if ((p[k] == '$')) {
                    abs_c = true;
                    k++;
                }
                while ((((p[k] >= 'A') && (p[k] <= 'Z')) ||
                        ((p[k] >= 'a') && (p[k] <= 'z'))))
                    k++;
                if ((p[k] == '$')) {
                    abs_r = true;
                    k++;
                }
                (void)k;
                if ((!abs_r))
                    nrow += dr;
                if ((!abs_c))
                    ncol += dc;
                if (((((nrow < 0) || (nrow >= SC_MAX_ROWS)) || (ncol < 0)) ||
                     (ncol >= SC_MAX_COLS))) {
                    const char *bad = "#REF!";
                    for (const char *q = bad; (*q); (q++)) {
                        if (((o + 1u) >= n))
                            return SC_ERR_RANGE;
                        out[(o++)] = (*q);
                    }
                } else {
                    char rb[8];
                    sc_col_name(ncol, rb, sizeof rb);
                    if (((o + 1u) >= n))
                        return SC_ERR_RANGE;
                    if (abs_c)
                        out[(o++)] = '$';
                    for (const char *q = rb; (*q); (q++)) {
                        if (((o + 1u) >= n))
                            return SC_ERR_RANGE;
                        out[(o++)] = (*q);
                    }
                    if (abs_r) {
                        if (((o + 1u) >= n))
                            return SC_ERR_RANGE;
                        out[(o++)] = '$';
                    }
                    char nb[16];
                    snprintf(nb, sizeof nb, "%d", (nrow + 1));
                    for (const char *q = nb; (*q); (q++)) {
                        if (((o + 1u) >= n))
                            return SC_ERR_RANGE;
                        out[(o++)] = (*q);
                    }
                }
                p += used;
                continue;
            }
        }
        /* copy one UTF-8 byte */
        if (((o + 1u) >= n))
            return SC_ERR_RANGE;
        out[(o++)] = (*(p++));
    }
    out[o] = 0;
    return SC_OK;
}

/* ---------------------------------------------------------------- clipboard */

int sc_clip_copy(const ScSheet *s, int r0, int c0, int r1, int c1,
                 ScClipboard *cb) {
    if (((!s) || (!cb)))
        return SC_ERR_RANGE;
    memset(cb, 0, sizeof *cb);
    if ((r0 > r1)) {
        int t = r0;
        r0 = r1;
        r1 = t;
    }
    if ((c0 > c1)) {
        int t = c0;
        c0 = c1;
        c1 = t;
    }
    if (((!in_sheet(r0, c0)) || (!in_sheet(r1, c1))))
        return SC_ERR_RANGE;
    const int rows = (((r1 - r0) + 1)), cols = (((c1 - c0) + 1));
    if ((((long long)rows * cols) > 8192))
        return SC_ERR_RANGE;
    cb->rows = rows;
    cb->cols = cols;
    cb->kind = (uint8_t *)calloc(((size_t)rows * (size_t)cols), 1);
    cb->input = (char **)calloc(((size_t)rows * (size_t)cols), sizeof(char *));
    if (((!cb->kind) || (!cb->input))) {
        sc_clip_free(cb);
        return SC_ERR_NOMEM;
    }
    for (int r = 0; (r < rows); (r++)) {
        for (int c = 0; (c < cols); (c++)) {
            const ScCell *cell = sc_get(s, (r0 + r), (c0 + c));
            const size_t i = ((((size_t)r * (size_t)cols) + (size_t)c));
            if (((!cell) || (cell->kind == SC_KIND_EMPTY)))
                continue;
            char tmp[SC_MAX_FORMULA + 4];
            sc_cell_input(cell, tmp, sizeof tmp);
            cb->kind[i] = cell->kind;
            cb->input[i] = dupstr(tmp);
            if ((!cb->input[i])) {
                sc_clip_free(cb);
                return SC_ERR_NOMEM;
            }
        }
    }
    return SC_OK;
}

int sc_clip_paste(ScSheet *s, const ScClipboard *cb, int row, int col) {
    if (((((!s) || (!cb)) || (!cb->kind)) || (!cb->input)))
        return SC_ERR_RANGE;
    for (int r = 0; (r < cb->rows); (r++)) {
        for (int c = 0; (c < cb->cols); (c++)) {
            const int dr = ((row + r)), dc = ((col + c));
            if ((!in_sheet(dr, dc)))
                continue;
            const size_t i = ((((size_t)r * (size_t)cb->cols) + (size_t)c));
            switch (cb->kind[i]) {
            case SC_KIND_EMPTY:
                sc_clear_cell(s, dr, dc);
                break;
            case SC_KIND_NUMBER: {
                double v = 0;
                if (cb->input[i])
                    (void)parse_number_full(cb->input[i], (&v));
                sc_set_number(s, dr, dc, v);
                break;
            }
            case SC_KIND_TEXT:
                sc_set_text(s, dr, dc, (cb->input[i] ? cb->input[i] : ""));
                break;
            case SC_KIND_FORMULA: {
                char shifted[SC_MAX_FORMULA + 1];
                int e =
                    sc_formula_shift((cb->input[i] ? (cb->input[i] + 1) : ""),
                                     r, c, shifted, sizeof shifted);
                if ((e == SC_OK))
                    sc_set_formula(s, dr, dc, shifted);
                break;
            }
            }
        }
    }
    return SC_OK;
}

void sc_clip_free(ScClipboard *cb) {
    if ((!cb))
        return;
    if (cb->input) {
        for (int i = 0; (i < (cb->rows * cb->cols)); (i++))
            free(cb->input[i]);
        free(cb->input);
    }
    free(cb->kind);
    memset(cb, 0, sizeof *cb);
}
