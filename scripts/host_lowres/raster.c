// ラスタオペレーションリスト（2026-10-28）のホスト試験。
// BG0 の CLUT 補正とスクロール補正が、lowres.c の描画（画素値・パレット番号・出力）に効くことを確かめる。
#include <stdio.h>
#include <string.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

static uint8_t  h_pattern[LR_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t h_map[2][LR_MAP_W * LR_MAP_H];
static uint16_t h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];

static unsigned fails;

static void check_pixel(const char *what, unsigned got, unsigned want) {
    if (got == want) return;
    printf("  NG %s: got %u want %u\n", what, got, want);
    fails++;
}

int main(void) {
    lr_pattern = h_pattern; lr_map = h_map; lr_palette = h_palette; lr_work = h_work;
    lr_pattern_bytes = LR_PATTERN_BYTES; lr_pattern_units = 64;
    lr_planes = 2; lr_palettes = 2;
    memset(h_pattern, 0, sizeof h_pattern);
    memset(h_map, 0, sizeof h_map);
    memset(&lr_ctrl, 0, sizeof lr_ctrl);
    lr_ctrl.bg_enable[0] = true;
    lr_ctrl.bg_enable[1] = false;
    lr_ctrl.obj_enable = false;
    h_pattern[0] = 1;                 // map pixel 0
    h_pattern[1] = 0;                 // map pixel 1
    h_palette[0][0] = 0x1111; h_palette[0][1] = 0x2222;
    h_palette[1][0] = 0x3333; h_palette[1][1] = 0x4444;
    static vga_raster_t table[VGA_V_ACTIVE];       // 2026-11-13: 表はポインタになった
    vga_raster = table;
    memset(table, 0, sizeof table);

    // 補正なし: パレット 0、スクロール 0
    lr_render_pair(0, 0);
    check_pixel("palette at x=0", LR_WORK_OF(0)->pal[LR_VIEW], 0);
    check_pixel("pixel at x=0", LR_WORK_OF(0)->pix[LR_VIEW], 1);
    check_pixel("output at x=0", (unsigned)(LR_WORK_OF(0)->out[0] & 0xFFFFu), 0x2222);

    // CLUT 補正 1: マップのパレット 0 に足して 1 になる
    vga_raster[0].flags = VGA_RASTER_LR0;
    vga_raster[0].clut[0] = 1;
    lr_render_pair_raster(0, 0, &vga_raster[0]);
    check_pixel("clut palette at x=0", LR_WORK_OF(0)->pal[LR_VIEW], 1);
    check_pixel("clut output at x=0", (unsigned)(LR_WORK_OF(0)->out[0] & 0xFFFFu), 0x4444);

    // スクロール補正 1: map 画素 1（0）が出る
    vga_raster[0].flags = VGA_RASTER_LR0;
    vga_raster[0].clut[0] = 0;
    vga_raster[0].sx[0] = 1;
    lr_render_pair_raster(0, 0, &vga_raster[0]);
    check_pixel("scrolled pixel at x=0", LR_WORK_OF(0)->pix[LR_VIEW], 0);
    check_pixel("scrolled palette at x=0", LR_WORK_OF(0)->pal[LR_VIEW], 0);
    check_pixel("scrolled output at x=0", (unsigned)(LR_WORK_OF(0)->out[0] & 0xFFFFu), 0x1111);

    // 負のスクロール: map 画素 511 は tile 0 の row 7 の最後（0）
    vga_raster[0].sx[0] = -1;
    lr_render_pair_raster(0, 0, &vga_raster[0]);
    check_pixel("negative scroll pixel at x=0", LR_WORK_OF(0)->pix[LR_VIEW], 0);

    // サイン波テーブル（128 = 0）の一括転記と、位相 +1 の回り込み
    static const uint8_t wave[4] = { 128, 160, 128, 96 };
    vga_raster_wave(0, wave, 4, 0);
    check_pixel("wave sx[0]", (unsigned)(int)vga_raster[0].sx[0], 0);
    check_pixel("wave sx[1]", (unsigned)(int)vga_raster[1].sx[0], 32);
    check_pixel("wave sx[2]", (unsigned)(int)vga_raster[2].sx[0], 0);
    check_pixel("wave sx[3]", (unsigned)(int)vga_raster[3].sx[0], (unsigned)-32);
    check_pixel("wave sx[4]", (unsigned)(int)vga_raster[4].sx[0], 0);
    vga_raster_wave(0, wave, 4, 1);
    check_pixel("wave phase sx[0]", (unsigned)(int)vga_raster[0].sx[0], 32);
    check_pixel("wave phase sx[3]", (unsigned)(int)vga_raster[3].sx[0], 0);

    if (fails) printf("raster: NG (%u)\n", fails); else puts("raster: OK");
    return fails ? 1 : 0;
}
