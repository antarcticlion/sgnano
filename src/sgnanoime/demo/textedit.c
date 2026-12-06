// ホスト用の小さなテキストエディタ。sgnano のテキスト画面シミュレータに
// 繋ぐときの見本（IME の状態と画面の出し方の対応）。
//
//   q / Ctrl-Q : 終わる
//   Enter      : 確定（変換中でなければ改行）
//   BS         : 変換中なら取り消し、そうでなければ 1 文字消す
//   Space      : 変換 / 次の候補（文節を選んでいればその文節）
//   ← / →      : 前の文節 / 次の文節
//   Shift+←/→  : 文節の右端を 1 語縮める / 広げる
//   ↑ / ↓      : 前の候補 / 次の候補
//   Ctrl-U     : いまの読み・表記をユーザー辞書に足す
//   Ctrl-L     : ユーザー辞書の一覧（Up/Down 選択、d 削除、Esc で戻る）
//   Esc        : 変換を取り消す
//
// S: は host_sd/ に写す。先に scripts/install_host_dict.sh を実行すること。
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

#include "sgnanoime.h"

#define DOC_MAX 8192

static char doc[DOC_MAX];
static size_t doc_len, cursor;
static bool user_view;
static int user_sel;
static struct termios saved_tio;

static void restore_term(void) {
    tcsetattr(STDIN_FILENO, TCSANOW, (&saved_tio));
}

static void raw_term(void) {
    struct termios t;
    tcgetattr(STDIN_FILENO, (&saved_tio));
    t = saved_tio;
    t.c_lflag &= (~(ICANON | ECHO));
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, (&t));
    atexit(restore_term);
}

static void doc_insert(const char *s, size_t n) {
    if ((n > ((DOC_MAX - doc_len) - 1)))
        n = (((DOC_MAX - doc_len) - 1));
    memmove(((doc + cursor) + n), (doc + cursor), (doc_len - cursor));
    memcpy((doc + cursor), s, n);
    doc_len += n;
    cursor += n;
    doc[doc_len] = '\0';
}

static size_t prev_char(size_t p) {
    if ((p == 0))
        return 0;
    p--;
    while (((p > 0) && (((unsigned char)doc[p] & 0xC0) == 0x80)))
        p--;
    return p;
}

static void doc_backspace(void) {
    if ((cursor == 0))
        return;
    size_t p = prev_char(cursor);
    memmove((doc + p), (doc + cursor), (doc_len - cursor));
    doc_len -= ((cursor - p));
    cursor = p;
    doc[doc_len] = '\0';
}

static int disp_width(const char *s) {
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)s; (*p);) {
        if (((*p) < 0x80)) {
            w += 1;
            p++;
        } else if ((((*p) & 0xE0) == 0xC0)) {
            w += 2;
            p += 2;
        } else if ((((*p) & 0xF0) == 0xE0)) {
            w += 2;
            p += 3;
        } else if ((((*p) & 0xF8) == 0xF0)) {
            w += 2;
            p += 4;
        } else {
            w += 1;
            p++;
        }
    }
    return w;
}

static void print_candidates(const char *const *list, int n, int sel,
                             int max_cols) {
    if ((n <= 0))
        return;
    int start = 0;
    for (;;) {
        int w = 0;
        for (int i = start; ((i <= sel) && (i < n)); (i++))
            w += ((disp_width(list[i]) + 1));
        if (((w <= max_cols) || (start >= sel)))
            break;
        start++;
    }
    int col = 0;
    if ((start > 0)) {
        printf("< ");
        col += 2;
    }
    for (int i = start; (i < n); (i++)) {
        const int w = disp_width(list[i]);
        if (((((col + w) + 1) > max_cols) && (i > start)))
            break;
        if ((i == sel))
            printf("\033[7m%s\033[0m", list[i]);
        else
            printf("%s", list[i]);
        col += w;
        if (((i + 1) < n)) {
            printf(" ");
            col++;
        }
    }
    if (((col + 2) <= max_cols))
        printf(" >");
}

static void draw_user_view(sgime_t *ime) {
    printf("\033[H\033[2J");
    printf("sgnanoime user dictionary  (%d)\n", sgime_user_count(ime));
    printf("Up/Down: select  d: delete  Ctrl-L / Esc: close  Ctrl-Q: quit\n");
    printf("------------------------------------------------------------\n");
    const int n = sgime_user_count(ime);
    if ((n == 0))
        printf("(empty)\n");
    for (int i = 0; ((i < n) && (i < 22)); (i++)) {
        if ((i == user_sel))
            printf("\033[7m");
        printf("  %2d  %s -> %s  (%d)\n", (i + 1), sgime_user_reading(ime, i),
               sgime_user_surface(ime, i), sgime_user_cost(ime, i));
        if ((i == user_sel))
            printf("\033[0m");
    }
    fflush(stdout);
}

static void draw(sgime_t *ime, const sgime_dict_t *dict) {
    if (user_view) {
        draw_user_view(ime);
        return;
    }
    printf("\033[H\033[2J");
    printf("sgnanoime textedit  %s  dict %s\n", sgime_version_string(),
           sgime_dict_revision(dict));
    printf(
        "q:quit Enter:commit BS:back Space:convert/next Left/Right:bunsetsu Shift+Left/Right:extend Up/Down:candidate Ctrl-U:user word Ctrl-L:user list\n");
    printf("------------------------------------------------------------\n");
    fwrite(doc, 1, cursor, stdout);
    printf("\033[7m");
    if ((cursor < doc_len)) {
        size_t n = 1;
        while ((((cursor + n) < doc_len) &&
                (((unsigned char)doc[(cursor + n)] & 0xC0) == 0x80)))
            n++;
        fwrite((doc + cursor), 1, n, stdout);
    } else {
        printf(" ");
    }
    printf("\033[0m");
    fwrite((doc + cursor), 1, (doc_len - cursor), stdout);
    printf("\n------------------------------------------------------------\n");

    if (sgime_is_converting(ime)) {
        printf("preedit: \033[4m%s\033[0m\n", sgime_preedit(ime));
        int nb = sgime_bunsetsu_count(ime, sgime_selected_candidate(ime));
        int sb = sgime_bunsetsu_selected(ime);
        printf("bunsetsu: ");
        for (int i = 0; (i < nb); (i++)) {
            if ((i == sb))
                printf("\033[7m");
            printf("%s",
                   sgime_bunsetsu_text(ime, sgime_selected_candidate(ime), i));
            if ((i == sb))
                printf("\033[0m");
            if (((i + 1) < nb))
                printf(" | ");
        }
        printf("\n");

        // 候補は画面の一番下の行に出す（出したら元に戻す）。
        struct winsize ws;
        int rows = 24, cols = 80;
        if ((ioctl(STDOUT_FILENO, TIOCGWINSZ, (&ws)) == 0)) {
            if ((ws.ws_row > 0))
                rows = ws.ws_row;
            if ((ws.ws_col > 0))
                cols = ws.ws_col;
        }
        printf("\0337\033[%d;1H\033[2K", rows);
        const char *list[64];
        int n, selected;
        if (((sb >= 0) && (sgime_bunsetsu_candidate_count(ime) > 0))) {
            n = sgime_bunsetsu_candidate_count(ime);
            selected = sgime_bunsetsu_candidate_selected(ime);
            if ((n > 64))
                n = 64;
            for (int i = 0; (i < n); (i++))
                list[i] = sgime_bunsetsu_candidate(ime, i);
        } else {
            n = sgime_candidate_count(ime);
            selected = sgime_selected_candidate(ime);
            if ((n > 64))
                n = 64;
            for (int i = 0; (i < n); (i++))
                list[i] = sgime_candidate(ime, i);
        }
        print_candidates(list, n, selected, ((cols > 90) ? 90 : (cols - 1)));
        printf("\0338");
    } else {
        printf("preedit: %s\n", sgime_preedit(ime));
    }
    fflush(stdout);
}

// 1 キー読む。special は矢印のとき 'A'/'B'/'C'/'D'。
static int read_key(uint32_t *cp, int *special, int *mods) {
    *special = 0;
    *mods = 0;
    unsigned char b;
    if ((read(STDIN_FILENO, (&b), 1) != 1))
        return -1;
    if ((b == 0x1B)) {
        unsigned char seq[10];
        int sn = 0;
        while ((sn < (int)sizeof seq)) {
            fd_set fds;
            struct timeval tv = {0, 20000};
            FD_ZERO((&fds));
            FD_SET(STDIN_FILENO, (&fds));
            if ((select((STDIN_FILENO + 1), (&fds), NULL, NULL, (&tv)) <= 0))
                break;
            unsigned char x;
            if ((read(STDIN_FILENO, (&x), 1) != 1))
                break;
            seq[(sn++)] = x;
            if ((((x >= 'A') && (x <= 'Z')) || (x == '~')))
                break;
        }
        if (((sn >= 2) && (seq[0] == '['))) {
            int params[4] = {0};
            int np = 0, val = 0, final = 0;
            bool have = false;
            for (int i = 1; (i < sn); (i++)) {
                const unsigned char c = seq[i];
                if ((c == ';')) {
                    if ((have && (np < 4)))
                        params[(np++)] = val;
                    val = 0;
                    have = false;
                } else if (((c >= '0') && (c <= '9'))) {
                    val = (((val * 10) + (c - '0')));
                    have = true;
                } else {
                    if ((have && (np < 4)))
                        params[(np++)] = val;
                    final = c;
                    break;
                }
            }
            if (final) {
                *special = final;
                for (int i = 0; (i < np); (i++))
                    if ((params[i] == 2))
                        *mods |= 1; // Shift
                return 0;
            }
        }
        *cp = 0x1B;
        return 1;
    }
    if ((b < 0x80)) {
        *cp = b;
        return 1;
    }
    int n = 0;
    uint32_t c = 0;
    if (((b & 0xE0) == 0xC0)) {
        c = ((b & 0x1F));
        n = 1;
    } else if (((b & 0xF0) == 0xE0)) {
        c = ((b & 0x0F));
        n = 2;
    } else if (((b & 0xF8) == 0xF0)) {
        c = ((b & 0x07));
        n = 3;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    for (int i = 0; (i < n); (i++)) {
        unsigned char x;
        if ((read(STDIN_FILENO, (&x), 1) != 1))
            return -1;
        if (((x & 0xC0) != 0x80)) {
            *cp = 0xFFFD;
            return 1;
        }
        c = (((c << 6) | (x & 0x3F)));
    }
    *cp = c;
    return ((n + 1));
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    setlocale(LC_ALL, "");

    sgime_io_t *io = sgime_io_host_open("host_sd");
    if ((!io)) {
        fprintf(stderr, "host io failed\n");
        return 1;
    }
    sgime_dict_t *dict = sgime_dict_open_io(io, SGIME_DICT_DEFAULT_PATH, NULL);
    if ((!dict)) {
        fprintf(stderr,
                "cannot load host_sd/SystemFiles/SgnanoIME/sgnanoime.dic\n"
                "run scripts/install_host_dict.sh first\n");
        sgime_io_host_dispose(io);
        return 1;
    }
    sgime_config_t cfg = {0};
    cfg.dict = dict;
    cfg.io = io;
    cfg.load_learning = true;
    cfg.autosave_learning = true;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "sgime_create failed\n");
        sgime_dict_close(dict);
        sgime_io_host_dispose(io);
        return 1;
    }

    raw_term();
    draw(ime, dict);
    for (;;) {
        uint32_t ch;
        int sp, mods;
        if ((read_key((&ch), (&sp), (&mods)) < 0))
            break;
        if (user_view) {
            const int n = sgime_user_count(ime);
            if ((ch == 0x11))
                break;
            if (((ch == 0x0C) || (ch == 0x1B))) {
                user_view = false;
                draw(ime, dict);
                continue;
            }
            if (((sp == 'A') && (user_sel > 0)))
                user_sel--;
            else if ((((sp == 'B') && (n > 0)) && ((user_sel + 1) < n)))
                user_sel++;
            else if (((((ch == 'd') || (ch == 0x7F)) || (ch == 0x08)) &&
                      (n > 0))) {
                sgime_user_remove(ime, user_sel);
                sgime_user_save(ime);
                if ((user_sel >= sgime_user_count(ime)))
                    user_sel = ((sgime_user_count(ime) - 1));
                if ((user_sel < 0))
                    user_sel = 0;
            }
            draw(ime, dict);
            continue;
        }
        if ((ch == 0x0C)) { // Ctrl-L: ユーザー辞書の一覧
            user_view = true;
            user_sel = 0;
            draw(ime, dict);
            continue;
        }
        if ((sp == 'C')) { // → / Shift+→
            if ((mods & 1))
                sgime_bunsetsu_extend_right(ime);
            else
                sgime_bunsetsu_next(ime);
            draw(ime, dict);
            continue;
        }
        if ((sp == 'D')) { // ← / Shift+←
            if ((mods & 1))
                sgime_bunsetsu_shrink_right(ime);
            else
                sgime_bunsetsu_prev(ime);
            draw(ime, dict);
            continue;
        }
        if ((sp == 'A')) { // ↑
            if ((sgime_bunsetsu_selected(ime) >= 0))
                sgime_bunsetsu_candidate_prev(ime);
            else
                sgime_key(ime, SGIME_KEY_PREV);
            draw(ime, dict);
            continue;
        }
        if ((sp == 'B')) { // ↓
            if ((sgime_bunsetsu_selected(ime) >= 0))
                sgime_bunsetsu_candidate_next(ime);
            else
                sgime_key(ime, SGIME_KEY_NEXT);
            draw(ime, dict);
            continue;
        }
        if ((ch == 0x11))
            break;          // Ctrl-Q
        if ((ch == 0x15)) { // Ctrl-U: ユーザー辞書へ
            if ((sgime_is_converting(ime) || sgime_preedit(ime)[0])) {
                const char *reading = sgime_reading(ime);
                const char *surface =
                    ((sgime_is_converting(ime)
                          ? sgime_candidate(ime, sgime_selected_candidate(ime))
                          : sgime_preedit(ime)));
                if (((reading && surface) &&
                     (sgime_user_add(ime, reading, surface, "名詞/普通名詞",
                                     3000) >= 0))) {
                    sgime_user_save(ime);
                    if (sgime_is_converting(ime))
                        sgime_convert(ime);
                }
            }
            draw(ime, dict);
            continue;
        }
        if (((ch == '\r') || (ch == '\n'))) {
            if ((sgime_is_converting(ime) || sgime_preedit(ime)[0])) {
                char commit[512];
                snprintf(commit, sizeof commit, "%s", sgime_preedit(ime));
                sgime_key(ime, SGIME_KEY_ENTER);
                doc_insert(commit, strlen(commit));
            } else {
                doc_insert("\n", 1);
            }
        } else if (((ch == 0x7F) || (ch == 0x08))) {
            if ((sgime_is_converting(ime) || sgime_preedit(ime)[0]))
                sgime_key(ime, SGIME_KEY_BACKSPACE);
            else
                doc_backspace();
        } else if ((ch == 0x1B)) {
            sgime_key(ime, SGIME_KEY_ESC);
        } else if ((ch == ' ')) {
            if (sgime_is_converting(ime)) {
                if ((sgime_bunsetsu_selected(ime) >= 0))
                    sgime_bunsetsu_candidate_next(ime);
                else
                    sgime_key(ime, SGIME_KEY_SPACE);
            } else if (sgime_preedit(ime)[0]) {
                sgime_key(ime, SGIME_KEY_SPACE);
            } else {
                doc_insert(" ", 1);
            }
        } else if ((ch == 0x0E)) { // Ctrl-N
            sgime_key(ime, SGIME_KEY_NEXT);
        } else if ((ch == 0x10)) { // Ctrl-P
            sgime_key(ime, SGIME_KEY_PREV);
        } else {
            sgime_key(ime, ch);
        }
        draw(ime, dict);
    }
    sgime_learn_save(ime);
    sgime_destroy(ime);
    sgime_dict_close(dict);
    sgime_io_host_dispose(io);
    printf("\n");
    return 0;
}
