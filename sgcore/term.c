// シリアルの端末の層（2026-12-19）。sh_term.c（テキスト面に 1 セルずつ描く端
// 末）の代わりに、字とエスケープ列をそのまま相手の端末へ流す。シェルの行の編
// 集が要るのは「何行目・何桁目へ」の移動だけなので、カーソルの位置を数えて相
// 対の移動に直す。相手の画面の本当の行は分からないが、行の差は合っているので
// 描き直しはずれない
#include "sgcore.h"
#include <stdio.h>
#include <string.h>
#include "input/uartcon.h"
#include "pico/stdlib.h"
#include "shell/sh.h"

static unsigned rows = 24, cols = 80;
static unsigned cr = 23, cc; // いまの行・桁。始めはいちばん下の行とみなす
static bool pend;            // 右の端まで書いて、折り返しを待っている
static void (*ext_out)(void *user, const char *s, uint32_t n, bool err);
static void *ext_user;

// ---- 幅 ----
unsigned term_cell_width(uint32_t c) {
    static const struct {
        uint32_t lo, hi;
    } wide[] = {
        {0x1100, 0x115F},   {0x231A, 0x231B},   {0x2E80, 0x303E},
        {0x3041, 0xA4CF},   {0xA960, 0xA97F},   {0xAC00, 0xD7A3},
        {0xF900, 0xFAFF},   {0xFE30, 0xFE6F},   {0xFF00, 0xFF60},
        {0xFFE0, 0xFFE6},   {0x1F300, 0x1F64F}, {0x1F680, 0x1F6FF},
        {0x1F900, 0x1F9FF}, {0x20000, 0x3FFFD},
    };
    for (unsigned i = 0; (i < (sizeof wide / sizeof wide[0])); (i++))
        if (((c >= wide[i].lo) && (c <= wide[i].hi)))
            return 2;
    return 1;
}
unsigned text_cell_width(uint32_t c);
unsigned text_cell_width(uint32_t c) {
    return term_cell_width(c);
}

// ---- 流した字から位置を追う ----
static enum { GROUND, ESC, ESC_INT, CSI, STR, STR_ESC } st;
static unsigned par[8], npar;
static uint32_t u8_cp;
static unsigned u8_need;

static void down(void) {
    if (((cr + 1u) < rows))
        cr++;
}
static void put_char(uint32_t c) {
    const unsigned w = term_cell_width(c);
    if ((pend || ((cc + w) > cols))) {
        cc = 0;
        down();
        pend = false;
    }
    cc += w;
    if ((cc >= cols)) {
        cc = cols;
        pend = true;
    }
}
static unsigned arg(unsigned i, unsigned def) {
    return ((((i < npar) && par[i]) ? par[i] : def));
}
static unsigned clampu(unsigned v, unsigned max) {
    return (((v > max) ? max : v));
}
static void csi_done(char c) {
    const unsigned n = arg(0, 1);
    switch (c) {
    case 'A':
        cr -= clampu(n, cr);
        break;
    case 'B':
        cr = clampu((cr + n), (rows - 1u));
        break;
    case 'C':
        cc = clampu((cc + n), (cols - 1u));
        break;
    case 'D':
        cc -= clampu(n, cc);
        break;
    case 'G':
        cc = clampu((n - 1u), (cols - 1u));
        break;
    case 'd':
        cr = clampu((n - 1u), (rows - 1u));
        break;
    case 'H':
    case 'f':
        cr = clampu((n - 1u), (rows - 1u));
        cc = clampu((arg(1, 1) - 1u), (cols - 1u));
        break;
    default:
        return;
    }
    pend = false;
}
static void c0(uint32_t c) {
    if ((c == '\r')) {
        cc = 0;
        pend = false;
    } else if ((c == '\n')) {
        down();
        pend = false;
    } else if ((c == '\b')) {
        if (cc)
            cc--;
        pend = false;
    } else if ((c == '\t'))
        cc = clampu(((cc | 7u) + 1u), (cols - 1u));
}
static void track(uint32_t c) {
    if ((c == 0x1B)) {
        st = (((st == STR) ? STR_ESC : ESC));
        return;
    }
    switch (st) {
    case STR: // 窓の題など。BEL か ESC \ まで
        if ((c == 7))
            st = GROUND;
        return;
    case STR_ESC:
        st = (((c == '\\') ? GROUND : STR));
        return;
    case ESC:
        if ((c == '[')) {
            st = CSI;
            npar = 0;
            memset(par, 0, sizeof par);
        } else if (((c == ']') || (c == 'P')))
            st = STR;
        else
            st = ((((c >= 0x20) && (c <= 0x2F)) ? ESC_INT : GROUND));
        return;
    case ESC_INT:
        st = GROUND;
        return;
    case CSI:
        if (((c >= '0') && (c <= '9'))) {
            if ((!npar))
                npar = 1;
            if (((npar <= 8u) && (par[(npar - 1u)] < 10000u)))
                par[(npar - 1u)] =
                    (((par[(npar - 1u)] * 10u) + (c - '0')));
        } else if ((c == ';')) {
            npar = ((npar ? (npar + 1u) : 2u));
        } else if (((c >= 0x40) && (c <= 0x7E))) {
            st = GROUND;
            npar = clampu(npar, 8u);
            csi_done((char)c);
        }
        return;
    default:
        break;
    }
    if ((c < 0x20))
        c0(c);
    else if ((c != 0x7F))
        put_char(c);
}
static void track_byte(uint8_t b) {
    if ((u8_need && ((b & 0xC0u) == 0x80u))) {
        u8_cp = (((u8_cp << 6) | (b & 63u)));
        if (((--u8_need) == 0))
            track(u8_cp);
        return;
    }
    u8_need = 0;
    if ((b < 0x80u))
        track(b);
    else if (((b & 0xE0u) == 0xC0u)) {
        u8_cp = ((b & 31u));
        u8_need = 1;
    } else if (((b & 0xF0u) == 0xE0u)) {
        u8_cp = ((b & 15u));
        u8_need = 2;
    } else if (((b & 0xF8u) == 0xF0u)) {
        u8_cp = ((b & 7u));
        u8_need = 3;
    } else
        track(0xFFFD);
}

// ---- 出す ----
void term_out_nolog(const char *s, uint32_t n) {
    if (ext_out) {
        ext_out(ext_user, s, n, false);
        return;
    }
    for (uint32_t i = 0; (i < n); (i++))
        track_byte((uint8_t)s[i]);
    con_shell_write(s, n);
}
void term_out(const char *s, uint32_t n) {
    term_out_nolog(s, n);
}
void term_outs(const char *s) {
    term_out_nolog(s, (uint32_t)strlen(s));
}
void term_outs_nolog(const char *s) {
    term_outs(s);
}
void term_flush(void) {
}
void term_force_redraw(void) {
}
void term_set_ext_out(void (*fn)(void *user, const char *s, uint32_t n,
                                 bool err),
                      void *user) {
    ext_out = fn;
    ext_user = user;
}
void term_headless_init(void) {
}

// ---- 位置 ----
unsigned term_rows(void) {
    return rows;
}
unsigned term_cols(void) {
    return cols;
}
void term_cursor_pos(unsigned *row, unsigned *col) {
    *row = cr;
    *col = ((pend ? (cols - 1u) : cc));
}
void term_goto(unsigned row, unsigned col) {
    char t[40];
    const int d = (((int)row - (int)cr));
    int n = 0;
    if (d)
        n = snprintf(t, sizeof t, "\x1b[%d%c", ((d < 0) ? (-d) : d),
                     ((d < 0) ? 'A' : 'B'));
    n += snprintf((t + n), (sizeof t - (size_t)n), "\r");
    if (col)
        n += snprintf((t + n), (sizeof t - (size_t)n), "\x1b[%uC", col);
    term_out_nolog(t, (uint32_t)n);
}
void term_erase_below(void) {
    term_outs("\x1b[J");
}
// 画面を 1 行送る。いちばん下の行で改行すれば、相手の画面のどこにいても合う
void term_scroll_up_bottom(void) {
    term_goto((rows - 1u), 0);
    term_outs("\n");
}
void term_clear_to_backlog(void) {
    term_outs("\x1b[H\x1b[2J");
}
bool term_alt_enter(void) {
    term_outs("\x1b[?1049h\x1b[H\x1b[2J");
    return true;
}
void term_alt_leave(void) {
    term_outs("\x1b[?1049l");
    cr = ((rows - 1u)); // 戻った先の行は分からないので、また下の行とみなす
    cc = 0;
}
// 見返しは相手の端末のスクロールバックで
void term_view_scroll(int lines) {
    (void)lines;
}
void term_view_reset(void) {
}
bool term_view_active(void) {
    return false;
}
unsigned term_backlog_lines(void) {
    return 0;
}
void term_reply(const char *s) {
    (void)s;
}

void term_set_size(unsigned c, unsigned r) {
    if (((c >= 20u) && (c <= 400u)))
        cols = c;
    if (((r >= 4u) && (r <= 200u)))
        rows = r;
    cr = ((rows - 1u));
    cc = 0;
    pend = false;
}
// 端末に大きさを聞く: カーソルをずっと右下へ動かして、その位置を答えてもらう
bool term_ask_size(void) {
    con_key_clear();
    static const char q[] = "\x1b" "7\x1b[999;999H\x1b[6n\x1b" "8";
    con_shell_write(q, (sizeof q - 1u));
    unsigned v[2] = {0, 0}, k = 0;
    bool in = false;
    for (;;) {
        const int c = uartcon_getkey(300000);
        if ((c < 0))
            return false; // 答えない端末（か、つながっていない）
        if ((c == 0x1B)) {
            in = true;
            k = ((v[0] = ((v[1] = 0))));
        } else if ((!in))
            continue;
        else if (((c >= '0') && (c <= '9')))
            v[k] = (((v[k] * 10u) + (unsigned)(c - '0')));
        else if ((c == ';'))
            k = 1;
        else if ((c == 'R'))
            break;
        else if ((c != '['))
            in = false;
    }
    term_set_size(v[1], v[0]);
    return true;
}
bool term_init(void) {
    return true;
}
