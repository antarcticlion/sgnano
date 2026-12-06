// UART（コンソール）から1キーを読む。エスケープ列（ANSI / VT100）を keycode.h のコードに直す（2026-10-05）。
// ESC を受けたら、続きを少しだけ待つ（921600 baud なら1文字 11µs。端末は列をまとめて送るので 3ms あれば足りる）。
// 何も来なければ単独の ESC。知らない列は捨てる（-1）。
#include "input/ansikey.h"
#include "input/keycode.h"
#include "input/uartcon.h"

#include <stdio.h>
#include "pico/stdlib.h"

#define SEQ_WAIT_US 3000u

static int next(void) {
    return uartcon_getkey(SEQ_WAIT_US);
} // 【2026-10-23】UART のタスクが分けたキーの環から（uartcon.c）

// F1..F12 に Shift が付いていれば Shift+F のコードへ（xterm の修飾の値: 2 = Shift。ほかの修飾は無視）
static int with_mod(int k, unsigned mod) {
    if ((((mod == 2u) && (k >= KEY_F(1))) && (k <= KEY_F(12))))
        return KEY_SHIFT_F(((k - KEY_F(1)) + 1));
    return k;
}
// xterm の修飾の値（1 + bit0 Shift・bit1 Alt・bit2 Ctrl。Meta の bit3 は Alt と同じに）-> 修飾キーの印（2026-10-18）
static int mod_bits(unsigned mod) {
    if ((mod < 2u))
        return 0;
    const unsigned m = ((mod - 1u));
    return (((((m & 1u) ? KEY_MOD_SHIFT : 0) |
              (((m & 2u) || (m & 8u)) ? KEY_MOD_ALT : 0)) |
             ((m & 4u) ? KEY_MOD_CTRL : 0)));
}
// 文字 1 つ（エスケープ列でないもの）の修飾キーつきの形: 大文字は Shift、0x01〜0x1A（BS・Tab・Enter を除く）は Ctrl+英字、NUL は Ctrl+Space
static int plain_rich(int c) {
    if (((c >= 'A') && (c <= 'Z')))
        return (((c + 32) | KEY_MOD_SHIFT));
    if ((((((c >= 1) && (c <= 26)) && (c != KEY_BS)) && (c != KEY_TAB)) &&
         (c != KEY_ENTER)))
        return (((('a' + c) - 1) | KEY_MOD_CTRL));
    if ((c == 0))
        return ((' ' | KEY_MOD_CTRL));
    return c;
}

// "ESC [ 数字 ~" の数字 -> キー
static int tilde_key(unsigned n) {
    switch (n) {
    case 1:
    case 7:
        return KEY_HOME;
    case 2:
        return KEY_INS;
    case 3:
        return KEY_DEL;
    case 4:
    case 8:
        return KEY_END;
    case 5:
        return KEY_PGUP;
    case 6:
        return KEY_PGDN;
    case 11:
    case 12:
    case 13:
    case 14:
        return KEY_F(((int)n - 10)); // F1..F4（古い xterm）
    case 15:
        return KEY_F(5);
    case 17:
    case 18:
    case 19:
    case 20:
    case 21:
        return KEY_F(((int)n - 11)); // F6..F10
    case 23:
    case 24:
        return KEY_F(((int)n - 12)); // F11, F12
    case 29:
        return KEY_MENU; // xterm のメニューキー（ESC [ 29 ~、2026-11-14）
    case 32:
        return KEY_PRINT_SCREEN; // xterm などの PrintScreen（2026-10-29）
    default:
        return -1;
    }
}

static int final_key(int c) {
    switch (c) {
    case 'A':
        return KEY_UP;
    case 'B':
        return KEY_DOWN;
    case 'C':
        return KEY_RIGHT;
    case 'D':
        return KEY_LEFT;
    case 'H':
        return KEY_HOME;
    case 'F':
        return KEY_END;
    case 'P':
        return KEY_F(1);
    case 'Q':
        return KEY_F(2);
    case 'R':
        return KEY_F(3);
    case 'S':
        return KEY_F(4);
    default:
        return -1;
    }
}

static int unread_c = -1;

void ansikey_unread(int c) {
    unread_c = c;
}

// 1 キーを読む。今までの形を返し、*rich に修飾キーつきの形を入れる（2026-10-18）。無ければ -1
int ansikey_read2(int *rich) {
    int c = unread_c;
    if ((c < 0))
        c = uartcon_getkey(0);
    else
        unread_c = -1;
    if ((c < 0))
        return c;
    if ((c == 0)) {
        *rich = KEY_IME;
        return KEY_IME;
    } // Ctrl+Space（UART の NUL も USB と同じ IME キーに。2026-11-03）
    if ((c != KEY_ESC)) {
        *rich = plain_rich(c);
        return c;
    }
    const int c1 = next();
    if ((c1 < 0)) {
        *rich = KEY_ESC;
        return KEY_ESC;
    } // 単独の ESC
    if ((c1 == 'O')) {
        const int c2 = next();
        const int k = (((c2 < 0) ? -1 : final_key(c2)));
        *rich = k;
        return k;
    }                  // ESC O P = F1 など
    if ((c1 != '[')) { // ESC + 文字 = Alt + その文字（端末の Meta）
        if (((c1 >= 0x20) && (c1 < 0x7F))) {
            *rich = ((plain_rich(c1) | KEY_MOD_ALT));
            return c1;
        }
        if (((c1 >= 1) && (c1 <= 26))) {
            *rich = ((plain_rich(c1) | KEY_MOD_ALT));
            return c1;
        }
        return -1; // 知らない列
    }
    unsigned n = 0, first = 0, mod = 0;
    bool digits = false, semi = false;
    for (unsigned i = 0; (i < 8); (i++)) {
        const int d = next();
        if ((d < 0))
            return -1;
        if (((d >= '0') && (d <= '9'))) {
            n = (((n * 10u) + (unsigned)(d - '0')));
            digits = true;
            continue;
        }
        if ((d == ';')) {
            first = n;
            semi = true;
            n = 0;
            digits = false;
            continue;
        } // 修飾キーつき（ESC [ 24 ; 2 ~ など）
        if (semi)
            mod = n;
        if ((d == '~')) {
            if (((!semi) && (!digits)))
                return -1;
            const int k = tilde_key((semi ? first : n));
            if ((k < 0))
                return -1;
            *rich = ((k | mod_bits(mod)));
            return with_mod(k, mod);
        }
        const int k = final_key(d);
        if ((k < 0))
            return k;
        *rich = ((k | mod_bits(mod)));
        return with_mod(k, mod); // ESC [ 1 ; 2 P = Shift+F1
    }
    return -1;
}
int ansikey_read(void) {
    int r;
    return ansikey_read2((&r));
}

const char *key_name(int c) {
    static const char *const f[12] = {"F1", "F2", "F3", "F4",  "F5",  "F6",
                                      "F7", "F8", "F9", "F10", "F11", "F12"};
    static const char *const sf[12] = {"S-F1", "S-F2",  "S-F3",  "S-F4",
                                       "S-F5", "S-F6",  "S-F7",  "S-F8",
                                       "S-F9", "S-F10", "S-F11", "S-F12"};
    static const char *const nav[9] = {"Up",   "Down", "Left", "Right", "PgUp",
                                       "PgDn", "Home", "End",  "Ins"};
    if (((c >= KEY_F(1)) && (c <= KEY_F(12))))
        return f[(c - KEY_F(1))];
    if (((c >= KEY_SHIFT_F(1)) && (c <= KEY_SHIFT_F(12))))
        return sf[(c - KEY_SHIFT_F(1))];
    if (((c >= KEY_UP) && (c <= KEY_INS)))
        return nav[(c - KEY_UP)];
    switch (c) {
    case KEY_ENTER:
        return "Enter";
    case KEY_BS:
        return "BS";
    case KEY_TAB:
        return "Tab";
    case KEY_ESC:
        return "ESC";
    case KEY_DEL:
        return "Del";
    case KEY_PRINT_SCREEN:
        return "PrintScreen";
    case KEY_MENU:
        return "Menu";
    default:
        return NULL;
    }
}
