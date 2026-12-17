// SingleStepTests（m68000、MIT）を apps/lib/cpu/cpu68000.c に当てる道具（2026-12-15）。
// 標準入力から試しを読み、1 命令走らせて結果を標準出力へ。
#include "cpu68000.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[1u << 24];
static uint32_t touched[1u << 16];
static unsigned ntouched;

static uint8_t rd(void *ctx, uint32_t addr) {
    (void)ctx;
    return ram[addr & 0xFFFFFFu];
}
static void wr(void *ctx, uint32_t addr, uint8_t v) {
    (void)ctx;
    addr &= 0xFFFFFFu;
    ram[addr] = v;
    if (ntouched < (1u << 16))
        touched[ntouched++] = addr;
}

static int get(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }
static uint32_t g32(void) {
    uint8_t b[4];
    if (!get(b, 4)) return 0;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static uint16_t g16(void) {
    uint8_t b[2];
    if (!get(b, 2)) return 0;
    return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}
static uint8_t g8(void) {
    uint8_t b;
    if (!get(&b, 1)) return 0;
    return b;
}
static void p32(uint32_t v) {
    const uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                           (uint8_t)(v >> 24) };
    fwrite(b, 1, 4, stdout);
}
static void p16(uint16_t v) {
    const uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    fwrite(b, 1, 2, stdout);
}

int main(void) {
    for (;;) {
        uint32_t regs[19];
        uint8_t buf[19 * 4];
        if (!get(buf, sizeof buf)) break;
        for (int i = 0; i < 19; i++)
            regs[i] = (uint32_t)buf[i * 4] | ((uint32_t)buf[i * 4 + 1] << 8) |
                      ((uint32_t)buf[i * 4 + 2] << 16) |
                      ((uint32_t)buf[i * 4 + 3] << 24);
        uint16_t pf0 = g16(), pf1 = g16();
        ntouched = 0;
        uint16_t ninit = g16();
        for (unsigned i = 0; i < ninit; i++) {
            uint32_t a = g32();
            uint8_t v = g8();
            ram[a & 0xFFFFFFu] = v;
            if (ntouched < (1u << 16))
                touched[ntouched++] = a & 0xFFFFFFu;
        }
        uint16_t ncheck = g16();
        static uint32_t check[1u << 16];
        for (unsigned i = 0; i < ncheck; i++)
            check[i] = g32();

        cpu68000_t c;
        cpu68000_init(&c, rd, wr, NULL);
        for (int i = 0; i < 8; i++) c.d[i] = regs[i];
        for (int i = 0; i < 7; i++) c.a[i] = regs[8 + i];
        c.usp = regs[15];
        c.ssp = regs[16];
        c.sr = (uint16_t)regs[17];
        c.pc = regs[18] - 4u;
        c.pf[0] = pf0;
        c.pf[1] = pf1;

        cpu68000_step(&c);

        for (int i = 0; i < 8; i++) p32(c.d[i]);
        for (int i = 0; i < 7; i++) p32(c.a[i]);
        p32(c.usp);
        p32(c.ssp);
        p32(c.sr);
        p32(c.pc + 4u);
        p16(c.pf[0]);
        p16(c.pf[1]);
        for (unsigned i = 0; i < ncheck; i++)
            fputc(ram[check[i] & 0xFFFFFFu], stdout);
        for (unsigned i = 0; i < ntouched; i++)
            ram[touched[i]] = 0;
    }
    return 0;
}
