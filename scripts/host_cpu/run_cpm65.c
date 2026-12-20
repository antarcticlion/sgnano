// CP/M-65 の再配置可能 .COM をホストで走らせる試しの道具（2026-12-15）。
// sgcc --target=6502 の出力を、CP/M-65 の CCP/BIOS と同じ手順で読み込んで動かす。
//   gcc -I apps/lib/cpu scripts/host_cpu/run_cpm65.c apps/lib/cpu/cpu6502.c
//   ./a.out [--page=N] [--zp=N] file.com [args...]
// page は読み込み先の TPA ページ（既定 2 = 0x0200）、zp は ZP の下駄（既定 0）。
// file.com の後ろの引数は、CP/M-65 の pblock のコマンド行へ空白区切り（大文字）で入れる。
// 画面出力は BDOS の関数 2（文字）と 9（$ 終端の文字列）だけを扱う。
#include "cpu6502.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BDOS_ADDR 0xFF00u
#define EXIT_ADDR 0xFF02u

static uint8_t mem[65536];

static uint8_t rd(void *ctx, uint16_t a) { (void)ctx; return mem[a]; }
static void wr(void *ctx, uint16_t a, uint8_t v) { (void)ctx; mem[a] = v; }

// 再配置の 4 ビット列を 1 本適用する。加算値は 1 本目（ZP 用）が ZP の下駄、
// 2 本目（絶対番地の上位バイト用）が読み込み先のページ番号。
static bool apply_reloc_stream(const uint8_t *img, size_t img_len, size_t *pos,
                               uint16_t base, uint8_t addend) {
    uint32_t offset = 0;
    bool done = false;
    while (!done) {
        if (*pos >= img_len) return false;
        uint8_t b = img[(*pos)++];
        for (int half = 0; half < 2; half++) {
            uint8_t nib = (half == 0) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0F);
            if (nib == 0x0F) {
                done = true;
                break;
            }
            offset += nib;
            if (nib != 0x0E) {
                if (offset >= img_len || base + offset >= 0x10000u) return false;
                mem[base + offset] = (uint8_t)(mem[base + offset] + addend);
            }
        }
    }
    return true;
}

int main(int argc, char **argv) {
    unsigned page = 2, zp_base = 0;
    const char *path = NULL;
    int guest_start = argc;
    for (int i = 1; i < argc; i++) {
        if (!path && strncmp(argv[i], "--page=", 7) == 0) page = (unsigned)strtoul(argv[i] + 7, NULL, 0);
        else if (!path && strncmp(argv[i], "--zp=", 5) == 0) zp_base = (unsigned)strtoul(argv[i] + 5, NULL, 0);
        else if (!path) {
            path = argv[i];
            guest_start = i + 1;
        }
    }
    if (!path || page == 0 || page > 0xFE || zp_base > 0xE0) {
        fprintf(stderr, "usage: run_cpm65 [--page=N] [--zp=N] file.com [args...]\n");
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
    uint16_t base = (uint16_t)(page << 8);
    if (n < 8 || n > (size_t)(BDOS_ADDR - base) || n > 0xFF00u) {
        fprintf(stderr, "run_cpm65: bad file size %zu\n", n);
        return 2;
    }
    if (img[4] != 0x4C) {
        fprintf(stderr, "run_cpm65: header byte 4 is 0x%02x (want 0x4c)\n", img[4]);
        return 2;
    }
    uint32_t rel = (uint32_t)img[2] | ((uint32_t)img[3] << 8);
    if (rel >= n) {
        fprintf(stderr, "run_cpm65: relocation offset 0x%lx is outside file\n", (unsigned long)rel);
        return 2;
    }
    memset(mem, 0, sizeof mem);
    memcpy(mem + base, img, n);

    // CP/M-65 の BIOS_RELOCATE と同じく、2 本の列を順に適用する
    size_t pos = rel;
    if (!apply_reloc_stream(img, n, &pos, base, (uint8_t)zp_base) ||
        !apply_reloc_stream(img, n, &pos, base, (uint8_t)(base >> 8))) {
        fprintf(stderr, "run_cpm65: bad relocation stream\n");
        return 2;
    }

    // pblock（再配置表の位置に置く 165 バイト: FCB 2 つとコマンド行）
    uint32_t pblock = (uint32_t)base + rel;
    if (pblock + 165u > sizeof mem) {
        fprintf(stderr, "run_cpm65: pblock does not fit in memory\n");
        return 2;
    }
    memset(mem + pblock, 0, 165u);
    uint8_t *cmd = mem + pblock + 38u;
    unsigned clen = 0;
    for (int i = guest_start; i < argc && clen < 126u; i++) {
        if (!argv[i]) continue;
        if (clen > 0u && clen < 126u) cmd[clen++] = ' ';
        for (const char *q = argv[i]; *q && clen < 126u; q++) {
            unsigned char c = (unsigned char)*q;
            if (c >= 'a' && c <= 'z') c -= 32;
            cmd[clen++] = c;
        }
    }
    mem[pblock + 37u] = (uint8_t)clen;
    if (clen < 127u) cmd[clen] = 0xE5u;

    // BDOS の入口（header+4 の JMP の飛び先）を書き換える
    mem[base + 5] = (uint8_t)(BDOS_ADDR & 0xFF);
    mem[base + 6] = (uint8_t)(BDOS_ADDR >> 8);

    // CCP と同じく、戻り先とスタックを置いて入口（header+7）から呼ぶ
    // 出口: LDY #0 / JMP BDOS。前は KIL（0x02）だったが、65C02 では NOP なので止まらなかった
    static const uint8_t leave[5] = {0xA0, 0x00, 0x4C, (BDOS_ADDR & 0xFF), (BDOS_ADDR >> 8)};
    memcpy(&mem[EXIT_ADDR], leave, sizeof(leave));
    mem[0x01FE] = (uint8_t)((EXIT_ADDR - 1) & 0xFF);
    mem[0x01FF] = (uint8_t)((EXIT_ADDR - 1) >> 8);

    cpu6502_t cpu;
    cpu6502_init(&cpu, rd, wr, NULL);
    for (unsigned i = 0; i < 256; i++) {
        cpu.rd_page[i] = mem + i * 256u;
        cpu.wr_page[i] = mem + i * 256u;
    }
#ifdef RUN_65C02
    cpu.is_65c02 = true;
#endif
    cpu6502_reset(&cpu);
    cpu.sp = 0xFD;
    cpu.p = P_I | P_U;
    cpu.pc = (uint16_t)(base + 7);
    cpu.stop_pc = BDOS_ADDR;
    cpu.stop_pc_en = true;

    uint64_t total = 0;
    bool via_bdos_exit = false;
    for (;;) {
        if (cpu.pc == BDOS_ADDR) {
            uint8_t func = cpu.y;
            if (func == 0) {
                via_bdos_exit = true;
                break;
            } else if (func == 2) {
                putchar(cpu.a);
            } else if (func == 9) {
                uint16_t a = (uint16_t)cpu.a | ((uint16_t)cpu.x << 8);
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
                cpu.x = 0;
            } else {
                cpu.a = 0;
            }
            // BDOS から戻る RTS を代わりに行う
            uint8_t sp = cpu.sp;
            uint8_t lo = mem[0x100 + ((sp + 1) & 0xFF)];
            uint8_t hi = mem[0x100 + ((sp + 2) & 0xFF)];
            cpu.sp = (uint8_t)(sp + 2);
            cpu.pc = (uint16_t)(((uint16_t)lo | ((uint16_t)hi << 8)) + 1);
            continue;
        }
        uint32_t used = cpu6502_run(&cpu, 5000000u);
        total += used;
        if (cpu.jam) break;
        if (cpu.pc == BDOS_ADDR) continue;
        if (used == 5000000u) {
            fprintf(stderr, "run_cpm65: timeout after %llu cycles at pc=%04x\n",
                    (unsigned long long)total, cpu.pc);
            return 3;
        }
        if (used == 0) {
            fprintf(stderr, "run_cpm65: stopped at pc=%04x\n", cpu.pc);
            return 3;
        }
    }
    fflush(stdout);
    if (via_bdos_exit) return 0;
    fprintf(stderr, "run_cpm65: jam at pc=%04x after %llu cycles\n",
            cpu.pc, (unsigned long long)total);
    return 3;
}
