// 6502（NMOS）の共通の CPU の部品（2026-11-22、SPEC_sidplay.md §5.2.1）。
//
// ほかの CPU（Z80・HuC6280・68000・8086）も同じ並びの口にする。名前の頭だけが変わる。
// この部品は C64・SID のことを知らない（ヘッダは stdint / stdbool だけ）。
//
//   xxx_init(c, read, write, ctx)  読み書きの関数と ctx を結ぶ
//   xxx_reset(c)                   その CPU のリセット
//   xxx_run(c, max_cycles)         命令を実行し、使ったサイクル数を返す
//   c->stop_pc / c->stop_pc_en     その番地に来たら止まる
//   xxx_set_irq(c, level)          IRQ の線（レベル）
//   xxx_nmi(c)                     NMI（端で 1 回）
//   c->cycles / c->jam
//
// 速さのため、256 バイトのページの表を持つ。表のページが NULL でない所は直に読み書きし、
// NULL のページ（I/O）だけ関数を呼ぶ。
#ifndef SGNANO_APPS_LIB_CPU_CPU6502_H
#define SGNANO_APPS_LIB_CPU_CPU6502_H

#include <stdbool.h>
#include <stdint.h>

typedef struct cpu6502 {
    uint8_t a, x, y, sp, p;
    uint16_t pc;
    uint64_t cycles;

    bool jam; // KIL に当たった
    bool is_65c02; // true なら 65C02 の追加命令も実行する（既定 false = NMOS 6502）
    bool stop_pc_en;
    uint16_t stop_pc;

    bool irq_level; // IRQ の線の高さ
    bool nmi_pending;

    void *ctx;
    uint8_t (*read)(void *ctx, uint16_t addr);
    void (*write)(void *ctx, uint16_t addr, uint8_t v);

    const uint8_t *rd_page[256];
    uint8_t *wr_page[256];
} cpu6502_t;

// フラグ
#define P_C 0x01
#define P_Z 0x02
#define P_I 0x04
#define P_D 0x08
#define P_B 0x10
#define P_U 0x20
#define P_V 0x40
#define P_N 0x80

void cpu6502_init(cpu6502_t *c, uint8_t (*rd)(void *, uint16_t),
                  void (*wr)(void *, uint16_t, uint8_t), void *ctx);
void cpu6502_reset(cpu6502_t *c);
uint32_t cpu6502_run(cpu6502_t *c, uint32_t max_cycles);
void cpu6502_set_irq(cpu6502_t *c, bool level);
void cpu6502_nmi(cpu6502_t *c);

static inline uint8_t cpu6502_rd(cpu6502_t *c, uint16_t a) {
    const uint8_t *p = c->rd_page[(a >> 8)];
    return ((p ? p[(a & 0xFF)] : c->read(c->ctx, a)));
}
static inline void cpu6502_wr(cpu6502_t *c, uint16_t a, uint8_t v) {
    uint8_t *p = c->wr_page[(a >> 8)];
    if (p)
        p[(a & 0xFF)] = v;
    else
        c->write(c->ctx, a, v);
}

#endif
