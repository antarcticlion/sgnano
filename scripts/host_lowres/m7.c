// M7（画面モード 8・9、SPEC_lowres_m7.md）のホスト試験。
// src/video/lowres.c + lowres_m7.c + lowres_ref.c をそのままコンパイルし、標準入力の場面を
// 最適化版（lr_render_pair_raster）・first=true の直接呼び出し・素朴版（lr_render_line_naive）で描いて、
// 画素値とパレット番号を標準出力へ返す。scripts/test_m7_c.py から使う。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

#define M7_PATTERN_BYTES (32u * 1024u)

static uint8_t   h_pattern[M7_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t   h_map[LR_MAX_PLANES][LR_MAP_W * LR_MAP_H];
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];
static vga_raster_t     h_raster;
static vga_raster_ext_t h_raster_ext;

static bool rd(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(void) {
    lr_pattern = h_pattern;
    lr_map = h_map;
    lr_palette = h_palette;
    lr_work = h_work;
    lr_pattern_bytes = M7_PATTERN_BYTES;
    lr_pattern_units = (uint16_t)(M7_PATTERN_BYTES / 64u);
    lr_planes = LR_MAX_PLANES;
    lr_palettes = LR_PALETTES;
    vga_raster = &h_raster;
    vga_raster_ext = &h_raster_ext;

    if (!rd(lr_pattern, M7_PATTERN_BYTES)) return 2;
    if (!rd(h_map, sizeof h_map)) return 2;
    if (!rd(lr_oam, sizeof lr_oam)) return 2;

    // 制御: m7, over, clut, obj, bg0..bg3, plane, planes（10 バイト）＋ sx[4] sy[4]
    uint8_t ctl[10];
    if (!rd(ctl, sizeof ctl)) return 2;
    uint16_t sxy[8];
    if (!rd(sxy, sizeof sxy)) return 2;
    const bool m7 = ctl[0] != 0;
    const unsigned over = ctl[1] != 0 ? LR_M7_TRANSPARENT : LR_M7_WRAP;
    const unsigned clut = ctl[2];
    const bool obj = ctl[3] != 0;
    const unsigned plane = (ctl[8] < LR_MAX_PLANES) ? ctl[8] : 0u;
    const unsigned planes = ((ctl[9] <= LR_MAX_PLANES) ? ctl[9] : LR_MAX_PLANES);
    memset(&lr_ctrl, 0, sizeof lr_ctrl);
    lr_ctrl.enable = true;
    lr_ctrl.m7 = m7;
    lr_ctrl.obj_enable = obj;
    lr_planes = (uint8_t)planes;
    for (unsigned p = 0; p < LR_MAX_PLANES; p++) {
        lr_ctrl.bg_enable[p] = ctl[4 + p] != 0;
        lr_ctrl.sx[p] = sxy[p];
        lr_ctrl.sy[p] = sxy[4 + p];
    }

    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned i = 0; i < LR_COLORS; i++) h_palette[c][i] = (uint16_t)(c * 128u + i);

    const char *e = lr_m7_open();
    if (e) { fprintf(stderr, "lr_m7_open: %s\n", e); return 2; }

    int32_t tab[LR_M7_LINES][4];
    if (!rd(tab, sizeof tab)) return 2;
    for (unsigned L = 0; L < LR_M7_LINES; L++)
        lr_m7_set_line(L, tab[L][0], tab[L][1], tab[L][2], tab[L][3]);
    lr_m7_set_over(over);
    lr_m7_set_plane(plane);
    lr_m7_commit();
    lr_m7_frame_prepare();                  // 表を front へ（1 フレーム待たずに使う）
    const unsigned active_plane = lr_ctrl.m7_plane;

    uint16_t nlines;
    if (!rd(&nlines, sizeof nlines)) return 2;
    for (unsigned n = 0; n < nlines; n++) {
        uint16_t L;
        if (!rd(&L, sizeof L)) return 2;

        // 最適化版（BG1〜3 と OBJ も含む。M7 の clut は選んだ面のラスタから）
        memset(&h_raster, 0, sizeof h_raster);
        memset(&h_raster_ext, 0, sizeof h_raster_ext);
        if (active_plane < 2u) {
            h_raster.flags = (uint8_t)(active_plane ? VGA_RASTER_LR1
                                                    : VGA_RASTER_LR0);
            h_raster.clut[active_plane] = (uint8_t)clut;
            h_raster.sx[active_plane] = 7;
            h_raster.sy[active_plane] = -9; // M7 は sx/sy を使わない（試験で確かめる）
        } else {
            const unsigned q = active_plane - 2u;
            h_raster_ext.flags = (uint8_t)((active_plane == 2u)
                                               ? VGA_RASTER_LR2
                                               : VGA_RASTER_LR3);
            h_raster_ext.clut[q] = (uint8_t)clut;
            h_raster_ext.sx[q] = 7;
            h_raster_ext.sy[q] = -9;
        }
        lr_render_pair_raster(0, L, &h_raster);
        fwrite(&lr_work[0].pix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&lr_work[0].pal[LR_VIEW], 1, LR_W, stdout);

        // first=true の直接呼び出し（受け場を埋めない）
        static uint8_t fpix[LR_BUF], fpal[LR_BUF];
        memset(fpix, 0xAA, sizeof fpix);
        memset(fpal, 0x55, sizeof fpal);
        const bool rem = lr_m7_draw_line(&fpix[LR_VIEW], &fpal[LR_VIEW],
                                         active_plane, L, clut, true);
        fwrite(&fpix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&fpal[LR_VIEW], 1, LR_W, stdout);
        const uint8_t rb = rem ? 1u : 0u;
        fwrite(&rb, 1, 1, stdout);

        // 素朴版（ラスタなし。M7 の clut は 0）
        static uint8_t npix[LR_BUF], npal[LR_BUF];
        lr_render_line_naive(npix, npal, L);
        fwrite(&npix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&npal[LR_VIEW], 1, LR_W, stdout);
    }
    return 0;
}
