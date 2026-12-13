/* SGCALC — Lotus-1-2-3 style spreadsheet for sgnano (SGX, screen mode 3).
 *
 * The grid is composed on the 80x30 text plane.  Charts are drawn in the
 * 640x480 CLUT8 frame buffer; text cells are used as transparent labels.
 * Lowres planes are explicitly disabled and never used.
 */
#include "app.h"
#include "graph.h"
#include "screen.h"
#include "version.h"
#include "appmacro.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

App app;
extern uint32_t sgx_heap_bytes;

static uint32_t A_BASE(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(0)));
}
static uint32_t A_DIM(void) {
    return ((SGX_T_FG(7) | SGX_T_BG(0)));
}
static uint32_t A_ACCENT(void) {
    return ((SGX_T_FG(14) | SGX_T_BG(0)));
}
static uint32_t A_ERROR(void) {
    return ((SGX_T_FG(10) | SGX_T_BG(0)));
}
static uint32_t A_MENU(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(13)));
}
static uint32_t A_MENU_ACTIVE(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(15)));
}
static uint32_t A_MENUBAR(void) {
    return ((SGX_T_FG(1) | SGX_T_BG(14)));
} /* 1-2-3 の頭の帯: 黄地に青（2026-11-19） */
static uint32_t A_MENUBAR_ACTIVE(void) {
    return ((SGX_T_FG(14) | SGX_T_BG(1)));
} /* 選んでいる項目は反転 */
static uint32_t A_HEAD(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(13)));
}
static uint32_t A_HEAD_CUR(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(1)));
}
static uint32_t A_GUTTER(void) {
    return ((SGX_T_FG(13) | SGX_T_BG(0)));
}
static uint32_t A_GUTTER_CUR(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(13)));
}
static uint32_t A_GRID(void) {
    return ((SGX_T_FG(5) | SGX_T_BG(0)));
}
static uint32_t cell_attr(uint8_t fg, uint8_t bg) {
    return ((SGX_T_FG((fg & 15u)) | SGX_T_BG((bg & 15u))));
}
static uint32_t A_SEL(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(15)));
}
static uint32_t A_SEL_RANGE(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(1)));
}
static uint32_t A_STATUS(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(1)));
}
static uint32_t A_FKEY(void) {
    return (((SGX_T_FG(0) | SGX_T_BG(14)) | SGX_T_UNDER));
}
static uint32_t A_BAR(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(1)));
}
static uint32_t A_MOD(void) {
    return ((SGX_T_FG(14) | SGX_T_BG(1)));
}
static uint32_t A_CURSOR(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(1)));
}

#define NMENU 6
static const char *const MENU_TITLE[NMENU] = {"File",  "Edit",  "Graph",
                                              "Sheet", "Macro", "Help"};

static void app_handle_key(int k);
static void app_do_action(int action);
static int graph_cell_parse(const char *s, GraphKind *kind, int *r0, int *c0,
                            int *r1, int *c1);
static bool graph_cell_kind_desc(GraphKind kind, const char **label,
                                 const char **desc);
static bool graph_cell_at_cursor(void);
static void edit_text_for_cell(const ScCell *c, char *out, size_t n);

#define KEY_F1 SGX_KEY_F(1)
#define KEY_F2 SGX_KEY_F(2)
#define KEY_F5 SGX_KEY_F(5)
#define KEY_F7 SGX_KEY_F(7)
#define KEY_F9 SGX_KEY_F(9)
#define KEY_F10 SGX_KEY_F(10)

/* ---------------------------------------------------------------- basics */

const char *app_tr(const char *s) {
    if ((!s))
        return "";
    return (((app.api && app.api->translate) ? app.api->translate(s) : s));
}

/* Translate one line of a multi-line message.  The locale table's keys for
 * the SGCALC help/About bodies include the trailing newline, while the
 * screen draws one line at a time, so try the line with "\n" first and then
 * without it.  The result is copied into buf (translate's buffer is reused). */
static const char *tr_line(const char *line, char *buf, size_t n) {
    char key[192];
    snprintf(key, sizeof key, "%s\n", line);
    const char *tr = app_tr(key);
    if ((strcmp(tr, key) != 0)) {
        snprintf(buf, n, "%s", tr);
        return buf;
    }
    tr = app_tr(line);
    snprintf(buf, n, "%s", tr);
    return buf;
}

void app_status(const char *fmt, ...) {
    /* Translate the format first: a finished line such as "Saved BOOK1.ods" never matches the firmware's
     * table, but "Saved %s" does.  The translation keeps the same % conversions (the locale tools check it).
     * The returned text lives until the next translate, so copy it. */
    char f[192];
    snprintf(f, sizeof f, "%s", app_tr(fmt));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(app.status, sizeof app.status, f, ap);
    va_end(ap);
}

static const char *base_name(const char *path) {
    if (((!path) || (!(*path))))
        return app_tr("Untitled");
    const char *slash = strrchr(path, '/');
    return ((slash ? (slash + 1) : path));
}

static int clampi(int v, int lo, int hi) {
    return (((v < lo) ? lo : ((v > hi) ? hi : v)));
}

static void sel_rect(int *r0, int *c0, int *r1, int *c1) {
    *r0 = (((app.anchor_row < app.row) ? app.anchor_row : app.row));
    *r1 = (((app.anchor_row > app.row) ? app.anchor_row : app.row));
    *c0 = (((app.anchor_col < app.col) ? app.anchor_col : app.col));
    *c1 = (((app.anchor_col > app.col) ? app.anchor_col : app.col));
}

static void goto_cell(int row, int col, bool extend) {
    app.row = clampi(row, 0, (SC_MAX_ROWS - 1));
    app.col = clampi(col, 0, (SC_MAX_COLS - 1));
    if ((!extend)) {
        app.anchor_row = app.row;
        app.anchor_col = app.col;
    }
    app_ensure_visible();
}

static void selection_name(char *out, size_t n) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    char a[8], b[8];
    sc_col_name(c0, a, sizeof a);
    sc_col_name(c1, b, sizeof b);
    if (((r0 == r1) && (c0 == c1)))
        snprintf(out, n, "%s%d", a, (r0 + 1));
    else
        snprintf(out, n, "%s%d:%s%d", a, (r0 + 1), b, (r1 + 1));
}

static void put_right(int x, int y, int w, const char *s, uint32_t attr) {
    scr_fill(x, y, w, ' ', attr);
    if ((!s))
        return;
    int n = (int)strlen(s);
    if ((n > w)) {
        s += ((n - w));
        n = w;
    }
    if ((n > 0))
        scr_puts_raw_limited(((x + w) - n), y, s, n, attr);
}

/* ---------------------------------------------------------------- layout */

void app_layout(void) {
    app.nvc = 0;
    int x = APP_GUTTER;
    for (int c = app.left_col; ((c < SC_MAX_COLS) && (app.nvc < 16)); (c++)) {
        int w = ((app.sheet.width[c] ? app.sheet.width[c] : SC_DEFAULT_WIDTH));
        if ((((x + w) + 1) > SCR_W))
            break;
        app.vc[app.nvc] = c;
        app.vx[app.nvc] = x;
        app.vw[app.nvc] = w;
        app.nvc++;
        x += ((w + 1));
    }

    app.nvr = 0;
    int y = APP_ROW0;
    for (int r = app.top_row;
         ((r < SC_MAX_ROWS) && (app.nvr < APP_MAX_VISIBLE_ROWS)); (r++)) {
        int h = sc_get_row_height((&app.sheet), r);
        if ((h < SC_MIN_HEIGHT))
            h = SC_MIN_HEIGHT;
        if ((h > SC_MAX_HEIGHT))
            h = SC_MAX_HEIGHT;
        if (((y + h) > APP_FKEY_ROW1))
            break; /* rows 27-29 are the f-key bar and status */
        app.vr[app.nvr] = r;
        app.vy[app.nvr] = y;
        app.vh[app.nvr] = h;
        app.nvr++;
        y += h;
    }
}

void app_ensure_visible(void) {
    if ((app.row < app.top_row))
        app.top_row = app.row;
    if ((app.top_row < 0))
        app.top_row = 0;
    if ((app.top_row >= SC_MAX_ROWS))
        app.top_row = ((SC_MAX_ROWS - 1));

    if ((app.col < app.left_col))
        app.left_col = app.col;
    for (int guard = 0; (guard < SC_MAX_COLS); (guard++)) {
        app_layout();
        bool vis = false;
        for (int i = 0; (i < app.nvc); (i++))
            if ((app.vc[i] == app.col))
                vis = true;
        if (vis)
            break;
        app.left_col++;
        if ((app.left_col > app.col))
            app.left_col = app.col;
    }
    if ((app.left_col < 0))
        app.left_col = 0;

    for (int guard = 0; (guard < SC_MAX_ROWS); (guard++)) {
        app_layout();
        bool vis = false;
        for (int i = 0; (i < app.nvr); (i++))
            if ((app.vr[i] == app.row))
                vis = true;
        if (vis)
            break;
        app.top_row++;
        if ((app.top_row > app.row))
            app.top_row = app.row;
        if ((app.top_row >= SC_MAX_ROWS))
            app.top_row = ((SC_MAX_ROWS - 1));
    }
    app_layout();
}

/* ---------------------------------------------------------------- draw */

/* The width of a string on the screen (full-width characters take 2 columns) */
static int str_width(const char *s) {
    int w = 0;
    for (const char *p = s; (p && (*p));) {
        uint32_t cp;
        scr_utf8_next((&p), (&cp));
        if (((cp < 0x20u) || (cp == 0x7fu)))
            cp = ' ';
        w += scr_char_width(cp);
    }
    return w;
}

static int menu_title_width(int i) {
    char b[64];
    snprintf(
        b, sizeof b, "%d %s", (i + 1),
        app_tr(MENU_TITLE
                   [i])); /* the table has "File", not "1 File" (2026-11-21) */
    const char *tr = b;
    int w = 0;
    for (const char *p = tr; (p && (*p));) {
        uint32_t cp;
        scr_utf8_next((&p), (&cp));
        if (((cp < 0x20u) || (cp == 0x7fu)))
            cp = ' ';
        w += scr_char_width(cp);
    }
    return w;
}

static void draw_menu_bar(void) {
    scr_fill(0, 0, SCR_W, ' ', A_MENUBAR());
    int x = 2;
    for (int i = 0; (i < NMENU); (i++)) {
        char b[64];
        snprintf(
            b, sizeof b, "%d %s", (i + 1),
            app_tr(
                MENU_TITLE
                    [i])); /* translate the title alone (the table has "File", not "1 File") */
        x += ((scr_puts_raw(x, 0, b, A_MENUBAR()) +
               3)); /* translated titles may be longer */
    }
    char file[64];
    snprintf(file, sizeof file, "%.40s%s",
             base_name((app.path[0] ? app.path : NULL)),
             (app.dirty ? " *" : ""));
    scr_puts_raw_limited(
        x, 0, file, ((SCR_W - x) - 1),
        A_MENUBAR()); /* after the menu titles (6 menus since 2026-11-15) */
}

static void draw_address(void) {
    scr_fill(0, 1, SCR_W, ' ', A_BASE());
    char ac[8];
    sc_col_name(app.col, ac, sizeof ac);
    char addr[24];
    snprintf(addr, sizeof addr, "%s%d", ac, (app.row + 1));
    scr_puts_raw(1, 1, addr, A_ACCENT());
    scr_puts_raw((1 + (int)strlen(addr)), 1, ":", A_ACCENT());

    const ScCell *cell = sc_get((&app.sheet), app.row, app.col);
    const char *type = "EMPTY";
    if (cell) {
        if ((cell->kind == SC_KIND_NUMBER))
            type = "NUMBER";
        else if ((cell->kind == SC_KIND_TEXT))
            type = "TEXT";
        else if ((cell->kind == SC_KIND_FORMULA))
            type = "FORMULA";
    }
    char info[80], ifmt[32], itype[16];
    snprintf(ifmt, sizeof ifmt, "%s", app_tr("  [%s]   %s"));
    snprintf(itype, sizeof itype, "%s", app_tr(type));
    snprintf(info, sizeof info, ifmt, itype, app.sheet.name);
    scr_puts_raw(12, 1, info, A_DIM());
    if ((cell && (cell->kind == SC_KIND_FORMULA))) {
        ScValue v = sc_cell_value((&app.sheet), app.row, app.col);
        if ((v.type == SC_V_ERROR))
            scr_puts(40, 1, sc_error_text(v.err), A_ERROR());
    }
    scr_puts((SCR_W - 6), 1, (app.editing ? "EDIT  " : "READY "), A_ACCENT());
}

/* Width in cells of the UTF-8 bytes [a, b) of the edit buffer (full width = 2). */
static int edit_cells(int a, int b) {
    int w = 0;
    const char *p = ((app.edit + a)), *end = ((app.edit + b));
    while (((p < end) && (*p))) {
        uint32_t cp;
        scr_utf8_next((&p), (&cp));
        w += scr_char_width(cp);
    }
    return w;
}
static int utf8_prev(int pos) {
    while (
        ((pos > 0) && (((unsigned char)app.edit[(--pos)] & 0xC0u) == 0x80u))) {
    }
    return pos;
}
static int utf8_next_pos(int pos) {
    if ((pos < app.edit_len)) {
        pos++;
        while (((pos < app.edit_len) &&
                (((unsigned char)app.edit[pos] & 0xC0u) == 0x80u)))
            pos++;
    }
    return pos;
}

static int ime_col =
    2; /* where the IME's text goes on the edit line (the cursor) */

static void draw_edit_line(void) {
    scr_fill(0, 2, SCR_W, ' ', A_BASE());
    scr_puts(0, 2, ">", A_ACCENT());
    ime_col = 2;
    if (app.editing) {
        const int avail =
            (((SCR_W - 2) - (app.api->ime_composing()
                                 ? 12
                                 : 0))); /* keep room for the IME's text */
        if ((app.edit_pos < app.edit_scroll))
            app.edit_scroll = app.edit_pos;
        while (((app.edit_scroll < app.edit_pos) &&
                (edit_cells(app.edit_scroll, app.edit_pos) >= avail)))
            app.edit_scroll = utf8_next_pos(app.edit_scroll);
        if ((app.edit_scroll < 0))
            app.edit_scroll = 0;
        if ((app.edit_scroll > app.edit_len))
            app.edit_scroll = app.edit_len;
        scr_puts_raw_limited(2, 2, (app.edit + app.edit_scroll), (SCR_W - 2),
                             A_BASE());
        const int cx = ((2 + edit_cells(app.edit_scroll, app.edit_pos)));
        ime_col = cx;
        if ((((cx >= 2) && (cx < SCR_W)) && (!app.api->ime_composing()))) {
            uint32_t c = ' ';
            if ((app.edit_pos < app.edit_len)) {
                const char *q = ((app.edit + app.edit_pos));
                scr_utf8_next((&q), (&c));
            }
            scr_put(cx, 2, c, A_CURSOR());
        }
    } else {
        char b[SC_MAX_FORMULA + 8];
        const ScCell *c = sc_get((&app.sheet), app.row, app.col);
        edit_text_for_cell(c, b, sizeof b);
        if (b[0])
            scr_puts_raw_limited(2, 2, b, (SCR_W - 2), A_BASE());
        else
            scr_puts(2, 2, "Type to enter, F2 to edit, F1 for help", A_DIM());
    }
}

static void draw_header(void) {
    scr_fill(0, 3, SCR_W, ' ', A_HEAD());
    scr_puts_limited(0, 3, "    ", APP_GUTTER, A_HEAD());
    scr_put((APP_GUTTER - 1), 3, ' ', (A_HEAD() | SGX_T_RIGHT_LINE));
    for (int i = 0; (i < app.nvc); (i++)) {
        const int c = app.vc[i];
        char name[8];
        sc_col_name(c, name, sizeof name);
        const uint32_t at =
            ((((c == app.col) ? A_HEAD_CUR() : A_HEAD()) | SGX_T_UNDER));
        scr_fill(app.vx[i], 3, app.vw[i], ' ', at);
        scr_puts_raw_limited((app.vx[i] + 1), 3, name, (app.vw[i] - 1), at);
        scr_fill((app.vx[i] + app.vw[i]), 3, 1, ' ',
                 ((A_GRID() | SGX_T_LEFT_LINE) | SGX_T_UNDER));
    }
}

/* Take one display line from s.  Newlines are consumed; width is in text
 * cells.  Returns the next position. */
static const char *wrap_line(const char *s, int width, char *out, size_t n,
                             int *used) {
    if ((!s)) {
        if (n)
            out[0] = 0;
        if (used)
            *used = 0;
        return s;
    }
    if ((width < 1))
        width = 1;
    const char *start = s;
    const char *p = s;
    int col = 0;
    while ((*p)) {
        const char *q = p;
        uint32_t cp = 0;
        scr_utf8_next((&q), (&cp));
        if ((cp == '\r')) {
            p = q;
            continue;
        }
        if ((cp == '\n')) {
            p = q;
            break;
        }
        const int cw = scr_char_width(cp);
        if (((col > 0) && ((col + cw) > width)))
            break;
        p = q;
        col += cw;
        if ((col >= width))
            break;
    }
    size_t len = (size_t)(p - start);
    if ((len >= n))
        len = ((n ? (n - 1u) : 0));
    memcpy(out, start, len);
    out[len] = 0;
    if (used)
        *used = col;
    return p;
}

static void draw_grid(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    for (int i = 0; (i < app.nvr); (i++)) {
        const int r = app.vr[i];
        const int y0 = app.vy[i];
        const int h = app.vh[i];
        const uint32_t gat = ((((r == app.row) ? A_GUTTER_CUR() : A_GUTTER()) |
                               SGX_T_RIGHT_LINE));
        for (int yy = y0; (yy < (y0 + h)); (yy++))
            scr_fill(0, yy, APP_GUTTER, ' ',
                     (gat | ((yy == ((y0 + h) - 1)) ? SGX_T_UNDER : 0u)));
        char rb[32];
        snprintf(rb, sizeof rb, "%4d ", (r + 1));
        const int rline = ((y0 + (h / 2)));
        scr_puts_raw(0, rline, rb,
                     (gat | ((rline == ((y0 + h) - 1)) ? SGX_T_UNDER : 0u)));

        for (int k = 0; (k < app.nvc); (k++)) {
            const int c = app.vc[k];
            const int x = app.vx[k], w = app.vw[k];
            const bool in_sel =
                (((((r >= r0) && (r <= r1)) && (c >= c0)) && (c <= c1)));
            const bool is_cur = (((r == app.row) && (c == app.col)));
            uint8_t fg, bg;
            sc_get_style((&app.sheet), r, c, (&fg), (&bg));
            uint32_t base = cell_attr(fg, bg);
            if (is_cur)
                base = A_SEL();
            else if (in_sel)
                base = A_SEL_RANGE();
            ScValue v = sc_cell_value((&app.sheet), r, c);
            const ScCell *cc = sc_get((&app.sheet), r, c);
            if ((((v.type == SC_V_ERROR) && (!in_sel)) &&
                 (!(cc && cc->has_style))))
                base = A_ERROR();

            char b[SC_MAX_TEXT + 1];
            b[0] = 0;
            bool right = false;
            if ((v.type == SC_V_NUMBER)) {
                sc_format_number(v.num, w, b, sizeof b);
                right = true;
            } else if ((v.type == SC_V_TEXT))
                snprintf(b, sizeof b, "%s", v.text);
            else if ((v.type == SC_V_ERROR))
                snprintf(b, sizeof b, "%s", sc_error_text(v.err));

            for (int yy = 0; (yy < h); (yy++)) {
                const uint32_t at =
                    ((base | ((yy == (h - 1)) ? SGX_T_UNDER : 0u)));
                scr_fill(x, (y0 + yy), w, ' ', at);
                scr_fill((x + w), (y0 + yy), 1, ' ',
                         ((A_GRID() | SGX_T_LEFT_LINE) |
                          ((yy == (h - 1)) ? SGX_T_UNDER : 0u)));
            }

            if (b[0]) {
                if (((v.type == SC_V_TEXT) && (h > 1))) {
                    const char *p = b;
                    for (int line = 0; ((line < h) && (*p)); (line++)) {
                        char lb[SC_MAX_TEXT + 1];
                        int used = 0;
                        p = wrap_line(p, w, lb, sizeof lb, (&used));
                        if (lb[0])
                            scr_puts_raw_limited(
                                x, (y0 + line), lb, w,
                                (base |
                                 ((line == (h - 1)) ? SGX_T_UNDER : 0u)));
                    }
                } else if (right) {
                    const int line = (((h > 1) ? (h / 2) : 0));
                    put_right(x, (y0 + line), w, b,
                              (base | ((line == (h - 1)) ? SGX_T_UNDER : 0u)));
                } else {
                    const int line =
                        ((((h > 1) && (v.type != SC_V_TEXT)) ? (h / 2) : 0));
                    scr_puts_raw_limited(
                        x, (y0 + line), b, w,
                        (base | ((line == (h - 1)) ? SGX_T_UNDER : 0u)));
                }
            }
        }
    }
}

/* Function-key labels, in the same layout as the filer: F1-F4 on the left,
 * F9-F12 on the right, F5-F8 in the middle, and [SHIFT]/[CTRL]/[ALT] at
 * the left of the second line.  Rows are indexed by the modifier bits
 * (1 = Shift, 2 = Ctrl, 4 = Alt).
 * The labels are the English keys of the language files (8 cells at most;
 * the Japanese is in resources/locale/ja.txt).  They were Japanese literals
 * until 2026-11-21, so every other language showed them in Japanese. */
static const char *const FKEY_LABEL[8][12] = {
    {"1 Help", "2 Edit", "3 Copy", "4 Paste", "5 Goto", "6 Colour", "7 Fit",
     "8 Backgr", "9 Recalc", "10 Graph", "11 Save", "12 Menu"},
    {"1 About", "2 Height", "3 Width", "4 SelAll", "", "", "", "", "",
     "10 Range", "11 Name", ""},
    {"1 New", "2 Open", "3 Save", "4 SaveAs", "5 CSV", "6 ODS", "", "", "", "",
     "", ""},
    {"", "", "", "", "", "", "", "", "", "", "", ""},
    {"", "", "", "", "", "", "", "", "", "", "", "12 Quit"},
    {"", "", "", "", "", "", "", "", "", "", "", ""},
    {"", "", "", "", "", "", "", "", "", "", "", ""},
    {"", "", "", "", "", "", "", "", "", "", "", ""},
};

static void fkey_cell(int x, int y, const char *label) {
    scr_fill(x, y, 8, ' ', A_FKEY());
    if ((label && (*label)))
        scr_puts_limited(x, y, label, 8, A_FKEY());
}

static void draw_fkeys(void) {
    for (int y = APP_FKEY_ROW1; (y <= APP_FKEY_ROW2); (y++))
        scr_fill(0, y, SCR_W, ' ', A_BAR());
    const unsigned mods = ((((app.api->key_down(SGX_KEY_SHIFT) ? 1u : 0u) |
                             (app.api->key_down(SGX_KEY_CTRL) ? 2u : 0u)) |
                            (app.api->key_down(SGX_KEY_ALT) ? 4u : 0u)));
    const char *const *l = FKEY_LABEL[(mods & 7u)];
    for (int i = 0; (i < 4); (i++))
        fkey_cell((i * 9), APP_FKEY_ROW1, l[i]);
    for (int i = 0; (i < 4); (i++))
        fkey_cell(((SCR_W - 8) - ((3 - i) * 9)), APP_FKEY_ROW1, l[(8 + i)]);
    const int x5 = (((SCR_W - ((((8 * 4) + 1) + 2) + 1)) / 2));
    fkey_cell(x5, APP_FKEY_ROW2, l[4]);
    fkey_cell((x5 + 9), APP_FKEY_ROW2, l[5]);
    fkey_cell((x5 + 19), APP_FKEY_ROW2, l[6]);
    fkey_cell((x5 + 28), APP_FKEY_ROW2, l[7]);
    int x = 0;
    if ((mods & 1u)) {
        scr_puts(x, APP_FKEY_ROW2, "[SHIFT]", A_MOD());
        x += 7;
    }
    if ((mods & 2u)) {
        scr_puts(x, APP_FKEY_ROW2, "[CTRL]", A_MOD());
        x += 6;
    }
    if ((mods & 4u))
        scr_puts(x, APP_FKEY_ROW2, "[ALT]", A_MOD());
}

static void draw_status(void) {
    scr_fill(0, APP_STATUS_ROW, SCR_W, ' ', A_STATUS());
    const char *msg = ((app.status[0] ? app.status : "Ready"));

    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    double sum = 0;
    long n = 0, seen = 0;
    bool has = false;
    for (int r = r0; ((r <= r1) && (seen < 4096)); (r++))
        for (int c = c0; ((c <= c1) && (seen < 4096)); (c++), (seen++)) {
            ScValue v = sc_cell_value((&app.sheet), r, c);
            if ((v.type == SC_V_NUMBER)) {
                sum += v.num;
                n++;
                has = true;
            }
        }
    char sel[96], range[64];
    selection_name(range, sizeof range);
    if (has)
        snprintf(sel, sizeof sel, "%s Sum %.7g N %ld%s", range, sum, n,
                 ((seen >= 4096) ? " +" : ""));
    else
        snprintf(sel, sizeof sel, "%s", range);
    int sx = (((SCR_W - 1) - (int)strlen(sel)));
    if ((sx < 32))
        sx = 32;
    scr_puts_raw_limited(sx, APP_STATUS_ROW, sel, (SCR_W - sx), A_STATUS());
    /* the message gets the room up to the selection info (macro errors are long); the IME state sits
     * just left of the selection info (2026-11-16: the message was cut at 30 columns and the IME mark
     * overlapped it) */
    int mx = ((sx - 1));
    if (app.api->ime_on()) {
        char b[24];
        snprintf(b, sizeof b, "[%s]", app.api->ime_state());
        int w = 0;
        for (const char *q = b; (*q);) {
            uint32_t cp;
            scr_utf8_next((&q), (&cp));
            w += scr_char_width(cp);
        }
        mx = (((sx - 1) - w));
        scr_puts(mx, APP_STATUS_ROW, b, A_MOD());
        mx--;
    }
    if ((mx > 1))
        scr_puts_raw_limited(1, APP_STATUS_ROW, msg, (mx - 1), A_STATUS());
}

void app_draw_all(void) {
    app_ensure_visible();
    scr_begin(A_BASE());
    draw_menu_bar();
    draw_address();
    draw_edit_line();
    draw_header();
    draw_grid();
    draw_fkeys();
    draw_status();
    /* Tell screen.c where the cursor is so it is drawn before the old
     * cell is cleared (flicker, 2026-12-01). */
    int px = -1, py = -1;
    for (int i = 0; (i < app.nvc); (i++))
        if ((app.vc[i] == app.col))
            px = app.vx[i];
    for (int i = 0; (i < app.nvr); (i++))
        if ((app.vr[i] == app.row))
            py = app.vy[i];
    scr_set_priority(px, py);
    scr_flush();
    /* The IME's text and its candidate box are written by the firmware straight into the terminal
     * copy, so the next flush has to send every cell again (2026-11-15). */
    static bool ime_drew;
    if ((app.editing && app.api->ime_composing())) {
        app.api->ime_draw((unsigned)ime_col, 2, (unsigned)(SCR_W - ime_col),
                          ((SGX_T_FG(15) | SGX_T_BG(0)) | SGX_T_UNDER));
        ime_drew = true;
        scr_invalidate();
    } else if (ime_drew) {
        ime_drew = false;
    }
}

/* ---------------------------------------------------------------- messages */

static void draw_message(const char *title, const char *msg, const char *foot) {
    scr_begin(A_BASE());
    scr_fill(0, 0, SCR_W, ' ', A_MENU());
    scr_puts(2, 0, (title ? title : "SGCALC"), A_MENU());
    int y = 3;
    const char *p = ((msg ? msg : ""));
    while (((*p) && (y < 26))) {
        const char *nl = strchr(p, '\n');
        const size_t len = ((nl ? (size_t)(nl - p) : strlen(p)));
        char raw[192], out[192];
        size_t n = (((len < (sizeof raw - 1u)) ? len : (sizeof raw - 1u)));
        memcpy(raw, p, n);
        raw[n] = 0;
        tr_line(raw, out, sizeof out);
        scr_puts_raw_limited(2, y, out, 74, A_BASE());
        y++;
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    scr_fill(0, 29, SCR_W, ' ', A_STATUS());
    scr_puts(2, 29, (foot ? foot : "Press any key"), A_STATUS());
    scr_flush();
}

void app_alert(const char *title, const char *fmt, ...) {
    char b[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, app_tr(fmt), ap);
    va_end(ap);
    draw_message(title, b, "Press any key");
    while ((!app.api->stop_requested())) {
        const int k = app.api->key(true);
        if ((k >= 0))
            break;
    }
}

int app_confirm3(const char *title, const char *fmt, ...) {
    char b[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, app_tr(fmt), ap);
    va_end(ap);
    draw_message(title, b, "Y = yes    N = no    Esc = cancel");
    for (;;) {
        const int k0 = app.api->key(true);
        if ((k0 < 0))
            continue;
        if (app.api->stop_requested())
            return -1;
        const int k = ((k0 & 0xffff));
        if ((k == SGX_KEY_ESC))
            return -1;
        if ((((k == 'y') || (k == 'Y')) || (k == SGX_KEY_ENTER)))
            return 1;
        if (((k == 'n') || (k == 'N')))
            return 0;
    }
}

bool app_confirm(const char *title, const char *fmt, ...) {
    char b[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, app_tr(fmt), ap);
    va_end(ap);
    return ((app_confirm3(title, "%s", b) == 1));
}

bool app_prompt(const char *title, const char *label, char *buf, size_t n) {
    char tmp[SC_MAX_FORMULA + 1];
    snprintf(tmp, sizeof tmp, "%s", (buf ? buf : ""));
    bool fresh = true;
    for (;;) {
        scr_begin(A_BASE());
        scr_fill(0, 0, SCR_W, ' ', A_MENU());
        scr_puts(2, 0, title, A_MENU());
        scr_puts(3, 3, label, A_ACCENT());
        scr_fill(2, 5, (SCR_W - 4), ' ', A_SEL());
        scr_puts_raw_limited(4, 5, tmp, (SCR_W - 8), A_SEL());
        const int cx = ((4 + (int)strlen(tmp)));
        if ((cx < (SCR_W - 2)))
            scr_put(cx, 5, ' ', A_CURSOR());
        scr_fill(0, 29, SCR_W, ' ', A_STATUS());
        scr_puts(2, 29, "Enter = OK    Esc = cancel    Ctrl-U = clear",
                 A_STATUS());
        scr_flush();
        const int k0 = app.api->key(true);
        if ((k0 < 0))
            continue;
        if (app.api->stop_requested())
            return false;
        const int k = ((k0 & 0xffff));
        if ((k == SGX_KEY_ESC))
            return false;
        if ((k == SGX_KEY_ENTER)) {
            snprintf(buf, n, "%s", tmp);
            return true;
        }
        if ((k == 0x15)) {
            tmp[0] = 0;
            fresh = false;
            continue;
        }
        if ((k == SGX_KEY_BS)) {
            size_t z = strlen(tmp);
            if (z)
                tmp[(z - 1)] = 0;
            fresh = false;
            continue;
        }
        if (((k >= 0x20) && (k < 0x7f))) {
            if (fresh) {
                tmp[0] = 0;
                fresh = false;
            }
            size_t z = strlen(tmp);
            if (((z + 1u) < sizeof tmp)) {
                tmp[(z++)] = (char)k;
                tmp[z] = 0;
            }
        }
    }
}

/* ---------------------------------------------------------------- help */

static void show_lines(const char *title, const char *body, const char *foot) {
    scr_begin(A_BASE());
    scr_fill(0, 0, SCR_W, ' ', A_MENU());
    scr_puts(2, 0, title, A_MENU());
    int y = 2;
    const char *p = ((body ? body : ""));
    while (((*p) && (y < 29))) {
        const char *nl = strchr(p, '\n');
        const size_t len = ((nl ? (size_t)(nl - p) : strlen(p)));
        char line[128], out[160];
        size_t n = (((len < (sizeof line - 1u)) ? len : (sizeof line - 1u)));
        memcpy(line, p, n);
        line[n] = 0;
        tr_line(line, out, sizeof out);
        scr_puts_raw_limited(2, y, out, (SCR_W - 3), A_BASE());
        y++;
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    scr_fill(0, 29, SCR_W, ' ', A_STATUS());
    scr_puts(2, 29, (foot ? foot : "Press any key"), A_STATUS());
    scr_flush();
    while ((!app.api->stop_requested())) {
        const int k = app.api->key(true);
        if ((k >= 0))
            break;
    }
}

static void show_help(void) {
    static const char BODY[] =
        "ARROWS      move the cell cursor\n"
        "SHIFT+ARR   extend the selection (for graphs/copy)\n"
        "ENTER       edit the cell; in edit, commit and move down\n"
        "TAB         next cell    SHIFT+TAB  previous cell\n"
        "DELETE      clear the selected cell(s)    ESC  cancel\n"
        "PGUP/PGDN   move one screen    HOME/END  first/last column\n"
        "CTRL+HOME   A1    CTRL+END  last used cell\n"
        "F1 help  F2 edit  F3 copy  F4 paste  F5 goto  F6 colour\n"
        "F7 auto-fit  F8 background  F9 recalc  F10 graph  F11 save  F12 menu\n"
        "SHIFT+F1 about  SHIFT+F2 row height  SHIFT+F3 column width\n"
        "SHIFT+F4 select all  SHIFT+F10 graph range  SHIFT+F11 save as\n"
        "CTRL+F1 new  CTRL+F2 open  CTRL+F3 save  CTRL+F4 save as\n"
        "CTRL+F5 export CSV  CTRL+F6 export ODS  ALT+F12 quit\n"
        "Bottom 2 lines: function keys; [SHIFT]/[CTRL]/[ALT] like the filer\n"
        "CTRL+S save  CTRL+O open  CTRL+N new  CTRL+C/V/X copy/paste/cut\n"
        "CTRL+G goto    /  open the menu (1 File, 2 Edit, ...)\n"
        "Built-in functions: SUM AVERAGE MIN MAX COUNT COUNTA\n"
        "PRODUCT ABS SQRT INT ROUND MOD POWER IF AND OR NOT\n"
        "IFERROR LEN LEFT RIGHT MID UPPER LOWER TRIM CONCATENATE PI\n"
        "Cell refs: A1, $A$1, A1:B10.  Formulas begin with '='.\n"
        "\n"
        "Files: .ods (LibreOffice), .fods (flat XML), .csv\n"
        "ODS/FODS keeps formulas, widths, heights and colours.\n"
        "CSV keeps values and formulas (no colours/heights).\n"
        "\n"
        "Graph: select a range, press F10, and choose Line/Bar/Mixed/Pie.\n"
        "First row/column = labels; charts use the 640x480 CLUT8 FB.";
    show_lines("SGCALC - HELP", BODY, "Press any key to return");
}

static void show_about(void) {
    char b[512], ver[80], abi[40], sh[96];
    snprintf(ver, sizeof ver, app_tr("Version %s"), SGCALC_VERSION);
    snprintf(abi, sizeof abi, app_tr("SGX ABI %u.%u"),
             (unsigned)app.api->abi_major, (unsigned)app.api->abi_minor);
    snprintf(sh, sizeof sh, app_tr("Sheet: %d rows x %d columns"), SC_MAX_ROWS,
             SC_MAX_COLS);
    snprintf(b, sizeof b,
             "SGCALC for sgnano\n"
             "%s\n"
             "A Lotus 1-2-3 style spreadsheet as an SGX program.\n\n"
             "%s\n"
             "Screen mode 3: text + CLUT8 FB (lowres disabled)\n"
             "%s\n"
             "Formats: .ods / .fods (LibreOffice), .csv\n\n"
             "The grid is drawn on the text plane.\n"
             "Charts and the 640x480 background use the FB.\n\n"
             "Press any key to return.",
             ver, abi, sh);
    app_alert("ABOUT SGCALC", "%s", b);
}

/* ---------------------------------------------------------------- menu */

enum {
    MI_NEW = 1,
    MI_OPEN,
    MI_SAVE,
    MI_SAVE_AS,
    MI_EXPORT_CSV,
    MI_EXPORT_ODS,
    MI_QUIT,
    MI_CLEAR,
    MI_COPY,
    MI_PASTE,
    MI_CUT,
    MI_SELECT_ALL,
    MI_TEXT_COLOR,
    MI_BG_COLOR,
    MI_GRAPH_LINE,
    MI_GRAPH_BAR,
    MI_GRAPH_MIXED,
    MI_GRAPH_PIE,
    MI_GRAPH_RANGE,
    MI_GRAPH_AGAIN,
    MI_GRAPH_CELL,
    MI_GOTO,
    MI_WIDTH,
    MI_ROW_HEIGHT,
    MI_AUTOFIT,
    MI_RECALC,
    MI_ERASE,
    MI_KEYS,
    MI_ABOUT,
    MI_EDIT_CELL,
    MI_MACRO_CURRENT,
    MI_MACRO_SELECTION,
    MI_MACRO_ALL,
    MI_MACRO_ERROR,
};

typedef struct {
    const char *label, *desc;
    int action;
} MenuItem;

static const MenuItem M_FILE[] = {
    {"New", "Start a new sheet", MI_NEW},
    {"Open...", "Open an ODS, FODS or CSV file", MI_OPEN},
    {"Save", "Save the current file", MI_SAVE},
    {"Save As...", "Save with a new name or format", MI_SAVE_AS},
    {"Export CSV...", "Write a CSV copy", MI_EXPORT_CSV},
    {"Export ODS...", "Write a LibreOffice copy", MI_EXPORT_ODS},
    {"Quit", "Leave SGCALC", MI_QUIT},
};
static const MenuItem M_EDIT[] = {
    {"Clear", "Clear the selected cells", MI_CLEAR},
    {"Copy", "Copy the selection", MI_COPY},
    {"Paste", "Paste at the cursor", MI_PASTE},
    {"Cut", "Copy and clear the selection", MI_CUT},
    {"Select all", "Select all used cells", MI_SELECT_ALL},
    {"Text color...", "Choose the text colour", MI_TEXT_COLOR},
    {"Background...", "Choose the cell background", MI_BG_COLOR},
};
static const MenuItem M_GRAPH[] = {
    {"Line", "Draw a line graph from the selection", MI_GRAPH_LINE},
    {"Bar", "Draw a bar graph from the selection", MI_GRAPH_BAR},
    {"Mixed", "Bars for the first series, lines for the rest", MI_GRAPH_MIXED},
    {"Pie", "Draw a pie graph from the selection", MI_GRAPH_PIE},
    {"Range...", "Set the graph range explicitly", MI_GRAPH_RANGE},
    {"Draw again", "Redraw the last graph", MI_GRAPH_AGAIN},
};
static const MenuItem M_SHEET[] = {
    {"Goto...", "Jump to a cell (for example C12)", MI_GOTO},
    {"Column width...", "Change the selected columns' width", MI_WIDTH},
    {"Row height...", "Change the selected rows' height", MI_ROW_HEIGHT},
    {"Auto fit", "Fit widths/heights to the contents (F7)", MI_AUTOFIT},
    {"Recalculate", "Re-evaluate all formulas", MI_RECALC},
    {"Erase all", "Clear the whole sheet", MI_ERASE},
};
static const MenuItem M_HELP[] = {
    {"Keys", "Show the key guide", MI_KEYS},
    {"About", "About SGCALC", MI_ABOUT},
};
/* Macro (2026-11-15): cells headed "#!ruby" / "#!python" / "#!basic" are run by the firmware (SGX ABI 5.10). */
static const MenuItem M_MACRO[] = {
    {"Run current",
     "Run the macro at the cursor (#! header cell and the cells below it)",
     MI_MACRO_CURRENT},
    {"Run selection",
     "Run the selected cells as one macro (top-left cell is the #! header)",
     MI_MACRO_SELECTION},
    {"Run all", "Run every macro in the sheet, top-left to bottom-right",
     MI_MACRO_ALL},
    {"Last error", "Show the last macro error", MI_MACRO_ERROR},
};
static const MenuItem *const MENUS[NMENU] = {M_FILE,  M_EDIT,  M_GRAPH,
                                             M_SHEET, M_MACRO, M_HELP};
static const int MENU_N[NMENU] = {7, 7, 6, 6, 4, 2};
static const char *const MENU_TOP_DESC[NMENU] = {
    "File: new, open, save, export, quit",
    "Edit: clear, copy, paste, cut, select all",
    "Graph: line, bar, mixed, pie (draws in the FB)",
    "Sheet: goto, column width, recalculate, erase",
    "Macro: run #!ruby / #!python / #!basic cells",
    "Help: keys and about",
};

/* Drop-down boxes (2026-11-15): the items of a menu are listed vertically in a framed box
 * under the menu title (or next to the cell for the context menu); Up/Down choose.  The frame
 * is drawn with the text plane's line attributes, like the filer's windows. */
static void box_line(int x, int y, int w, const char *label, uint32_t attr,
                     bool top, bool bottom) {
    const uint32_t tb =
        (((top ? SGX_T_OVER : 0u) | (bottom ? SGX_T_UNDER : 0u)));
    scr_fill(x, y, w, ' ', (attr | tb));
    if (label)
        scr_puts_limited((x + 2), y, label, (w - 3), (attr | tb));
    scr_put(x, y, ' ', ((attr | tb) | SGX_T_LEFT_LINE));
    scr_put(((x + w) - 1), y, ' ', ((attr | tb) | SGX_T_RIGHT_LINE));
}

/* Draws n items as a box.  up = false: the box starts at row y and goes down; up = true: the box
 * ends at row y and goes up.  It is moved left / clipped to the rows 1..26 when it does not fit. */
static void draw_dropdown(int x, int y, bool up, const MenuItem *m, int n,
                          int sel) {
    int w = 8;
    for (int i = 0; (i < n); (i++)) {
        const int l = ((str_width(app_tr(m[i].label)) + 4));
        if ((l > w))
            w = l;
    } /* translated width (2026-11-21) */
    if (((x + w) > SCR_W))
        x = ((SCR_W - w));
    if ((x < 0))
        x = 0;
    if (up)
        y = (((y - n) + 1));
    if (((y + n) > APP_FKEY_ROW1))
        y = ((APP_FKEY_ROW1 - n));
    if ((y < 1))
        y = 1;
    for (int i = 0; (i < n); (i++))
        box_line(x, (y + i), w, m[i].label,
                 ((i == sel) ? A_MENU_ACTIVE() : A_MENU()), (i == 0),
                 (i == (n - 1)));
}

static int menu_title_x(int top) {
    int x = 2;
    for (int i = 0; (i < top); (i++))
        x += ((menu_title_width(i) + 3));
    return x;
}

/* The menu bar.  Left/Right (and the left / right GUI keys) move between the menus, Up/Down
 * between the items of the open drop-down, Enter chooses, Esc closes. */
static int app_menu(int top) {
    int item = 0;
    for (;;) {
        if ((top < 0))
            top = 0;
        if ((top > (NMENU - 1)))
            top = ((NMENU - 1));
        if ((item < 0))
            item = 0;
        if ((item >= MENU_N[top]))
            item = ((MENU_N[top] - 1));
        app_draw_all();
        scr_fill(0, 0, SCR_W, ' ', A_MENUBAR());
        for (int i = 0; (i < NMENU); (i++)) {
            char b[64];
            snprintf(b, sizeof b, "%d %s", (i + 1), app_tr(MENU_TITLE[i]));
            scr_puts_raw(menu_title_x(i), 0, b,
                         ((i == top) ? A_MENUBAR_ACTIVE() : A_MENUBAR()));
        }
        const MenuItem *m = MENUS[top];
        draw_dropdown((menu_title_x(top) - 1), 1, false, m, MENU_N[top], item);
        scr_fill(0, 29, SCR_W, ' ', A_STATUS());
        scr_puts_limited(2, 29,
                         (m[item].desc ? m[item].desc : MENU_TOP_DESC[top]),
                         (SCR_W - 4), A_STATUS());
        scr_flush();

        const int k0 = app.api->key(true);
        if ((k0 < 0))
            continue;
        if (app.api->stop_requested())
            return -1;
        const int k = ((k0 & 0xffff));
        if ((k == SGX_KEY_ESC))
            return -1;
        if (((k == SGX_KEY_LEFT) || (k == SGX_KEY_GUI_L))) {
            top = ((((top + NMENU) - 1) % NMENU));
            item = 0;
            continue;
        }
        if (((k == SGX_KEY_RIGHT) || (k == SGX_KEY_GUI_R))) {
            top = (((top + 1) % NMENU));
            item = 0;
            continue;
        }
        if ((k == SGX_KEY_UP)) {
            item = ((((item + MENU_N[top]) - 1) % MENU_N[top]));
            continue;
        }
        if ((k == SGX_KEY_DOWN)) {
            item = (((item + 1) % MENU_N[top]));
            continue;
        }
        if (((k >= '1') && (k < ('1' + NMENU)))) {
            top = ((k - '1'));
            item = 0;
            continue;
        }
        if ((k == SGX_KEY_ENTER))
            return m[item].action;
        if ((k == KEY_F1))
            return MI_KEYS;
    }
}

/* The context menu of the cell (menu key, 2026-11-15).  It opens under the cell, or above it
 * when the cell is in the bottom third of the screen. */
static const MenuItem M_CELL[] = {
    {"Edit", "Edit the cell (F2)", MI_EDIT_CELL},
    {"Cut", "Copy and clear the selection", MI_CUT},
    {"Copy", "Copy the selection", MI_COPY},
    {"Paste", "Paste at the cursor", MI_PASTE},
    {"Clear", "Clear the selected cells", MI_CLEAR},
    {"Text color...", "Choose the text colour", MI_TEXT_COLOR},
    {"Background...", "Choose the cell background", MI_BG_COLOR},
    {"Column width...", "Change the selected columns' width", MI_WIDTH},
    {"Auto fit", "Fit widths/heights to the contents", MI_AUTOFIT},
};
static int app_context_menu(void) {
    MenuItem items[((sizeof M_CELL / sizeof M_CELL[0]) + 1)];
    int n = (int)(sizeof M_CELL / sizeof M_CELL[0]);
    memcpy(items, M_CELL, sizeof M_CELL);
    /* A cell that says #!graph <kind> <range> gets a "draw this graph" item
     * (2026-11-30).  Only a valid instruction adds it; a broken one is
     * reported by F10, so the rest of the menu stays usable. */
    {
        const ScCell *c = sc_get((&app.sheet), app.row, app.col);
        GraphKind kind = GRAPH_LINE;
        int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
        const char *label = NULL, *desc = NULL;
        if (((((c && (c->kind == SC_KIND_TEXT)) && c->text) &&
              (graph_cell_parse(c->text, (&kind), (&r0), (&c0), (&r1), (&c1)) ==
               1)) &&
             graph_cell_kind_desc(kind, (&label), (&desc))))
            items[(n++)] = (MenuItem){label, desc, MI_GRAPH_CELL};
    }
    int x = APP_GUTTER, y = APP_ROW0, h = 1;
    for (int i = 0; (i < app.nvc); (i++))
        if ((app.vc[i] == app.col))
            x = app.vx[i];
    for (int i = 0; (i < app.nvr); (i++))
        if ((app.vr[i] == app.row)) {
            y = app.vy[i];
            h = app.vh[i];
        }
    const bool up = ((y >= ((SCR_H * 2) / 3))); /* bottom third: grow upwards */
    int item = 0;
    for (;;) {
        app_draw_all();
        if (up)
            draw_dropdown(x, (y - 1), true, items, n, item);
        else
            draw_dropdown(x, (y + h), false, items, n, item);
        scr_fill(0, 29, SCR_W, ' ', A_STATUS());
        scr_puts_limited(2, 29, items[item].desc, (SCR_W - 4), A_STATUS());
        scr_flush();
        const int k0 = app.api->key(true);
        if ((k0 < 0))
            continue;
        if (app.api->stop_requested())
            return -1;
        const int k = ((k0 & 0xffff));
        if (((k == SGX_KEY_ESC) || (k == SGX_KEY_MENU)))
            return -1;
        if ((k == SGX_KEY_UP)) {
            item = ((((item + n) - 1) % n));
            continue;
        }
        if ((k == SGX_KEY_DOWN)) {
            item = (((item + 1) % n));
            continue;
        }
        if ((k == SGX_KEY_ENTER))
            return items[item].action;
    }
}

/* ---------------------------------------------------------------- editing */

static void edit_text_for_cell(const ScCell *c, char *out, size_t n) {
    sc_cell_input(c, out, n);
    if (((c && (c->kind == SC_KIND_TEXT)) && (out[0] == '='))) {
        const size_t l = strlen(out);
        if (((l + 1u) < n)) {
            memmove((out + 1), out, (l + 1u));
            out[0] = '\'';
        }
    }
}

static void edit_begin(bool replace) {
    app.editing = true;
    if (replace)
        app.edit[0] = 0;
    else {
        const ScCell *c = sc_get((&app.sheet), app.row, app.col);
        edit_text_for_cell(c, app.edit, sizeof app.edit);
    }
    app.edit_len = (int)strlen(app.edit);
    app.edit_pos = app.edit_len;
    app.edit_scroll = 0;
    app_status("Edit");
}

static void edit_finish(bool commit, bool move_down, bool move_right) {
    if (commit) {
        int e = sc_set_input((&app.sheet), app.row, app.col, app.edit);
        if ((e != SC_OK))
            app_alert("Edit", "Cannot store the cell (%d).", e);
        else {
            sc_recalc((&app.sheet));
            app.dirty = true;
            app_status("Ready");
        }
    }
    app.editing = false;
    app.edit_len = 0;
    app.edit_pos = 0;
    if (move_down)
        goto_cell((app.row + 1), app.col, false);
    if (move_right)
        goto_cell(app.row, (app.col + 1), false);
    app_ensure_visible();
}

/* Inserts UTF-8 text (the IME's committed text) at the cursor. */
static void edit_insert(const char *t) {
    const int n = (int)strlen(t);
    if (((n <= 0) || ((app.edit_len + n) >= (int)sizeof app.edit)))
        return;
    memmove(((app.edit + app.edit_pos) + n), (app.edit + app.edit_pos),
            (size_t)((app.edit_len - app.edit_pos) + 1));
    memcpy((app.edit + app.edit_pos), t, (size_t)n);
    app.edit_pos += n;
    app.edit_len += n;
}

static void edit_key(int k) {
    if ((k == SGX_KEY_ESC)) {
        edit_finish(false, false, false);
        app_status("Cancelled");
        return;
    }
    if ((k == SGX_KEY_ENTER)) {
        edit_finish(true, true, false);
        return;
    }
    if ((k == SGX_KEY_TAB)) {
        edit_finish(true, false, true);
        return;
    }
    if ((k == SGX_KEY_LEFT)) {
        app.edit_pos = utf8_prev(app.edit_pos);
        return;
    }
    if ((k == SGX_KEY_RIGHT)) {
        app.edit_pos = utf8_next_pos(app.edit_pos);
        return;
    }
    if ((k == SGX_KEY_HOME)) {
        app.edit_pos = 0;
        return;
    }
    if ((k == SGX_KEY_END)) {
        app.edit_pos = app.edit_len;
        return;
    }
    if ((k == SGX_KEY_BS)) {
        if ((app.edit_pos > 0)) {
            const int p = utf8_prev(app.edit_pos);
            memmove((app.edit + p), (app.edit + app.edit_pos),
                    (size_t)((app.edit_len - app.edit_pos) + 1));
            app.edit_len -= ((app.edit_pos - p));
            app.edit_pos = p;
        }
        return;
    }
    if ((k == SGX_KEY_DEL)) {
        if ((app.edit_pos < app.edit_len)) {
            const int q = utf8_next_pos(app.edit_pos);
            memmove((app.edit + app.edit_pos), (app.edit + q),
                    (size_t)((app.edit_len - q) + 1));
            app.edit_len -= ((q - app.edit_pos));
        }
        return;
    }
    if (((k >= 0x20) && (k < 0x7f))) {
        if (((app.edit_len + 1) < (int)sizeof app.edit)) {
            memmove(((app.edit + app.edit_pos) + 1), (app.edit + app.edit_pos),
                    (size_t)((app.edit_len - app.edit_pos) + 1));
            app.edit[(app.edit_pos++)] = (char)k;
            app.edit_len++;
        }
    }
}

/* ---------------------------------------------------------------- actions */

static void copy_selection(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    sc_clip_free((&app.clip));
    app.clip_valid = false;
    int e = sc_clip_copy((&app.sheet), r0, c0, r1, c1, (&app.clip));
    if ((e == SC_OK)) {
        app.clip_valid = true;
        app_status("Copied %d x %d cells", app.clip.rows, app.clip.cols);
    } else
        app_alert("Copy", "The selection is too large or memory is low.");
}

static void clear_selection(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    sc_clear_range((&app.sheet), r0, c0, r1, c1);
    sc_recalc((&app.sheet));
    app.dirty = true;
    app_status((((app.anchor_row == app.row) && (app.anchor_col == app.col))
                    ? "Cleared the cell"
                    : "Cleared the selection"));
}

static void paste_selection(void) {
    if ((!app.clip_valid)) {
        app_status("Nothing to paste");
        return;
    }
    sc_clip_paste((&app.sheet), (&app.clip), app.row, app.col);
    sc_recalc((&app.sheet));
    app.dirty = true;
    app_status("Pasted");
}

static void do_goto(void) {
    char b[24], cur[24], cn[8];
    sc_col_name(app.col, cn, sizeof cn);
    snprintf(cur, sizeof cur, "%s%d", cn, (app.row + 1));
    snprintf(b, sizeof b, "%s", cur);
    if ((!app_prompt("GO TO CELL", "Cell reference (A1):", b, sizeof b)))
        return;
    int r, c;
    size_t used = 0;
    if ((sc_parse_ref(b, strlen(b), (&r), (&c), (&used)) &&
         (used == strlen(b))))
        goto_cell(r, c, false);
    else
        app_alert("Goto", "'%s' is not a cell reference.", b);
}

static void do_width(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    (void)r0;
    (void)r1;
    char b[16];
    snprintf(b, sizeof b, "%d",
             (app.sheet.width[app.col] ? app.sheet.width[app.col]
                                       : SC_DEFAULT_WIDTH));
    if ((!app_prompt("COLUMN WIDTH", "Width in characters (4..30):", b,
                     sizeof b)))
        return;
    int w = atoi(b);
    if ((w < SC_MIN_WIDTH))
        w = SC_MIN_WIDTH;
    if ((w > SC_MAX_WIDTH))
        w = SC_MAX_WIDTH;
    for (int c = c0; (c <= c1); (c++))
        app.sheet.width[c] = (uint8_t)w;
    app.dirty = true;
    app_ensure_visible();
    app_status("Column width = %d", w);
}

static void do_row_height(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    (void)c0;
    (void)c1;
    char b[16];
    snprintf(b, sizeof b, "%d", sc_get_row_height((&app.sheet), app.row));
    if ((!app_prompt("ROW HEIGHT", "Height in text rows (1..8):", b, sizeof b)))
        return;
    int h = atoi(b);
    if ((h < SC_MIN_HEIGHT))
        h = SC_MIN_HEIGHT;
    if ((h > SC_MAX_HEIGHT))
        h = SC_MAX_HEIGHT;
    for (int r = r0; (r <= r1); (r++))
        sc_set_row_height((&app.sheet), r, h);
    app.dirty = true;
    app_ensure_visible();
    app_status("Row height = %d", h);
}

static void do_autofit(void) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    int ur0, uc0, ur1, uc1;
    if ((!sc_bounds((&app.sheet), (&ur0), (&uc0), (&ur1), (&uc1)))) {
        app_status("Auto fit: the sheet is empty");
        return;
    }
    int ncols = 0, nrows = 0;
    for (int c = c0; (c <= c1); (c++)) {
        int maxw = SC_MIN_WIDTH;
        bool any = false;
        for (int r = ur0; (r <= ur1); (r++)) {
            ScValue v = sc_cell_value((&app.sheet), r, c);
            if ((v.type == SC_V_EMPTY))
                continue;
            any = true;
            char b[SC_MAX_TEXT + 1];
            if ((v.type == SC_V_NUMBER))
                sc_format_number(v.num, 30, b, sizeof b);
            else if ((v.type == SC_V_ERROR))
                snprintf(b, sizeof b, "%s", sc_error_text(v.err));
            else
                snprintf(b, sizeof b, "%s", v.text);
            int w = ((sc_text_max_line_width(b) + 1));
            if ((w > maxw))
                maxw = w;
        }
        if ((!any))
            continue;
        if ((maxw < SC_MIN_WIDTH))
            maxw = SC_MIN_WIDTH;
        if ((maxw > SC_MAX_WIDTH))
            maxw = SC_MAX_WIDTH;
        if ((app.sheet.width[c] != (uint8_t)maxw)) {
            app.sheet.width[c] = (uint8_t)maxw;
            ncols++;
        }
    }
    for (int r = r0; (r <= r1); (r++)) {
        int maxh = SC_MIN_HEIGHT;
        bool any = false;
        for (int c = uc0; (c <= uc1); (c++)) {
            ScValue v = sc_cell_value((&app.sheet), r, c);
            if ((v.type == SC_V_EMPTY))
                continue;
            any = true;
            int lines = 1;
            if ((v.type == SC_V_TEXT)) {
                int w = ((app.sheet.width[c] ? app.sheet.width[c]
                                             : SC_DEFAULT_WIDTH));
                lines = sc_text_wrap_count(v.text, w);
            }
            if ((lines > maxh))
                maxh = lines;
        }
        if ((!any))
            continue;
        if ((maxh < SC_MIN_HEIGHT))
            maxh = SC_MIN_HEIGHT;
        if ((maxh > SC_MAX_HEIGHT))
            maxh = SC_MAX_HEIGHT;
        if ((sc_get_row_height((&app.sheet), r) != maxh)) {
            sc_set_row_height((&app.sheet), r, maxh);
            nrows++;
        }
    }
    app.dirty = true;
    app_ensure_visible();
    app_status("Auto fit: %d column(s), %d row(s)", ncols, nrows);
}

static bool pick_colour(bool background, int *out) {
    uint8_t fg, bg;
    sc_get_style((&app.sheet), app.row, app.col, (&fg), (&bg));
    int sel = ((background ? bg : fg));
    for (;;) {
        scr_begin(A_BASE());
        scr_fill(0, 0, SCR_W, ' ', A_MENU());
        scr_puts(2, 0, (background ? "BACKGROUND COLOUR" : "TEXT COLOUR"),
                 A_MENU());
        scr_puts(2, 1, "Arrows: choose    Enter: apply    Esc: cancel",
                 A_DIM());
        scr_puts(2, 2, "Colour index (PC-98 16-colour palette)", A_DIM());
        for (int i = 0; (i < 16); (i++)) {
            const int row = ((i / 4)), col = ((i % 4));
            const int x = ((3 + (col * 19))), y = ((4 + (row * 5)));
            char lab[8];
            snprintf(lab, sizeof lab, "%2d", i);
            scr_puts(x, y, lab, A_ACCENT());
            uint32_t sample;
            if (background)
                sample = ((SGX_T_FG(((i < 8) ? 15 : 0)) | SGX_T_BG(i)));
            else
                sample = ((SGX_T_FG(i) | SGX_T_BG(0)));
            scr_fill((x + 1), (y + 1), 15, ' ', sample);
            scr_fill((x + 1), (y + 2), 15, ' ', sample);
            scr_puts_limited((x + 2), (y + 1), "Aa 123", 10, sample);
            if ((i == sel)) {
                scr_put(x, (y + 2), '[', A_ACCENT());
                scr_put((x + 16), (y + 2), ']', A_ACCENT());
            }
        }
        scr_fill(0, 29, SCR_W, ' ', A_STATUS());
        scr_puts(2, 29, "Enter = apply    Esc = cancel", A_STATUS());
        scr_flush();
        const int k0 = app.api->key(true);
        if ((k0 < 0))
            continue;
        if (app.api->stop_requested())
            return false;
        const int k = ((k0 & 0xffff));
        if ((k == SGX_KEY_ESC))
            return false;
        if ((k == SGX_KEY_ENTER)) {
            *out = sel;
            return true;
        }
        if ((k == SGX_KEY_LEFT))
            sel = ((((sel % 4) == 0) ? (sel + 3) : (sel - 1)));
        else if ((k == SGX_KEY_RIGHT))
            sel = ((((sel % 4) == 3) ? (sel - 3) : (sel + 1)));
        else if ((k == SGX_KEY_UP))
            sel = (((sel >= 4) ? (sel - 4) : (sel + 12)));
        else if ((k == SGX_KEY_DOWN))
            sel = (((sel < 12) ? (sel + 4) : (sel - 12)));
    }
}

static void do_colour(bool background) {
    int colour = SC_DEFAULT_FG;
    if ((!pick_colour(background, (&colour))))
        return;
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    int e = sc_set_style_range((&app.sheet), r0, c0, r1, c1, colour, colour,
                               (!background), background);
    if ((e != SC_OK)) {
        app_alert("Colour", "Cannot apply the colour (%d).", e);
        return;
    }
    app.dirty = true;
    app_status((background ? "Background colour = %d" : "Text colour = %d"),
               colour);
}

static void do_graph_range(void) {
    char b[40];
    selection_name(b, sizeof b);
    if ((!app_prompt("GRAPH RANGE", "Range (for example A1:C10):", b,
                     sizeof b)))
        return;
    char *s = b;
    while ((((*s) == ' ') || ((*s) == '\t')))
        s++;
    size_t len = strlen(s);
    while ((len && ((s[(len - 1)] == ' ') || (s[(len - 1)] == '\t'))))
        s[(--len)] = 0;
    char *colon = strchr(s, ':');
    if ((!colon)) {
        app_alert("Graph range", "Use a range such as A1:C10.");
        return;
    }
    *colon = 0;
    const char *second = ((colon + 1));
    while ((((*second) == ' ') || ((*second) == '\t')))
        second++;
    int r0, c0, r1, c1;
    size_t u0 = 0, u1 = 0;
    if (((((!sc_parse_ref(s, strlen(s), (&r0), (&c0), (&u0))) ||
           (u0 != strlen(s))) ||
          (!sc_parse_ref(second, strlen(second), (&r1), (&c1), (&u1)))) ||
         (u1 != strlen(second)))) {
        app_alert("Graph range",
                  "Not a valid range.\nUse a range such as A1:C10.");
        return;
    }
    app.anchor_row = r0;
    app.anchor_col = c0;
    app.row = r1;
    app.col = c1;
    app_ensure_visible();
    selection_name(b, sizeof b);
    app_status("Graph range %s", b);
}

static void do_graph(GraphKind kind) {
    int r0, c0, r1, c1;
    sel_rect((&r0), (&c0), (&r1), (&c1));
    char err[160];
    err[0] = 0;
    int e = graph_show((&app), kind, err, sizeof err);
    app.api->fb_clear(0);
    if ((e != SC_OK)) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s",
                 app_tr((err[0] ? err : "Cannot draw the graph.")));
        app_alert("Graph", "%s", msg);
        return;
    }
    app.last_graph = kind;
    app.gr0 = r0;
    app.gc0 = c0;
    app.gr1 = r1;
    app.gc1 = c1;
    app.graph_valid = true;
    app_status((
        (kind == GRAPH_LINE)
            ? "Graph: line"
            : ((kind == GRAPH_BAR)
                   ? "Graph: bar"
                   : ((kind == GRAPH_MIXED) ? "Graph: mixed" : "Graph: pie"))));
}

/* #!graph <kind> <range> をセルの文字から読む（2026-11-30）。
 * 戻り値: 0 = 指示ではない、1 = 読めた、-1 = 指示だが誤り。範囲は A1:C10 の形だけ。 */
static int graph_cell_parse(const char *s, GraphKind *kind, int *r0, int *c0,
                            int *r1, int *c1) {
    if (((!s) || (strncmp(s, "#!graph", 7) != 0)))
        return 0;
    if (((s[7] != ' ') && (s[7] != '\t')))
        return 0;
    const char *p = ((s + 7));
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    const char *ks = p;
    while ((((*p) && ((*p) != ' ')) && ((*p) != '\t')))
        p++;
    const size_t kn = (size_t)(p - ks);
    if (((kn == 4) && (strncasecmp(ks, "line", 4) == 0)))
        *kind = GRAPH_LINE;
    else if (((kn == 3) && (strncasecmp(ks, "bar", 3) == 0)))
        *kind = GRAPH_BAR;
    else if (((kn == 5) && (strncasecmp(ks, "mixed", 5) == 0)))
        *kind = GRAPH_MIXED;
    else if (((kn == 3) && (strncasecmp(ks, "pie", 3) == 0)))
        *kind = GRAPH_PIE;
    else
        return -1;
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    const char *rs = p;
    while ((((*p) && ((*p) != ' ')) && ((*p) != '\t')))
        p++;
    const size_t rn = (size_t)(p - rs);
    const char *colon = memchr(rs, ':', rn);
    if ((!colon))
        return -1;
    const size_t alen = (size_t)(colon - rs);
    const char *b = ((colon + 1));
    const size_t blen = (((rn - alen) - 1u));
    size_t u0 = 0, u1 = 0;
    if (((!sc_parse_ref(rs, alen, r0, c0, (&u0))) || (u0 != alen)))
        return -1;
    if (((!sc_parse_ref(b, blen, r1, c1, (&u1))) || (u1 != blen)))
        return -1;
    if (((*r0) > (*r1))) {
        const int t = (*r0);
        *r0 = (*r1);
        *r1 = t;
    }
    if (((*c0) > (*c1))) {
        const int t = (*c0);
        *c0 = (*c1);
        *c1 = t;
    }
    return 1;
}

static bool graph_cell_kind_desc(GraphKind kind, const char **label,
                                 const char **desc) {
    for (int i = 0; (i < (int)(sizeof M_GRAPH / sizeof M_GRAPH[0])); (i++)) {
        const MenuItem *m = (&M_GRAPH[i]);
        if ((((((kind == GRAPH_LINE) && (m->action == MI_GRAPH_LINE)) ||
               ((kind == GRAPH_BAR) && (m->action == MI_GRAPH_BAR))) ||
              ((kind == GRAPH_MIXED) && (m->action == MI_GRAPH_MIXED))) ||
             ((kind == GRAPH_PIE) && (m->action == MI_GRAPH_PIE)))) {
            *label = m->label;
            *desc = m->desc;
            return true;
        }
    }
    return false;
}

/* カーソルのセルが #!graph の指示なら、その範囲を選んで描き、カーソルを戻す。
 * 戻り値: 指示として扱った（描いた・誤りを出した）なら true。 */
static bool graph_cell_at_cursor(void) {
    const ScCell *c = sc_get((&app.sheet), app.row, app.col);
    if ((((!c) || (c->kind != SC_KIND_TEXT)) || (!c->text)))
        return false;
    GraphKind kind = GRAPH_LINE;
    int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
    const int p =
        graph_cell_parse(c->text, (&kind), (&r0), (&c0), (&r1), (&c1));
    if ((p == 0))
        return false;
    if ((p < 0)) {
        app_alert("Graph", "Use #!graph line A1:C10.");
        return true;
    }
    const int save_row = app.row, save_col = app.col;
    const int save_ar = app.anchor_row, save_ac = app.anchor_col;
    app.anchor_row = r0;
    app.anchor_col = c0;
    app.row = r1;
    app.col = c1;
    do_graph(kind);
    app.row = save_row;
    app.col = save_col;
    app.anchor_row = save_ar;
    app.anchor_col = save_ac;
    app_ensure_visible();
    return true;
}

static void do_erase_all(void) {
    if ((!app_confirm("Erase all", "Clear every cell in this sheet?")))
        return;
    sc_clear((&app.sheet));
    sc_recalc((&app.sheet));
    app.dirty = true;
    app.row = ((app.col = ((app.anchor_row = ((app.anchor_col = 0))))));
    app.top_row = ((app.left_col = 0));
    app.graph_valid = false;
    app_status("Sheet erased");
}

static void do_save_or_prompt(void) {
    app_save_current();
}

static void app_do_action(int action) {
    switch (action) {
    case MI_NEW:
        app_new_sheet();
        break;
    case MI_OPEN:
        if (app_ask_save_changes())
            app_open_dialog();
        break;
    case MI_SAVE:
        do_save_or_prompt();
        break;
    case MI_SAVE_AS:
        app_save_as();
        break;
    case MI_EXPORT_CSV:
        app_export_dialog(SC_FMT_CSV);
        break;
    case MI_EXPORT_ODS:
        app_export_dialog(SC_FMT_ODS);
        break;
    case MI_QUIT:
        if (app_ask_save_changes())
            app.quit = true;
        break;
    case MI_CLEAR:
        clear_selection();
        break;
    case MI_COPY:
        copy_selection();
        break;
    case MI_PASTE:
        paste_selection();
        break;
    case MI_CUT:
        copy_selection();
        if (app.clip_valid)
            clear_selection();
        break;
    case MI_TEXT_COLOR:
        do_colour(false);
        break;
    case MI_BG_COLOR:
        do_colour(true);
        break;
    case MI_SELECT_ALL: {
        int r0, c0, r1, c1;
        if (sc_bounds((&app.sheet), (&r0), (&c0), (&r1), (&c1))) {
            app.anchor_row = r0;
            app.anchor_col = c0;
            app.row = r1;
            app.col = c1;
        } else {
            app.anchor_row = ((app.anchor_col = ((app.row = ((app.col = 0))))));
        }
        app_ensure_visible();
        app_status("Selected all used cells");
        break;
    }
    case MI_GRAPH_LINE:
        do_graph(GRAPH_LINE);
        break;
    case MI_GRAPH_BAR:
        do_graph(GRAPH_BAR);
        break;
    case MI_GRAPH_MIXED:
        do_graph(GRAPH_MIXED);
        break;
    case MI_GRAPH_PIE:
        do_graph(GRAPH_PIE);
        break;
    case MI_GRAPH_RANGE:
        do_graph_range();
        break;
    case MI_GRAPH_AGAIN:
        if ((!app.graph_valid)) {
            do_graph(app.last_graph);
            break;
        }
        app.anchor_row = app.gr0;
        app.anchor_col = app.gc0;
        app.row = app.gr1;
        app.col = app.gc1;
        do_graph(app.last_graph);
        break;
    case MI_GRAPH_CELL:
        (void)graph_cell_at_cursor();
        break;
    case MI_GOTO:
        do_goto();
        break;
    case MI_WIDTH:
        do_width();
        break;
    case MI_ROW_HEIGHT:
        do_row_height();
        break;
    case MI_AUTOFIT:
        do_autofit();
        break;
    case MI_RECALC:
        sc_recalc((&app.sheet));
        sc_recalc_all((&app.sheet));
        app_status("Recalculated");
        break;
    case MI_ERASE:
        do_erase_all();
        break;
    case MI_KEYS:
        show_help();
        break;
    case MI_MACRO_CURRENT:
        macro_run_current();
        break;
    case MI_MACRO_SELECTION: {
        int r0, c0, r1, c1;
        sel_rect((&r0), (&c0), (&r1), (&c1));
        macro_run_selection(r0, c0, r1, c1);
        break;
    }
    case MI_MACRO_ALL:
        macro_run_all();
        break;
    case MI_MACRO_ERROR:
        if (macro_last_error[0])
            app_alert("Last macro error", "%s", macro_last_error);
        else
            app_alert("Last macro error", "No macro error.");
        break;
    case MI_EDIT_CELL:
        edit_begin(false);
        break;
    case MI_ABOUT:
        show_about();
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- input */

enum { FK_EDIT = -1, FK_GRAPH = -2, FK_MENU = -3 };

static const int FKEY_ACTION[8][12] = {
    {MI_KEYS, FK_EDIT, MI_COPY, MI_PASTE, MI_GOTO, MI_TEXT_COLOR, MI_AUTOFIT,
     MI_BG_COLOR, MI_RECALC, FK_GRAPH, MI_SAVE, FK_MENU},
    {MI_ABOUT, MI_ROW_HEIGHT, MI_WIDTH, MI_SELECT_ALL, 0, 0, 0, 0, 0,
     MI_GRAPH_RANGE, MI_SAVE_AS, 0},
    {MI_NEW, MI_OPEN, MI_SAVE, MI_SAVE_AS, MI_EXPORT_CSV, MI_EXPORT_ODS, 0, 0,
     0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, MI_QUIT},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};

static void do_fkey(int n, unsigned mods) {
    const int a = FKEY_ACTION[(mods & 7u)][n];
    if ((a == 0))
        return;
    if ((a == FK_EDIT)) {
        edit_begin(false);
        return;
    }
    if ((a == FK_GRAPH)) {
        if (graph_cell_at_cursor())
            return;
        app_do_action(app_menu(2));
        return;
    }
    if ((a == FK_MENU)) {
        app_do_action(app_menu(0));
        return;
    }
    app_do_action(a);
}

static void app_handle_key(int k0) {
    if ((k0 < 0))
        return;
    const bool ctrl = app.api->key_down(SGX_KEY_CTRL);
    const bool shift = app.api->key_down(SGX_KEY_SHIFT);
    const bool alt = app.api->key_down(SGX_KEY_ALT);
    const int k = ((k0 & 0xffff));
    /* The IME sees the key first (2026-11-15): while it is composing it takes the keys; text it
     * commits goes into the edit line (starting an edit of the cell when none is open). */
    {
        char c[1024]; /* as long as the edit line: a long commit keeps its tail */
        const bool was_composing = app.api->ime_composing();
        if (app.api->ime_key(k0, c, sizeof c)) {
            if (((!app.editing) && (c[0] || app.api->ime_composing())))
                edit_begin(true);
            if (c[0])
                edit_insert(c);
            if ((((!app.editing) && (!c[0])) && (!was_composing)))
                app_status((app.api->ime_on() ? "IME on" : "IME off"));
            return;
        }
    }
    if (app.editing) {
        edit_key(k);
        return;
    }

    if ((k == SGX_KEY_ESC)) {
        app_status("Ready");
        return;
    }
    if ((k == SGX_KEY_ENTER)) {
        edit_begin(false);
        return;
    }
    if (((k >= SGX_KEY_F(1)) && (k <= SGX_KEY_F(12)))) {
        const unsigned mods =
            ((((shift ? 1u : 0u) | (ctrl ? 2u : 0u)) | (alt ? 4u : 0u)));
        do_fkey((int)(k - SGX_KEY_F(1)), mods);
        return;
    }
    if ((k == '/')) {
        app_do_action(app_menu(0));
        return;
    }
    if (((k == SGX_KEY_GUI_L) || (k == SGX_KEY_GUI_R))) {
        app_do_action(app_menu(0));
        return;
    } /* GUI keys focus the menu bar (2026-11-15) */
    if ((k == SGX_KEY_MENU)) {
        app_do_action(app_context_menu());
        return;
    } /* context menu of the cell */
    if ((k == 0x13)) {
        do_save_or_prompt();
        return;
    } /* Ctrl-S */
    if ((k == 0x0f)) {
        if (app_ask_save_changes())
            app_open_dialog();
        return;
    } /* Ctrl-O */
    if ((k == 0x0e)) {
        app_new_sheet();
        return;
    } /* Ctrl-N */
    if ((k == 0x11)) {
        if (app_ask_save_changes())
            app.quit = true;
        return;
    } /* Ctrl-Q */
    if ((k == 0x07)) {
        do_goto();
        return;
    } /* Ctrl-G */
    if ((k == 0x03)) {
        copy_selection();
        return;
    } /* Ctrl-C */
    if ((k == 0x16)) {
        paste_selection();
        return;
    } /* Ctrl-V */
    if ((k == 0x18)) {
        copy_selection();
        if (app.clip_valid)
            clear_selection();
        return;
    } /* Ctrl-X */

    if ((k == SGX_KEY_UP)) {
        goto_cell((app.row - 1), app.col, shift);
        return;
    }
    if ((k == SGX_KEY_DOWN)) {
        goto_cell((app.row + 1), app.col, shift);
        return;
    }
    if ((k == SGX_KEY_LEFT)) {
        goto_cell(app.row, (app.col - 1), shift);
        return;
    }
    if ((k == SGX_KEY_RIGHT)) {
        goto_cell(app.row, (app.col + 1), shift);
        return;
    }
    if ((k == SGX_KEY_PGUP)) {
        goto_cell((app.row - ((app.nvr > 0) ? app.nvr : 1)), app.col, shift);
        return;
    }
    if ((k == SGX_KEY_PGDN)) {
        goto_cell((app.row + ((app.nvr > 0) ? app.nvr : 1)), app.col, shift);
        return;
    }
    if ((k == SGX_KEY_HOME)) {
        if (ctrl)
            goto_cell(0, 0, false);
        else
            goto_cell(app.row, 0, shift);
        return;
    }
    if ((k == SGX_KEY_END)) {
        if (ctrl) {
            int r0, c0, r1, c1;
            if (sc_bounds((&app.sheet), (&r0), (&c0), (&r1), (&c1)))
                goto_cell(r1, c1, false);
            else
                goto_cell(0, 0, false);
        } else {
            int r0, c0, r1, c1;
            if (sc_bounds((&app.sheet), (&r0), (&c0), (&r1), (&c1)))
                goto_cell(app.row, c1, shift);
            else
                goto_cell(app.row, 0, shift);
        }
        return;
    }
    if ((k == SGX_KEY_TAB)) {
        goto_cell(app.row, (app.col + (shift ? -1 : 1)), false);
        return;
    }
    if ((k == SGX_KEY_DEL)) {
        clear_selection();
        return;
    }
    if ((k == SGX_KEY_BS)) {
        edit_begin(true);
        return;
    }
    if (((k >= 0x20) && (k < 0x7f))) {
        edit_begin(true);
        edit_key(k);
        return;
    }
}

/* ---------------------------------------------------------------- main */

static void disable_lowres(void) {
    if (((!app.api->lr_ready) || (!app.api->lr_ready())))
        return;
    sgx_lr_ctrl_t *c = app.api->lr_ctrl();
    if ((!c))
        return;
    c->bg[0] = false;
    c->bg[1] = false;
    c->obj = false;
    app.api->lr_commit();
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    memset((&app), 0, sizeof app);
    app.api = api;
    app.format = SC_FMT_ODS;
    app.last_graph = GRAPH_BAR;
    snprintf(app.status, sizeof app.status, "%s", app_tr("Ready"));

    /* SGCALC does not use the lowres planes, so mode 3 is opened without them (SGX ABI 5.8,
     * SGX_MODE_NO_LR).  With the planes the text plane got glyph rows for only 17 of its 30 rows
     * and the menu and the function keys were not drawn (2026-11-15). */
    const char *why = api->set_mode((3 | SGX_MODE_NO_LR));
    if (why) {
        char b[200];
        snprintf(b, sizeof b, "SGCALC: cannot set screen mode 3: %s\n", why);
        api->term_write(b, (unsigned)strlen(b));
        api->key(true);
        return 1;
    }

    /* Keep enough PSRAM for the firmware's file buffers.  The mode-3 FB is
     * already allocated, so ask for the remaining largest block. */
    const uint32_t avail = api->psram_largest();
    uint32_t want =
        (((avail > ((2u * 1024u) * 1024u)) ? (avail - (1024u * 1024u))
                                           : (avail / 2u)));
    if ((want > ((4u * 1024u) * 1024u)))
        want = (((4u * 1024u) * 1024u));
    if ((want < (512u * 1024u)))
        want = ((512u * 1024u));
    sgx_heap_bytes = want;

    disable_lowres();
    api->set_text_visible(true);
    api->set_fb_visible(true);
    for (int i = 0; (i < 256); (i++))
        api->fb_palette(i, api->rgb(0, 0, 0));
    api->fb_clear(0);

    scr_init(api);
    sc_init((&app.sheet));
    if ((!app.sheet.slots)) {
        app_alert("Memory", "Not enough PSRAM for the spreadsheet.");
        api->set_mode(SGX_MODE_TEXT);
        return 1;
    }
    app.row = ((app.col = 0));
    app.anchor_row = ((app.anchor_col = 0));
    app.top_row = ((app.left_col = 0));
    app.nvc = 0;

    if ((((argc > 1) && argv[1]) && argv[1][0]))
        app_load_path(argv[1]);

    /* Pressing only a modifier delivers no key, so the loop looks at the modifiers every frame and
     * redraws when they change: the function-key rows show the Shift / Ctrl / Alt labels (2026-11-15). */
    /* The IME starts off (numbers and formulas are typed far more often than Japanese); Ctrl+Space turns it
     * on.  The filer's setting is put back when SGCALC ends (2026-11-15). */
    const bool ime_was_on = api->ime_on();
    if (ime_was_on) {
        char c[64];
        api->ime_key(SGX_KEY_IME, c, sizeof c);
    }
    unsigned shown_mods = (~0u);
    while (((!app.quit) && (!api->stop_requested()))) {
        const unsigned mods = ((((api->key_down(SGX_KEY_SHIFT) ? 1u : 0u) |
                                 (api->key_down(SGX_KEY_CTRL) ? 2u : 0u)) |
                                (api->key_down(SGX_KEY_ALT) ? 4u : 0u)));
        if ((mods != shown_mods)) {
            app_draw_all();
            shown_mods = mods;
        }
        const int k = api->key(false);
        if ((k < 0)) {
            api->wait_frames(1);
            continue;
        }
        app_handle_key(k);
        shown_mods = (~0u);
    }

    // The IME can be toggled from the key loop (Ctrl+Space); ime_on() is not constant here.
    // cppcheck-suppress knownConditionTrueFalse
    if ((api->ime_on() != ime_was_on)) {
        char c[64];
        api->ime_key(SGX_KEY_IME, c, sizeof c);
    }
    sc_clip_free((&app.clip));
    sc_free((&app.sheet));
    api->set_mode(SGX_MODE_TEXT);
    return 0;
}
