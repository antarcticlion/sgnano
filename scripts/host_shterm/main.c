// シェルの端末（src/shell/sh_term.c）をホストで動かす（2026-12-12）。
// 関数の表 SA のテキスト面を 30 行 x 80 桁のセル（字と属性）にまねて、
// 流し込んだバイト列のあとの
// 画面・属性・カーソル・端末の答え（DA・DSR）・バックログの行数を書き出す。
// 使い方: shterm 入力のファイル [塊の大きさ（0 = 丸ごと）]
// [乱数の種（塊の大きさを乱数に）]
//   入力の中の 0x01 'F' = そこで term_flush、0x01 'V' 数字 =
// バックログを見る（term_view_scroll）、
//   0x01 'R' = term_view_reset、0x01 'C' = term_clear_to_backlog、0x01 'E' =
// term_erase_below
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh.h"

#define ROWS 30u
#define COLS 80u
static uint32_t cell_cp[ROWS][COLS], cell_a[ROWS][COLS];
static unsigned puts_count;
static char replies[4096];
static int hint_x = -9, hint_y = -9;

static unsigned h_text_rows(void) {
    return ROWS;
}
static void h_text_clear(uint32_t attr) {
    for (unsigned r = 0; (r < ROWS); (r++))
        for (unsigned c = 0; (c < COLS); (c++)) {
            cell_cp[r][c] = ' ';
            cell_a[r][c] = attr;
        }
}
static unsigned h_text_put(unsigned col, unsigned row, uint32_t cp,
                           uint32_t attr) {
    puts_count++;
    if (((row >= ROWS) || (col >= COLS))) {
        printf("PUT OUT OF RANGE %u %u\n", row, col);
        return 1;
    }
    cell_cp[row][col] = cp;
    cell_a[row][col] = attr;
    return 1;
}
static uint16_t
h_pal(unsigned i) { // PC-98 の 16 色に近い並び（RGB555、R が下位）
    static const uint16_t p[16] = {
        0x0000, 0x0010, 0x0200, 0x0210, 0x4000, 0x4010, 0x4200, 0x6318,
        0x4210, 0x001F, 0x03E0, 0x03FF, 0x7C00, 0x7C1F, 0x7FE0, 0x7FFF};
    return p[(i & 15u)];
}
static void *h_psram_alloc(uint32_t n, uint32_t al) {
    (void)al;
    return calloc(1, n);
}
static void h_log(const char *s, unsigned n) {
    (void)s;
    (void)n;
}
static sgx_api_t api;
const sgx_api_t *SA = (&api);

void *sh_alloc(size_t n) {
    return calloc(1, n);
}
void sh_free(void *p) {
    free(p);
}
void sh_unget_keys(const char *s) {
    strncat(replies, s, ((sizeof replies - strlen(replies)) - 1));
}
unsigned text_cell_width(uint32_t cp) { // 全角の目安（フォント ROM の代わり）
    if ((((((((cp >= 0x1100) && (cp <= 0x115F)) ||
             ((cp >= 0x2E80) && (cp <= 0xA4CF))) ||
            ((cp >= 0xAC00) && (cp <= 0xD7A3))) ||
           ((cp >= 0xF900) && (cp <= 0xFAFF))) ||
          ((cp >= 0xFF00) && (cp <= 0xFF60))) ||
         ((cp >= 0xFFE0) && (cp <= 0xFFE6))))
        return 2;
    return 1;
}
void rbterm_set_cursor_hint(int x, int y) {
    hint_x = x;
    hint_y = y;
}

static uint32_t rnd = 1;
static uint32_t R(void) {
    rnd = (((rnd * 1103515245u) + 12345u));
    return ((rnd >> 8));
}

static void feed(const char *s, uint32_t n, unsigned chunk) {
    uint32_t i = 0;
    while ((i < n)) {
        uint32_t k = ((chunk ? chunk : (n - i)));
        if ((chunk == 0xFFFFu))
            k = ((1 + (R() % 7)));
        if ((k > (n - i)))
            k = ((n - i));
        term_out((s + i), k);
        i += k;
    }
}

int main(int argc, char **argv) {
    if ((argc < 2)) {
        fprintf(stderr, "usage: shterm input [chunk] [seed]\n");
        return 2;
    }
    unsigned chunk = (((argc > 2) ? (unsigned)atoi(argv[2]) : 0));
    if ((argc > 3)) {
        rnd = (uint32_t)atoi(argv[3]);
        chunk = 0xFFFFu;
    }
    api.text_rows = h_text_rows;
    api.text_clear = h_text_clear;
    api.text_put = h_text_put;
    api.text_palette_get = h_pal;
    api.psram_alloc = h_psram_alloc;
    api.log = h_log;
    FILE *f = fopen(argv[1], "rb");
    if ((!f))
        return 2;
    static char buf[1 << 20];
    const uint32_t n = (uint32_t)fread(buf, 1, sizeof buf, f);
    fclose(f);
    if ((!term_init())) {
        printf("term_init failed\n");
        return 1;
    }
    uint32_t a = 0;
    for (uint32_t i = 0; (i < n); (i++)) {
        if (((buf[i] != 0x01) || ((i + 1) >= n)))
            continue;
        feed((buf + a), (i - a), chunk);
        const char op = buf[(i + 1)];
        i++;
        if ((op == 'F'))
            term_flush();
        else if ((op == 'V')) {
            int v = 0;
            while (((((i + 1) < n) && (buf[(i + 1)] >= '0')) &&
                    (buf[(i + 1)] <= '9')))
                v = (((v * 10) + (buf[(++i)] - '0')));
            term_view_scroll(v);
        } else if ((op == 'R'))
            term_view_reset();
        else if ((op == 'C'))
            term_clear_to_backlog();
        else if ((op == 'E'))
            term_erase_below();
        a = ((i + 1));
    }
    feed((buf + a), (n - a), chunk);
    term_flush();
    unsigned cr = 0, cc = 0;
    term_cursor_pos((&cr), (&cc));
    printf("CURSOR %u %u HINT %d %d BACKLOG %u VIEW %d\n", cr, cc, hint_x,
           hint_y, term_backlog_lines(), (term_view_active() ? 1 : 0));
    printf("REPLY");
    for (const char *p = replies; (*p); (p++))
        printf(((((*p) < 0x20) || ((*p) > 0x7E)) ? " %02X" : " %c"),
               (unsigned char)(*p));
    printf("\n");
    for (unsigned r = 0; (r < ROWS); (r++)) {
        char line[COLS * 4 + 1];
        unsigned w = 0;
        int last = -1;
        for (unsigned c = 0; (c < COLS); (c++))
            if ((cell_cp[r][c] != ' '))
                last = (int)c;
        for (int c = 0; (c <= last); (c++)) {
            const uint32_t cp = cell_cp[r][c];
            if (((cp == 0xFFFFFFFFu) || (cp < 0x20))) {
                line[(w++)] = '?';
                continue;
            }
            if ((cp < 0x80))
                line[(w++)] = (char)cp;
            else if ((cp < 0x800)) {
                line[(w++)] = (char)(0xC0 | (cp >> 6));
                line[(w++)] = (char)(0x80 | (cp & 63));
            } else if ((cp < 0x10000)) {
                line[(w++)] = (char)(0xE0 | (cp >> 12));
                line[(w++)] = (char)(0x80 | ((cp >> 6) & 63));
                line[(w++)] = (char)(0x80 | (cp & 63));
            } else {
                line[(w++)] = (char)(0xF0 | (cp >> 18));
                line[(w++)] = (char)(0x80 | ((cp >> 12) & 63));
                line[(w++)] = (char)(0x80 | ((cp >> 6) & 63));
                line[(w++)] = (char)(0x80 | (cp & 63));
            }
        }
        line[w] = 0;
        printf("ROW %02u |%s|\n", r, line);
    }
    // 属性は、行ごとに (桁:属性) の変わり目だけ
    for (unsigned r = 0; (r < ROWS); (r++)) {
        uint32_t prev = 0xFFFFFFFFu;
        int any = 0;
        for (unsigned c = 0; (c < COLS); (c++))
            if ((cell_a[r][c] != prev)) {
                if ((!any))
                    printf("ATTR %02u", r);
                printf(" %u:%08X", c, cell_a[r][c]);
                prev = cell_a[r][c];
                any = 1;
            }
        if (any)
            printf("\n");
    }
    return 0;
}
