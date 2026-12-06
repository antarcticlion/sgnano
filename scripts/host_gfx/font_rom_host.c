// ホストの試し用: フォント ROM の代わり（8x8 を 2 倍の 16 ドットとして）（2026-11-13）
#include "gfx/gfx.h"
static unsigned rom_glyph(const gfx_font_t *f, uint32_t cp, uint32_t vs,
                          uint32_t *rows) {
    uint32_t r8[8];
    const unsigned w = gfx_font_8x8.glyph(f, cp, vs, r8);
    for (unsigned y = 0; y < 16u; y++) {
        const uint32_t s = r8[y / 2u];
        uint32_t d = 0;
        for (unsigned x = 0; x < 8u; x++) if (s & (1u << (31u - x))) d |= 3u << (30u - 2u * x);
        rows[y] = d;
    }
    (void)w;
    return cp < 0x2E80u ? 8u : 16u;                     // 8x8 を横に縮めずに 16 段へ（半角は左の 8 ドット）
}
static unsigned rom_advance(const gfx_font_t *f, uint32_t cp, uint32_t vs) {
    (void)f;
    (void)vs;
    return cp < 0x2E80u ? 8u : 16u;
}   // ROM と同じく ASCII などは半角
const gfx_font_ops_t gfx_font_rom = {16u, 13u, rom_glyph, rom_advance, NULL};
