#include "video/testpattern.h"
#include "video/vga.h"
#include "mem/appmem.h"

// パターンは「パレット番号」で定義し、RGB555 モードではその番号をパレットで色に変換して書く。
// こうすると3形式で同じ絵になり、パレットの内容と画素の詰め方の両方を1つのパターンで確認できる。
//
// CLUT4 以外（RGB555 / CLUT8、137色使用）:
//   上半分(0..239)  : 8色カラーバー（各80ドット）
//   下半分(240..479): R・G・B・グレーの32段階グラデーション（各120ライン、1段20ドット）
//   外周            : 1ドット幅の白枠
// CLUT4（16色）:
//   上半分          : 8色カラーバー（各80ドット）
//   下半分          : パレット16色を左から順に並べた帯（各40ドット）= 全エントリの確認用
//   外周            : 1ドット幅の白枠（= パレット0番の白）

#define BAR_COUNT 8
#define GRAD_STEPS 32
#define PAL_BARS 0                      // 0..7
#define PAL_GRAD (PAL_BARS + BAR_COUNT) // 8..135（R,G,B,グレーの順に各32）
#define PAL_BORDER (PAL_GRAD + 4 * GRAD_STEPS) // 136
#define PAL_COUNT_FULL (PAL_BORDER + 1)        // 137
#define PAL_COUNT_16 16

// パレットは描く間だけ PSRAM から借りる（2026-10-10。SRAM はテスト用アプリが使い切っている。描画側は写しを取る）
static uint16_t *pal;
static unsigned pal_count;
static bool pal_is16;

// 白・黄・シアン・緑・マゼンタ・赤・青・黒
static void build_bars(void) {
    static const uint8_t rgb[BAR_COUNT][3] = {
        {31, 31, 31}, {31, 31, 0}, {0, 31, 31}, {0, 31, 0},
        {31, 0, 31},  {31, 0, 0},  {0, 0, 31},  {0, 0, 0},
    };
    for (unsigned i = 0; (i < BAR_COUNT); (i++))
        pal[(PAL_BARS + i)] = RGB(rgb[i][0], rgb[i][1], rgb[i][2]);
}

static void build_palette(vga_mode_t mode) {
    pal_is16 = ((mode == VGA_MODE_CLUT4));
    build_bars();
    if (pal_is16) {
        for (unsigned i = 0; (i < 8); (i++)) { // 8..15: 8段階のグレー（黒〜白）
            unsigned v = (((i * 31) / 7));
            pal[(8 + i)] = RGB(v, v, v);
        }
        pal_count = PAL_COUNT_16;
    } else {
        for (unsigned v = 0; (v < GRAD_STEPS); (v++)) {
            pal[((PAL_GRAD + (0 * GRAD_STEPS)) + v)] = RGB(v, 0, 0);
            pal[((PAL_GRAD + (1 * GRAD_STEPS)) + v)] = RGB(0, v, 0);
            pal[((PAL_GRAD + (2 * GRAD_STEPS)) + v)] = RGB(0, 0, v);
            pal[((PAL_GRAD + (3 * GRAD_STEPS)) + v)] = RGB(v, v, v);
        }
        pal[PAL_BORDER] = RGB(31, 31, 31);
        pal_count = PAL_COUNT_FULL;
    }
}

static unsigned pat_index(unsigned x, unsigned y) {
    const unsigned border = ((pal_is16 ? 0 : PAL_BORDER)); // CLUT4 では0番が白
    if (((y == 0) || (y == (VGA_V_ACTIVE - 1))))
        return border;
    if (((x == 0) || (x == (VGA_H_ACTIVE - 1))))
        return border;
    if ((y < (VGA_V_ACTIVE / 2)))
        return ((PAL_BARS + (x / (VGA_H_ACTIVE / BAR_COUNT))));
    if (pal_is16)
        return ((x / (VGA_H_ACTIVE / 16))); // 16色を40ドットずつ並べる
    unsigned band = (((y - (VGA_V_ACTIVE / 2)) / (VGA_V_ACTIVE / 8))); // 0..3
    return (
        ((PAL_GRAD + (band * GRAD_STEPS)) + (x / (VGA_H_ACTIVE / GRAD_STEPS))));
}

// 32bit 単位で組み立てて PSRAM へ直接書く（2026-10-10 に 1 ライン分の SRAM のバッファ 1.25KB をやめた）
void testpattern_render(void *fb, vga_mode_t mode) {
    pal = app_alloc_psram_high((VGA_PALETTE_SIZE * sizeof *pal), 4,
                               "test pattern palette");
    if ((!pal))
        return;
    build_palette(mode);
    if ((mode != VGA_MODE_RGB555))
        vga_set_palette_all(pal, pal_count);

    const uint32_t stride = vga_mode_stride(mode);
    for (unsigned y = 0; (y < VGA_V_ACTIVE); (y++)) {
        volatile uint32_t *dst =
            (volatile uint32_t *)((uint8_t *)fb + (y * stride));
        unsigned x = 0;
        for (unsigned i = 0; (i < (stride / 4)); (i++)) {
            uint32_t w;
            if ((mode == VGA_MODE_RGB555)) {
                w = ((pal[pat_index(x, y)] |
                      ((uint32_t)pal[pat_index((x + 1), y)] << 16)));
                x += 2;
            } else if ((mode == VGA_MODE_CLUT8)) {
                w = 0;
                for (unsigned b = 0; (b < 4); (b++), (x++))
                    w |= (((uint32_t)(uint8_t)pat_index(x, y) << (8 * b)));
            } else { // 上位ニブルが左のピクセル
                w = 0;
                for (unsigned b = 0; (b < 4); (b++), (x += 2))
                    w |= (((uint32_t)(uint8_t)((pat_index(x, y) << 4) |
                                               (pat_index((x + 1), y) & 15))
                           << (8 * b)));
            }
            dst[i] = w;
        }
    }
    app_free_psram(pal);
    pal = NULL;
}
