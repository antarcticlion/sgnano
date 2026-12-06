// gfx の字の形: 8x8（2026-11-13）。src/video/fonts の font128_set_normal（256 字、1 字 64 バイトで 1 画素 1 バイト、0x00 / 0xFF）。
// ホストの試験でも使える（フォント ROM の代わり）
#include "gfx/gfx_int.h"
#include "video/fonts/font128.h"

static unsigned g8_glyph(const gfx_font_t *f, uint32_t cp, uint32_t vs,
                         uint32_t *rows) {
    (void)f;
    (void)vs;
    if ((cp > 255u))
        cp = '?';
    const uint8_t *g = font128_set_normal[cp];
    for (unsigned y = 0; (y < 8u); (y++)) {
        uint32_t r = 0;
        for (unsigned x = 0; (x < 8u); (x++))
            if (g[((y * 8u) + x)])
                r |= ((1u << (31u - x)));
        rows[y] = r;
    }
    return 8u;
}
static unsigned g8_advance(const gfx_font_t *f, uint32_t cp, uint32_t vs) {
    (void)f;
    (void)cp;
    (void)vs;
    return 8u;
}
const gfx_font_ops_t gfx_font_8x8 = {8u, 7u, g8_glyph, g8_advance, NULL};
