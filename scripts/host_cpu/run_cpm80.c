// CP/M-80 の .COM をホストで走らせる試しの道具（2026-12-15）。
// sgcc --target=z80 の出力を 0x0100 に読み、BDOS の関数 2/9/0 だけを扱う。
//   gcc -I apps/lib/cpu scripts/host_cpu/run_cpm80.c apps/lib/cpu/cpu_z80.c
//   ./a.out file.com [args...]
// file.com の後ろの引数は CP/M-80 のコマンド行（0x0080 に長さ、0x0081 から）へ空白区切りで入れる。
#include "cpu_z80.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BDOS_ADDR 0x0005u

static uint8_t mem[65536];

static uint8_t rd(void *ctx, uint16_t a) { (void)ctx; return mem[a]; }
static void wr(void *ctx, uint16_t a, uint8_t v) { (void)ctx; mem[a] = v; }

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : NULL;
    int guest_start = 2;
    if (!path) {
        fprintf(stderr, "usage: run_cpm80 file.com [args...]\n");
        return 2;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    static uint8_t img[65536];
    size_t n = fread(img, 1, sizeof img, f);
    fclose(f);
    if (n < 4 || n > 0xFD00u) {
        fprintf(stderr, "run_cpm80: bad file size %zu\n", n);
        return 2;
    }
    memset(mem, 0, sizeof mem);
    memcpy(mem + 0x0100, img, n);
    unsigned clen = 0;
    for (int i = guest_start; i < argc && clen < 126u; i++) {
        if (!argv[i]) continue;
        if (clen > 0u && clen < 126u) mem[0x0081u + clen++] = ' ';
        for (const char *q = argv[i]; *q && clen < 126u; q++)
            mem[0x0081u + clen++] = (uint8_t)*q;
    }
    mem[0x0080u] = (uint8_t)clen;
    mem[0x0081u + clen] = 0;

    cpu_z80_t cpu;
    cpu_z80_init(&cpu, rd, wr, NULL);
    for (unsigned i = 0; i < 256; i++) {
        cpu.rd_page[i] = mem + i * 256u;
        cpu.wr_page[i] = mem + i * 256u;
    }
    cpu_z80_reset(&cpu);
    cpu.sp = 0xFD00u;
    cpu.pc = 0x0100u;

    uint64_t total = 0;
    for (;;) {
        if (cpu.pc == BDOS_ADDR) {
            uint8_t func = cpu.c;
            if (func == 0)
                break;
            if (func == 2) {
                putchar(cpu.e);
            } else if (func == 9) {
                uint16_t a = (uint16_t)(((uint16_t)cpu.d << 8) | cpu.e);
                for (;;) {
                    uint8_t ch = mem[a++];
                    if (ch == '$' || ch == 0) break;
                    putchar(ch);
                }
                cpu.a = '$';
            } else if (func == 11) {
                cpu.a = 0;
            } else if (func == 12) {
                cpu.a = 0;
                cpu.b = 0;
            } else {
                cpu.a = 0;
            }
            // CALL 5 の戻り先（スタックの下位 2 バイト）へ戻る
            uint8_t lo = mem[cpu.sp];
            uint8_t hi = mem[(uint16_t)(cpu.sp + 1u)];
            cpu.sp = (uint16_t)(cpu.sp + 2u);
            cpu.pc = (uint16_t)(lo | ((uint16_t)hi << 8));
            continue;
        }
        uint32_t used = cpu_z80_step(&cpu);
        total += used;
        if (cpu.pc == BDOS_ADDR) continue;
        if (cpu.pc == 0u && !cpu.halted) {
            fprintf(stderr, "run_cpm80: jumped to 0 after %llu cycles\n",
                    (unsigned long long)total);
            return 3;
        }
        if (used == 0) {
            fprintf(stderr, "run_cpm80: stopped at pc=%04x\n", cpu.pc);
            return 3;
        }
        if (total > 200000000ull) {
            fprintf(stderr, "run_cpm80: timeout at pc=%04x\n", cpu.pc);
            return 3;
        }
    }
    fflush(stdout);
    return 0;
}
