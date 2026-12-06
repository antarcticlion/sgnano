// ローレゾの出力段（lr_to_out -> lr_overlay）をホストで検算する。scripts/test_lr_overlay.py から使う。
//
// 【なぜ要るか・2026-10-02】320幅・256幅ネイティブでは1ワードに別々の2画素が入る。
// 重ね合わせが下位の画素の透過ビットだけでワード全体を判定していたため、
// 「左が透過・右が不透明」のワードで右の画素が消えた（実機でドットが飛び、スクロールでちらついた）。
// 既存の試験（test_lowres_c.py）は画素値とパレット番号までしか見ておらず、この段を通っていなかった。
//
// スロットの画素 p は「ワード p/2 の、p が偶数なら下位・奇数なら上位の半分」（下位が左）。
// 期待値の定義:
//   倍幅 : スロットの画素 2*off + 2x, 2x+1 がローレゾの x
//   等倍 : スロットの画素 2*off + x がローレゾの x
//   ローレゾの画素が透過なら「下の色」（背景色モードは背景色、FB モードは元のスロットの中身）
//   範囲の外は元のまま
#include <stdio.h>
#include <stdlib.h>
#include "../../src/video/lowres.c"
#include "../../src/video/lowres_m7.c"
#include "../../src/video/lowres_ref.c"

#define SLOT_WORDS 320u

static uint32_t rnd_state = 12345u;
static uint32_t rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8; }

static uint16_t half(const uint32_t *slot, unsigned p) {
    return (uint16_t)((p & 1u) ? (slot[p / 2u] >> 16) : (slot[p / 2u] & 0xFFFFu));
}

static unsigned run_case(unsigned view_w, bool doubled, unsigned off, vga_mode_t mode, unsigned opaque_pct) {
    lr_work_t *const w = &lr_work[0];
    for (unsigned i = 0; i < LR_BUF; i++) {
        const bool tr = (rnd() % 100u) >= opaque_pct;
        w->pix[i] = tr ? (uint8_t)(0x80u | (rnd() & 0x7Fu)) : (uint8_t)(rnd() & 0x7Fu);
        w->pal[i] = (uint8_t)(rnd() % LR_PALETTES);
    }
    // 全画素が不透明なときの近道（w->opaque）も試す
    bool all = true;
    for (unsigned x = 0; x < view_w; x++) if (w->pix[LR_VIEW + x] & 0x80u) all = false;
    w->opaque = all;

    lr_set_geometry(view_w, doubled, off);
    lr_to_out(w);

    static uint32_t slot[SLOT_WORDS], orig[SLOT_WORDS];
    for (unsigned i = 0; i < SLOT_WORDS; i++) slot[i] = orig[i] = (rnd() & 0x7FFFu) | ((rnd() & 0x7FFFu) << 16);
    const uint32_t bd2 = 0x1234u | (0x1234u << 16);
    lr_overlay(0, (uint16_t *)slot, mode, bd2);

    unsigned bad = 0;
    const unsigned px_per = doubled ? 2u : 1u;
    const unsigned p0 = off * 2u, p1 = p0 + view_w * px_per;
    for (unsigned p = 0; p < SLOT_WORDS * 2u; p++) {
        uint16_t want;
        if (p < p0 || p >= p1) {
            want = half(orig, p);
        } else {
            const unsigned x = (p - p0) / px_per;
            const uint8_t q = w->pix[LR_VIEW + x];
            if (q & 0x80u) want = (mode == VGA_MODE_NONE) ? 0x1234u : half(orig, p);
            else           want = lr_palette[w->pal[LR_VIEW + x]][q];
        }
        const uint16_t got = half(slot, p);
        if (got != want) {
            if (bad < 3)
                printf("  NG view=%u %s off=%u mode=%d p=%u got=%04x want=%04x\n",
                       view_w, doubled ? "doubled" : "native", off, (int)mode, p, got, want);
            bad++;
        }
    }
    return bad;
}

static uint8_t   h_pattern[LR_PATTERN_BYTES] __attribute__((aligned(32)));
static lr_me_t  h_map[2][LR_MAP_W * LR_MAP_H];
static uint16_t  h_palette[LR_PALETTES][LR_COLORS];
static lr_work_t h_work[2];

int main(void) {
    lr_pattern = h_pattern; lr_map = h_map; lr_palette = h_palette; lr_work = h_work;
    lr_pattern_bytes = LR_PATTERN_BYTES; lr_pattern_units = LR_PATTERN_UNITS;
    lr_planes = 2; lr_palettes = LR_PALETTES;
    for (unsigned c = 0; c < LR_PALETTES; c++)
        for (unsigned i = 0; i < LR_COLORS; i++) lr_palette[c][i] = (uint16_t)((c * 128u + i) & 0x7FFFu);
    static const struct { unsigned view; bool dbl; unsigned off; } geo[] = {
        { 320, true, 0 },       // 640幅のスロット（モード3〜5、640幅で出すモード6）
        { 320, false, 0 },      // 320幅ネイティブ
        { 256, false, 16 },     // 31kHz の 256幅（320 画素のスロットの両端 32 画素が余白）
        { 256, false, 0 },      // 15kHz の 256幅
    };
    static const vga_mode_t modes[] = { VGA_MODE_NONE, VGA_MODE_CLUT8 };
    static const unsigned opq[] = { 0, 30, 50, 70, 100 };
    unsigned total = 0, cases = 0;
    for (unsigned g = 0; g < sizeof geo / sizeof geo[0]; g++)
        for (unsigned m = 0; m < 2; m++)
            for (unsigned o = 0; o < sizeof opq / sizeof opq[0]; o++)
                for (unsigned r = 0; r < 20; r++) {
                    const unsigned b = run_case(geo[g].view, geo[g].dbl, geo[g].off, modes[m], opq[o]);
                    total += b; cases++;
                }
    printf("%u cases, %u mismatched pixels\n", cases, total);
    return total ? 1 : 0;
}
