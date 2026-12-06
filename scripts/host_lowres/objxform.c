// オブジェクトの回転・拡大縮小（2026-12-03）のホスト試験。
// src/video/lowres.c + lowres_m7.c + lowres_ref.c をそのままコンパイルし、標準入力の OAM を
// 最適化版（lr_render_pair_raster）と素朴版（lr_render_line_naive）で描いて比べる。
// scripts/test_obj_xform.py から使う。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

#define XF_PATTERN_BYTES (32u * 1024u)

static uint8_t   h_pattern[XF_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t   h_map[1][LR_MAP_W * LR_MAP_H];
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];

static bool rd(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(void) {
    lr_pattern = h_pattern;
    lr_map = h_map;
    lr_palette = h_palette;
    lr_work = h_work;
    lr_pattern_bytes = XF_PATTERN_BYTES;
    lr_pattern_units = (uint16_t)(XF_PATTERN_BYTES / 64u);
    lr_planes = 1;
    lr_palettes = LR_PALETTES;

    if (!rd(lr_pattern, XF_PATTERN_BYTES)) return 2;
    if (!rd(h_map, sizeof h_map)) return 2;
    if (!rd(lr_oam, sizeof lr_oam)) return 2;

    memset(&lr_ctrl, 0, sizeof lr_ctrl);
    lr_ctrl.enable = true;
    lr_ctrl.obj_enable = true;
    lr_ctrl.bg_enable[0] = true;
    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned i = 0; i < LR_COLORS; i++)
            h_palette[c][i] = (uint16_t)(c * 128u + i);

    // attr2 の往復（set_transform / get_transform）も確かめる
    for (unsigned i = 0; i < LR_OBJ_COUNT; i++) {
        const uint8_t pal0 = (uint8_t)(lr_oam[i].attr2 & LR_OBJ_PAL_MASK);
        unsigned r0 = lr_obj_rot(lr_oam[i].attr2);
        const int s0 = lr_obj_scale(lr_oam[i].attr2);
        lr_obj_set_transform((int)i, r0, s0);
        unsigned r1 = 0;
        int s1 = 0;
        lr_obj_get_transform((int)i, &r1, &s1);
        if ((r0 != r1) || (s0 != s1))
            return 3;
        if (pal0 != (uint8_t)(lr_oam[i].attr2 & LR_OBJ_PAL_MASK))
            return 3;
    }

    lr_obj_xf_update();

    uint16_t nlines;
    if (!rd(&nlines, sizeof nlines)) return 2;
    for (unsigned n = 0; n < nlines; n++) {
        uint16_t L;
        if (!rd(&L, sizeof L)) return 2;
        vga_raster_t r;
        memset(&r, 0, sizeof r);
        lr_render_pair_raster(0, L, &r);
        fwrite(&lr_work[0].pix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&lr_work[0].pal[LR_VIEW], 1, LR_W, stdout);
        static uint8_t npix[LR_BUF], npal[LR_BUF];
        lr_render_line_naive(npix, npal, L);
        fwrite(&npix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&npal[LR_VIEW], 1, LR_W, stdout);
    }
    return 0;
}
