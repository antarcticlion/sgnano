// 68000 の共通 CPU 部品（2026-12-15、パッチ 2）。
//
// cpu6502 / cpu8086 / cpu_z80 と同じ形の口を持つ、68000（24 ビットのアドレス、
// 16 ビットのデータバス、ビッグエンディアン）の実行部。外部依存は stdint / stdbool だけ。
//
//   cpu68000_init(c, rd, wr, ctx)   読み書きの関数と ctx を結ぶ
//   cpu68000_reset(c)               リセット（0 番地から SSP、4 番地から PC、2 語を先取り）
//   cpu68000_step(c)                1 命令（または割り込み）を実行し、使ったサイクル数を返す
//                                   （いまのサイクル数は 1 命令 4・割り込み 44 の粗いもの）
//   cpu68000_run(c, max_cycles)     max_cycles まで実行し、使ったサイクル数を返す
//   c->stop_pc / c->stop_pc_en      命令の先頭がその番地に来たら止まる
//   cpu68000_set_irq(c, level, vec) 割り込みの線（0..7）とベクタ番号（0 = 自動ベクタ）
//   cpu68000_nmi(c)                 レベル 7 の割り込みを端で 1 回
//
// pc は次に実行する命令の番地。pf[0], pf[1] はその番地と +2 の先取り語。
// 命令を実行する間、pc は次に読む語の番地として進む（最後には次の命令の番地に戻る）。
// アドレスは 24 ビットに丸めて読み書きの関数へ渡す。PC などの 32 ビット値は丸めない。
#ifndef SGNANO_APPS_LIB_CPU_CPU68000_H
#define SGNANO_APPS_LIB_CPU_CPU68000_H

#include <stdbool.h>
#include <stdint.h>

// ステータスレジスタのビット（68000）
#define CPU68000_SR_T 0x8000u
#define CPU68000_SR_S 0x2000u
#define CPU68000_SR_I 0x0700u
#define CPU68000_SR_X 0x0010u
#define CPU68000_SR_N 0x0008u
#define CPU68000_SR_Z 0x0004u
#define CPU68000_SR_V 0x0002u
#define CPU68000_SR_C 0x0001u
#define CPU68000_SR_MASK 0xA71Fu

typedef struct cpu68000 {
    uint32_t d[8]; // D0..D7
    uint32_t a[7]; // A0..A6（A7 は SR.S に応じて usp / ssp）
    uint32_t usp, ssp;
    uint32_t pc;       // 次に実行する命令の番地（命令中は次に読む語の番地）
    uint16_t pf[2];    // pc と pc+2 の先取り語
    uint16_t sr;
    uint64_t cycles;

    bool stopped; // STOP で止まっている
    bool halted;  // 二重のバス／アドレスエラーで止まった

    bool stop_pc_en;
    uint32_t stop_pc;

    int irq_level;     // 割り込みの線（0..7）
    bool irq_pending;  // 端で受けた割り込み
    uint8_t irq_vec;   // 0 = 自動ベクタ（24 + level）、ほかはベクタ番号

    bool trace_enable; // true なら命令のあとに T ビットでトレース例外を起こす
                         // （既定 false。SingleStepTests は T を無視する）

    void *ctx;
    uint8_t (*read)(void *ctx, uint32_t addr);
    void (*write)(void *ctx, uint32_t addr, uint8_t v);

    // 命令の実行中だけ使う
    uint32_t insn_pc;
    uint16_t ir;
    uint16_t frame_ir; // アドレスエラーの枠に積む命令語（MAME の m_ir 相当）
    bool faulted; // アドレスエラーで命令を打ち切った
    bool exception_taken; // この命令で例外に入った（トレースを重ねない）
} cpu68000_t;

void cpu68000_init(cpu68000_t *c, uint8_t (*rd)(void *, uint32_t),
                   void (*wr)(void *, uint32_t, uint8_t), void *ctx);
void cpu68000_reset(cpu68000_t *c);
uint32_t cpu68000_step(cpu68000_t *c);
uint32_t cpu68000_run(cpu68000_t *c, uint32_t max_cycles);
void cpu68000_set_irq(cpu68000_t *c, int level, int vector);
void cpu68000_nmi(cpu68000_t *c);

static inline uint32_t cpu68000_get_a(const cpu68000_t *c, unsigned n) {
    if (n == 7u)
        return (c->sr & CPU68000_SR_S) ? c->ssp : c->usp;
    return c->a[n & 7u];
}
static inline void cpu68000_set_a(cpu68000_t *c, unsigned n, uint32_t v) {
    if (n == 7u) {
        if (c->sr & CPU68000_SR_S)
            c->ssp = v;
        else
            c->usp = v;
    } else {
        c->a[n & 7u] = v;
    }
}

#endif
