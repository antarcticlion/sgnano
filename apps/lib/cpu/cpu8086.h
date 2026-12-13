// 8086 / 80186 / NEC V30 / 80286 の共通 CPU 部品（2026-12-06、SPEC_sidplay.md
// §5.2.1）。
//
// cpu6502 と同じ並びの口を持ち、モデル指定で 8086 / 80186 / V30 / 80286 を
// 切り替える。外部依存は <stdint.h> と <stdbool.h> のみ。
//
//   cpu8086_init(c, rd, wr, ctx)          8086 として初期化
//   cpu8086_init_model(c, m, rd, wr, ctx) モデルを指定して初期化
//   cpu80186_init / cpuv30_init / cpu80286_init 各モデル用ラッパー
//   cpu8086_set_io(c, io_rd, io_wr)       I/O ポート読み書きを結ぶ
//   cpu8086_set_int_ack(c, ack)           PIC 割り込みベクタ取得を結ぶ
//   cpu80286_set_a20(c, enable)           80286 A20 ゲート制御（20/24 bit）
//   cpu8086_reset(c)                      リセット
//   cpu8086_run(c, max_cycles)            命令を実行し、使ったサイクル数を返す
//   cpu8086_step(c)                       1
//   命令を実行し、使ったサイクル数を返す cpu8086_set_irq(c, level) INTR
//   の線（レベル） cpu8086_nmi(c)                        NMI（エッジで 1 回）
//
// 先頭 1MB を 4KB ページ x 256 の表で高速化し、80286 の 1MB 以上（最大 16MB）は
// read / write コールバックへ流す。
#ifndef SGNANO_APPS_LIB_CPU_CPU8086_H
#define SGNANO_APPS_LIB_CPU_CPU8086_H

#include <stdbool.h>
#include <stdint.h>

// CPU モデル
typedef enum {
  CPU8086_MODEL_8086 = 0,
  CPU8086_MODEL_80186 = 1,
  CPU8086_MODEL_V30 = 2,
  CPU8086_MODEL_80286 = 3
} cpu8086_model_t;

// 汎用レジスタ番号（ModR/M の reg 並びと一致）
#define CPU8086_AX 0
#define CPU8086_CX 1
#define CPU8086_DX 2
#define CPU8086_BX 3
#define CPU8086_SP 4
#define CPU8086_BP 5
#define CPU8086_SI 6
#define CPU8086_DI 7

// セグメントレジスタ番号（sreg 並びと一致）
#define CPU8086_ES 0
#define CPU8086_CS 1
#define CPU8086_SS 2
#define CPU8086_DS 3

// フラグビット
#define CPU8086_CF 0x0001u
#define CPU8086_PF 0x0004u
#define CPU8086_AF 0x0010u
#define CPU8086_ZF 0x0040u
#define CPU8086_SF 0x0080u
#define CPU8086_TF 0x0100u
#define CPU8086_IF 0x0200u
#define CPU8086_DF 0x0400u
#define CPU8086_OF 0x0800u
#define CPU8086_IOPL_MASK 0x3000u // 80286: IOPL (bit 12..13)
#define CPU8086_NT 0x4000u        // 80286: Nested Task
#define CPU8086_MD 0x8000u        // V30: 1=ネイティブモード, 0=8080 モード

// 80286 MSW ビット
#define CPU80286_MSW_PE 0x0001u // Protection Enable
#define CPU80286_MSW_MP 0x0002u // Math Present
#define CPU80286_MSW_EM 0x0004u // Emulate Coprocessor
#define CPU80286_MSW_TS 0x0008u // Task Switched

typedef struct cpu8086 {
  uint8_t model; // cpu8086_model_t
  uint16_t regs[8];
  uint16_t sregs[4];
  uint16_t ip;
  uint16_t flags;
  uint64_t cycles;

  // 80286 用システムレジスタ・セグメントキャッシュ（24 ビット空間）
  uint32_t addr_mask; // 0xFFFFF (20bit) または 0xFFFFFF (24bit)
  uint32_t seg_base[4];
  uint16_t seg_limit[4];
  uint8_t seg_access[4];
  uint16_t msw;
  uint32_t gdtr_base;
  uint16_t gdtr_limit;
  uint32_t idtr_base;
  uint16_t idtr_limit;
  uint16_t ldtr;
  uint32_t ldtr_base;
  uint16_t ldtr_limit;
  uint16_t tr;
  uint32_t tr_base;
  uint16_t tr_limit;
  uint8_t cpl;

  bool halted;
  bool jam;
  bool stop_pc_en;
  uint32_t stop_pc; // 物理アドレス（20/24 ビット）

  bool irq_level;
  bool nmi_pending;
  uint8_t irq_vector; // int_ack 未設定時の既定ベクタ
  uint8_t int_shadow; // MOV SS / POP SS / STI 直後の割り込み抑制

  void *ctx;
  uint8_t (*read)(void *ctx, uint32_t addr);
  void (*write)(void *ctx, uint32_t addr, uint8_t v);
  uint8_t (*io_read)(void *ctx, uint16_t port);
  void (*io_write)(void *ctx, uint16_t port, uint8_t v);
  uint8_t (*int_ack)(void *ctx);

  const uint8_t *rd_page[256]; // 先頭 1MB（4KB x 256）
  uint8_t *wr_page[256];
} cpu8086_t;

void cpu8086_init_model(cpu8086_t *c, cpu8086_model_t model,
                        uint8_t (*rd)(void *, uint32_t),
                        void (*wr)(void *, uint32_t, uint8_t), void *ctx);
void cpu8086_init(cpu8086_t *c, uint8_t (*rd)(void *, uint32_t),
                  void (*wr)(void *, uint32_t, uint8_t), void *ctx);
void cpu8086_set_io(cpu8086_t *c, uint8_t (*io_rd)(void *, uint16_t),
                    void (*io_wr)(void *, uint16_t, uint8_t));
void cpu8086_set_int_ack(cpu8086_t *c, uint8_t (*ack)(void *));
void cpu80286_set_a20(cpu8086_t *c, bool enable);
void cpu8086_reset(cpu8086_t *c);
uint32_t cpu8086_step(cpu8086_t *c);
uint32_t cpu8086_run(cpu8086_t *c, uint32_t max_cycles);
void cpu8086_set_irq(cpu8086_t *c, bool level);
void cpu8086_irq(cpu8086_t *c, uint8_t vector);
void cpu8086_nmi(cpu8086_t *c);

static inline void cpu80186_init(cpu8086_t *c, uint8_t (*rd)(void *, uint32_t),
                                 void (*wr)(void *, uint32_t, uint8_t),
                                 void *ctx) {
  cpu8086_init_model(c, CPU8086_MODEL_80186, rd, wr, ctx);
}

static inline void cpuv30_init(cpu8086_t *c, uint8_t (*rd)(void *, uint32_t),
                               void (*wr)(void *, uint32_t, uint8_t),
                               void *ctx) {
  cpu8086_init_model(c, CPU8086_MODEL_V30, rd, wr, ctx);
}

static inline void cpu80286_init(cpu8086_t *c, uint8_t (*rd)(void *, uint32_t),
                                 void (*wr)(void *, uint32_t, uint8_t),
                                 void *ctx) {
  cpu8086_init_model(c, CPU8086_MODEL_80286, rd, wr, ctx);
}

static inline uint32_t cpu8086_phys(uint16_t seg, uint16_t off) {
  return (((((uint32_t)seg << 4) + (uint32_t)off) & 0xFFFFFu));
}

static inline uint8_t cpu8086_rd(cpu8086_t *c, uint32_t a) {
  uint32_t pa = ((a & c->addr_mask));
  if ((pa < 0x100000u)) {
    const uint8_t *p = c->rd_page[(pa >> 12)];
    if (p) {
      return p[(pa & 0xFFFu)];
    }
  }
  return c->read(c->ctx, pa);
}

static inline void cpu8086_wr(cpu8086_t *c, uint32_t a, uint8_t v) {
  uint32_t pa = ((a & c->addr_mask));
  if ((pa < 0x100000u)) {
    uint8_t *p = c->wr_page[(pa >> 12)];
    if (p) {
      p[(pa & 0xFFFu)] = v;
      return;
    }
  }
  c->write(c->ctx, pa, v);
}

#endif
