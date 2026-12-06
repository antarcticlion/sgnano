// 小さい設定（パターン 32KB・BG 1面・パレット 5本）で、範囲外のタイル番号・パレット番号・オブジェクトを
// わざと混ぜ、最適化版（lowres.c）と素朴版（lowres_ref.c）が全ライン・全画素で一致することを確かめる。
// 範囲外の扱い（SPEC_vram_alloc.md §9.1）が両方で同じであること、範囲外を読みに行かないことの検算。
// 確保した領域の後ろに「番兵」を置き、描画がそこを読んでいたら結果に混ざるようにしてある。
#include <stdio.h>
#include <stdlib.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

#define PAT_BYTES (32u * 1024u)
#define PALS      5u
// パターンの直後に 96KB の番兵（不透明な色 0x7E）を置く。範囲外のタイルを読めば画素に出る。
// 範囲内の画素は 0..0x3F に限るので、0x7E が出たら範囲外を読んだことになる
static uint8_t   h_pattern[LR_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t  h_map[1][LR_MAP_W * LR_MAP_H];
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];
static uint32_t  rs = 7;
static uint32_t rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }

int main(void) {
    lr_pattern = h_pattern; lr_map = h_map; lr_palette = h_palette; lr_work = h_work;
    lr_pattern_bytes = PAT_BYTES; lr_pattern_units = PAT_BYTES / 64u; lr_planes = 1; lr_palettes = PALS;
    for (unsigned i = 0; i < LR_PATTERN_BYTES; i++)
        h_pattern[i] = (i < PAT_BYTES) ? ((rnd() % 4u) ? (uint8_t)(rnd() & 0x3Fu) : LR_TRANSPARENT) : 0x7Eu;
    for (unsigned i = 0; i < LR_MAP_W * LR_MAP_H; i++)          // タイル番号 0..2047（半分以上が範囲外）、パレット 0..63
        h_map[0][i] = lr_map_entry((uint16_t)(rnd() & 0x3FFu), (uint8_t)(rnd() & 15u), rnd() & 1u, rnd() & 1u);
    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned k = 0; k < LR_COLORS; k++) h_palette[c][k] = (uint16_t)(c * 128u + k);
    lr_ctrl.enable = true; lr_ctrl.bg_enable[0] = true;
    lr_ctrl.bg_enable[1] = true;                                  // 面数1なので無視されるはず
    lr_ctrl.obj_enable = true;
    lr_ctrl.sx[0] = 37; lr_ctrl.sy[0] = 101;
    for (unsigned i = 0; i < LR_OBJ_COUNT; i++)                  // パターン番号の一部は範囲外、パレットも 0..63
        lr_obj_set((int)i, (int16_t)(rnd() % 360) - 40, (int16_t)(rnd() % 280) - 40,
                   (uint16_t)(rnd() % 700u), (uint8_t)(rnd() % 4u), (uint16_t)(1u + rnd() % 64u),
                   (uint8_t)(rnd() % 3u), (uint8_t)(rnd() & 63u), rnd() & 1u, rnd() & 1u, true);
    static uint8_t npix[LR_BUF], npal[LR_BUF];
    unsigned bad = 0, sentinel = 0, overpal = 0;
    for (unsigned L = 0; L < LR_H; L++) {
        lr_render_pair(0, L);
        lr_render_line_naive(npix, npal, L);
        const lr_work_t *w = &h_work[0];
        for (unsigned x = 0; x < LR_W; x++) {
            const uint8_t a = w->pix[LR_VIEW + x], b = npix[LR_VIEW + x];
            if (a != b || (!(b & 0x80u) && w->pal[LR_VIEW + x] != npal[LR_VIEW + x])) bad++;
            if (a == 0x7Eu) sentinel++;                           // 範囲外を読んだ（番兵の値）
            if (!(a & 0x80u) && w->pal[LR_VIEW + x] >= PALS) overpal++;
        }
    }
    printf("small config (32KB, 1 BG, 5 palettes): %u mismatched pixels, %u sentinel pixels, %u palette>=5, objects out of range=%u\n",
           bad, sentinel, overpal, (unsigned)lr_obj_range_err[0]);
    return (bad || overpal || sentinel) ? 1 : 0;
}
