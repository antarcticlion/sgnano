// SingleStepTests（6502、MIT）を apps/lib/cpu/cpu6502.c に当てる試しの道具（2026-11-22、SPEC_sidplay.md §10）。
// 標準入力から試しを読み、1 命令を走らせて結果を標準出力へ。比べるのは scripts/test_cpu6502.py。
//   入力（1 つの試し、すべて小さい方が先）:
//     pc:u16 s a x y p:u8 | n:u16 (addr:u16 val:u8)*n | m:u16 addr:u16*m
//   出力: pc:u16 s a x y p:u8 cycles:u16 | val:u8*m
// 引数 "page" なら 256 個のページの表をすべて RAM に向け、"func" なら表を空にして読み書きの関数だけで走らせる。
#include "cpu6502.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[65536];
static uint8_t rd(void *ctx, uint16_t a) { (void)ctx; return ram[a]; }
static void wr(void *ctx, uint16_t a, uint8_t v) { (void)ctx; ram[a] = v; }

static int get(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(int argc, char **argv) {
    const int pages = argc > 1 && !strcmp(argv[1], "page");
    static uint16_t want[4096];
    for (;;) {
        uint16_t pc, n, m;
        uint8_t r[5];
        if (!get(&pc, 2)) break;
        if (!get(r, 5) || !get(&n, 2)) return 1;
        memset(ram, 0, sizeof ram);
        for (unsigned i = 0; i < n; i++) {
            uint16_t a; uint8_t v;
            if (!get(&a, 2) || !get(&v, 1)) return 1;
            ram[a] = v;
        }
        if (!get(&m, 2) || m > 4096 || !get(want, (size_t)m * 2u)) return 1;
        cpu6502_t c;
        cpu6502_init(&c, rd, wr, NULL);
        if (pages) for (unsigned i = 0; i < 256; i++) { c.rd_page[i] = ram + i * 256u; c.wr_page[i] = ram + i * 256u; }
        c.pc = pc; c.sp = r[0]; c.a = r[1]; c.x = r[2]; c.y = r[3]; c.p = r[4];
        const uint32_t used = cpu6502_run(&c, 1);
        uint8_t out[8];
        memcpy(out, &c.pc, 2);
        out[2] = c.sp; out[3] = c.a; out[4] = c.x; out[5] = c.y; out[6] = c.p;
        fwrite(out, 1, 7, stdout);
        const uint16_t cy = (uint16_t)used;
        fwrite(&cy, 1, 2, stdout);
        for (unsigned i = 0; i < m; i++) fputc(ram[want[i]], stdout);
    }
    return 0;
}
