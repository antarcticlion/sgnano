// 画面モード 7 の試しの C 版（外部実行ファイル、2026-10-25）。samples/ruby/mode7.rb をそのまま写した。
// テキスト（25 行）+ 320x200、1 画素 1 バイト（256 色のパレット）。VGA のモード 13h と同じ形。まず描いたものを読み返して確かめ、そのあとデモ:
// パレットの色見本・線・プラズマ・パレットの回転。q で終わる（ESC はファームが止める）。約 10 秒でも終わる
#ifndef TESTAPP_MUSIC
#define TESTAPP_MUSIC 0
#endif
#include "sgx_api.h"
#if TESTAPP_MUSIC
#include "tmusic.h" // MP3 版・VGM 版（2026-11-13）
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

static void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, (sizeof b - 1u), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 2)))
        n = (((int)sizeof b - 2));
    b[(n++)] = '\n';
    sgx->term_write(b, (unsigned)n);
}

static uint8_t *vram;
static int ng;
static void check(const char *what, long got, long want) {
    if ((got != want)) {
        say("NG %s: got %ld, want %ld", what, got, want);
        ng++;
    }
}
// Ruby の Bitmap と同じ口（範囲の外は描かない・pget は -1）
static void pset(int x, int y, int c) {
    if ((((unsigned)x < SGX_BM_W) && ((unsigned)y < SGX_BM_H)))
        vram[((y * SGX_BM_W) + x)] = (uint8_t)c;
}
static int pget(int x, int y) {
    return (((((unsigned)x < SGX_BM_W) && ((unsigned)y < SGX_BM_H))
                 ? vram[((y * SGX_BM_W) + x)]
                 : -1));
}
static void fill_rect(int x, int y, int w, int h, int c) {
    int x1 = ((x + w)), y1 = ((y + h));
    if ((x < 0))
        x = 0;
    if ((y < 0))
        y = 0;
    if ((x1 > SGX_BM_W))
        x1 = SGX_BM_W;
    if ((y1 > SGX_BM_H))
        y1 = SGX_BM_H;
    for (int j = y; (j < y1); (j++))
        if ((x < x1))
            memset(((vram + (j * SGX_BM_W)) + x), (c & 255), (size_t)(x1 - x));
}
static void rect(int x, int y, int w, int h, int c) {
    if (((w <= 0) || (h <= 0)))
        return;
    fill_rect(x, y, w, 1, c);
    fill_rect(x, ((y + h) - 1), w, 1, c);
    fill_rect(x, y, 1, h, c);
    fill_rect(((x + w) - 1), y, 1, h, c);
}
static void line(int x, int y, int x1, int y1, int c) { // ブレゼンハム
    const int dx = (((x1 > x) ? (x1 - x) : (x - x1))),
              dy = (((y1 > y) ? (y - y1) : (y1 - y))),
              sx = (((x < x1) ? 1 : -1)), sy = (((y < y1) ? 1 : -1));
    int e = ((dx + dy));
    for (unsigned n = 0; (n < 4096u); (n++)) {
        pset(x, y, c);
        if (((x == x1) && (y == y1)))
            break;
        const int e2 = ((2 * e));
        if ((e2 >= dy)) {
            e += dy;
            x += sx;
        }
        if ((e2 <= dx)) {
            e += dx;
            y += sy;
        }
    }
}
static unsigned
wr(unsigned off, const uint8_t *s,
   unsigned n) { // Ruby の write(offset, s): はみ出た分は書かない
    if ((off > (SGX_BM_W * SGX_BM_H)))
        return 0;
    if ((n > ((SGX_BM_W * SGX_BM_H) - off)))
        n = (((SGX_BM_W * SGX_BM_H) - off));
    memcpy((vram + off), s, n);
    return n;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *e = api->set_mode(SGX_MODE_TEXT_BM8);
    if (e) {
        say("mode7: %s", e);
        return 1;
    }
    vram = api->bm_vram();
    if ((!vram)) {
        say("mode7: no bitmap");
        return 1;
    }
    check("text rows", (long)api->text_rows(), 25);
    memset(vram, 0, (SGX_BM_W * SGX_BM_H));
    check("clear", pget(319, 199), 0);
    pset(10, 20, 200);
    check("pset", pget(10, 20), 200);
    check("pget outside", pget(320, 0), -1);
    fill_rect(100, 50, 8, 4, 77);
    check("fill_rect inside", pget(107, 53), 77);
    check("fill_rect edge", pget(108, 53), 0);
    fill_rect(-5, -5, 10, 10, 5); // 左上の角で切れる
    check("fill_rect clip 0,0", pget(0, 0), 5);
    check("fill_rect clip 4,4", pget(4, 4), 5);
    check("fill_rect clip 5,5", pget(5, 5), 0);
    line(0, 199, 319, 0, 9);
    check("line end 0,199", pget(0, 199), 9);
    check("line end 319,0", pget(319, 0), 9);
    rect(200, 100, 20, 10, 33);
    check("rect corner", pget(200, 100), 33);
    check("rect corner 2", pget(219, 109), 33);
    check("rect inside", pget(210, 105), 0);
    static const uint8_t b3[3] = {1, 2, 3}, b2[2] = {7, 8};
    check("write", (long)wr(((320 * 150) + 10), b3, 3), 3);
    check("read",
          (long)(((vram[((320 * 150) + 10)] * 65536) +
                  (vram[((320 * 150) + 11)] * 256)) +
                 vram[((320 * 150) + 12)]),
          0x010203);
    check("write at the end", (long)wr(63999, b2, 2), 1);
    api->bm_palette(250, api->rgb(255, 0, 0));
    check("palette", api->bm_palette_get(250), api->rgb(255, 0, 0));
    check("default palette 15", api->bm_palette_get(15),
          api->rgb(255, 255, 255));
    if (ng)
        say("mode7 checks: %d NG", ng);
    else
        say("mode7 checks: all ok");

    // ---- デモ ----
    memset(vram, 0, (SGX_BM_W * SGX_BM_H));
    for (int r = 0; (r < 16); (r++))
        for (int c = 0; (c < 16); (c++))
            fill_rect((c * 8), (r * 6), 8, 6,
                      ((r * 16) + c)); // 256 色の見本（8x6 ずつ、左上）
    // 右にプラズマ（色 16〜231 = 6x6x6 の立方体）。1 行ずつまとめて書く
    uint8_t row[192];
    for (int y = 0; (y < 96); (y++)) {
        for (int x = 0; (x < 192); (x++))
            row[x] =
                (uint8_t)(16 + ((((x * 3) + (y * 5)) + ((x * y) / 40)) % 216));
        wr((unsigned)((y * 320) + 128), row, sizeof row);
    }
    for (int k = 0; (k < 20); (k++))
        line(0, (100 + (k * 5)), 319, (199 - (k * 5)), (232 + k));
    api->text_clear(SGX_T_BG_TRANS);
    api->text_puts(0, 0, "SCREEN MODE 7  320x200x8 + text 80x25",
                   (SGX_T_FG(15) | SGX_T_BG(1)));
#if TESTAPP_MUSIC
    api->text_puts(
        0, 24, "q: quit   m: pause the music   (the bottom text row is row 24)",
        SGX_T_FG(14));
    tm_start();
#else
    api->text_puts(0, 24, "q: quit   (the bottom text row is row 24)",
                   SGX_T_FG(14));
#endif
    const uint32_t t0 = api->ms();
    unsigned f = 0;
    for (;;) {
        const int c = api->key(false);
        // cppcheck-suppress [duplicateExpression, unsignedLessThanZero]   // api->ms() は呼ぶたびに進む（関数の表なので道具は同じ値と見る）
#if TESTAPP_MUSIC // 音楽の版は時間で終わらない（q まで鳴らす）
        if ((c >= 0))
            tm_key(c);
        if (((c >= 0) && ((c & 0xFFFF) == 'q')))
            break;
        (void)t0;
#else
        // cppcheck-suppress [knownConditionTrueFalse, duplicateExpression] ; api->ms() は呼ぶたびに進む（関数の表なので道具は同じ値と見る）
        const int elapsed_ms = ((int)(api->ms() - t0));
        // cppcheck-suppress knownConditionTrueFalse ; 同じ理由（elapsed_ms は毎回進む）
        if ((((c >= 0) && ((c & 0xFFFF) == 'q')) || (elapsed_ms > 10000)))
            break;
#endif
        api->wait_frames(1);
        f++;
        for (
            unsigned i = 0; (i < 216u);
            (i++)) { // プラズマの色（16〜231）を回す: 1 フレームにパレットを 216 書く
            const unsigned cc = (((i + f) % 216u));
            api->bm_palette((16 + (int)i),
                            api->rgb(((cc * 7u) % 256u), ((cc * 3u) % 256u),
                                     (255u - ((cc * 5u) % 256u))));
        }
    }
    api->text_clear(SGX_T_BG_TRANS);
    say("MODE7 done");
    return 0;
}
