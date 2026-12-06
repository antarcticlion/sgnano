// text.c（テキスト面）をホストで動かす（2026-10-10、属性の拡張の試験。scripts/test_text_attr.py から使う）。
// フォントは決まった形の字に差し替える:
//   'A'（半角）: 点 (0,0) と (5,9)。'B'（半角）: 縦線 x=2。U+3042（全角）: 点 (0,0)・(15,3)・(9,12)。U+3044（全角）: 横線 y=5 の左半分
// 入力（標準入力）: 1 行に「col row cp attr」。そのあと展開して、置いたセル（と全角の右側）のグリフを "G col row b0..b15" で出す。
// 「R col row cp attr」は 1 セルをそのまま置く（text_put_raw。倍角のセルごとの線の試験）。
// 「Q col row cp attr」は text_render_char で外へ描いて text_put_rendered で置く（2026-11-27、起動バナーの「Ａ」）。展開はしない。
// 出し方は ふつうの行と同じ "G ..."、ほかに "A col row ch attr dirty" でセルの中身と展開の印も出す
// 続けて "L y off" の行でブリンクの半周期（off=1 で消えている）を決めてライン合成し、"P y 画素の色番号..." を出す
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
uint32_t host_time_us;
#include "../../src/video/text.c"

void *vmem_alloc(size_t bytes, size_t align, vmem_life_t life, const char *name) { (void)align; (void)life; (void)name; return calloc(1, bytes); }
bool vmem_free(void *p) { free(p); return true; }
size_t vmem_free_largest(void) { return 1u << 20; }
size_t vmem_free_total(void) { return 1u << 20; }   // 2026-11-13: グリフの行を取る前に見る
bool font_is_half(uint32_t cp) { return cp < 0x3000u; }
bool font_get_glyph(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half) {
    memset(rows, 0, FONT_CELL_HEIGHT * 2);
    *half = cp < 0x3000u;
    switch (cp) {
    case 'A': rows[0] = 0x8000; rows[9] = 0x8000 >> 5; return true;
    case 'B': for (int i = 0; i < 16; i++) rows[i] = 0x8000 >> 2; return true;
    case 0x3042: rows[0] = 0x8000; rows[3] = 0x0001; rows[12] = 0x8000 >> 9; return true;
    case 0x3044: rows[5] = 0xFF00; return true;
    default: return false;
    }
}

bool font_get_glyph_fallback(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half) { return font_get_glyph(cp, rows, half); }
int main(void) {
    text_open();
    text_set_palette(1, 1); text_set_palette(2, 2);
    enabled = true;
    char line[128];
    unsigned placed[256][2], np = 0;
    while (fgets(line, sizeof line, stdin)) {
        unsigned col, row, cp; unsigned long attr;
        if (line[0] == 'L') {
            unsigned y, off;
            if (sscanf(line + 1, "%u %u", &y, &off) != 2) continue;
            host_time_us = off ? 500000u : 0u;
            text_refresh(0);
            uint16_t px[640];
            for (unsigned i = 0; i < 640; i++) px[i] = 0xEEEE;   // 透過なら残る値
            text_overlay_line(px, y);
            printf("P %u", y);
            for (unsigned i = 0; i < 64; i++) printf(" %x", px[i]);
            printf("\n");
            continue;
        }
        if (line[0] == 'R') {                                   // 1 セルをそのまま置く（セルごとの線の試験。2026-10-27）
            unsigned rcol, rrow, rcp; unsigned long rattr;
            if (sscanf(line + 1, "%u %u %x %lx", &rcol, &rrow, &rcp, &rattr) != 4) continue;
            text_put_raw(rcol, rrow, (uint16_t)rcp, (uint32_t)rattr);
            text_refresh(0);
            printf("G %u %u", rcol, rrow);
            const uint8_t *gp = glyph[rrow] ? glyph[rrow] + (size_t)rcol * TEXT_CELL_H : NULL;
            for (unsigned y = 0; y < 16; y++) printf(" %02x", gp ? gp[y] : 0u);
            printf("\n");
            continue;
        }
        if (line[0] == 'Q') {
            unsigned qcol, qrow, qcp; unsigned long qattr;
            if (sscanf(line + 1, "%u %u %x %lx", &qcol, &qrow, &qcp, &qattr) != 4) continue;
            text_cell_img_t cells[8];
            const unsigned n = text_render_char(qcp, (uint32_t)qattr, cells, 8);
            text_put_rendered(qcol, qrow, cells, n);            // 展開しない（写すだけで済むこと）
            for (unsigned i = 0; i < n; i++) {
                const unsigned c = qcol + cells[i].dx, r = qrow + cells[i].dy;
                printf("G %u %u", c, r);
                const uint8_t *gp = glyph[r] ? glyph[r] + (size_t)c * TEXT_CELL_H : NULL;
                for (unsigned y = 0; y < 16; y++) printf(" %02x", gp ? gp[y] : 0u);
                printf("\n");
                printf("A %u %u %x %lx %u\n", c, r, (unsigned)vram_ch[r][c], (unsigned long)vram_at[r][c], (unsigned)is_dirty(r, c));
            }
            continue;
        }
        if (line[0] == 'S') {                                   // セルの中身と展開の印（ふつうの置き方のあと。Q と比べる）
            unsigned scol, srow;
            if (sscanf(line + 1, "%u %u", &scol, &srow) != 2) continue;
            printf("A %u %u %x %lx %u\n", scol, srow, (unsigned)vram_ch[srow][scol], (unsigned long)vram_at[srow][scol], (unsigned)is_dirty(srow, scol));
            continue;
        }
        if (sscanf(line, "%u %u %x %lx", &col, &row, &cp, &attr) != 4) continue;
        const unsigned n = text_put(col, row, cp, (uint32_t)attr);
        for (unsigned v = 0; v < ((attr & TATTR_DH) ? 2u : 1u); v++)   // 縦倍角は次の行にも置かれる
            for (unsigned k = 0; k < n && np < 256; k++) { placed[np][0] = col + k; placed[np][1] = row + v; np++; }
        text_refresh(0);
        for (unsigned i = 0; i < np; i++) {
            printf("G %u %u", placed[i][0], placed[i][1]);
            const uint8_t *gp = glyph[placed[i][1]] ? glyph[placed[i][1]] + (size_t)placed[i][0] * TEXT_CELL_H : NULL;
            for (unsigned y = 0; y < 16; y++) printf(" %02x", gp ? gp[y] : 0u);
            printf("\n");
        }
        np = 0;
    }
    return 0;
}
