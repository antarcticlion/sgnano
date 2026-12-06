// FB のプリミティブ描画の見本（SGX ABI 5.3、2026-11-13、SPEC_gfx.md）。samples/ruby/gfxdemo.rb・python/gfxdemo.py・basic/gfxdemo.bas と同じ絵。
// 画面モード 2（RGB555）で 3 枚: 1 図形と線（ハッチ・ペンの幅と破線・つなぎ目）・2 パスと文字（TrueType の形の穴あきの字・
// 行列で回した星（アンチエイリアスあり・なし）・字の飾り・折り返しの段落）・3 ビットマップ（画像に描いて写す・拡大・裏返し・透明色）。
// 何かキーで次へ、3 枚目のあと・ESC で終わる。
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define FB SGX_GFX_FB
static uint32_t C(unsigned r, unsigned g, unsigned b) {
    return sgx->gfx_rgb(FB, r, g, b);
}
static int wait_next(void) { // 何かキーを待つ（ESC = 終わり）
    for (;;) {
        const int k = sgx->key(true);
        if ((k >= 0))
            return ((((k & 0xFF) == 0x1B) ? -1 : 0));
    }
}
static void title(const char *s) {
    sgx->gfx_font(FB, SGX_FONT_ROM, 32, SGX_FW_BOLD, 0, 0);
    // SGX_TA_LEFT and SGX_TA_TOP are both 0; naming both axes is intentional.
    // cppcheck-suppress duplicateExpression
    sgx->gfx_text_color(FB, C(31, 31, 31), (SGX_TA_LEFT | SGX_TA_TOP), 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_out(FB, 16, 8, s, (uint32_t)strlen(s));
    sgx->gfx_font(FB, SGX_FONT_ROM, 16, SGX_FW_NORMAL, 0, 0);
    const char *h = "any key: next   ESC: quit";
    sgx->gfx_text_color(FB, C(20, 20, 20), (SGX_TA_RIGHT | SGX_TA_TOP), 0);
    sgx->gfx_text_out(FB, 624, 456, h, (uint32_t)strlen(h));
}
static void clear(void) {
    sgx->gfx_reset(FB);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(2, 3, 6));
}

static void page_shapes(void) {
    clear();
    title("1. shapes and lines");
    static const unsigned hatch[6] = {SGX_BS_HORIZONTAL, SGX_BS_VERTICAL,
                                      SGX_BS_FDIAGONAL,  SGX_BS_BDIAGONAL,
                                      SGX_BS_CROSS,      SGX_BS_DIAGCROSS};
    sgx->gfx_bk(FB, SGX_BK_OPAQUE, C(4, 4, 10));
    for (int i = 0; (i < 6); (i++)) { // ハッチのブラシの長方形
        sgx->gfx_pen(FB, C(31, 31, 31), 1, SGX_PS_SOLID);
        sgx->gfx_brush(FB, C(31, 20, (unsigned)(5 * i)), hatch[i]);
        sgx->gfx_rectangle(FB, (20 + (i * 100)), 60, (100 + (i * 100)), 120);
    }
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_pen(FB, C(31, 31, 0), 3, SGX_PS_SOLID);
    sgx->gfx_brush(FB, C(0, 12, 31), SGX_BS_SOLID);
    sgx->gfx_round_rect(FB, 20, 140, 150, 230, 40, 40);
    sgx->gfx_brush(FB, C(31, 8, 8), SGX_BS_SOLID);
    sgx->gfx_ellipse(FB, 170, 140, 300, 230);
    sgx->gfx_brush(FB, C(8, 28, 8), SGX_BS_SOLID);
    sgx->gfx_pie(FB, 320, 130, 440, 240, 440, 185, 380,
                 130); // 0 度から 90 度の 4 分の 3 を残す（逆向き）
    sgx->gfx_brush(FB, C(28, 8, 28), SGX_BS_SOLID);
    sgx->gfx_chord(FB, 460, 140, 620, 230, 620, 185, 460, 185);
    static const int32_t star[10] = {80,  250, 104, 330, 30,
                                     280, 130, 280, 56,  330};
    sgx->gfx_pen(FB, C(31, 31, 31), 1, SGX_PS_SOLID);
    sgx->gfx_brush(FB, C(31, 24, 0), SGX_BS_SOLID);
    sgx->gfx_fill_rule(FB, SGX_FILL_NONZERO);
    sgx->gfx_polygon(FB, star, 5);
    static const int32_t star2[10] = {230, 250, 254, 330, 180,
                                      280, 280, 280, 206, 330};
    sgx->gfx_fill_rule(FB, SGX_FILL_EVENODD);
    sgx->gfx_polygon(FB, star2, 5);
    sgx->gfx_fill_rule(FB, SGX_FILL_NONZERO);
    static const unsigned styles[5] = {SGX_PS_SOLID, SGX_PS_DASH, SGX_PS_DOT,
                                       SGX_PS_DASHDOT, SGX_PS_DASHDOTDOT};
    for (int i = 0; (i < 5); (i++)) { // 線の種類
        sgx->gfx_pen(FB, C(20, 31, 31), 1, styles[i]);
        sgx->gfx_line(FB, 320, (260 + (i * 14)), 620, (260 + (i * 14)));
    }
    static const unsigned joins[3] = {SGX_JOIN_ROUND, SGX_JOIN_BEVEL,
                                      SGX_JOIN_MITER};
    static const unsigned caps[3] = {SGX_CAP_ROUND, SGX_CAP_SQUARE,
                                     SGX_CAP_FLAT};
    for (int i = 0; (i < 3); (i++)) { // 幅 14 の折れ線のつなぎ目と端
        const int32_t x = ((330 + (i * 100)));
        const int32_t z[6] = {x, 440, ((x + 40)), 360, ((x + 80)), 440};
        sgx->gfx_pen(FB, C(31, 16, 0), 14, SGX_PS_SOLID);
        sgx->gfx_pen_ext(FB, caps[i], joins[i]);
        sgx->gfx_polyline(FB, z, 3);
        sgx->gfx_pen(FB, C(31, 31, 31), 1, SGX_PS_SOLID);
        sgx->gfx_polyline(FB, z, 3);
    }
    for (int i = 0; (i < 6); (i++)) { // 3 次ベジェ
        sgx->gfx_pen(FB, C((unsigned)(31 - (i * 5)), (unsigned)(i * 6), 31), 2,
                     SGX_PS_SOLID);
        const int32_t b[8] = {
            20, 440, 80, ((350 + (i * 12))), 200, ((470 - (i * 12))), 290, 380};
        sgx->gfx_poly_bezier(FB, b, 4);
    }
}

static void star_path(int32_t cx, int32_t cy, float r,
                      float rot) { // パスの 5 角の星（24.8）
    sgx->gfx_path_begin(FB);
    for (int i = 0; (i < 10); (i++)) {
        const float a = ((rot + (((float)i * 3.14159265f) / 5.0f))),
                    rr = (((i & 1) ? (r * 0.45f) : r));
        const int32_t x = (int32_t)((cx + (rr * sinf(a))) * 256.0f),
                      y = (int32_t)((cy - (rr * cosf(a))) * 256.0f);
        if ((i == 0))
            sgx->gfx_path_move_to(FB, x, y);
        else
            sgx->gfx_path_line_to(FB, x, y);
    }
    sgx->gfx_path_close(FB);
}
static void page_paths(void) {
    clear();
    title("2. paths and text");
    // TrueType の形: 2 次ベジェの外の輪と、逆向きの穴（"O"）
    sgx->gfx_brush(FB, C(31, 22, 6), SGX_BS_SOLID);
    sgx->gfx_pen(FB, C(31, 31, 31), 2, SGX_PS_SOLID);
    sgx->gfx_aa(FB, true);
    sgx->gfx_path_begin(FB);
    const int32_t k = 256;
    sgx->gfx_path_move_to(FB, (90 * k), (60 * k));
    sgx->gfx_path_quad_to(FB, (160 * k), (60 * k), (160 * k), (130 * k));
    sgx->gfx_path_quad_to(FB, (160 * k), (200 * k), (90 * k), (200 * k));
    sgx->gfx_path_quad_to(FB, (20 * k), (200 * k), (20 * k), (130 * k));
    sgx->gfx_path_quad_to(FB, (20 * k), (60 * k), (90 * k), (60 * k));
    sgx->gfx_path_close(FB);
    sgx->gfx_path_move_to(FB, (90 * k), (95 * k));
    sgx->gfx_path_quad_to(FB, (60 * k), (95 * k), (60 * k), (130 * k));
    sgx->gfx_path_quad_to(FB, (60 * k), (165 * k), (90 * k), (165 * k));
    sgx->gfx_path_quad_to(FB, (120 * k), (165 * k), (120 * k), (130 * k));
    sgx->gfx_path_quad_to(FB, (120 * k), (95 * k), (90 * k), (95 * k));
    sgx->gfx_path_close(FB);
    sgx->gfx_path_fill_stroke(FB);
    // 行列で回して並べた星: 左はアンチエイリアスなし、右はあり
    for (int side = 0; (side < 2); (side++)) {
        sgx->gfx_aa(FB, (side == 1));
        for (int i = 0; (i < 4); (i++)) {
            sgx->gfx_brush(
                FB, C((8 + (6u * (unsigned)i)), 16, (31 - (6u * (unsigned)i))),
                SGX_BS_SOLID);
            sgx->gfx_pen(FB, 0, 1, SGX_PS_NULL);
            star_path(((230 + (side * 200)) + (i * 40)), 130,
                      (50.0f - (9.0f * (float)i)), ((float)i * 0.3f));
            sgx->gfx_path_fill(FB);
        }
    }
    sgx->gfx_aa(FB, false);
    // 字の飾り
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    static const struct {
        unsigned w, f;
        const char *s;
    } st[] = {{SGX_FW_NORMAL, 0, "Normal"},
              {SGX_FW_BOLD, 0, "Bold"},
              {SGX_FW_NORMAL, SGX_FF_ITALIC, "Italic"},
              {SGX_FW_NORMAL, SGX_FF_UNDERLINE, "Underline"},
              {SGX_FW_NORMAL, SGX_FF_STRIKEOUT, "Strike"}};
    int32_t x = 20;
    for (unsigned i = 0; (i < 5u); (i++)) {
        sgx->gfx_font(FB, SGX_FONT_ROM, 24, st[i].w, st[i].f, 0);
        sgx->gfx_text_color(FB, C(31, 31, 20), 0, 0);
        sgx->gfx_text_out(FB, x, 230, st[i].s, (uint32_t)strlen(st[i].s));
        int32_t w = 0, h = 0;
        sgx->gfx_text_extent(FB, st[i].s, (uint32_t)strlen(st[i].s), (&w),
                             (&h));
        x += ((w + 20));
    }
    sgx->gfx_font(FB, SGX_FONT_ROM, 16, SGX_FW_NORMAL, 0, 900); // 縦（90 度）
    sgx->gfx_text_color(FB, C(20, 31, 20), 0, 0);
    sgx->gfx_text_out(FB, 600, 440, "rotated 90", 10);
    sgx->gfx_font(FB, SGX_FONT_ROM, 48, SGX_FW_BOLD, 0,
                  0); // 大きい字（漢字も）
    sgx->gfx_text_color(FB, C(31, 16, 31), 0, 0);
    sgx->gfx_text_out(FB, 20, 270, "描画 Draw", (uint32_t)strlen("描画 Draw"));
    // 長方形の中に折り返す段落（中央揃え）と、その外枠
    static const char para[] =
        "DrawText wraps this paragraph inside the rectangle and centres every line. "
        "日本語も字の境で折り返す。";
    int32_t r[4] = {300, 270, 580, 440};
    sgx->gfx_pen(FB, C(12, 12, 20), 1, SGX_PS_DOT);
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_rectangle(FB, (r[0] - 4), (r[1] - 4), (r[2] + 4), (r[3] + 4));
    sgx->gfx_font(FB, SGX_FONT_ROM, 16, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_text_color(FB, C(31, 31, 31), 0, 0);
    sgx->gfx_draw_text(FB, para, (uint32_t)strlen(para), r,
                       (SGX_DT_WORDBREAK | SGX_DT_CENTER));
}

static void page_bitmaps(void) {
    clear();
    title("3. bitmaps");
    const int im = sgx->gfx_image_new(64, 64, SGX_GFX_FMT_RGB555);
    if ((im < 0)) {
        sgx->gfx_text_out(FB, 20, 80, "no memory for the image", 23);
        return;
    }
    const uint32_t key =
        sgx->gfx_rgb(im, 31, 0, 31); // 透明色にする色（マゼンタ）
    sgx->gfx_fill_rect(im, 0, 0, 64, 64, key);
    sgx->gfx_pen(im, sgx->gfx_rgb(im, 31, 31, 31), 2, SGX_PS_SOLID);
    sgx->gfx_brush(im, sgx->gfx_rgb(im, 0, 20, 31), SGX_BS_SOLID);
    sgx->gfx_ellipse(im, 4, 4, 60, 60);
    sgx->gfx_brush(im, sgx->gfx_rgb(im, 31, 31, 0), SGX_BS_SOLID);
    static const int32_t arrow[14] = {16, 28, 36, 28, 36, 18, 50,
                                      32, 36, 46, 36, 36, 16, 36};
    sgx->gfx_polygon(im, arrow, 7);
    // 背景の模様（写した絵が透けて見えるように）
    for (int y = 60; (y < 440); (y += 20))
        for (int x = 0; (x < 640); (x += 20))
            sgx->gfx_fill_rect(
                FB, x, y, (x + 20), (y + 20),
                ((((x + y) / 20) & 1) ? C(6, 6, 10) : C(3, 3, 6)));
    sgx->gfx_bitblt(FB, 20, 80, 64, 64, im, 0, 0, SGX_SRCCOPY, -1); // そのまま
    sgx->gfx_bitblt(FB, 100, 80, 64, 64, im, 0, 0, SGX_SRCCOPY,
                    (int32_t)key); // 透明色
    sgx->gfx_stretch_blt(FB, 180, 80, 128, 128, im, 0, 0, 64, 64, SGX_SRCCOPY,
                         (int32_t)key); // 2 倍
    sgx->gfx_stretch_blt(FB, 452, 80, -128, 128, im, 0, 0, 64, 64, SGX_SRCCOPY,
                         (int32_t)key); // 左右を裏返す
    sgx->gfx_stretch_blt(FB, 470, 208, 160, -128, im, 0, 0, 64, 64, SGX_SRCCOPY,
                         (int32_t)key); // 上下を裏返して横長に
    sgx->gfx_bitblt(FB, 20, 240, 64, 64, im, 0, 0, SGX_SRCINVERT, -1);   // XOR
    sgx->gfx_bitblt(FB, 100, 240, 64, 64, im, 0, 0, SGX_NOTSRCCOPY, -1); // 反転
    for (int i = 0; (i < 8); (i++)) { // 小さく並べる
        const int32_t s = ((16 + (i * 6)));
        sgx->gfx_stretch_blt(FB, (20 + (i * 70)), 330, s, s, im, 0, 0, 64, 64,
                             SGX_SRCCOPY, (int32_t)key);
    }
    // DIB: 色の帯（RGB888 の 32x1 を引き伸ばす）
    uint8_t dib[32 * 3];
    for (int i = 0; (i < 32); (i++)) {
        dib[(i * 3)] = (uint8_t)(i * 8);
        dib[((i * 3) + 1)] = (uint8_t)(255 - (i * 8));
        dib[((i * 3) + 2)] = (uint8_t)(128 + (i * 4));
    }
    sgx->gfx_draw_dib(FB, 200, 240, 400, 60, dib, SGX_DIB_RGB888, 32, 1, 96,
                      NULL, 0, 0, 0, 32, 1, SGX_SRCCOPY);
    sgx->gfx_image_free(im);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    if ((sgx->size < (offsetof(sgx_api_t, gfx_text_extent) +
                      sizeof(sgx->gfx_text_extent)))) {
        sgx->term_write("needs SGX ABI 5.3\n", 18);
        return 1;
    }
    const char *e = sgx->set_mode(2);
    if (e) {
        sgx->term_write(e, (unsigned)strlen(e));
        return 1;
    }
    sgx->set_text_visible(false);
    page_shapes();
    if ((wait_next() == 0)) {
        page_paths();
        if ((wait_next() == 0)) {
            page_bitmaps();
            (void)wait_next();
        }
    }
    sgx->set_text_visible(true);
    sgx->set_mode(1);
    return 0;
}
