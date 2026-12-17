// SingleStepTests（Z80、MIT）を apps/lib/cpu/cpu_z80.c に当てる道具（2026-12-15）。
// 標準入力から試しを読み、1 命令を走らせて結果を標準出力へ。比べるのは scripts/test_cpu_z80.py。
//   page = 256 ページの表を全部 RAM へ / func = 表を空にして関数だけで走らせる
#include "cpu_z80.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[65536];
static uint8_t rd(void *ctx, uint16_t a) { (void)ctx; return ram[a]; }
static void wr(void *ctx, uint16_t a, uint8_t v) { (void)ctx; ram[a] = v; }

typedef struct {
    uint16_t port;
    uint8_t val;
    uint8_t used;
} prd_t;
static prd_t prd[16];
static int np_reads;
static uint16_t pwr_addr[16];
static uint8_t pwr_val[16];
static int np_writes;

static uint8_t io_rd(void *ctx, uint16_t port) {
    (void)ctx;
    for (int i = 0; i < np_reads; i++) {
        if (prd[i].port == port) {
            prd[i].used = 1;
            return prd[i].val;
        }
    }
    return 0xFF;
}
static void io_wr(void *ctx, uint16_t port, uint8_t v) {
    (void)ctx;
    if (np_writes < 16) {
        pwr_addr[np_writes] = port;
        pwr_val[np_writes] = v;
        np_writes++;
    }
}

static int get(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }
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

int main(int argc, char **argv) {
    const int pages = argc > 1 && !strcmp(argv[1], "page");
    for (;;) {
        uint16_t w[5];
        uint8_t b[16];
        uint16_t alt[4];
        if (!get(w, 10)) break;
        if (!get(b, 16)) return 1;
        if (!get(alt, 8)) return 1;

        memset(ram, 0, sizeof ram);
        uint16_t n = g16();
        for (unsigned i = 0; i < n; i++) {
            uint16_t a = g16();
            uint8_t v = g8();
            ram[a] = v;
        }
        np_reads = g8();
        if (np_reads > 16) return 1;
        for (int i = 0; i < np_reads; i++) {
            prd[i].port = g16();
            prd[i].val = g8();
            prd[i].used = 0;
        }
        np_writes = 0;
        uint16_t m = g16();
        static uint16_t want_addrs[4096];
        if (m > 4096) return 1;
        for (unsigned i = 0; i < m; i++) want_addrs[i] = g16();

        cpu_z80_t c;
        cpu_z80_init(&c, rd, wr, NULL);
        cpu_z80_set_io(&c, io_rd, io_wr);
        if (pages) {
            for (unsigned i = 0; i < 256; i++) {
                c.rd_page[i] = ram + i * 256u;
                c.wr_page[i] = ram + i * 256u;
            }
        }
        c.pc = w[0];
        c.sp = w[1];
        c.ix = w[2];
        c.iy = w[3];
        c.wz = w[4];
        c.a = b[0]; c.b = b[1]; c.c = b[2]; c.d = b[3];
        c.e = b[4]; c.f = b[5]; c.h = b[6]; c.l = b[7];
        c.i = b[8]; c.r = b[9];
        c.ei_pending = b[10] != 0;
        c.p = b[11]; c.q = b[12];
        c.iff1 = b[13]; c.iff2 = b[14]; c.im = b[15];
        c.a2 = (uint8_t)(alt[0] >> 8); c.f2 = (uint8_t)alt[0];
        c.b2 = (uint8_t)(alt[1] >> 8); c.c2 = (uint8_t)alt[1];
        c.d2 = (uint8_t)(alt[2] >> 8); c.e2 = (uint8_t)alt[2];
        c.h2 = (uint8_t)(alt[3] >> 8); c.l2 = (uint8_t)alt[3];

        uint32_t cyc = cpu_z80_step(&c);

        uint16_t ow[5] = { c.pc, c.sp, c.ix, c.iy, c.wz };
        fwrite(ow, 1, 10, stdout);
        uint8_t ob[16];
        ob[0] = c.a; ob[1] = c.b; ob[2] = c.c; ob[3] = c.d;
        ob[4] = c.e; ob[5] = c.f; ob[6] = c.h; ob[7] = c.l;
        ob[8] = c.i; ob[9] = c.r; ob[10] = c.ei_pending ? 1 : 0;
        ob[11] = c.p; ob[12] = c.q;
        ob[13] = c.iff1; ob[14] = c.iff2; ob[15] = c.im;
        fwrite(ob, 1, 16, stdout);
        uint16_t ow2[4] = {
            (uint16_t)(((uint16_t)c.a2 << 8) | c.f2),
            (uint16_t)(((uint16_t)c.b2 << 8) | c.c2),
            (uint16_t)(((uint16_t)c.d2 << 8) | c.e2),
            (uint16_t)(((uint16_t)c.h2 << 8) | c.l2)
        };
        fwrite(ow2, 1, 8, stdout);
        uint16_t cy16 = (uint16_t)cyc;
        fwrite(&cy16, 1, 2, stdout);
        uint8_t nw = (uint8_t)np_writes;
        fwrite(&nw, 1, 1, stdout);
        for (int i = 0; i < np_writes; i++) {
            fwrite(&pwr_addr[i], 1, 2, stdout);
            fwrite(&pwr_val[i], 1, 1, stdout);
        }
        for (unsigned i = 0; i < m; i++) fputc(ram[want_addrs[i]], stdout);
    }
    return 0;
}
