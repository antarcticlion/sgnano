// src/video/lowres.c をホストでそのままコンパイルし、標準入力で与えた場面を描いて
// 結果（画素値とパレット番号）を標準出力へ返す。scripts/test_lowres_c.py から使う。
//
// sadd8/sel は ARM 専用なので、ホストでは同じ意味の移植可能な実装に差し替える
// （SGNANO_HOST_TEST）。差し替えるのは合成の1関数だけで、タイルの索引・反転・
// 折り返し・非整列の書き込み・出力への変換は実機とまったく同じコードを試験する。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

// 【2026-10-03】ローレゾの資源は実機ではアリーナから取るポインタになった。ホストでは静的な領域をつなぐ
static uint8_t   h_pattern[LR_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t  h_map[LR_MAX_PLANES][LR_MAP_W * LR_MAP_H];   // 4 面（2026-11-29）
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];

int main(int argc, char **argv) {
    const bool selfcheck_mode = argc > 1 && !strcmp(argv[1], "selfcheck");
    lr_pattern = h_pattern; lr_map = h_map; lr_palette = h_palette; lr_work = h_work;
    lr_pattern_bytes = LR_PATTERN_BYTES; lr_pattern_units = LR_PATTERN_UNITS;
    lr_planes = 2; lr_palettes = LR_PALETTES;
    if (fread(lr_pattern, 1, LR_PATTERN_BYTES, stdin) != LR_PATTERN_BYTES) return 2;
    if (fread(lr_map, 1, sizeof h_map, stdin) != sizeof h_map) return 2;
    if (fread(lr_oam, 1, sizeof lr_oam, stdin) != sizeof lr_oam) return 2;
    // 制御値（2026-11-29 から 4 面）: sx[4] sy[4] bg_enable[4] obj_enable planes
    uint16_t ctl[14];
    if (fread(ctl, sizeof ctl, 1, stdin) != 1) return 2;
    for (unsigned p = 0; p < LR_MAX_PLANES; p++) {
        lr_ctrl.sx[p] = ctl[p]; lr_ctrl.sy[p] = ctl[4 + p];
        lr_ctrl.bg_enable[p] = ctl[8 + p] != 0;
    }
    lr_ctrl.obj_enable = ctl[12] != 0;
    lr_planes = (uint8_t)ctl[13];
    lr_ctrl.enable = true;
    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned i = 0; i < LR_COLORS; i++) lr_palette[c][i] = (uint16_t)(c * 128u + i);

    uint16_t nlines;
    if (fread(&nlines, sizeof nlines, 1, stdin) != 1) return 2;
    if (selfcheck_mode) {
        unsigned bad = lr_selfcheck(NULL, NULL);
        printf("selfcheck %u\n", bad);
        return bad ? 1 : 0;
    }
    for (unsigned n = 0; n < nlines; n++) {
        uint16_t L;
        if (fread(&L, sizeof L, 1, stdin) != 1) return 2;
        lr_render_pair(0, L);
        fwrite(&lr_work[0].pix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&lr_work[0].pal[LR_VIEW], 1, LR_W, stdout);
        // 実機自己検証で使う「素朴版」（lowres_ref.c）も同じ場面で走らせて出す
        static uint8_t npix[LR_BUF], npal[LR_BUF];
        lr_render_line_naive(npix, npal, L);
        fwrite(&npix[LR_VIEW], 1, LR_W, stdout);
        fwrite(&npal[LR_VIEW], 1, LR_W, stdout);
    }
    return 0;
}
