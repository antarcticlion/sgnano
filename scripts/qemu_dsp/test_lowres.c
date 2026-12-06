// ローレゾの合成: C の版とアセンブラの版（src/video/lowres_m33.S）を QEMU で同じ場面に走らせて比べる（2026-10-31）。
// lowres.c を LR_TEST_BOTH で組み、lr_use_asm で切り替える。乱数の場面（パターン・マップ・OAM・スクロール・ラスタ・
// パレットの本数・範囲外のタイル・面の数・倍幅 / 等倍・320 / 256 幅）ごとに全 240 ラインを描き、
//   画素（透過どうしは同じと見る）・不透明の画素のパレット番号・出力の語・「全部不透明」・スロットへの重ね（NONE / FB）
// を比べる。結果は「LOWRES 場面 ライン 不一致」の行と最後の「END 不一致の合計」
#include <string.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_ref.c"
// 2026-11-13: ラスタの表は使うときに取るポインタになった（ファームは vga.c）。試しは静的な表を指す
static vga_raster_t raster_table[VGA_V_ACTIVE];
bool vga_raster_ensure(void) { if (!vga_raster) vga_raster = raster_table; return true; }
static vga_raster_ext_t raster_ext_table[VGA_V_ACTIVE];   // BG2・BG3（2026-11-29）
bool vga_raster_ext_ensure(void) { (void)vga_raster_ensure(); if (!vga_raster_ext) vga_raster_ext = raster_ext_table; return true; }

void qput_str(const char *s); void qput_hex(uint32_t v); void qput_dec(uint32_t v); void qput_end(void);

static uint8_t   h_pattern[LR_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t  h_map[LR_MAX_PLANES][LR_MAP_W * LR_MAP_H];   // 4 面（2026-11-29）
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2] __attribute__((aligned(32)));

static uint32_t seed;
static uint32_t rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }

static uint8_t c_pix[LR_W], c_pal[LR_W];
static uint32_t c_out[LR_W], c_slot[LR_W], a_slot[LR_W], base_slot[LR_W];

static unsigned bad;
static void ng(unsigned scene, unsigned L, const char *what, unsigned x) {
    if (bad < 40) { qput_str("LOWRES NG "); qput_dec(scene); qput_dec(L); qput_str(what); qput_str(" "); qput_dec(x); qput_end(); }
    bad++;
}

static void scene_setup(unsigned s) {
    seed = 0x1234567u + s * 2654435761u;
    const unsigned dens = rnd() % 4u;                  // 透過の多さ
    for (unsigned i = 0; i < LR_PATTERN_BYTES; i++) {
        const uint32_t v = rnd();
        h_pattern[i] = (uint8_t)(((v & 3u) < dens) ? (0x80u | (v >> 2 & 0x7Fu)) : (v >> 9 & 0x7Fu));
    }
    for (unsigned p = 0; p < LR_MAX_PLANES; p++)
        for (unsigned i = 0; i < LR_MAP_W * LR_MAP_H; i++) h_map[p][i] = (lr_me_t)rnd();   // 16 ビットのます（2026-10-31）: どの値も正しい（タイル 10・反転 2・パレット 4）
    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned i = 0; i < LR_COLORS; i++) h_palette[c][i] = (uint16_t)(rnd() & 0x7FFFu);
    lr_pattern_bytes = LR_PATTERN_BYTES;
    lr_pattern_units = (uint16_t)((s % 3u) ? LR_PATTERN_UNITS : 300u + rnd() % 500u);   // 範囲外のタイル・オブジェクトも
    lr_planes = (uint8_t)(s % 5u);                     // 0〜4 面（2026-11-29、α3。以前は 1・2）
    lr_palettes = (uint8_t)((s % 5u) ? LR_PALETTES : 1u + rnd() % 8u);
    memset(&lr_ctrl, 0, sizeof lr_ctrl);
    lr_ctrl.enable = true;
    lr_ctrl.bg_enable[0] = (s % 7u) != 3u;
    lr_ctrl.bg_enable[1] = (s % 6u) != 2u;
    lr_ctrl.bg_enable[2] = (s % 9u) != 4u;
    lr_ctrl.bg_enable[3] = (s % 11u) != 6u;
    lr_ctrl.obj_enable = (s % 8u) != 5u;
    for (unsigned p = 0; p < LR_MAX_PLANES; p++) { lr_ctrl.sx[p] = (uint16_t)(rnd() & 511u); lr_ctrl.sy[p] = (uint16_t)(rnd() & 511u); }
    const unsigned nobj = (s % 3u == 0u) ? LR_OBJ_COUNT : rnd() % 40u;
    for (unsigned i = 0; i < LR_OBJ_COUNT; i++) {
        lr_obj_t *o = &lr_oam[i];
        memset(o, 0, sizeof *o);
        if (i >= nobj) continue;
        const unsigned wc = rnd() & 3u, h = 1u + rnd() % 64u;
        o->x = (int16_t)((int)(rnd() % 420u) - 70);
        o->y = (int16_t)((int)(rnd() % 300u) - 40);
        o->pattern = (uint16_t)(rnd() % (LR_PATTERN_UNITS + 20u));
        o->attr = lr_obj_attr((uint16_t)h, (uint8_t)wc, (uint8_t)(rnd() % 6u), rnd() & 1u, rnd() & 1u, (rnd() % 8u) != 0u);   // 優先度 0〜4 と描かない 5（2026-11-29）
        if ((rnd() % 16u) == 0u) o->attr = (uint16_t)(o->attr | 0x8C00u);   // 拡張の印で 3（描かない）
        o->attr2 = rnd() & 0x3Fu;
    }
    for (unsigned y = 0; y < VGA_V_ACTIVE; y++) {
        (void)vga_raster_ensure();
        vga_raster_t *r = &vga_raster[y];
        memset(r, 0, sizeof *r);
        if (s % 2u) {
            r->flags = (uint8_t)(rnd() & 7u);
            r->sx[0] = (int16_t)((int)(rnd() % 64u) - 32); r->sx[1] = (int16_t)((int)(rnd() % 64u) - 32);
            r->sy[0] = (int16_t)((int)(rnd() % 16u) - 8);  r->sy[1] = (int16_t)((int)(rnd() % 16u) - 8);
            r->clut[0] = (uint8_t)(rnd() % 8u); r->clut[1] = (uint8_t)(rnd() % 8u);
        }
        (void)vga_raster_ext_ensure();                   // BG2・BG3（2026-11-29）
        vga_raster_ext_t *e = &vga_raster_ext[y];
        memset(e, 0, sizeof *e);
        if (s % 2u) {
            e->flags = (uint8_t)(rnd() & 3u);
            e->sx[0] = (int16_t)((int)(rnd() % 64u) - 32); e->sx[1] = (int16_t)((int)(rnd() % 64u) - 32);
            e->sy[0] = (int16_t)((int)(rnd() % 16u) - 8);  e->sy[1] = (int16_t)((int)(rnd() % 16u) - 8);
            e->clut[0] = (uint8_t)(rnd() % 8u); e->clut[1] = (uint8_t)(rnd() % 8u);
        }
    }
    // 幾何: 倍幅 320 / 等倍 320 / 倍幅 256（余白 16 語）/ 等倍 256
    const unsigned g = s % 4u;
    lr_set_geometry(g >= 2u ? 256u : 320u, (g & 1u) == 0u, g == 2u ? 16u : 0u);
}

int main(void) {
    lr_pattern = h_pattern; lr_map = h_map; lr_palette = h_palette; lr_work = h_work;
    memset(h_work, 0, sizeof h_work);
    for (unsigned k = 0; k < 2u; k++) memset(h_work[k].bgs, 0x80, sizeof h_work[k].bgs);
    const unsigned scenes = 60;                      // 2026-11-29: 面の数 0〜4 を回すので 48 -> 60
    unsigned lines = 0;
    for (unsigned s = 0; s < scenes; s++) {
        scene_setup(s);
        const unsigned nw = lr_output_words(), vw = (s % 4u >= 2u) ? 256u : 320u;
        lr_frame_prepare();                          // アセンブラの版は OAM の要約を使う（実機は video_start_frame で）
        for (unsigned L = 0; L < LR_H; L++) {
            const vga_raster_t *r = (s % 2u) ? (vga_raster_ensure(), &vga_raster[2u * L]) : NULL;
            for (unsigned i = 0; i < LR_W; i++) base_slot[i] = rnd();
            lr_use_asm = false;
            lr_render_pair_raster(0, L, r);
            memcpy(c_pix, &h_work[0].pix[LR_VIEW], LR_W); memcpy(c_pal, &h_work[0].pal[LR_VIEW], LR_W);
            memcpy(c_out, h_work[0].out, sizeof c_out);
            const bool c_opaque = h_work[0].opaque;
            const uint32_t bd2 = rnd() & 0x7FFF7FFFu;
            const vga_mode_t mode = (L & 1u) ? VGA_MODE_NONE : VGA_MODE_CLUT8;
            memcpy(c_slot, base_slot, sizeof c_slot);
            lr_overlay(0, (uint16_t *)(void *)c_slot, mode, bd2);
            memset(h_work[1].pix, 0x5A, sizeof h_work[1].pix);   // 受け場は前の行のごみのつもり
            lr_use_asm = true;
            lr_render_pair_raster(1, L, r);
            const uint8_t *ap = &h_work[1].pix[LR_VIEW], *aq = &h_work[1].pal[LR_VIEW];
            for (unsigned x = 0; x < vw; x++) {
                const bool bt = (ap[x] & 0x80u) && (c_pix[x] & 0x80u);
                if (!bt && ap[x] != c_pix[x]) { ng(s, L, "pix", x); break; }
                if (!(c_pix[x] & 0x80u) && aq[x] != c_pal[x]) { ng(s, L, "pal", x); break; }
            }
            for (unsigned i = 0; i < nw; i++) if (h_work[1].out[i] != c_out[i]) { ng(s, L, "out", i); break; }
            if (h_work[1].opaque != c_opaque) ng(s, L, "opaque", h_work[1].opaque);
            memcpy(a_slot, base_slot, sizeof a_slot);
            lr_overlay(1, (uint16_t *)(void *)a_slot, mode, bd2);
            for (unsigned i = 0; i < LR_W; i++) if (a_slot[i] != c_slot[i]) { ng(s, L, mode == VGA_MODE_NONE ? "overlay-none" : "overlay-fb", i); break; }
            lines++;
        }
    }
    qput_str("END "); qput_dec(lines); qput_dec(bad); qput_end();
    return bad ? 1 : 0;
}
