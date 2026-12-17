// fdisasm.h — バイナリビュアーの逆アセンブラ（M33 Thumb-2 / x86 16-bit / 6502・65C02 / Z80 / 68000）
// 2026-12-15 (MIT License)
#ifndef SGNANO_FILER_FDISASM_H
#define SGNANO_FILER_FDISASM_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FDIS_M33 = 0,
    FDIS_X86,
    FDIS_6502,
    FDIS_Z80,
    FDIS_68000,
    FDIS_CPU_COUNT
} fdis_cpu_t;

typedef struct {
    uint8_t len;
    char text[56]; // ニーモニックとオペランド（アドレスとバイト列はビュアーが付ける）
} fdis_insn_t;

const char *fdis_cpu_label(fdis_cpu_t cpu);
fdis_cpu_t fdis_cpu_next(fdis_cpu_t cpu);
fdis_cpu_t fdis_cpu_detect(const char *name, const uint8_t *p, uint32_t n);
uint32_t fdis_entry_off(fdis_cpu_t cpu, const uint8_t *p, uint32_t n);
uint32_t fdis_addr_base(fdis_cpu_t cpu, const char *name);
bool fdis_decode(fdis_cpu_t cpu, const uint8_t *p, uint32_t n, uint32_t addr,
                 fdis_insn_t *out);
bool fdis_prev(fdis_cpu_t cpu, const uint8_t *p, uint32_t loaded,
               uint32_t start, uint32_t off, uint32_t *prev);
// off の直前の命令境界を最大 max 個、古い順に out へ（start より前へは戻らない）
uint32_t fdis_prev_list(fdis_cpu_t cpu, const uint8_t *p, uint32_t loaded,
                        uint32_t start, uint32_t off, uint32_t *out,
                        uint32_t max);

#endif
