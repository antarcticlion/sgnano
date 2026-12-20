// Motorola 68000 のフラットイメージをホストで走らせる試しの道具（2026-12-15）。
// sgcc --target=68000 の出力を 0x0000 に読み、cpu68000.c で実行する。
// モニターの約束: TRAP #15（ベクタ 47）で D0=0 終了（D1=状態）、D0=1 文字出力（D1=文字）。
// ベクタ 47 の飛び先（画像内の RTE）に PC が来たら割り込みを処理して RTE を実行する。
//   gcc -I apps/lib/cpu scripts/host_cpu/run_m68k.c apps/lib/cpu/cpu68000.c
//   ./a.out file.bin
#include "cpu68000.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define M68K_MEM_SIZE 0x00100000u
#define M68K_STACK_TOP 0x000FF000u

static uint8_t mem[M68K_MEM_SIZE];

static uint8_t rd(void *ctx, uint32_t a) {
    (void)ctx;
    a &= 0x00FFFFFFu;
    return a < M68K_MEM_SIZE ? mem[a] : 0;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
    (void)ctx;
    a &= 0x00FFFFFFu;
    if (a < M68K_MEM_SIZE) mem[a] = v;
}
static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int main(int argc, char **argv) {
    uint64_t max_cycles = 500000000ull;
    const char *path = NULL;
    int guest_start = argc;
    for (int i = 1; i < argc; i++) {
        if (!path && strncmp(argv[i], "--max-cycles=", 13) == 0) {
            max_cycles = strtoull(argv[i] + 13, NULL, 0);
        } else if (!path) {
            path = argv[i];
            guest_start = i + 1;
        }
    }
    if (!path) {
        fprintf(stderr, "usage: run_m68k [--max-cycles=N] file.bin [args...]\n");
        return 2;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    static uint8_t img[M68K_STACK_TOP];
    size_t n = fread(img, 1, sizeof img, f);
    fclose(f);
    if (n < 8 || n > M68K_STACK_TOP) {
        fprintf(stderr, "run_m68k: bad file size %zu\n", n);
        return 2;
    }
    memset(mem, 0, sizeof mem);
    memcpy(mem, img, n);
    // フラット画像のコマンド行（スタックより上の空き、NUL 終端）を A5 で渡す
    unsigned clen = 0u;
    for (int i = guest_start; i < argc && clen < 250u; i++) {
        if (clen > 0u && clen < 250u) mem[0x000FFE00u + clen++] = ' ';
        for (const char *p = argv[i]; *p && clen < 250u; p++)
            mem[0x000FFE00u + clen++] = (uint8_t)*p;
    }
    mem[0x000FFE00u + clen] = 0u;

    uint32_t trap_pc = get_be32(mem + 0x00BCu);
    uint32_t init_ssp = get_be32(mem);
    uint32_t init_pc = get_be32(mem + 4);
    if (trap_pc == 0 || init_pc < 0x100u || init_pc >= n || init_ssp > M68K_MEM_SIZE) {
        fprintf(stderr, "run_m68k: bad vectors (ssp=0x%08x pc=0x%08x trap=0x%08x)\n",
                init_ssp, init_pc, trap_pc);
        return 2;
    }

    cpu68000_t cpu;
    cpu68000_init(&cpu, rd, wr, NULL);
    cpu68000_reset(&cpu);
    cpu.a[5] = 0x000FFE00u;

    int exit_code = 0;
    uint64_t total = 0;
    for (;;) {
        if (cpu.pc == trap_pc) {
            uint32_t fn = cpu.d[0];
            uint32_t arg = cpu.d[1];
            if (fn == 0) {
                exit_code = (int)(arg & 0xFFu);
                break;
            }
            if (fn == 1) {
                putchar((int)(arg & 0xFFu));
                cpu.d[0] = arg;
            } else {
                cpu.d[0] = 0;
            }
            uint32_t used = cpu68000_step(&cpu); // 画像内の RTE
            total += used;
            continue;
        }
        if (cpu.stopped || cpu.halted) {
            fprintf(stderr, "run_m68k: cpu stopped at pc=0x%08x (stopped=%d halted=%d)\n",
                    cpu.pc, (int)cpu.stopped, (int)cpu.halted);
            return 3;
        }
        uint32_t used = cpu68000_step(&cpu);
        total += used;
        if (total > max_cycles) {
            fprintf(stderr, "run_m68k: timeout at pc=0x%08x after %llu cycles\n",
                    cpu.pc, (unsigned long long)total);
            return 3;
        }
    }
    fflush(stdout);
    return exit_code;
}
