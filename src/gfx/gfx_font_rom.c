// gfx の字の形: フォント ROM（EmbFont16、16 ドット、半角 8 / 全角 16）（2026-11-13、ファームだけ）。
// 読み出しはフラッシュ（XIP）。描くのは言語・SGX のタスクなので、そのまま読んでよい（表示の取得の間は関所で待たされるだけ）
#include "gfx/gfx_int.h"
#include "video/font.h"

static unsigned rom_glyph(const gfx_font_t *f, uint32_t cp, uint32_t vs,
                          uint32_t *rows) {
    (void)f;
    (void)vs;
    uint16_t r16[FONT_CELL_HEIGHT];
    bool half = true;
    if ((!font_get_glyph_fallback(cp, r16, (&half))))
        return 8u; // 規定文字も無い（ROM が無い）
    for (unsigned y = 0; (y < FONT_CELL_HEIGHT); (y++))
        rows[y] = (((uint32_t)r16[y] << 16));
    return ((half ? 8u : 16u));
}
static unsigned rom_advance(const gfx_font_t *f, uint32_t cp, uint32_t vs) {
    (void)f;
    (void)vs;
    return ((font_is_half(cp) ? 8u : 16u));
}
const gfx_font_ops_t gfx_font_rom = {FONT_CELL_HEIGHT, 13u, rom_glyph,
                                     rom_advance, NULL};
