// SingleStepTests（8086、MIT）を apps/lib/cpu/cpu8086.c に当てる試しの道具（2026-12-06）。
// 標準入力から試しを読み、1 命令を走らせて結果を標準出力へ。比べるのは scripts/test_cpu8086.py。
//   入力（1 つの試し、リトルエンディアン）:
//     regs[14]:u16 (ax,bx,cx,dx,cs,ss,ds,es,sp,bp,si,di,ip,flags)
//     | n:u16 (addr:u32 val:u8)*n
//     | m:u16 addr:u32*m
//   出力:
//     regs[14]:u16 | val:u8*m
// 引数 "page" なら 256 個の 4KB ページの表をすべて RAM に向け、"func" なら関数だけで走らせる。
#include "cpu8086.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[1024 * 1024];

static uint8_t rd(void *ctx, uint32_t a) {
    (void)ctx;
    return ram[a & 0xFFFFFu];
}

static void wr(void *ctx, uint32_t a, uint8_t v) {
    (void)ctx;
    ram[a & 0xFFFFFu] = v;
}

static int get(void *p, size_t n) {
    return fread(p, 1, n, stdin) == n;
}

int main(int argc, char **argv) {
    const int pages = (argc > 1) && (strcmp(argv[1], "page") == 0);
    static uint32_t init_addr[4096];
    static uint32_t want[4096];
    for (;;) {
        uint16_t r[14];
        uint16_t n;
        uint16_t m;
        if (!get(r, sizeof(r))) {
            break;
        }
        if (!get(&n, 2) || n > 4096) {
            return 1;
        }
        for (unsigned i = 0; i < n; i++) {
            uint32_t a;
            uint8_t v;
            if (!get(&a, 4) || !get(&v, 1)) {
                return 1;
            }
            a &= 0xFFFFFu;
            init_addr[i] = a;
            ram[a] = v;
        }
        if (!get(&m, 2) || m > 4096 || !get(want, (size_t)m * 4u)) {
            return 1;
        }
        cpu8086_t c;
        cpu8086_init(&c, rd, wr, NULL);
        if (pages) {
            for (unsigned i = 0; i < 256; i++) {
                c.rd_page[i] = ram + (i * 4096u);
                c.wr_page[i] = ram + (i * 4096u);
            }
        }
        c.regs[CPU8086_AX] = r[0];
        c.regs[CPU8086_BX] = r[1];
        c.regs[CPU8086_CX] = r[2];
        c.regs[CPU8086_DX] = r[3];
        c.sregs[CPU8086_CS] = r[4];
        c.sregs[CPU8086_SS] = r[5];
        c.sregs[CPU8086_DS] = r[6];
        c.sregs[CPU8086_ES] = r[7];
        c.regs[CPU8086_SP] = r[8];
        c.regs[CPU8086_BP] = r[9];
        c.regs[CPU8086_SI] = r[10];
        c.regs[CPU8086_DI] = r[11];
        c.ip = r[12];
        c.flags = r[13];

        (void)cpu8086_step(&c);

        uint16_t out[14];
        out[0] = c.regs[CPU8086_AX];
        out[1] = c.regs[CPU8086_BX];
        out[2] = c.regs[CPU8086_CX];
        out[3] = c.regs[CPU8086_DX];
        out[4] = c.sregs[CPU8086_CS];
        out[5] = c.sregs[CPU8086_SS];
        out[6] = c.sregs[CPU8086_DS];
        out[7] = c.sregs[CPU8086_ES];
        out[8] = c.regs[CPU8086_SP];
        out[9] = c.regs[CPU8086_BP];
        out[10] = c.regs[CPU8086_SI];
        out[11] = c.regs[CPU8086_DI];
        out[12] = c.ip;
        out[13] = c.flags;
        fwrite(out, 1, sizeof(out), stdout);
        for (unsigned i = 0; i < m; i++) {
            fputc(ram[want[i] & 0xFFFFFu], stdout);
        }
        // 使用した RAM だけ 0 に戻す（1MB 全体の memset を避けて高速化）
        for (unsigned i = 0; i < n; i++) {
            ram[init_addr[i]] = 0;
        }
        for (unsigned i = 0; i < m; i++) {
            ram[want[i] & 0xFFFFFu] = 0;
        }
    }
    return 0;
}
