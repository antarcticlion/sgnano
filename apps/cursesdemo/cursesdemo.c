// cursesdemo.c — sgcurses (sgnano 拡張 ncurses 互換ライブラリ) のデモ & セルフテスト
// 2026-12-14
//   通常起動: 倍角文字・回転文字・1px セル属性枠・16色パレット・UTF-8日本語・
//             内蔵 IME 入力・マウス/ゲームパッド・PT8211 ビープ音・透過背景のデモ
//   --selftest: 非対話で全 API を呼び出して描画・終了し "cursesdemo: selftest OK" を出力

#include <curses.h>
#include <sgx_api.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void draw_demo(WINDOW *w_left, WINDOW *w_right,
                      const char *ime_text, const char *last_ev,
                      bool trans_on) {
    int maxy = LINES;
    int maxx = COLS;

    // 背景クリア
    sg_set_transparent(stdscr, trans_on);
    werase(stdscr);

    // 1. 倍角タイトルバナー（2行分占有: 行 0..1）
    attrset(COLOR_PAIR(1) | A_BOLD | A_SG_DOUBLE);
    mvaddstr(0, 2, "sgcurses  sgnano ncurses");
    attrset(COLOR_PAIR(6));
    mvaddstr(0, 54, "Rot:");
    attrset(COLOR_PAIR(3) | A_SG_ROT90);
    mvaddstr(0, 59, "90");
    attrset(COLOR_PAIR(4) | A_SG_ROT180);
    mvaddstr(0, 62, "180");
    attrset(COLOR_PAIR(5) | A_SG_ROT270);
    mvaddstr(0, 66, "270");
    attrset(A_NORMAL);

    // 2. 左ウィンドウ: 標準 box() + 16色パレット + 属性一覧
    sg_set_transparent(w_left, trans_on);
    werase(w_left);
    wattrset(w_left, COLOR_PAIR(2));
    box(w_left, 0, 0);
    wattrset(w_left, COLOR_PAIR(1) | A_BOLD);
    mvwaddstr(w_left, 0, 2, " Standard box() & Attrs ");

    wattrset(w_left, A_NORMAL);
    mvwaddstr(w_left, 2, 2, "16-Color Palette:");
    for (int i = 0; i < 8; i++) {
        wattrset(w_left, COLOR_PAIR(10 + i));
        mvwprintw(w_left, 3, 2 + i * 4, " %d ", i);
        wattrset(w_left, COLOR_PAIR(10 + i) | A_BOLD);
        mvwprintw(w_left, 4, 2 + i * 4, " %X ", i + 8);
    }

    wattrset(w_left, A_NORMAL);
    mvwaddstr(w_left, 6, 2, "Normal text");
    wattrset(w_left, A_BOLD);
    mvwaddstr(w_left, 7, 2, "Bold / Bright (A_BOLD)");
    wattrset(w_left, A_UNDERLINE);
    mvwaddstr(w_left, 8, 2, "Underline (A_UNDERLINE)");
    wattrset(w_left, A_REVERSE);
    mvwaddstr(w_left, 9, 2, "Reverse (A_REVERSE)");
    wattrset(w_left, A_BLINK);
    mvwaddstr(w_left, 10, 2, "Blink (A_BLINK)");

    wattrset(w_left, COLOR_PAIR(5) | A_SG_OVERLINE);
    mvwaddstr(w_left, 12, 2, "Overline (A_SG_OVERLINE)");
    wattrset(w_left, COLOR_PAIR(3) | A_SG_STRIKE);
    mvwaddstr(w_left, 13, 2, "Strikeout (A_SG_STRIKE)");
    wattrset(w_left, COLOR_PAIR(6) | A_SG_DH);
    mvwaddstr(w_left, 14, 2, "Double Height (A_SG_DH)");
    wattrset(w_left, COLOR_PAIR(4) | A_SG_DW);
    mvwaddstr(w_left, 16, 2, "Double Width");
    wattrset(w_left, A_NORMAL);

    // 3. 右ウィンドウ: sg_box_lines() (1px セル属性枠・文字セル消費なし) + UTF-8 + IME
    sg_set_transparent(w_right, trans_on);
    werase(w_right);
    wattrset(w_right, COLOR_PAIR(5));
    sg_box_lines(w_right);

    wattrset(w_right, COLOR_PAIR(5) | A_BOLD);
    mvwaddstr(w_right, 0, 1, "sg_box_lines() 1px Frame + UTF-8");
    wattrset(w_right, A_NORMAL);
    mvwaddstr(w_right, 2, 1, "sgnano 独自拡張: セル属性線による");
    mvwaddstr(w_right, 3, 1, "1px枠線なので端の文字を潰しません。");
    mvwaddstr(w_right, 5, 1, "日本語全角・半角混在テスト:");
    wattrset(w_right, COLOR_PAIR(6));
    mvwaddstr(w_right, 6, 1, "漢字・ひらがな・カタカナ 12345 ABC");

    wattrset(w_right, COLOR_PAIR(4));
    mvwprintw(w_right, 8, 1, "IME State: [%s]", sg_ime_state());
    wattrset(w_right, A_NORMAL);
    mvwaddstr(w_right, 9, 1, "Input ('i' key to edit with IME):");
    wattrset(w_right, COLOR_PAIR(1) | A_UNDERLINE);
    mvwprintw(w_right, 10, 1, "%-34s", ime_text);

    wattrset(w_right, COLOR_PAIR(2));
    mvwprintw(w_right, 12, 1, "Transparent BG ('t'): %s", trans_on ? "ON " : "OFF");
    mvwprintw(w_right, 13, 1, "Screen Size: %dx%d", maxx, maxy);
    mvwprintw(w_right, 15, 1, "Last Event:");
    wattrset(w_right, COLOR_PAIR(6));
    mvwprintw(w_right, 16, 1, "%-35s", last_ev);
    wattrset(w_right, A_NORMAL);

    // 4. 下部ステータスバー
    if (maxy >= 24) {
        attrset(COLOR_PAIR(7) | A_REVERSE);
        mvhline(maxy - 1, 0, ' ', maxx);
        mvprintw(maxy - 1, 1,
                 "[i] IME Input  [b] Beep  [t] Transparent  [Mouse/Pad] Live  [q/ESC] Quit");
        attrset(A_NORMAL);
    }

    wnoutrefresh(stdscr);
    wnoutrefresh(w_left);
    wnoutrefresh(w_right);
    doupdate();
}

static int run_selftest(void) {
    if (!initscr()) return 1;
    cbreak();
    noecho();
    keypad(stdscr, true);
    curs_set(0);
    if (has_colors()) {
        start_color();
        init_pair(1, COLOR_CYAN, COLOR_BLACK);
        init_pair(2, COLOR_WHITE, COLOR_BLACK);
        init_pair(3, COLOR_RED, COLOR_BLACK);
        init_pair(4, COLOR_GREEN, COLOR_BLACK);
        init_pair(5, COLOR_CYAN, COLOR_BLACK);
        init_pair(6, COLOR_YELLOW, COLOR_BLACK);
        init_pair(7, COLOR_WHITE, COLOR_BLUE);
        for (int i = 0; i < 8; i++) {
            init_pair((short)(10 + i), (short)i, (i == COLOR_BLACK) ? COLOR_WHITE : COLOR_BLACK);
        }
    }
    int win_h = (LINES >= 22) ? 18 : (LINES - 4);
    if (win_h < 6) win_h = 6;
    WINDOW *w_left = newwin(win_h, 38, 3, 1);
    WINDOW *w_right = newwin(win_h, 38, 3, 41);
    if (!w_left || !w_right) {
        if (w_left) delwin(w_left);
        if (w_right) delwin(w_right);
        endwin();
        return 2;
    }

    draw_demo(w_left, w_right, "テスト入力 OK", "selftest mode", false);
    napms(300);

    // スクロールと透過切替のテスト
    scrollok(w_right, true);
    wscrl(w_right, 1);
    draw_demo(w_left, w_right, "テスト入力 OK", "transparent test", true);
    napms(150);

    delwin(w_left);
    delwin(w_right);
    endwin();

    fputs("cursesdemo: selftest OK\n", stdout);
    fflush(stdout);
    return 0;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    for (int i = 1; i < argc; i++) {
        if (argv[i] && strcmp(argv[i], "--selftest") == 0) {
            return run_selftest();
        }
    }

    if (!initscr()) return 1;
    cbreak();
    noecho();
    keypad(stdscr, true);
    curs_set(0);
    mousemask(ALL_MOUSE_EVENTS, NULL);
    sg_pad_enable(true);

    if (has_colors()) {
        start_color();
        init_pair(1, COLOR_CYAN, COLOR_BLACK);
        init_pair(2, COLOR_WHITE, COLOR_BLACK);
        init_pair(3, COLOR_RED, COLOR_BLACK);
        init_pair(4, COLOR_GREEN, COLOR_BLACK);
        init_pair(5, COLOR_CYAN, COLOR_BLACK);
        init_pair(6, COLOR_YELLOW, COLOR_BLACK);
        init_pair(7, COLOR_WHITE, COLOR_BLUE);
        for (int i = 0; i < 8; i++) {
            init_pair((short)(10 + i), (short)i, (i == COLOR_BLACK) ? COLOR_WHITE : COLOR_BLACK);
        }
    }

    int win_h = (LINES >= 22) ? 18 : (LINES - 4);
    if (win_h < 6) win_h = 6;
    WINDOW *w_left = newwin(win_h, 38, 3, 1);
    WINDOW *w_right = newwin(win_h, 38, 3, 41);
    if (!w_left || !w_right) {
        if (w_left) delwin(w_left);
        if (w_right) delwin(w_right);
        endwin();
        return 1;
    }

    char ime_text[64] = "こんにちは sgnano!";
    char last_ev[64] = "Ready (press any key)";
    bool trans_on = false;

    for (;;) {
        draw_demo(w_left, w_right, ime_text, last_ev, trans_on);
        int ch = wgetch(stdscr);
        if (ch == ERR) break;
        if (ch == 'q' || ch == 'Q' || ch == 27) break;

        if (ch == 't' || ch == 'T') {
            trans_on = !trans_on;
            snprintf(last_ev, sizeof(last_ev), "Transparent: %s", trans_on ? "ON" : "OFF");
        } else if (ch == 'b' || ch == 'B') {
            snprintf(last_ev, sizeof(last_ev), "Beep: C5-E5-G5");
            draw_demo(w_left, w_right, ime_text, last_ev, trans_on);
            sg_beep_tone(72, 70);
            sg_beep_tone(76, 70);
            sg_beep_tone(79, 100);
        } else if (ch == 'i' || ch == 'I') {
            curs_set(1);
            wattrset(w_right, COLOR_PAIR(6) | A_REVERSE);
            int rc = sg_getstr_ime(w_right, 10, 1, ime_text, (int)sizeof(ime_text));
            curs_set(0);
            snprintf(last_ev, sizeof(last_ev), "IME %s (len=%u)",
                     (rc == OK) ? "OK" : "Cancel", (unsigned)strlen(ime_text));
        } else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                snprintf(last_ev, sizeof(last_ev), "Mouse (%d,%d) b=0x%lx",
                         ev.x, ev.y, (unsigned long)ev.bstate);
            }
        } else if (ch >= KEY_PAD_UP && ch <= KEY_PAD_R) {
            static const char *const pad_names[] = {
                "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "START", "SELECT", "L", "R"
            };
            int idx = ch - KEY_PAD_UP;
            snprintf(last_ev, sizeof(last_ev), "Pad: %s", pad_names[idx]);
        } else if (ch >= 32 && ch < 127) {
            snprintf(last_ev, sizeof(last_ev), "Key: '%c' (%d)", ch, ch);
        } else {
            snprintf(last_ev, sizeof(last_ev), "Special Key: 0x%x", ch);
        }
    }

    delwin(w_left);
    delwin(w_right);
    endwin();
    return 0;
}
