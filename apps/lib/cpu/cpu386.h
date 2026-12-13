// Intel 80386（IA-32）の共通 CPU 部品（2026-12-06、SPEC_sidplay.md §5.2.1）。
//
// cpu6502 / cpu8086 と同じ並びの口を持ち、リアルモード・32 ビットプロテクト
// モード・2 段ページング（CR0.PG）・仮想 8086 モードフラグを備える。
// 外部依存は <stdint.h> と <stdbool.h> のみ。
//
//   cpu386_init(c, rd, wr, ctx)     初期化
//   cpu386_set_io(c, io_rd, io_wr)  I/O ポート読み書きを結ぶ
//   cpu386_set_int_ack(c, ack)      PIC 割り込みベクタ取得を結ぶ
//   cpu386_set_a20(c, enable)       A20 ゲート制御（20 / 32 bit）
//   cpu386_reset(c)                 リセット（CS=0xF000 base=0xFFFF0000
//   EIP=FFF0） cpu386_step(c)                  1
//   命令を実行し、使ったサイクル数を返す cpu386_run(c, max_cycles)
//   命令を実行し、使ったサイクル数を返す cpu386_set_irq(c, level)        INTR
//   の線（レベル） cpu386_nmi(c)                   NMI（エッジで 1 回）
//
// 先頭 1MB（4KB x 256）はページ表で高速化し、1MB 以上（最大 4GB）は
// read / write コールバックへ流す。
#ifndef SGNANO_APPS_LIB_CPU_CPU386_H
#define SGNANO_APPS_LIB_CPU_CPU386_H

#include <stdbool.h>
#include <stdint.h>

// 汎用レジスタ番号（ModR/M の reg 並びと一致）
#define CPU386_EAX 0
#define CPU386_ECX 1
#define CPU386_EDX 2
#define CPU386_EBX 3
#define CPU386_ESP 4
#define CPU386_EBP 5
#define CPU386_ESI 6
#define CPU386_EDI 7

// セグメントレジスタ番号（6 本）
#define CPU386_ES 0
#define CPU386_CS 1
#define CPU386_SS 2
#define CPU386_DS 3
#define CPU386_FS 4
#define CPU386_GS 5

// EFLAGS ビット
#define CPU386_CF 0x00000001u
#define CPU386_PF 0x00000004u
#define CPU386_AF 0x00000010u
#define CPU386_ZF 0x00000040u
#define CPU386_SF 0x00000080u
#define CPU386_TF 0x00000100u
#define CPU386_IF 0x00000200u
#define CPU386_DF 0x00000400u
#define CPU386_OF 0x00000800u
#define CPU386_IOPL_MASK 0x00003000u
#define CPU386_NT 0x00004000u
#define CPU386_RF 0x00010000u
#define CPU386_VM 0x00020000u
#define CPU386_ID 0x00200000u // CPUID が使えるか（486 以降）

// CR0 ビット
#define CPU386_CR0_PE 0x00000001u // Protection Enable
#define CPU386_CR0_MP 0x00000002u // Monitor Coprocessor
#define CPU386_CR0_EM 0x00000004u // Emulation
#define CPU386_CR0_TS 0x00000008u // Task Switched
#define CPU386_CR0_ET 0x00000010u // Extension Type (387)
#define CPU386_CR0_NE 0x00000020u // Numeric Error
#define CPU386_CR0_WP 0x00010000u // Write Protect
#define CPU386_CR0_AM 0x00040000u // Alignment Mask
#define CPU386_CR0_PG 0x80000000u // Paging Enable

// CR4 ビット（486 以降。使うのは PSE / PAE / PGE だけ）
#define CPU386_CR4_VME 0x00000001u
#define CPU386_CR4_PVI 0x00000002u
#define CPU386_CR4_TSD 0x00000004u
#define CPU386_CR4_DE 0x00000008u
#define CPU386_CR4_PSE 0x00000010u
#define CPU386_CR4_PAE 0x00000020u
#define CPU386_CR4_MCE 0x00000040u
#define CPU386_CR4_PGE 0x00000080u
#define CPU386_CR4_PCE 0x00000100u

// CPU の型（既定は 386SX。pcemu は 486SX を既定にする）
#define CPU386_MODEL_386SX 0u
#define CPU386_MODEL_486SX 1u
#define CPU386_MODEL_486DX 2u
#define CPU386_MODEL_PENTIUM 3u
#define CPU386_MODEL_PENTIUM_MMX 4u
#define CPU386_MODEL_P6 5u

// CPUID の機能ビット（EDX。必要なものだけ）
#define CPU386_FEAT_FPU 0x00000001u
#define CPU386_FEAT_VME 0x00000002u
#define CPU386_FEAT_DE 0x00000004u
#define CPU386_FEAT_PSE 0x00000008u
#define CPU386_FEAT_TSC 0x00000010u
#define CPU386_FEAT_MSR 0x00000020u
#define CPU386_FEAT_PAE 0x00000040u
#define CPU386_FEAT_MCE 0x00000080u
#define CPU386_FEAT_CX8 0x00000100u
#define CPU386_FEAT_SEP 0x00000800u
#define CPU386_FEAT_MTRR 0x00001000u
#define CPU386_FEAT_PGE 0x00002000u
#define CPU386_FEAT_CMOV 0x00008000u
#define CPU386_FEAT_MMX 0x00800000u

// x87 FPU の状態（80 ビット拡張精度のレジスタ 8 本＋制御/状態）。
typedef struct {
  uint8_t reg[8][10]; // 80-bit extended（メモリ形式）
  uint16_t control;
  uint16_t status;
  uint16_t tag;
  uint32_t ip;
  uint32_t dp;
  uint16_t fcs; // FSTENV / FSAVE 用のセレクタ
  uint16_t fds;
  uint16_t fop; // 最後の x87 命令（簡略）
} x87_t;

// ページングの変換を覚える小さな TLB（2026-12-09）。1 バイトの読み書きごとに
// 2 段のページテーブルを歩くと実機で極端に遅いため、4KB ページ単位で覚える。
// 書き換えたとき（CR3・PTE・INVLPG）に捨てる。
#define CPU386_TLB_ENTRIES 128u
#define CPU386_PT_MAP_BYTES 512u // 16MB / 4KB / 8
typedef struct {
  uint32_t vpn;   // 線形アドレスのページ番号
  uint32_t ppage; // 物理ページの先頭（4KB 整列）
  uint8_t perm;   // bit0 = ユーザー可, bit1 = 書き込み可
  uint8_t valid;
} cpu386_tlb_ent_t;

typedef struct cpu386 {
  uint32_t regs[8];  // EAX..EDI
  uint16_t sregs[6]; // ES, CS, SS, DS, FS, GS
  uint32_t eip;
  uint32_t eflags;
  uint64_t cycles;
  x87_t x87;

  // TLB と、ページテーブルとして使われた物理ページの印（書き換えを見つける）
  cpu386_tlb_ent_t tlb[CPU386_TLB_ENTRIES];
  uint8_t pt_map[CPU386_PT_MAP_BYTES];
  bool in_pt_walk; // ページ歩きの中の A/D 更新では捨てない

  // セグメントデスクリプタキャッシュ
  uint32_t seg_base[6];
  uint32_t seg_limit[6];
  uint8_t seg_access[6];
  uint8_t seg_flags[6]; // bit 6 = D/B (1=32bit), bit 7 = G (1=4KB)

  // 制御・デバッグ・テーブルレジスタ
  uint32_t cr[8]; // CR0..CR4（CR1/CR5..7 は未使用）, CR2=#PF, CR3=PDBR
  uint32_t dr[8]; // DR0..DR7
  uint32_t model;    // CPU386_MODEL_*
  uint32_t cpu_id;   // CPUID の EAX に返す型番
  uint32_t features; // CPUID の EDX に返す機能ビット
  uint64_t tsc;      // タイムスタンプカウンタ（RDTSC）
  uint32_t sysenter_cs;
  uint32_t sysenter_esp;
  uint32_t sysenter_eip;
  uint32_t gdtr_base;
  uint16_t gdtr_limit;
  uint32_t idtr_base;
  uint16_t idtr_limit;
  uint16_t ldtr;
  uint32_t ldtr_base;
  uint32_t ldtr_limit;
  uint16_t tr;
  uint32_t tr_base;
  uint32_t tr_limit;
  uint8_t cpl;
  uint32_t addr_mask; // 0xFFFFF (A20 OFF) または 0xFFFFFFFF (A20 ON)

  bool halted;
  bool jam;
  bool stop_pc_en;
  uint32_t stop_pc; // リニアアドレス

  bool irq_level;
  bool nmi_pending;
  uint8_t irq_vector;
  uint8_t int_shadow;

  // 命令実行中のページフォルト / 例外中断フラグと命令先頭 EIP
  bool faulted;
  uint32_t insn_eip;

  void *ctx;
  uint8_t (*read)(void *ctx, uint32_t addr);
  void (*write)(void *ctx, uint32_t addr, uint8_t v);
  // 16bit の書き込みを 1 回で受け取る（EGC の word 用。NULL なら 8bit x2）
  bool (*write16)(void *ctx, uint32_t addr, uint16_t v);
  bool (*read16)(void *ctx, uint32_t addr, uint16_t *out);
  uint8_t (*io_read)(void *ctx, uint16_t port);
  void (*io_write)(void *ctx, uint16_t port, uint8_t v);
  uint8_t (*int_ack)(void *ctx);

  const uint8_t *rd_page[256]; // 先頭 1MB（4KB x 256）
  uint8_t *wr_page[256];
} cpu386_t;

void cpu386_tlb_flush(cpu386_t *c);
static inline void cpu386_tlb_flush_page(cpu386_t *c, uint32_t lin) {
  cpu386_tlb_ent_t *e =
      (&c->tlb[((lin >> 12) & (CPU386_TLB_ENTRIES - 1u))]);
  if (((e->valid) && (e->vpn == (lin >> 12)))) {
    e->valid = 0u;
  }
}
// ページテーブルとして使われたページへの書き込みなら、TLB を捨てる。
static inline void cpu386_pt_touch(cpu386_t *c, uint32_t pa) {
  if (((c->in_pt_walk) ||
       (pa >= (((uint32_t)CPU386_PT_MAP_BYTES * 8u) * 4096u)))) {
    return;
  }
  const uint32_t page = ((pa >> 12));
  if (((c->pt_map[((page >> 3) & (CPU386_PT_MAP_BYTES - 1u))] &
        ((uint8_t)(1u << (page & 7u)))) != 0u)) {
    cpu386_tlb_flush(c);
  }
}

void cpu386_init(cpu386_t *c, uint8_t (*rd)(void *, uint32_t),
                 void (*wr)(void *, uint32_t, uint8_t), void *ctx);
void cpu386_set_write16(cpu386_t *c,
                        bool (*wr16)(void *, uint32_t, uint16_t));
void cpu386_set_read16(cpu386_t *c,
                       bool (*rd16)(void *, uint32_t, uint16_t *));
void cpu386_set_io(cpu386_t *c, uint8_t (*io_rd)(void *, uint16_t),
                   void (*io_wr)(void *, uint16_t, uint8_t));
void cpu386_set_int_ack(cpu386_t *c, uint8_t (*ack)(void *));
void cpu386_set_a20(cpu386_t *c, bool enable);
void cpu386_set_model(cpu386_t *c, uint32_t model);
uint8_t cpu386_rd_lin(cpu386_t *c, uint32_t lin);
void cpu386_wr_lin(cpu386_t *c, uint32_t lin, uint8_t v);
void cpu386_reset(cpu386_t *c);
uint32_t cpu386_step(cpu386_t *c);
uint32_t cpu386_run(cpu386_t *c, uint32_t max_cycles);
void cpu386_set_irq(cpu386_t *c, bool level);
void cpu386_irq(cpu386_t *c, uint8_t vector);
void cpu386_nmi(cpu386_t *c);
// ゲストへファーコールを注入する（マウスのユーザー定義サブルーチン用）。
// 戻り先 ret_cs:ret_ip をスタックへ積み、CS:IP を cs:ip に移す。
bool cpu386_inject_far_call(cpu386_t *c, uint16_t cs, uint32_t ip,
                            uint16_t ret_cs, uint32_t ret_ip);

static inline uint8_t cpu386_rd_phys(cpu386_t *c, uint32_t a) {
  uint32_t pa = ((a & c->addr_mask));
  if ((pa < 0x100000u)) {
    const uint8_t *p = c->rd_page[(pa >> 12)];
    if (p) {
      return p[(pa & 0xFFFu)];
    }
  }
  return c->read(c->ctx, pa);
}

static inline void cpu386_wr_phys(cpu386_t *c, uint32_t a, uint8_t v) {
  uint32_t pa = ((a & c->addr_mask));
  cpu386_pt_touch(c, pa);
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
