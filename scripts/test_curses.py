#!/usr/bin/env python3
"""sgcurses (sdk/sgx/sgx_curses.c) のホスト単体テスト (ASan + UBSan)。"""

import os
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CURSES_C = os.path.join(REPO, "sdk", "sgx", "sgx_curses.c")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")

DRIVER_C = r'''
#include <curses.h>
#include <sgx_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        g_fail++; \
    } \
} while (0)

static void test_init_and_basic_draw(void) {
    WINDOW *w = initscr();
    CHECK(w != NULL && w == stdscr, "initscr returns stdscr");
    CHECK(!isendwin(), "not endwin after initscr");
    CHECK(LINES == 30 && COLS == 80, "default host screen size 80x30");

    mvaddstr(1, 2, "Hello");
    refresh();

    uint32_t cp = 0, attr = 0;
    CHECK(sg_host_vram_get(1, 2, &cp, &attr) && cp == 'H', "cell (1,2) == 'H'");
    CHECK(sg_host_vram_get(1, 6, &cp, &attr) && cp == 'o', "cell (1,6) == 'o'");

    int y = -1, x = -1;
    getyx(stdscr, y, x);
    CHECK(y == 1 && x == 7, "cursor moved to (1,7)");
}

static void test_colors_and_sg_attrs(void) {
    CHECK(has_colors(), "has_colors is true");
    CHECK(start_color() == OK, "start_color OK");
    CHECK(init_pair(1, COLOR_CYAN, COLOR_BLUE) == OK, "init_pair(1, cyan, blue)");

    short f = -1, b = -1;
    CHECK(pair_content(1, &f, &b) == OK && f == COLOR_CYAN && b == COLOR_BLUE, "pair_content");

    attrset(COLOR_PAIR(1) | A_BOLD | A_UNDERLINE | A_SG_OVERLINE | A_SG_STRIKE);
    mvaddch(2, 0, 'X');
    refresh();

    uint32_t cp = 0, attr = 0;
    CHECK(sg_host_vram_get(2, 0, &cp, &attr), "read (2,0)");
    CHECK(cp == 'X', "cp == 'X'");
    CHECK((attr & 0x0Fu) == (uint32_t)(COLOR_CYAN + 8), "bold adds +8 to fg");
    CHECK(((attr >> 4) & 0x0Fu) == (uint32_t)COLOR_BLUE, "bg == COLOR_BLUE");
    CHECK((attr & SGX_T_UNDER) != 0, "A_UNDERLINE -> SGX_T_UNDER");
    CHECK((attr & SGX_T_OVER) != 0, "A_SG_OVERLINE -> SGX_T_OVER");
    CHECK((attr & SGX_T_STRIKE) != 0, "A_SG_STRIKE -> SGX_T_STRIKE");

    // Reverse sets SGX_T_REVERSE
    attrset(COLOR_PAIR(1) | A_REVERSE);
    mvaddch(2, 1, 'R');
    refresh();
    CHECK(sg_host_vram_get(2, 1, &cp, &attr), "read (2,1)");
    CHECK((attr & SGX_T_REVERSE) != 0, "A_REVERSE -> SGX_T_REVERSE");

    // Double size & rotation
    attrset(A_SG_DOUBLE | A_SG_ROT90);
    mvaddch(2, 2, 'D');
    refresh();
    CHECK(sg_host_vram_get(2, 2, &cp, &attr), "read (2,2)");
    CHECK((attr & (SGX_T_DH | SGX_T_DW)) == (SGX_T_DH | SGX_T_DW), "A_SG_DOUBLE -> DH|DW");
    CHECK((attr & SGX_T_ROT270) == SGX_T_ROT90, "A_SG_ROT90 -> SGX_T_ROT90");

    attrset(A_NORMAL);
}

static void test_utf8_wide(void) {
    // "あ" (U+3042, 2 cells), 'A' (1 cell), "漢" (U+6F22, 2 cells)
    mvaddstr(4, 0, "\xe3\x81\x82" "A" "\xe6\xbc\xa2");
    refresh();

    uint32_t cp = 0, attr = 0;
    CHECK(sg_host_vram_get(4, 0, &cp, &attr) && cp == 0x3042u, "col 0 == U+3042");
    CHECK(sg_host_vram_get(4, 2, &cp, &attr) && cp == 'A', "col 2 == 'A' (wide char took 2 cols)");
    CHECK(sg_host_vram_get(4, 3, &cp, &attr) && cp == 0x6F22u, "col 3 == U+6F22");

    int y = 0, x = 0;
    getyx(stdscr, y, x);
    CHECK(y == 4 && x == 5, "cursor after wide string at col 5");
}

static void test_windows_and_sg_box_lines(void) {
    WINDOW *w = newwin(5, 10, 10, 20);
    CHECK(w != NULL, "newwin(5,10,10,20)");
    CHECK(getmaxy(w) == 5 && getmaxx(w) == 10, "getmaxy/getmaxx");
    CHECK(getbegy(w) == 10 && getbegx(w) == 20, "getbegy/getbegx");

    mvwaddstr(w, 0, 0, "TopLeft");
    sg_box_lines(w);
    sg_set_transparent(w, true);
    wrefresh(w);

    uint32_t cp = 0, attr = 0;
    // Top-left corner (10,20): keeps 'T' and has OVERLINE | LEFTLINE | BG_TRANS
    CHECK(sg_host_vram_get(10, 20, &cp, &attr), "read top-left");
    CHECK(cp == 'T', "sg_box_lines preserves character 'T'");
    CHECK((attr & SGX_T_OVER) != 0, "top-left has OVER");
    CHECK((attr & SGX_T_LEFT_LINE) != 0, "top-left has LEFT_LINE");
    CHECK((attr & SGX_T_BG_TRANS) != 0, "sg_set_transparent sets BG_TRANS");

    // Bottom-right corner (14,29): UNDER | RIGHT_LINE
    CHECK(sg_host_vram_get(14, 29, &cp, &attr), "read bottom-right");
    CHECK((attr & SGX_T_UNDER) != 0, "bottom-right has UNDER");
    CHECK((attr & SGX_T_RIGHT_LINE) != 0, "bottom-right has RIGHT_LINE");

    // Move window
    CHECK(mvwin(w, 12, 25) == OK, "mvwin");
    CHECK(getbegy(w) == 12 && getbegx(w) == 25, "moved origin");

    // Standard box()
    WINDOW *b = newwin(4, 8, 18, 5);
    CHECK(b != NULL, "newwin for box");
    box(b, 0, 0);
    wrefresh(b);
    CHECK(sg_host_vram_get(18, 5, &cp, &attr) && cp == 0x250Cu, "box top-left ACS_ULCORNER");
    CHECK(sg_host_vram_get(18, 6, &cp, &attr) && cp == 0x2500u, "box top ACS_HLINE");
    CHECK(sg_host_vram_get(19, 5, &cp, &attr) && cp == 0x2502u, "box left ACS_VLINE");
    CHECK(sg_host_vram_get(21, 12, &cp, &attr) && cp == 0x2518u, "box bottom-right ACS_LRCORNER");

    CHECK(delwin(w) == OK, "delwin w");
    CHECK(delwin(b) == OK, "delwin b");
}

static void test_scroll_and_clear(void) {
    WINDOW *w = newwin(4, 12, 20, 40);
    CHECK(w != NULL, "newwin for scroll");
    scrollok(w, true);
    mvwaddstr(w, 0, 0, "LINE0");
    mvwaddstr(w, 1, 0, "LINE1");
    mvwaddstr(w, 2, 0, "LINE2");
    mvwaddstr(w, 3, 0, "LINE3");
    wscrl(w, 1);
    wrefresh(w);

    uint32_t cp = 0, attr = 0;
    CHECK(sg_host_vram_get(20, 44, &cp, &attr) && cp == '1', "scroll up: row 0 is now LINE1");
    CHECK(sg_host_vram_get(23, 40, &cp, &attr) && cp == ' ', "scroll up: bottom row cleared");

    wscrl(w, -1);
    wrefresh(w);
    CHECK(sg_host_vram_get(20, 40, &cp, &attr) && cp == ' ', "scroll down: top row cleared");
    CHECK(sg_host_vram_get(21, 44, &cp, &attr) && cp == '1', "scroll down: row 1 is LINE1");

    // clrtoeol
    wmove(w, 1, 2);
    wclrtoeol(w);
    wrefresh(w);
    CHECK(sg_host_vram_get(21, 41, &cp, &attr) && cp == 'I', "before clrtoeol kept");
    CHECK(sg_host_vram_get(21, 42, &cp, &attr) && cp == ' ', "after clrtoeol cleared");

    delwin(w);
}

static void test_input_and_printw(void) {
    // ungetch LIFO
    ungetch('a');
    ungetch('b');
    CHECK(getch() == 'b', "ungetch LIFO 1");
    CHECK(getch() == 'a', "ungetch LIFO 2");

    // Host key queue + getnstr with backspace
    sg_host_push_key('h');
    sg_host_push_key('i');
    sg_host_push_key('x');
    sg_host_push_key(KEY_BACKSPACE);
    sg_host_push_key('!');
    sg_host_push_key('\n');

    char buf[16];
    memset(buf, 0, sizeof(buf));
    CHECK(mvgetnstr(6, 0, buf, (int)sizeof(buf)) == OK, "mvgetnstr OK");
    CHECK(strcmp(buf, "hi!") == 0, "mvgetnstr result == 'hi!'");

    // printw
    mvprintw(7, 0, "val=%d %s", 42, "ok");
    refresh();
    uint32_t cp = 0, attr = 0;
    CHECK(sg_host_vram_get(7, 4, &cp, &attr) && cp == '4', "mvprintw '4'");
    CHECK(sg_host_vram_get(7, 5, &cp, &attr) && cp == '2', "mvprintw '2'");
    CHECK(sg_host_vram_get(7, 7, &cp, &attr) && cp == 'o', "mvprintw 'o'");

    // endwin
    CHECK(endwin() == OK, "endwin OK");
    CHECK(isendwin(), "isendwin true after endwin");
}

int main(void) {
    test_init_and_basic_draw();
    test_colors_and_sg_attrs();
    test_utf8_wide();
    test_windows_and_sg_box_lines();
    test_scroll_and_clear();
    test_input_and_printw();

    printf("test_curses: %d OK, %d NG\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix="sgcurses_test_") as td:
        drv = os.path.join(td, "test_curses_driver.c")
        exe = os.path.join(td, "test_curses_bin")
        with open(drv, "w", encoding="utf-8") as f:
            f.write(DRIVER_C)

        cmd = [
            "gcc", "-O1", "-g",
            "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DSGX_HOST_TEST",
            f"-I{INC_DIR}",
            drv, CURSES_C,
            "-o", exe,
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        r = subprocess.run([exe], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
