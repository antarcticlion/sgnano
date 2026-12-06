#include "video/font.h"

#include <stdio.h>
#include <string.h>

// ---- ROM 内の固定オフセット（EmbFont16 の docs/rom_format.md、ROM の形式 v2.0。2026-11-16 に v1 から移った）----
#define OFF_HEADER 0x000000u
#define OFF_CREDITS 0x000100u
#define OFF_TABLE 0x002000u      // ブロックテーブル（8B x 1024。v1 は 0x1000）
#define OFF_GLYPH_AREA 0x008000u // グリフデータ領域
#define RECORD_SIZE 36u          // 1レコード（exists/half/reserved/data32）
#define BLOCK_CHARS 256u
#define FONT_MAGIC 0x544E4F46u // "FONT"

// ブロックテーブルの1件（8B）。u32 glyph_offset / u16 block_id / u8 line_value / u8 予約
//
// 【意図的】`block_id` と `reserved` はこのコードでは読まないが、**ROM の並びを表すために残す**。
// 詰めると仕様書（EmbFont16 の docs/rom_format.md）と読み比べられなくなり、オフセットもずれる。
// cppcheck-suppress-begin unusedStructMember
typedef struct __attribute__((packed)) {
    uint32_t glyph_offset;
    uint16_t block_id;
    uint8_t line_value; // 下位4bit=start行、上位4bit=行数-1
    uint8_t reserved;
} font_block_entry_t;
// cppcheck-suppress-end unusedStructMember

static bool rom_ok;
static uint32_t rom_char_count;

static inline const uint8_t *rom_at(uint32_t off) {
    return (const uint8_t *)(FONT_ROM_BASE + off);
}

static inline uint32_t rd32(uint32_t off) {
    uint32_t v;
    memcpy((&v), rom_at(off),
           sizeof(v)); // ROM は4バイト境界でない位置も読むため memcpy で
    return v;
}

bool font_init(void) {
    rom_ok = false;
    rom_char_count = 0;
    if ((rd32(OFF_HEADER) != FONT_MAGIC))
        return false;
    const uint32_t version = rd32((OFF_HEADER + 4));
    if (((version >> 16) != 2))
        return false; // メジャー版数 2 のみ対応（v1 の ROM は表の置き場が違う。EmbFont16Uni.uf2 を書き込む）
    rom_char_count = rd32((OFF_HEADER + 8));
    rom_ok = true;
    return true;
}

bool font_available(void) {
    return rom_ok;
}
uint32_t font_char_count(void) {
    return rom_char_count;
}

static bool font_glyph_raw(uint32_t cp,
                           uint16_t rows[FONT_CELL_HEIGHT], bool *half) {
    for (unsigned i = 0; (i < FONT_CELL_HEIGHT); (i++))
        rows[i] = 0;
    if (half)
        *half = true;
    if (((!rom_ok) || (cp > 0x3FFFFu)))
        return false;

    font_block_entry_t e;
    memcpy((&e), rom_at((OFF_TABLE + ((cp >> 8) * sizeof(e)))), sizeof(e));
    if ((e.glyph_offset == 0xFFFFFFFFu))
        return false; // 空ブロック

    const uint32_t rec =
        (((OFF_GLYPH_AREA + e.glyph_offset) + ((cp & 0xFFu) * RECORD_SIZE)));
    const uint8_t *r = rom_at(rec);
    if ((!r[0]))
        return false; // exists == 0
    if (half)
        *half = ((r[1] != 0));

    const unsigned start = ((e.line_value & 0x0Fu));
    const unsigned lines = (((e.line_value >> 4) + 1u));
    const uint8_t *bm = ((r + 4));
    for (unsigned k = 0; (k < lines); (k++)) {
        const unsigned y = ((start + k));
        if ((y >= FONT_CELL_HEIGHT))
            break;
        rows[y] =
            (uint16_t)((bm[(k * 2)] << 8) |
                       bm[((k * 2) + 1)]); // 1バイト目が左8ドット、MSBが左端
    }
    return true;
}

bool font_get_glyph(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half) {
    return font_glyph_raw(cp, rows, half);
}

// 表示用のフォールバック。cp が無ければ規定文字の並びを試す。
bool font_get_glyph_fallback(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT],
                             bool *half) {
    if ((cp && font_glyph_raw(cp, rows, half)))
        return true;
    static const uint32_t fb[] = {FONT_FALLBACK_CP, '?', 0x3013u, ' '};
    for (unsigned i = 0; (i < (sizeof fb / sizeof fb[0])); i++) {
        if ((fb[i] != cp) && font_glyph_raw(fb[i], rows, half))
            return true;
    }
    for (unsigned i = 0; (i < FONT_CELL_HEIGHT); (i++))
        rows[i] = 0;
    if (half)
        *half = true;
    return false;
}

// 規定文字の幅（半角なら true）。font_is_half のフォールバック用。
static bool fallback_half(void) {
    uint16_t rows[FONT_CELL_HEIGHT];
    bool h = true;
    return ((font_get_glyph_fallback(0, rows, (&h)) ? h : true));
}

bool font_is_half(uint32_t cp) {
    if (((cp < 0x80u) || (!rom_ok)))
        return true;
    if ((cp > 0x3FFFFu))
        return fallback_half();
    // 同じブロック（256文字）が続くことが多い（テキストの索引づくり）ので、ブロックの項目を1つ覚えておく
    static uint32_t last_blk = 0xFFFFFFFFu, last_off;
    const uint32_t blk = ((cp >> 8));
    if ((blk != last_blk)) {
        font_block_entry_t e;
        memcpy((&e), rom_at((OFF_TABLE + (blk * sizeof(e)))), sizeof(e));
        last_blk = blk;
        last_off = e.glyph_offset;
    }
    if ((last_off == 0xFFFFFFFFu))
        return fallback_half(); // 空ブロック
    const uint8_t *r =
        rom_at(((OFF_GLYPH_AREA + last_off) + ((cp & 0xFFu) * RECORD_SIZE)));
    if ((!r[0]))
        return fallback_half(); // 収録なし
    return (r[1] != 0); // あれば半角/全角のフラグ
}

void font_print_info(void) {
    if ((!rom_ok)) {
        printf("[font] ROM not found at 0x%08X (no \"FONT\" magic). "
               "Write EmbFont16Uni.uf2 first\n",
               (unsigned)FONT_ROM_BASE);
        return;
    }
    printf("[font] EmbFont16 ROM @0x%08X, version %u.%u, %u glyphs\n",
           (unsigned)FONT_ROM_BASE, (unsigned)(rd32((OFF_HEADER + 4)) >> 16),
           (unsigned)(rd32((OFF_HEADER + 4)) & 0xFFFFu),
           (unsigned)rom_char_count);
}
