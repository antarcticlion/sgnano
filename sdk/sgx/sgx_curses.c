// sgcurses: sgnano 向け軽量 ncurses 互換ライブラリ + sgnano 拡張実装（2026-12-14）
// MIT License (part of sgnano SGX SDK)
#include "curses.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SGX_HOST_TEST
#include "sgx_api.h"
extern const sgx_api_t *sgx;
#else
// ホスト試験用の SGX テキスト属性定数
#define SGX_T_FG(c)       ((uint32_t)(c) & 15u)
#define SGX_T_BG(c)       (((uint32_t)(c) & 15u) << 4)
#define SGX_T_FG_TRANS    0x00000200u
#define SGX_T_BG_TRANS    0x00000400u
#define SGX_T_REVERSE     0x00000800u
#define SGX_T_BLINK       0x00001000u
#define SGX_T_UNDER       0x00002000u
#define SGX_T_STRIKE      0x00004000u
#define SGX_T_OVER        0x00008000u
#define SGX_T_BOLD        0x00010000u
#define SGX_T_ROT90       0x00020000u
#define SGX_T_ROT180      0x00040000u
#define SGX_T_ROT270      0x00060000u
#define SGX_T_DH          0x00080000u
#define SGX_T_DW          0x00100000u
#define SGX_T_LEFT_LINE   0x00800000u
#define SGX_T_RIGHT_LINE  0x01000000u
#endif

#define SG_MAX_COLS 240
#define SG_MAX_ROWS 80
#define SG_MAX_PAIRS 64
#define SG_UNGET_MAX 32

typedef struct {
    uint32_t cp;    // Unicode codepoint (0 = wide char trailing cell)
    attr_t attr;    // curses attribute + color pair
} sg_cell_t;

struct _sg_win {
    int beg_y, beg_x;
    int max_y, max_x;
    int cur_y, cur_x;
    attr_t attrs;
    chtype bkgd_ch;
    bool scroll_ok;
    bool keypad_on;
    int timeout_ms; // -1 = blocking, 0 = nodelay, >0 = timeout ms
    bool dirty;
    sg_cell_t *cells; // max_y * max_x
};

WINDOW *stdscr = NULL;
WINDOW *curscr = NULL;
int LINES = 30;
int COLS = 80;
int COLORS = 16;
int COLOR_PAIRS = SG_MAX_PAIRS;

static bool g_inited = false;
static bool g_echo = true;
static bool g_color_on = false;
static bool g_pad_on = false;
static int g_cursor_vis = 1;
static mmask_t g_mouse_mask = 0;
static MEVENT g_last_mouse;
#ifndef SGX_HOST_TEST
static uint8_t g_prev_mouse_btn = 0;
static int32_t g_prev_mouse_wheel = 0;
static uint32_t g_prev_pad_btn = 0;
static uint8_t g_prev_pad_hat = 8;
#endif

static short g_pair_fg[SG_MAX_PAIRS];
static short g_pair_bg[SG_MAX_PAIRS];

static sg_cell_t *g_newscr = NULL;
static sg_cell_t *g_phys = NULL;
static bool g_force_full = true;

static int g_unget[SG_UNGET_MAX];
static int g_unget_n = 0;

#ifdef SGX_HOST_TEST
static uint32_t g_host_cp[SG_MAX_ROWS * SG_MAX_COLS];
static uint32_t g_host_attr[SG_MAX_ROWS * SG_MAX_COLS];
static int g_host_keys[64];
static int g_host_kh = 0, g_host_kt = 0;

bool sg_host_vram_get(int y, int x, uint32_t *cp, uint32_t *attr) {
    if (y < 0 || y >= LINES || x < 0 || x >= COLS) return false;
    int idx = y * COLS + x;
    if (cp) *cp = g_host_cp[idx];
    if (attr) *attr = g_host_attr[idx];
    return true;
}
void sg_host_push_key(int key) {
    int nxt = (g_host_kt + 1) & 63;
    if (nxt != g_host_kh) {
        g_host_keys[g_host_kt] = key;
        g_host_kt = nxt;
    }
}
static void *sgc_alloc(size_t n) { return malloc(n ? n : 1u); }
static void sgc_free(void *p) { free(p); }
#else
// SDK の malloc（psram_alloc は 1 本 48 個まで。窓 1 枚で 2 つ取るので 24 枚で尽きた。2026-12-18）
static void *sgc_alloc(size_t n) {
    return malloc((n ? n : 1u));
}
static void sgc_free(void *p) {
    free(p);
}
#endif

// ---- UTF-8 デコード & 全角幅判定 ----
static unsigned utf8_decode(const char *s, int rem, uint32_t *out_cp) {
    const uint8_t *p = (const uint8_t *)s;
    if (rem <= 0) { *out_cp = 0; return 0; }
    if (p[0] < 0x80u) { *out_cp = p[0]; return 1u; }
    if ((p[0] & 0xE0u) == 0xC0u && rem >= 2) {
        *out_cp = (((uint32_t)p[0] & 0x1Fu) << 6) | ((uint32_t)p[1] & 0x3Fu);
        return 2u;
    }
    if ((p[0] & 0xF0u) == 0xE0u && rem >= 3) {
        *out_cp = (((uint32_t)p[0] & 0x0Fu) << 12) |
                  (((uint32_t)p[1] & 0x3Fu) << 6) |
                  ((uint32_t)p[2] & 0x3Fu);
        return 3u;
    }
    if ((p[0] & 0xF8u) == 0xF0u && rem >= 4) {
        *out_cp = (((uint32_t)p[0] & 0x07u) << 18) |
                  (((uint32_t)p[1] & 0x3Fu) << 12) |
                  (((uint32_t)p[2] & 0x3Fu) << 6) |
                  ((uint32_t)p[3] & 0x3Fu);
        return 4u;
    }
    *out_cp = '?';
    return 1u;
}

static int cp_width(uint32_t cp) {
    if (cp < 0x80u) return 1;
    if (cp >= 0xFF61u && cp <= 0xFF9Fu) return 1; // 半角カナ
    if ((cp >= 0x1100u && cp <= 0x115Fu) ||
        (cp >= 0x2E80u && cp <= 0x9FFFu) ||
        (cp >= 0xAC00u && cp <= 0xD7A3u) ||
        (cp >= 0xF900u && cp <= 0xFAFFu) ||
        (cp >= 0xFE10u && cp <= 0xFE6Fu) ||
        (cp >= 0xFF01u && cp <= 0xFF60u) ||
        (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
        (cp >= 0x20000u))
        return 2;
    return 1;
}

// curses 属性 -> sgnano SGX_T_* 32bit 属性へ変換
static uint32_t attr_to_sgx(attr_t a) {
    int pair = PAIR_NUMBER(a);
    int fg = COLOR_WHITE, bg = COLOR_BLACK;
    if (g_color_on && pair > 0 && pair < SG_MAX_PAIRS) {
        fg = g_pair_fg[pair];
        bg = g_pair_bg[pair];
    }
    if ((a & A_BOLD) && fg < 8) fg += 8;
    uint32_t t = SGX_T_FG(fg) | SGX_T_BG(bg);
    if (a & A_BOLD) t |= SGX_T_BOLD;
    if (a & (A_REVERSE | A_STANDOUT)) t |= SGX_T_REVERSE;
    if (a & A_UNDERLINE) t |= SGX_T_UNDER;
    if (a & A_BLINK) t |= SGX_T_BLINK;
    if (a & A_SG_OVERLINE) t |= SGX_T_OVER;
    if (a & A_SG_STRIKE) t |= SGX_T_STRIKE;
    if (a & A_SG_LEFTLINE) t |= SGX_T_LEFT_LINE;
    if (a & A_SG_RIGHTLINE) t |= SGX_T_RIGHT_LINE;
    if (a & A_SG_DH) t |= SGX_T_DH;
    if (a & A_SG_DW) t |= SGX_T_DW;
    uint32_t rot = a & A_SG_ROT_MASK;
    if (rot == A_SG_ROT90) t |= SGX_T_ROT90;
    else if (rot == A_SG_ROT180) t |= SGX_T_ROT180;
    else if (rot == A_SG_ROT270) t |= SGX_T_ROT270;
    if (a & A_SG_FG_TRANS) t |= SGX_T_FG_TRANS;
    if (a & A_SG_BG_TRANS) t |= SGX_T_BG_TRANS;
    return t;
}

// ---- ライフサイクル ----
WINDOW *initscr(void) {
    if (g_inited && stdscr) return stdscr;
#ifdef SGX_HOST_TEST
    LINES = 30;
    COLS = 80;
    memset(g_host_cp, 0, sizeof g_host_cp);
    memset(g_host_attr, 0, sizeof g_host_attr);
#else
    if (sgx->text_rows && sgx->text_cols) {
        int r = (int)sgx->text_rows();
        int c = (int)sgx->text_cols();
        if (r > SG_MAX_ROWS) r = SG_MAX_ROWS;
        if (c > SG_MAX_COLS) c = SG_MAX_COLS;
        if (r > 0) LINES = r;
        if (c > 0) COLS = c;
    }
    sgx->key_clear();
#endif
    const size_t ncells = (size_t)LINES * (size_t)COLS;
    g_newscr = (sg_cell_t *)sgc_alloc(ncells * sizeof(sg_cell_t));
    g_phys = (sg_cell_t *)sgc_alloc(ncells * sizeof(sg_cell_t));
    if (!g_newscr || !g_phys) {
        sgc_free(g_newscr); g_newscr = NULL;
        sgc_free(g_phys); g_phys = NULL;
        return NULL;
    }
    for (int i = 0; i < SG_MAX_PAIRS; i++) {
        g_pair_fg[i] = COLOR_WHITE;
        g_pair_bg[i] = COLOR_BLACK;
    }
    for (size_t i = 0; i < ncells; i++) {
        g_newscr[i].cp = ' ';
        g_newscr[i].attr = A_NORMAL;
        g_phys[i].cp = 0xFFFFFFFFu;
        g_phys[i].attr = 0xFFFFFFFFu;
    }
    g_force_full = true;
    g_inited = true;
    g_echo = true;
    g_color_on = false;
    g_unget_n = 0;
    stdscr = newwin(LINES, COLS, 0, 0);
    curscr = stdscr;
    return stdscr;
}

int endwin(void) {
    if (!g_inited) return ERR;
    if (stdscr) {
        delwin(stdscr);
        stdscr = NULL;
        curscr = NULL;
    }
    sgc_free(g_newscr); g_newscr = NULL;
    sgc_free(g_phys); g_phys = NULL;
    g_inited = false;
#ifndef SGX_HOST_TEST
    if (sgx->text_clear) sgx->text_clear(SGX_T_FG(7) | SGX_T_BG(0));
#endif
    return OK;
}

bool isendwin(void) { return !g_inited; }

// ---- ウィンドウ ----
WINDOW *newwin(int nlines, int ncols, int begin_y, int begin_x) {
    if (nlines <= 0) nlines = LINES - begin_y;
    if (ncols <= 0) ncols = COLS - begin_x;
    if (nlines <= 0 || ncols <= 0) return NULL;
    WINDOW *w = (WINDOW *)sgc_alloc(sizeof(WINDOW));
    if (!w) return NULL;
    memset(w, 0, sizeof *w);
    w->beg_y = begin_y;
    w->beg_x = begin_x;
    w->max_y = nlines;
    w->max_x = ncols;
    w->bkgd_ch = ' ';
    w->timeout_ms = -1;
    w->dirty = true;
    w->cells = (sg_cell_t *)sgc_alloc((size_t)nlines * (size_t)ncols * sizeof(sg_cell_t));
    if (!w->cells) { sgc_free(w); return NULL; }
    werase(w);
    return w;
}

WINDOW *subwin(WINDOW *orig, int nlines, int ncols, int begin_y, int begin_x) {
    (void)orig;
    return newwin(nlines, ncols, begin_y, begin_x);
}

WINDOW *derwin(WINDOW *orig, int nlines, int ncols, int begin_y, int begin_x) {
    if (!orig) return NULL;
    return newwin(nlines, ncols, orig->beg_y + begin_y, orig->beg_x + begin_x);
}

int delwin(WINDOW *win) {
    if (!win) return ERR;
    sgc_free(win->cells);
    sgc_free(win);
    return OK;
}

int mvwin(WINDOW *win, int y, int x) {
    if (!win || y < 0 || x < 0 || y + win->max_y > LINES || x + win->max_x > COLS)
        return ERR;
    win->beg_y = y;
    win->beg_x = x;
    win->dirty = true;
    return OK;
}

int touchwin(WINDOW *win) {
    if (!win) return ERR;
    win->dirty = true;
    return OK;
}

// ---- 描画 & 差分更新 ----
int wnoutrefresh(WINDOW *win) {
    if (!win) return ERR;
    for (int r = 0; r < win->max_y; r++) {
        int sy = win->beg_y + r;
        if (sy < 0 || sy >= LINES) continue;
        for (int c = 0; c < win->max_x; c++) {
            int sx = win->beg_x + c;
            if (sx < 0 || sx >= COLS) continue;
            g_newscr[sy * COLS + sx] = win->cells[r * win->max_x + c];
        }
    }
    win->dirty = false;
    return OK;
}

int doupdate(void) {
    if (!g_inited) return ERR;
    for (int y = 0; y < LINES; y++) {
        for (int x = 0; x < COLS; x++) {
            int idx = y * COLS + x;
            sg_cell_t nc = g_newscr[idx];
            if (nc.cp == 0u) {
                // 全角文字の後半セル（前半の text_put で描画済み）
                g_phys[idx] = nc;
                continue;
            }
            if (!g_force_full &&
                g_phys[idx].cp == nc.cp && g_phys[idx].attr == nc.attr) {
                continue;
            }
            uint32_t sa = attr_to_sgx(nc.attr);
            uint32_t cp = (nc.attr & A_INVIS) ? ' ' : nc.cp;
#ifdef SGX_HOST_TEST
            g_host_cp[idx] = cp;
            g_host_attr[idx] = sa;
#else
            sgx->text_put((unsigned)x, (unsigned)y, cp, sa);
#endif
            g_phys[idx] = nc;
        }
    }
    g_force_full = false;
    return OK;
}

int wrefresh(WINDOW *win) {
    if (wnoutrefresh(win) != OK) return ERR;
    return doupdate();
}
int refresh(void) { return wrefresh(stdscr); }

int werase(WINDOW *win) {
    if (!win) return ERR;
    uint32_t ch = (win->bkgd_ch & 0xFFu) ? (win->bkgd_ch & 0xFFu) : ' ';
    attr_t at = (win->bkgd_ch & ~0xFFu) ? (win->bkgd_ch & ~0xFFu) : win->attrs;
    for (int i = 0; i < win->max_y * win->max_x; i++) {
        win->cells[i].cp = ch;
        win->cells[i].attr = at;
    }
    win->cur_y = 0;
    win->cur_x = 0;
    win->dirty = true;
    return OK;
}
int erase(void) { return werase(stdscr); }

int wclear(WINDOW *win) {
    g_force_full = true;
    return werase(win);
}
int clear(void) { return wclear(stdscr); }

int wclrtoeol(WINDOW *win) {
    if (!win) return ERR;
    for (int c = win->cur_x; c < win->max_x; c++) {
        win->cells[win->cur_y * win->max_x + c].cp = ' ';
        win->cells[win->cur_y * win->max_x + c].attr = win->attrs;
    }
    win->dirty = true;
    return OK;
}
int clrtoeol(void) { return wclrtoeol(stdscr); }

int wclrtobot(WINDOW *win) {
    if (!win) return ERR;
    wclrtoeol(win);
    for (int r = win->cur_y + 1; r < win->max_y; r++) {
        for (int c = 0; c < win->max_x; c++) {
            win->cells[r * win->max_x + c].cp = ' ';
            win->cells[r * win->max_x + c].attr = win->attrs;
        }
    }
    win->dirty = true;
    return OK;
}
int clrtobot(void) { return wclrtobot(stdscr); }

int wmove(WINDOW *win, int y, int x) {
    if (!win || y < 0 || y >= win->max_y || x < 0 || x >= win->max_x) return ERR;
    win->cur_y = y;
    win->cur_x = x;
    return OK;
}
int move(int y, int x) { return wmove(stdscr, y, x); }
int getcury(const WINDOW *win) { return win ? win->cur_y : ERR; }
int getcurx(const WINDOW *win) { return win ? win->cur_x : ERR; }
int getmaxy(const WINDOW *win) { return win ? win->max_y : ERR; }
int getmaxx(const WINDOW *win) { return win ? win->max_x : ERR; }
int getbegy(const WINDOW *win) { return win ? win->beg_y : ERR; }
int getbegx(const WINDOW *win) { return win ? win->beg_x : ERR; }

int scrollok(WINDOW *win, bool bf) {
    if (!win) return ERR;
    win->scroll_ok = bf;
    return OK;
}

int wscrl(WINDOW *win, int n) {
    if (!win || !win->scroll_ok) return ERR;
    if (n == 0) return OK;
    if (n > 0) {
        if (n >= win->max_y) return werase(win);
        memmove(win->cells, win->cells + n * win->max_x,
                (size_t)(win->max_y - n) * (size_t)win->max_x * sizeof(sg_cell_t));
        for (int r = win->max_y - n; r < win->max_y; r++) {
            for (int c = 0; c < win->max_x; c++) {
                win->cells[r * win->max_x + c].cp = ' ';
                win->cells[r * win->max_x + c].attr = win->attrs;
            }
        }
    } else {
        int d = -n;
        if (d >= win->max_y) return werase(win);
        memmove(win->cells + d * win->max_x, win->cells,
                (size_t)(win->max_y - d) * (size_t)win->max_x * sizeof(sg_cell_t));
        for (int r = 0; r < d; r++) {
            for (int c = 0; c < win->max_x; c++) {
                win->cells[r * win->max_x + c].cp = ' ';
                win->cells[r * win->max_x + c].attr = win->attrs;
            }
        }
    }
    win->dirty = true;
    return OK;
}
int scroll(WINDOW *win) { return wscrl(win, 1); }

static void win_newline(WINDOW *win) {
    win->cur_x = 0;
    if (win->cur_y + 1 < win->max_y) {
        win->cur_y++;
    } else if (win->scroll_ok) {
        wscrl(win, 1);
    }
}

static int win_put_cp(WINDOW *win, uint32_t cp, attr_t at) {
    if (!win) return ERR;
    if (cp == '\n') { win_newline(win); return OK; }
    if (cp == '\r') { win->cur_x = 0; return OK; }
    if (cp == '\t') {
        int next = (win->cur_x + 8) & ~7;
        while (win->cur_x < next && win->cur_x < win->max_x)
            win_put_cp(win, ' ', at);
        return OK;
    }
    int w = cp_width(cp) * ((at & A_SG_DW) ? 2 : 1);
    if (win->cur_x + w > win->max_x) {
        win_newline(win);
    }
    if (win->cur_y >= win->max_y || win->cur_x >= win->max_x) return ERR;
    int idx = win->cur_y * win->max_x + win->cur_x;
    win->cells[idx].cp = cp;
    win->cells[idx].attr = at;
    for (int k = 1; k < w && win->cur_x + k < win->max_x; k++) {
        win->cells[idx + k].cp = 0u;
        win->cells[idx + k].attr = at;
    }
    win->cur_x += w;
    if (win->cur_x >= win->max_x) {
        if (win->cur_y + 1 < win->max_y || win->scroll_ok)
            win_newline(win);
        else
            win->cur_x = win->max_x - 1;
    }
    win->dirty = true;
    return OK;
}

int waddch(WINDOW *win, chtype ch) {
    if (!win) return ERR;
    // ACS_* や Unicode 拡張コードポイント (0x2000..0x2FFF) をそのまま通す
    if (ch >= 0x2000u && ch <= 0x2FFFu) {
        return win_put_cp(win, ch, win->attrs);
    }
    uint32_t cp = ch & 0xFFu;
    attr_t at = (ch & ~0xFFu) ? ((ch & ~0xFFu) | (win->attrs & A_COLOR)) : win->attrs;
    return win_put_cp(win, cp, at);
}
int addch(chtype ch) { return waddch(stdscr, ch); }
int mvwaddch(WINDOW *win, int y, int x, chtype ch) {
    return (wmove(win, y, x) == OK) ? waddch(win, ch) : ERR;
}
int mvaddch(int y, int x, chtype ch) { return mvwaddch(stdscr, y, x, ch); }

int waddnstr(WINDOW *win, const char *str, int n) {
    if (!win || !str) return ERR;
    int len = (int)strlen(str);
    if (n >= 0 && n < len) len = n;
    int pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        unsigned step = utf8_decode(str + pos, len - pos, &cp);
        if (step == 0) break;
        win_put_cp(win, cp, win->attrs);
        pos += (int)step;
    }
    return OK;
}
int waddstr(WINDOW *win, const char *str) { return waddnstr(win, str, -1); }
int addnstr(const char *str, int n) { return waddnstr(stdscr, str, n); }
int addstr(const char *str) { return waddnstr(stdscr, str, -1); }
int mvwaddnstr(WINDOW *win, int y, int x, const char *str, int n) {
    return (wmove(win, y, x) == OK) ? waddnstr(win, str, n) : ERR;
}
int mvwaddstr(WINDOW *win, int y, int x, const char *str) {
    return mvwaddnstr(win, y, x, str, -1);
}
int mvaddnstr(int y, int x, const char *str, int n) {
    return mvwaddnstr(stdscr, y, x, str, n);
}
int mvaddstr(int y, int x, const char *str) {
    return mvwaddnstr(stdscr, y, x, str, -1);
}

int vw_printw(WINDOW *win, const char *fmt, va_list ap) {
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    return waddstr(win, buf);
}
int wprintw(WINDOW *win, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vw_printw(win, fmt, ap);
    va_end(ap);
    return r;
}
int printw(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vw_printw(stdscr, fmt, ap);
    va_end(ap);
    return r;
}
int mvwprintw(WINDOW *win, int y, int x, const char *fmt, ...) {
    if (wmove(win, y, x) != OK) return ERR;
    va_list ap; va_start(ap, fmt);
    int r = vw_printw(win, fmt, ap);
    va_end(ap);
    return r;
}
int mvprintw(int y, int x, const char *fmt, ...) {
    if (wmove(stdscr, y, x) != OK) return ERR;
    va_list ap; va_start(ap, fmt);
    int r = vw_printw(stdscr, fmt, ap);
    va_end(ap);
    return r;
}

// ---- 属性・カラー ----
int wattron(WINDOW *win, attr_t attrs) {
    if (!win) return ERR;
    if (attrs & A_COLOR) win->attrs = (win->attrs & ~A_COLOR) | (attrs & A_COLOR);
    win->attrs |= (attrs & ~A_COLOR);
    return OK;
}
int wattroff(WINDOW *win, attr_t attrs) {
    if (!win) return ERR;
    if (attrs & A_COLOR) win->attrs &= ~A_COLOR;
    win->attrs &= ~(attrs & ~A_COLOR);
    return OK;
}
int wattrset(WINDOW *win, attr_t attrs) {
    if (!win) return ERR;
    win->attrs = attrs;
    return OK;
}
int attron(attr_t attrs) { return wattron(stdscr, attrs); }
int attroff(attr_t attrs) { return wattroff(stdscr, attrs); }
int attrset(attr_t attrs) { return wattrset(stdscr, attrs); }

int wbkgd(WINDOW *win, chtype ch) {
    if (!win) return ERR;
    win->bkgd_ch = ch;
    attr_t at = ch & ~0xFFu;
    for (int i = 0; i < win->max_y * win->max_x; i++) {
        if (at) win->cells[i].attr = at;
    }
    win->dirty = true;
    return OK;
}
int bkgd(chtype ch) { return wbkgd(stdscr, ch); }

bool has_colors(void) { return true; }
int start_color(void) { g_color_on = true; return OK; }
int init_pair(short pair, short f, short b) {
    if (pair <= 0 || pair >= SG_MAX_PAIRS) return ERR;
    g_pair_fg[pair] = (short)(f & 15);
    g_pair_bg[pair] = (short)(b & 15);
    return OK;
}
int pair_content(short pair, short *f, short *b) {
    if (pair < 0 || pair >= SG_MAX_PAIRS) return ERR;
    if (f) *f = g_pair_fg[pair];
    if (b) *b = g_pair_bg[pair];
    return OK;
}

// ---- 罫線 ----
int wborder(WINDOW *win, chtype ls, chtype rs, chtype ts, chtype bs,
            chtype tl, chtype tr, chtype bl, chtype br) {
    if (!win || win->max_y < 2 || win->max_x < 2) return ERR;
    if (!ls) ls = ACS_VLINE;
    if (!rs) rs = ACS_VLINE;
    if (!ts) ts = ACS_HLINE;
    if (!bs) bs = ACS_HLINE;
    if (!tl) tl = ACS_ULCORNER;
    if (!tr) tr = ACS_URCORNER;
    if (!bl) bl = ACS_LLCORNER;
    if (!br) br = ACS_LRCORNER;
    int my = win->max_y - 1, mx = win->max_x - 1;
    for (int x = 1; x < mx; x++) {
        win->cells[x].cp = ts; win->cells[x].attr = win->attrs;
        win->cells[my * win->max_x + x].cp = bs; win->cells[my * win->max_x + x].attr = win->attrs;
    }
    for (int y = 1; y < my; y++) {
        win->cells[y * win->max_x].cp = ls; win->cells[y * win->max_x].attr = win->attrs;
        win->cells[y * win->max_x + mx].cp = rs; win->cells[y * win->max_x + mx].attr = win->attrs;
    }
    win->cells[0].cp = tl; win->cells[0].attr = win->attrs;
    win->cells[mx].cp = tr; win->cells[mx].attr = win->attrs;
    win->cells[my * win->max_x].cp = bl; win->cells[my * win->max_x].attr = win->attrs;
    win->cells[my * win->max_x + mx].cp = br; win->cells[my * win->max_x + mx].attr = win->attrs;
    win->dirty = true;
    return OK;
}
int box(WINDOW *win, chtype verch, chtype horch) {
    return wborder(win, verch, verch, horch, horch, 0, 0, 0, 0);
}
int whline(WINDOW *win, chtype ch, int n) {
    if (!win) return ERR;
    if (!ch) ch = ACS_HLINE;
    int x = win->cur_x;
    for (int i = 0; i < n && x + i < win->max_x; i++) {
        win->cells[win->cur_y * win->max_x + x + i].cp = ch;
        win->cells[win->cur_y * win->max_x + x + i].attr = win->attrs;
    }
    win->dirty = true;
    return OK;
}
int hline(chtype ch, int n) { return whline(stdscr, ch, n); }
int mvwhline(WINDOW *win, int y, int x, chtype ch, int n) {
    return (wmove(win, y, x) == OK) ? whline(win, ch, n) : ERR;
}
int mvhline(int y, int x, chtype ch, int n) { return mvwhline(stdscr, y, x, ch, n); }
int wvline(WINDOW *win, chtype ch, int n) {
    if (!win) return ERR;
    if (!ch) ch = ACS_VLINE;
    int y = win->cur_y;
    for (int i = 0; i < n && y + i < win->max_y; i++) {
        win->cells[(y + i) * win->max_x + win->cur_x].cp = ch;
        win->cells[(y + i) * win->max_x + win->cur_x].attr = win->attrs;
    }
    win->dirty = true;
    return OK;
}
int vline(chtype ch, int n) { return wvline(stdscr, ch, n); }
int mvwvline(WINDOW *win, int y, int x, chtype ch, int n) {
    return (wmove(win, y, x) == OK) ? wvline(win, ch, n) : ERR;
}
int mvvline(int y, int x, chtype ch, int n) { return mvwvline(stdscr, y, x, ch, n); }

// ---- 入力モード ----
int cbreak(void) { return OK; }
int nocbreak(void) { return OK; }
int raw(void) { return OK; }
int noraw(void) { return OK; }
int echo(void) { g_echo = true; return OK; }
int noecho(void) { g_echo = false; return OK; }
int keypad(WINDOW *win, bool bf) { if (!win) return ERR; win->keypad_on = bf; return OK; }
int nodelay(WINDOW *win, bool bf) { if (!win) return ERR; win->timeout_ms = bf ? 0 : -1; return OK; }
void wtimeout(WINDOW *win, int delay) { if (win) win->timeout_ms = delay; }
void timeout(int delay) { wtimeout(stdscr, delay); }
int halfdelay(int tenths) { wtimeout(stdscr, tenths * 100); return OK; }
int curs_set(int visibility) { int old = g_cursor_vis; g_cursor_vis = visibility; return old; }

int ungetch(int ch) {
    if (g_unget_n >= SG_UNGET_MAX) return ERR;
    g_unget[g_unget_n++] = ch;
    return OK;
}

mmask_t mousemask(mmask_t newmask, mmask_t *oldmask) {
    if (oldmask) *oldmask = g_mouse_mask;
    g_mouse_mask = newmask;
    return newmask;
}
int getmouse(MEVENT *event) {
    if (!event) return ERR;
    *event = g_last_mouse;
    return OK;
}

#ifndef SGX_HOST_TEST
static int map_sgx_key(int raw, bool kp) {
    int k = raw & 0xFFFF;
    if (!kp) return k;
    if (k == SGX_KEY_UP) return KEY_UP;
    if (k == SGX_KEY_DOWN) return KEY_DOWN;
    if (k == SGX_KEY_LEFT) return KEY_LEFT;
    if (k == SGX_KEY_RIGHT) return KEY_RIGHT;
    if (k == SGX_KEY_HOME) return KEY_HOME;
    if (k == SGX_KEY_END) return KEY_END;
    if (k == SGX_KEY_PGUP) return KEY_PPAGE;
    if (k == SGX_KEY_PGDN) return KEY_NPAGE;
    if (k == SGX_KEY_INS) return KEY_IC;
    if (k == SGX_KEY_DEL) return KEY_DC;
    if (k == SGX_KEY_BS) return KEY_BACKSPACE;
    if (k >= SGX_KEY_F(1) && k <= SGX_KEY_F(12)) return KEY_F(k - SGX_KEY_F(0));
    return k;
}

static int poll_mouse_pad(void) {
    if (g_mouse_mask && sgx->mouse) {
        sgx_mouse_t m;
        sgx->mouse(&m);
        if (m.connected) {
            uint8_t diff = m.buttons ^ g_prev_mouse_btn;
            mmask_t bs = 0;
            if (diff & 1u) bs |= (m.buttons & 1u) ? BUTTON1_PRESSED : BUTTON1_RELEASED;
            if (diff & 2u) bs |= (m.buttons & 2u) ? BUTTON3_PRESSED : BUTTON3_RELEASED;
            if (diff & 4u) bs |= (m.buttons & 4u) ? BUTTON2_PRESSED : BUTTON2_RELEASED;
            if (m.wheel > g_prev_mouse_wheel) bs |= BUTTON4_PRESSED;
            else if (m.wheel < g_prev_mouse_wheel) bs |= BUTTON5_PRESSED;
            g_prev_mouse_btn = m.buttons;
            g_prev_mouse_wheel = m.wheel;
            if (bs & g_mouse_mask) {
                g_last_mouse.id = 0;
                g_last_mouse.x = (m.x * COLS) / 640;
                g_last_mouse.y = (m.y * LINES) / 480;
                if (g_last_mouse.x < 0) g_last_mouse.x = 0;
                if (g_last_mouse.x >= COLS) g_last_mouse.x = COLS - 1;
                if (g_last_mouse.y < 0) g_last_mouse.y = 0;
                if (g_last_mouse.y >= LINES) g_last_mouse.y = LINES - 1;
                g_last_mouse.z = 0;
                g_last_mouse.bstate = bs;
                return KEY_MOUSE;
            }
        }
    }
    if (g_pad_on && sgx->pad) {
        sgx_pad_t p;
        if (sgx->pad(0, &p) && p.connected) {
            uint32_t rise = p.buttons & ~g_prev_pad_btn;
            g_prev_pad_btn = p.buttons;
            uint8_t hat = p.hat;
            uint8_t prev_hat = g_prev_pad_hat;
            g_prev_pad_hat = hat;
            if (hat != prev_hat) {
                if (hat == 0) return KEY_PAD_UP;
                if (hat == 4) return KEY_PAD_DOWN;
                if (hat == 6) return KEY_PAD_LEFT;
                if (hat == 2) return KEY_PAD_RIGHT;
            }
            if (rise & (1u << 1)) return KEY_PAD_A;
            if (rise & (1u << 2)) return KEY_PAD_B;
            if (rise & (1u << 0)) return KEY_PAD_X;
            if (rise & (1u << 3)) return KEY_PAD_Y;
            if (rise & (1u << 4)) return KEY_PAD_L;
            if (rise & (1u << 5)) return KEY_PAD_R;
            if (rise & (1u << 8)) return KEY_PAD_SELECT;
            if (rise & (1u << 9)) return KEY_PAD_START;
        }
    }
    return ERR;
}
#endif

int wgetch(WINDOW *win) {
    if (!win) return ERR;
    if (win->dirty) wrefresh(win);
    if (g_unget_n > 0) return g_unget[--g_unget_n];
#ifdef SGX_HOST_TEST
    if (g_host_kh == g_host_kt) return ERR;
    int k = g_host_keys[g_host_kh];
    g_host_kh = (g_host_kh + 1) & 63;
    return k;
#else
    uint32_t t0 = sgx->ms();
    for (;;) {
        if (sgx->stop_requested()) return 27; // ESC
        int k = sgx->key(false);
        if (k >= 0) {
            int mk = map_sgx_key(k, win->keypad_on);
            if (g_echo && mk >= 0x20 && mk < 0x7F) {
                waddch(win, (chtype)mk);
                wrefresh(win);
            }
            return mk;
        }
        int ev = poll_mouse_pad();
        if (ev != ERR) return ev;
        if (win->timeout_ms == 0) return ERR;
        if (win->timeout_ms > 0 && (int)(sgx->ms() - t0) >= win->timeout_ms)
            return ERR;
        sgx->sleep_us(10000u);
    }
#endif
}
int getch(void) { return wgetch(stdscr); }
int mvwgetch(WINDOW *win, int y, int x) {
    return (wmove(win, y, x) == OK) ? wgetch(win) : ERR;
}
int mvgetch(int y, int x) { return mvwgetch(stdscr, y, x); }

int wgetnstr(WINDOW *win, char *str, int n) {
    if (!win || !str || n <= 0) return ERR;
    int len = 0;
    str[0] = '\0';
    for (;;) {
        int ch = wgetch(win);
        if (ch == ERR) return ERR;
        if (ch == '\r' || ch == '\n' || ch == KEY_ENTER) break;
        if (ch == 27) { str[0] = '\0'; return ERR; }
        if (ch == 8 || ch == 127 || ch == KEY_BACKSPACE) {
            if (len > 0) {
                len--;
                str[len] = '\0';
                if (g_echo && win->cur_x > 0) {
                    wmove(win, win->cur_y, win->cur_x - 1);
                    waddch(win, ' ');
                    wmove(win, win->cur_y, win->cur_x - 1);
                    wrefresh(win);
                }
            }
            continue;
        }
        if (ch >= 0x20 && ch < 0x7F && len < n - 1) {
            str[len++] = (char)ch;
            str[len] = '\0';
        }
    }
    return OK;
}
int getnstr(char *str, int n) { return wgetnstr(stdscr, str, n); }
int mvwgetnstr(WINDOW *win, int y, int x, char *str, int n) {
    return (wmove(win, y, x) == OK) ? wgetnstr(win, str, n) : ERR;
}
int mvgetnstr(int y, int x, char *str, int n) { return mvwgetnstr(stdscr, y, x, str, n); }

int beep(void) { return sg_beep_tone(72, 60); }
int flash(void) {
    g_force_full = true;
    doupdate();
    return OK;
}
int napms(int ms) {
    if (ms <= 0) return OK;
#ifndef SGX_HOST_TEST
    sgx->sleep_us((uint32_t)ms * 1000u);
#endif
    return OK;
}

// ==== sgnano 独自拡張 API ====
int sg_box_lines(WINDOW *win) {
    if (!win || win->max_y < 1 || win->max_x < 1) return ERR;
    int my = win->max_y - 1, mx = win->max_x - 1;
    for (int x = 0; x <= mx; x++) {
        win->cells[x].attr |= A_SG_OVERLINE;
        win->cells[my * win->max_x + x].attr |= A_UNDERLINE;
    }
    for (int y = 0; y <= my; y++) {
        win->cells[y * win->max_x].attr |= A_SG_LEFTLINE;
        win->cells[y * win->max_x + mx].attr |= A_SG_RIGHTLINE;
    }
    win->dirty = true;
    return OK;
}

int sg_set_transparent(WINDOW *win, bool on) {
    if (!win) return ERR;
    if (on) wattron(win, A_SG_BG_TRANS);
    else wattroff(win, A_SG_BG_TRANS);
    for (int i = 0; i < win->max_y * win->max_x; i++) {
        if (on) win->cells[i].attr |= A_SG_BG_TRANS;
        else win->cells[i].attr &= ~A_SG_BG_TRANS;
    }
    win->dirty = true;
    return OK;
}

void sg_pad_enable(bool on) { g_pad_on = on; }

const char *sg_ime_state(void) {
#ifdef SGX_HOST_TEST
    return "A";
#else
    return (sgx->ime_state) ? sgx->ime_state() : "A";
#endif
}

int sg_beep_tone(int midi_note, int duration_ms) {
#ifdef SGX_HOST_TEST
    (void)midi_note; (void)duration_ms;
    return OK;
#else
    if (!sgx->snd_open || !sgx->snd_note_on || !sgx->snd_note_off) return ERR;
    if (sgx->snd_open()) {
        if (sgx->snd_wave) sgx->snd_wave(0, SGX_WAVE_SQUARE);
        if (sgx->snd_volume) sgx->snd_volume(0, 80);
        sgx->snd_note_on(0, (unsigned)midi_note, 100);
        sgx->sleep_us((uint32_t)(duration_ms > 0 ? duration_ms : 50) * 1000u);
        sgx->snd_note_off(0);
    }
    return OK;
#endif
}

int sg_getstr_ime(WINDOW *win, int y, int x, char *buf, int maxlen) {
    if (!win || !buf || maxlen <= 1) return ERR;
    int len = (int)strlen(buf);
    if (len >= maxlen) len = maxlen - 1;
    buf[len] = '\0';
#ifdef SGX_HOST_TEST
    return mvwgetnstr(win, y, x, buf, maxlen);
#else
    for (;;) {
        wmove(win, y, x);
        wclrtoeol(win);
        waddstr(win, buf);
        wrefresh(win);
        if (sgx->ime_draw && sgx->ime_composing && sgx->ime_composing()) {
            unsigned abs_x = (unsigned)(win->beg_x + win->cur_x);
            unsigned abs_y = (unsigned)(win->beg_y + y);
            unsigned maxc = (abs_x < (unsigned)COLS) ? ((unsigned)COLS - abs_x) : 1u;
            sgx->ime_draw(abs_x, abs_y, maxc, attr_to_sgx(win->attrs));
            g_force_full = true;
        }
        int raw = sgx->key(true);
        if (raw < 0 || sgx->stop_requested()) return ERR;
        if (sgx->ime_key) {
            char commit[128];
            commit[0] = '\0';
            if (sgx->ime_key(raw, commit, sizeof commit)) {
                int cl = (int)strlen(commit);
                if (cl > 0 && len + cl < maxlen) {
                    memcpy(buf + len, commit, (size_t)cl);
                    len += cl;
                    buf[len] = '\0';
                }
                g_force_full = true;
                continue;
            }
        }
        int k = raw & 0xFFFF;
        if (k == SGX_KEY_ENTER || k == '\n') return OK;
        if (k == SGX_KEY_ESC) {
            if (sgx->ime_cancel) sgx->ime_cancel();
            return ERR;
        }
        if (k == SGX_KEY_BS || k == SGX_KEY_DEL) {
            if (len > 0) {
                // UTF-8 1 文字ぶん戻す
                len--;
                while (len > 0 && (((uint8_t)buf[len] & 0xC0u) == 0x80u)) len--;
                buf[len] = '\0';
            }
            continue;
        }
        if (k >= 0x20 && k < 0x7F && len + 1 < maxlen) {
            buf[len++] = (char)k;
            buf[len] = '\0';
        }
    }
#endif
}
