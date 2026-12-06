// SGX 版のディスクデフラグ／エンフラグ（2026-11-03）。samples/ruby/defrag.rb・enfrag.rb を C へ移した。
// 画面モード 7 の 320x200x8 に、8x8 フォントで Windows 95 風の画面とクラスタ地図を描く。
// S: のデフラグ本体はファームの sysdisk（ABI 3.2）。1 回の step で 4KB を 1 つ書き、
// その間に地図を描き直すので、クラスタが動く様子がそのまま見える。
// defrag は D で前詰め（低いクラスタ）／後ろ詰め（高いクラスタ）を選べる。Z は空きクラスタの 0 クリア。
// キー: Enter/S = 実行、D = 向き（defrag だけ）、Z = 空きを 0（defrag だけ）、R = 描き直す、Q/ESC = 終わる
// 試験用の引数: --auto = 起動してすぐ実行、--back = 後ろ詰め、--hold = 終わって 600 フレーム見せる
#include "sgx_api.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#ifdef ENFRAG
#define APP_TITLE "Enfrag - S:"
#define APP_VERB "ENFRAG"
#define APP_DONE "Fragmentation Complete"
#define APP_LINE "2+ cluster files scattered."
#else
#define APP_TITLE "Disk Defragmenter - S:"
#define APP_VERB "DEFRAG"
#define APP_DONE "Defragmentation Complete"
#define APP_LINE "Drive S: was defragmented."
#endif

// ファームの font128 "normal"（' '..'~'、1 文字 8 バイト、1 ビット 1 点）。Ruby 版から写した
static const uint8_t font8[95][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, //
    {0x30, 0x30, 0x30, 0x20, 0x20, 0x00, 0x20, 0x00}, // !
    {0x50, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // "
    {0x50, 0xf8, 0x50, 0x50, 0x50, 0xf8, 0x50, 0x00}, // #
    {0x20, 0x78, 0xa0, 0x70, 0x28, 0xf0, 0x20, 0x00}, // $
    {0x00, 0xc8, 0xd0, 0x20, 0x58, 0x98, 0x00, 0x00}, // %
    {0x60, 0xa0, 0x40, 0xa0, 0xa8, 0x90, 0x78, 0x00}, // &
    {0x20, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // '
    {0x30, 0x40, 0x40, 0x40, 0x40, 0x40, 0x30, 0x00}, // (
    {0x60, 0x10, 0x10, 0x10, 0x10, 0x10, 0x60, 0x00}, // )
    {0x20, 0xa8, 0x70, 0x20, 0x70, 0xa8, 0x20, 0x00}, // *
    {0x00, 0x20, 0x20, 0xf8, 0x20, 0x20, 0x00, 0x00}, // +
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x10, 0x20}, // ,
    {0x00, 0x00, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x00}, // -
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00}, // .
    {0x00, 0x08, 0x10, 0x20, 0x40, 0x80, 0x00, 0x00}, // /
    {0x70, 0x88, 0x98, 0xa8, 0xc8, 0x88, 0x70, 0x00}, // 0
    {0x20, 0x60, 0x20, 0x20, 0x20, 0x20, 0xf8, 0x00}, // 1
    {0x70, 0x88, 0x08, 0x70, 0x80, 0x80, 0xf8, 0x00}, // 2
    {0x70, 0x88, 0x08, 0x70, 0x08, 0x88, 0x70, 0x00}, // 3
    {0x30, 0x50, 0x90, 0x90, 0xf8, 0x10, 0x10, 0x00}, // 4
    {0xf8, 0x80, 0x80, 0xf0, 0x08, 0x88, 0x70, 0x00}, // 5
    {0x70, 0x88, 0x80, 0xf0, 0x88, 0x88, 0x70, 0x00}, // 6
    {0xf8, 0x08, 0x10, 0x20, 0x20, 0x20, 0x20, 0x00}, // 7
    {0x70, 0x88, 0x88, 0x70, 0x88, 0x88, 0x70, 0x00}, // 8
    {0x70, 0x88, 0x88, 0x78, 0x08, 0x88, 0x70, 0x00}, // 9
    {0x00, 0x30, 0x30, 0x00, 0x00, 0x30, 0x30, 0x00}, // :
    {0x00, 0x30, 0x30, 0x00, 0x00, 0x30, 0x30, 0x60}, // ;
    {0x10, 0x20, 0x40, 0x80, 0x40, 0x20, 0x10, 0x00}, // <
    {0x00, 0x00, 0xf8, 0x00, 0xf8, 0x00, 0x00, 0x00}, // =
    {0x40, 0x20, 0x10, 0x08, 0x10, 0x20, 0x40, 0x00}, // >
    {0x70, 0x88, 0x08, 0x30, 0x20, 0x00, 0x30, 0x00}, // ?
    {0x70, 0x88, 0xa8, 0xa8, 0xb8, 0x80, 0x78, 0x00}, // @
    {0x70, 0x88, 0x88, 0xf8, 0x88, 0x88, 0x88, 0x00}, // A
    {0xf0, 0x88, 0x88, 0xf0, 0x88, 0x88, 0xf0, 0x00}, // B
    {0x70, 0x88, 0x80, 0x80, 0x80, 0x88, 0x70, 0x00}, // C
    {0xf0, 0x88, 0x88, 0x88, 0x88, 0x88, 0xf0, 0x00}, // D
    {0xf8, 0x80, 0x80, 0xf0, 0x80, 0x80, 0xf8, 0x00}, // E
    {0xf8, 0x80, 0x80, 0xf0, 0x80, 0x80, 0x80, 0x00}, // F
    {0x70, 0x88, 0x80, 0xb8, 0x88, 0x88, 0x78, 0x00}, // G
    {0x88, 0x88, 0x88, 0xf8, 0x88, 0x88, 0x88, 0x00}, // H
    {0x70, 0x20, 0x20, 0x20, 0x20, 0x20, 0x70, 0x00}, // I
    {0x08, 0x08, 0x08, 0x08, 0x08, 0x88, 0x70, 0x00}, // J
    {0x88, 0x90, 0xa0, 0xc0, 0xa0, 0x90, 0x88, 0x00}, // K
    {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0xf8, 0x00}, // L
    {0x88, 0xd8, 0xa8, 0x88, 0x88, 0x88, 0x88, 0x00}, // M
    {0x88, 0xc8, 0xc8, 0xa8, 0x98, 0x98, 0x88, 0x00}, // N
    {0x70, 0x88, 0x88, 0x88, 0x88, 0x88, 0x70, 0x00}, // O
    {0xf0, 0x88, 0x88, 0xf0, 0x80, 0x80, 0x80, 0x00}, // P
    {0x70, 0x88, 0x88, 0x88, 0xa8, 0x90, 0x68, 0x00}, // Q
    {0xf0, 0x88, 0x88, 0xf0, 0x88, 0x88, 0x88, 0x00}, // R
    {0x70, 0x88, 0x80, 0x70, 0x08, 0x88, 0x70, 0x00}, // S
    {0xf8, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00}, // T
    {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x70, 0x00}, // U
    {0x88, 0x88, 0x88, 0x50, 0x50, 0x20, 0x20, 0x00}, // V
    {0x88, 0x88, 0x88, 0x88, 0xa8, 0xd8, 0x88, 0x00}, // W
    {0x88, 0x88, 0x50, 0x20, 0x50, 0x88, 0x88, 0x00}, // X
    {0x88, 0x88, 0x50, 0x20, 0x20, 0x20, 0x20, 0x00}, // Y
    {0xf8, 0x08, 0x10, 0x20, 0x40, 0x80, 0xf8, 0x00}, // Z
    {0x70, 0x40, 0x40, 0x40, 0x40, 0x40, 0x70, 0x00}, // [
    {0x88, 0x88, 0x50, 0xf8, 0x20, 0xf8, 0x20, 0x00}, // backslash
    {0x70, 0x10, 0x10, 0x10, 0x10, 0x10, 0x70, 0x00}, // ]
    {0x20, 0x50, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00}, // ^
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x00}, // _
    {0x80, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00}, // `
    {0x00, 0x00, 0x68, 0x98, 0x88, 0x88, 0x78, 0x00}, // a
    {0x80, 0x80, 0xf0, 0x88, 0x88, 0x88, 0xf0, 0x00}, // b
    {0x00, 0x00, 0x70, 0x88, 0x80, 0x88, 0x70, 0x00}, // c
    {0x08, 0x08, 0x78, 0x88, 0x88, 0x88, 0x78, 0x00}, // d
    {0x00, 0x00, 0x70, 0x88, 0xf8, 0x80, 0x78, 0x00}, // e
    {0x10, 0x20, 0x20, 0xf8, 0x20, 0x20, 0x20, 0x00}, // f
    {0x00, 0x00, 0x78, 0x88, 0x88, 0x78, 0x08, 0xf0}, // g
    {0x80, 0x80, 0x80, 0xf0, 0x88, 0x88, 0x88, 0x00}, // h
    {0x20, 0x00, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00}, // i
    {0x08, 0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x70}, // j
    {0x80, 0x88, 0x90, 0xa0, 0xe0, 0x90, 0x88, 0x00}, // k
    {0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x30, 0x00}, // l
    {0x00, 0x00, 0xf0, 0xa8, 0xa8, 0xa8, 0xa8, 0x00}, // m
    {0x00, 0x00, 0xf0, 0x88, 0x88, 0x88, 0x88, 0x00}, // n
    {0x00, 0x00, 0x70, 0x88, 0x88, 0x88, 0x70, 0x00}, // o
    {0x00, 0xb0, 0xc8, 0x88, 0x88, 0xf0, 0x80, 0x80}, // p
    {0x00, 0x78, 0x88, 0x88, 0x78, 0x08, 0x08, 0x06}, // q
    {0x00, 0x00, 0xb8, 0xc0, 0x80, 0x80, 0x80, 0x00}, // r
    {0x00, 0x00, 0x78, 0x80, 0x70, 0x08, 0xf0, 0x00}, // s
    {0x20, 0x20, 0xf8, 0x20, 0x20, 0x20, 0x20, 0x00}, // t
    {0x00, 0x00, 0x88, 0x88, 0x88, 0x88, 0x78, 0x00}, // u
    {0x00, 0x00, 0x88, 0x88, 0x88, 0x50, 0x20, 0x00}, // v
    {0x00, 0x00, 0xa8, 0xa8, 0xa8, 0xa8, 0x58, 0x00}, // w
    {0x00, 0x00, 0x88, 0x50, 0x20, 0x50, 0x88, 0x00}, // x
    {0x00, 0x88, 0x88, 0x88, 0x78, 0x08, 0x08, 0xf0}, // y
    {0x00, 0x00, 0xf8, 0x10, 0x20, 0x40, 0xf8, 0x00}, // z
    {0x18, 0x20, 0x20, 0x40, 0x20, 0x20, 0x18, 0x00}, // {
    {0x20, 0x20, 0x20, 0x00, 0x20, 0x20, 0x20, 0x00}, // |
    {0xc0, 0x20, 0x20, 0x10, 0x20, 0x20, 0xc0, 0x00}, // }
    {0x00, 0x00, 0x40, 0xa8, 0x10, 0x00, 0x00, 0x00}, // ~
};

#define COLS 32u // 地図の横（32 x 32 = 1,024。S: は 1,021 クラスタ）
#define CELL_W 8
#define CELL_H 4
#define MAP_X 32
#define MAP_Y 32
#define MAP_MAX (COLS * 32u)

enum {
    C_BLACK = 0,
    C_BLUE = 1,
    C_YELLOW = 6,
    C_GRAY = 7,
    C_DARK = 8,
    C_WHITE = 15
};

static uint8_t *vram;   // 描く面（影があれば影、無ければ表示中のビットマップ）
static uint8_t *shadow; // PSRAM の影（fb_borrow）。描き終えたら表示面へ写す
static uint8_t map_now[MAP_MAX];
static uint8_t map_prev[MAP_MAX];
static bool map_valid;
static bool back_pack; // true = 高いクラスタ側へ寄せる（defrag）
static bool
    auto_mode; // 試験用（--auto）: 起動したらすぐ実行し、終わりの窓で待たない
static unsigned
    hold_frames; // 試験用（--hold）: 実行のあと、このフレームだけ画面を出したままにする

static void sayf(const char *fmt, ...) {
    char b[240];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 1)))
        n = (((int)sizeof b - 1));
    sgx->term_write(b, (unsigned)n);
}

// 影の面を表示中のビットマップへ写す。呼ぶ側はフレームの頭（wait_frames の直後）にすること
static void present(void) {
    if ((!shadow))
        return;
    uint8_t *front = sgx->bm_vram();
    if ((front && (front != shadow)))
        memcpy(front, shadow, (SGX_BM_W * SGX_BM_H));
}

static void fill_rect(int x, int y, int w, int h, int c) {
    if ((((!vram) || (w <= 0)) || (h <= 0)))
        return;
    int x0 = (((x < 0) ? 0 : x)), y0 = (((y < 0) ? 0 : y));
    int x1 = ((x + w)), y1 = ((y + h));
    if ((x1 > SGX_BM_W))
        x1 = SGX_BM_W;
    if ((y1 > SGX_BM_H))
        y1 = SGX_BM_H;
    if (((x0 >= x1) || (y0 >= y1)))
        return;
    for (int yy = y0; (yy < y1); (yy++))
        memset(((vram + (yy * SGX_BM_W)) + x0), c, (size_t)(x1 - x0));
}

// 1 文字 8x8。文字の外は bg で塗る（Ruby 版の BM.write と同じ）
static void btext(int x, int y, const char *s, int fg, int bg) {
    if (((!vram) || (!s)))
        return;
    for (; (*s); (s++)) {
        int ch = (unsigned char)(*s);
        if (((ch < 0x20) || (ch > 0x7e)))
            ch = 0x20;
        const uint8_t *g = font8[(ch - 0x20)];
        for (int row = 0; (row < 8); (row++)) {
            const int yy = ((y + row));
            if (((yy < 0) || (yy >= SGX_BM_H)))
                continue;
            uint8_t *d = ((vram + (yy * SGX_BM_W)));
            const unsigned bits = g[row];
            for (int col = 0; (col < 8); (col++)) {
                const int xx = ((x + col));
                if (((xx >= 0) && (xx < SGX_BM_W)))
                    d[xx] = (uint8_t)((bits & (0x80u >> col)) ? fg : bg);
            }
        }
        x += 8;
        if ((x >= SGX_BM_W))
            break;
    }
}

static void bar(int row, const char *text, int fg, int bg) {
    const int y = ((row * 8));
    fill_rect(0, y, SGX_BM_W, 8, bg);
    btext(0, y, text, fg, bg);
}

static void bytes_text(uint64_t b, char *out, size_t n) {
    if ((b >= (1024u * 1024u)))
        snprintf(
            out, n, "%lu.%lu MB", (unsigned long)(b / (1024u * 1024u)),
            (unsigned long)(((b % (1024u * 1024u)) * 10u) / (1024u * 1024u)));
    else
        snprintf(out, n, "%lu KB", (unsigned long)((b + 1023u) / 1024u));
}

static void progress_text(uint32_t done, uint32_t total, char *out, size_t n) {
    unsigned pct =
        ((total ? (unsigned)(((uint64_t)done * 100u) / total) : 100u));
    if ((pct > 100u))
        pct = 100u;
    const unsigned k = (((pct * 20u) / 100u));
    char bar20[21];
    for (unsigned i = 0; (i < 20u); (i++))
        bar20[i] = (((i < k) ? '#' : '-'));
    bar20[20] = 0;
    snprintf(out, n, "[%s] %u%%", bar20, pct);
}

// クラスタ地図を描く。中身が変わっていなければ描き直さない（毎フレームの無駄を省く）
static void draw_map(void) {
    if ((!vram))
        return;
    if ((!sgx->sysdisk_cluster_map(map_now, MAP_MAX))) {
        map_valid = false;
        fill_rect(MAP_X, MAP_Y, (int)(COLS * CELL_W), (int)(COLS * CELL_H),
                  C_BLACK);
        btext((MAP_X + 8), (MAP_Y + 56), "S: is not ready.", C_WHITE, C_BLACK);
        return;
    }
    if ((map_valid && (!memcmp(map_now, map_prev, MAP_MAX))))
        return;
    fill_rect(MAP_X, MAP_Y, (int)(COLS * CELL_W), (int)(COLS * CELL_H),
              C_BLACK);
    const uint32_t n = sgx->sysdisk_clusters();
    for (uint32_t r = 0; (r < 32u); (r++)) {
        const uint32_t base = ((r * COLS));
        if ((base >= n))
            break;
        uint32_t last = ((n - base));
        if ((last > COLS))
            last = COLS;
        for (uint32_t x = 0; (x < last);) {
            const uint8_t v = map_now[(base + x)];
            uint32_t x2 = ((x + 1u));
            while (((x2 < last) && (map_now[(base + x2)] == v)))
                x2++;
            const int color = ((v ? C_BLUE : C_WHITE));
            fill_rect((MAP_X + ((int)x * CELL_W)), (MAP_Y + ((int)r * CELL_H)),
                      (((int)(x2 - x) * CELL_W) - 1), (CELL_H - 1), color);
            x = x2;
        }
    }
    memcpy(map_prev, map_now, MAP_MAX);
    map_valid = true;
}

static const char *dir_text(void) {
#ifdef ENFRAG
    return "Random";
#else
    return ((back_pack ? "Back" : "Front"));
#endif
}

static void draw_chrome(const char *title) {
    fill_rect(0, 0, SGX_BM_W, SGX_BM_H, C_GRAY);
    fill_rect(0, 0, SGX_BM_W, 8, C_BLUE);
    fill_rect((MAP_X - 2), (MAP_Y - 2), ((int)(COLS * CELL_W) + 4), 1, C_WHITE);
    fill_rect((MAP_X - 2), (MAP_Y - 2), 1, ((int)(COLS * CELL_H) + 4), C_WHITE);
    fill_rect((MAP_X - 2), ((MAP_Y + (int)(COLS * CELL_H)) + 1),
              ((int)(COLS * CELL_W) + 4), 1, C_DARK);
    fill_rect(((MAP_X + (int)(COLS * CELL_W)) + 1), (MAP_Y - 2), 1,
              ((int)(COLS * CELL_H) + 4), C_DARK);
    bar(0, title, C_WHITE, C_BLUE);
    btext(296, 0, "[X]", C_WHITE, C_BLUE);
    bar(1, " File  View  Help", C_BLACK, C_GRAY);
    bar(2, " Drive: [ S: System (4 MB) ]", C_BLACK, C_GRAY);
    bar(3, " Cluster map  (1 block = 4 KB)", C_BLACK, C_GRAY);
}

static void draw_legend(void) {
    bar(20, "  Legend:", C_BLACK, C_GRAY);
    fill_rect(80, 160, 32, 8, C_BLUE);
    btext(80, 160, "Used", C_WHITE, C_BLUE);
    fill_rect(128, 160, 32, 8, C_WHITE);
    btext(128, 160, "Free", C_BLACK, C_WHITE);
    fill_rect(176, 160, 56, 8, C_YELLOW);
    btext(176, 160, "Working", C_BLACK, C_YELLOW);
    btext(240, 160, "4KB block", C_BLACK, C_GRAY);
}

static void draw_buttons(void) {
    char b[48];
#ifndef ENFRAG
    snprintf(b, sizeof b, "  [Start] [Refresh] [Quit]  %s",
             (back_pack ? "Back" : "Front"));
#else
    snprintf(b, sizeof b, "  [Start] [Refresh] [Quit]  Random");
#endif
    bar(22, b, C_BLACK, C_GRAY);
}

static void draw_idle(void) {
    char b[96], bytes[32];
    draw_chrome(APP_TITLE);
    map_valid = false;
    draw_map();
    draw_legend();
    const uint32_t cl = sgx->sysdisk_clusters();
    const uint32_t free_cl = sgx->sysdisk_free_clusters();
    const uint64_t free_b = sgx->sysdisk_free_bytes();
    bytes_text(free_b, bytes, sizeof bytes);
    bar(21, "  Progress  [--------------------]   0%", C_BLACK, C_GRAY);
    draw_buttons();
    snprintf(b, sizeof b, "  Ready  %s free  %lu used", bytes,
             (unsigned long)((cl > free_cl) ? (cl - free_cl) : 0));
    bar(23, b, C_BLACK, C_GRAY);
#ifndef ENFRAG
    bar(24, "  Enter/S: run  D: direction  Z: zero  Q", C_BLACK, C_GRAY);
#else
    bar(24, "  Enter/S: split  R: redraw  Q: quit", C_BLACK, C_GRAY);
#endif
    present();
}

static void draw_working(uint32_t done, uint32_t total, uint32_t done_files,
                         uint32_t files) {
    char b[96], prog[40];
    char title[48];
    snprintf(title, sizeof title, " %s (%s)", APP_TITLE, dir_text());
    bar(0, title, C_WHITE, C_BLUE);
    progress_text(done, total, prog, sizeof prog);
    snprintf(b, sizeof b, "  Progress  %s", prog);
    bar(21, b, C_BLACK, C_GRAY);
    bar(22, "  Working...  Q: stop", C_BLACK, C_GRAY);
    if (files)
        snprintf(b, sizeof b, "  %lu/%lu cl  %lu/%lu files",
                 (unsigned long)done, (unsigned long)total,
                 (unsigned long)done_files, (unsigned long)files);
    else
        snprintf(b, sizeof b, "  %lu/%lu clusters", (unsigned long)done,
                 (unsigned long)total);
    bar(23, b, C_BLACK, C_GRAY);
    bar(24, "  Changing S:...  Do not power off.", C_BLACK, C_GRAY);
    present();
}

static void dialog(const char *title, const char *line) {
    fill_rect(38, 62, 246, 58, C_DARK);
    fill_rect(36, 60, 246, 56, C_GRAY);
    fill_rect(36, 60, 246, 1, C_WHITE);
    fill_rect(36, 60, 1, 56, C_WHITE);
    fill_rect(36, 115, 246, 1, C_DARK);
    fill_rect(281, 60, 1, 56, C_DARK);
    fill_rect(36, 60, 246, 10, C_BLUE);
    btext(38, 61, title, C_WHITE, C_BLUE);
    btext(40, 76, line, C_BLACK, C_GRAY);
    btext(136, 100, "[ OK ]", C_BLACK, C_GRAY);
    present();
    if (auto_mode)
        return;
    (void)sgx->key(true);
    sgx->key_clear();
}

static bool stop_key(int k) {
    k &= 0xFFFF;
    return ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)));
}

#ifndef ENFRAG
static void run_defrag(void) {
    uint32_t files = 0, total = 0;
    bool ok = false;
    for (int i = 0; ((i < 8) && (!ok)); (i++)) {
        ok = sgx->sysdisk_defrag_start_dir((&files), (&total), back_pack);
        if ((!ok))
            sgx->wait_frames(1);
    }
    if ((!ok)) {
        dialog("Defragmenter", "Could not start (busy/memory).");
        draw_idle();
        return;
    }
    uint32_t done = 0, all = 0, dfiles = 0, afiles = 0;
    bool fin = false;
    for (;;) {
        if ((!sgx->sysdisk_defrag_step((&done), (&all), (&dfiles), (&afiles),
                                       (&fin)))) {
            sgx->sysdisk_work_abort();
            break;
        }
        if ((!fin)) { // 描くのはフレームの頭（走査の途中で書かない）
            const int k = sgx->key(false);
            if (((k >= 0) && stop_key(k))) {
                sgx->sysdisk_work_abort();
                break;
            }
            sgx->wait_frames(1);
        }
        draw_map();
        draw_working(done, all, dfiles, afiles);
        if (fin)
            break;
    }
    if (fin) {
        sayf("DEFRAG COMPLETE %lu/%lu clusters (%s)\n", (unsigned long)done,
             (unsigned long)all, (back_pack ? "back" : "front"));
        draw_idle();
        dialog(APP_DONE, APP_LINE);
    }
    draw_idle();
}

static void run_zero(void) {
    uint32_t total = 0;
    bool ok = false;
    for (int i = 0; ((i < 8) && (!ok)); (i++)) {
        ok = sgx->sysdisk_zero_start((&total));
        if ((!ok))
            sgx->wait_frames(1);
    }
    if ((!ok)) {
        dialog("Defragmenter", "Could not start (busy/memory).");
        draw_idle();
        return;
    }
    uint32_t done = 0, all = 0;
    bool fin = false;
    for (;;) {
        if ((!sgx->sysdisk_zero_step((&done), (&all), (&fin)))) {
            sgx->sysdisk_work_abort();
            break;
        }
        if ((!fin)) {
            const int k = sgx->key(false);
            if (((k >= 0) && stop_key(k))) {
                sgx->sysdisk_work_abort();
                break;
            }
            sgx->wait_frames(1);
        }
        draw_working(done, all, 0, 0);
        if (fin)
            break;
    }
    if (fin) {
        sayf("ZERO COMPLETE %lu/%lu clusters\n", (unsigned long)done,
             (unsigned long)all);
        draw_idle();
        dialog("Free Space Cleared", "All unused clusters are zero.");
    }
    draw_idle();
}
#else
static void run_enfrag(void) {
    uint32_t files = 0, total = 0;
    bool ok = false;
    for (int i = 0; ((i < 8) && (!ok)); (i++)) {
        ok = sgx->sysdisk_enfrag_start((&files), (&total));
        if ((!ok))
            sgx->wait_frames(1);
    }
    if ((!ok)) {
        dialog("Enfrag", "Could not start (busy/memory).");
        draw_idle();
        return;
    }
    uint32_t done = 0, all = 0, dfiles = 0, afiles = 0;
    bool fin = false;
    for (;;) {
        if ((!sgx->sysdisk_enfrag_step((&done), (&all), (&dfiles), (&afiles),
                                       (&fin)))) {
            sgx->sysdisk_work_abort();
            break;
        }
        if ((!fin)) {
            const int k = sgx->key(false);
            if (((k >= 0) && stop_key(k))) {
                sgx->sysdisk_work_abort();
                break;
            }
            sgx->wait_frames(1);
        }
        draw_map();
        draw_working(done, all, dfiles, afiles);
        if (fin)
            break;
    }
    if (fin) {
        sayf("ENFRAG COMPLETE %lu/%lu clusters\n", (unsigned long)done,
             (unsigned long)all);
        draw_idle();
        dialog(APP_DONE, APP_LINE);
    }
    draw_idle();
}
#endif

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    for (int i = 1; (i < argc); (i++)) {
        if ((!strcmp(argv[i], "--auto")))
            auto_mode = true;
        else if ((!strcmp(argv[i], "--back")))
            back_pack = true;
        else if ((!strcmp(argv[i], "--hold")))
            hold_frames = 600u;
    }
    if (((api->abi_minor < 2) || (!api->sysdisk_cluster_map))) {
        sayf("defrag: firmware ABI 3.2 or newer is needed\n");
        return 1;
    }
    // テキスト面は使わない（文字はビットマップへ直接描く）。閉じて SRAM を空け、ビットマップを SRAM に取る
    const char *why = api->set_mode((SGX_MODE_TEXT_BM8 | SGX_MODE_NO_TEXT));
    if (why) {
        sayf("defrag: %s\n", why);
        return 1;
    }
    api->set_text_visible(false);
    vram = api->bm_vram();
    if ((!vram)) {
        api->set_text_visible(true);
        (void)api->set_mode(SGX_MODE_TEXT);
        sayf("defrag: no memory for the 320x200 bitmap\n");
        return 1;
    }
    void *pages[4];
    uint32_t page_bytes = 0;
    const unsigned np = api->fb_borrow(pages, 4, (&page_bytes));
    if ((np && (page_bytes >= (SGX_BM_W * SGX_BM_H)))) {
        shadow = pages[0];
        vram = shadow;
    }
    sgx_mem_info_t mi;
    api->mem_info((&mi));
    sayf("defrag: bitmap %s, shadow %s, SRAM free %lu B (largest %lu B)\n",
         ((((uintptr_t)api->bm_vram() >= 0x20000000u) &&
           ((uintptr_t)api->bm_vram() < 0x20080000u))
              ? "SRAM"
              : "PSRAM"),
         (shadow ? "PSRAM" : "none"), (unsigned long)mi.sram_free,
         (unsigned long)mi.sram_largest);
    api->key_clear();
    api->wait_frames(1); // 最初の描画もフレームの頭に
    draw_idle();

    if (auto_mode) {
#ifdef ENFRAG
        run_enfrag();
#else
        run_defrag();
#endif
    } else {
        for (;;) {
            const int raw = api->key(false);
            if ((raw >= 0)) {
                const int k = ((raw & 0xFFFF));
                if (stop_key(k))
                    break;
                if ((((k == SGX_KEY_ENTER) || (k == 's')) || (k == 'S'))) {
#ifdef ENFRAG
                    run_enfrag();
#else
                    run_defrag();
#endif
                } else if (((k == 'r') || (k == 'R'))) {
                    draw_idle();
#ifndef ENFRAG
                } else if (((k == 'd') || (k == 'D'))) {
                    back_pack = (!back_pack);
                    draw_idle();
                } else if (((k == 'z') || (k == 'Z'))) {
                    run_zero();
#endif
                }
            }
            api->wait_frames(1);
        }
    }
    for (unsigned i = 0; (i < hold_frames); (i++))
        api->wait_frames(1);
    api->sysdisk_work_abort();
    if (shadow)
        api->fb_return();
    (void)api->set_mode(SGX_MODE_TEXT);
    api->set_text_visible(true);
    sayf("%s done\n", APP_VERB);
    return 0;
}
