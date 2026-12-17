// Z80 の共通 CPU 部品（2026-12-15、パッチ 2。SPEC_sidplay.md §5.2.1 と同じ並びの口）。
//
// cpu6502 / cpu8086 と同じ形の口を持ち、外部依存は <stdint.h> と <stdbool.h> だけ。
// 既定は Zilog NMOS。CMOS / U880 / Z180(HD64180) / R800 / NEC μPD9002 の
// Z80 互換モードを model で切り替える。
//
//   cpu_z80_init(c, rd, wr, ctx)          リセット前の結線
//   cpu_z80_init_model(c, model, ...)     モデルを指定して結線
//   cpu_z80_set_io(c, io_rd, io_wr)       I/O ポート読み書きを結ぶ
//   cpu_z80_set_int_ack(c, ack)           IM 2 などの割り込みデータ取得
//   cpu_z80_set_native_rd(c, rd)          μPD9002 のネイティブ側ページ 0（IVT）読み
//   cpu_z80_reset(c)                      リセット（PC=0, I=R=0, IFF1=IFF2=0, IM=0）
//   cpu_z80_step(c)                       1 命令を実行し、使った T ステート数を返す
//   cpu_z80_run(c, max_cycles)            max_cycles まで命令を実行し、使った T ステート数を返す
//   c->stop_pc / c->stop_pc_en            その PC に来たら止まる
//   cpu_z80_set_irq(c, level)             IRQ の線（レベル）
//   cpu_z80_nmi(c)                        NMI（端で 1 回）
#ifndef SGNANO_APPS_LIB_CPU_CPU_Z80_H
#define SGNANO_APPS_LIB_CPU_CPU_Z80_H

#include <stdbool.h>
#include <stdint.h>

// CPU モデル
typedef enum {
    CPU_Z80_MODEL_NMOS = 0,   // Zilog NMOS（既定。SCF/CCF の Q モデル、OUT (C),0 = 0）
    CPU_Z80_MODEL_CMOS = 1,   // CMOS 相当（OUT (C),0 = 0xFF）
    CPU_Z80_MODEL_U880 = 2,   // MME U880（OUTI 系でキャリーを保存）
    CPU_Z80_MODEL_Z180 = 3,   // Z180 / HD64180（拡張命令、非公式命令は 0 番地トラップ）
    CPU_Z80_MODEL_R800 = 4,   // ASCII R800（MULUB/MULUW、SLL=SLA、非公式形は NOP）
    CPU_Z80_MODEL_UPD9002 = 5 // NEC μPD9002 の Z80 互換モード（フラグ規則 R1-R19）
} cpu_z80_model_t;
#define CPU_Z80_MODEL_HD64180 CPU_Z80_MODEL_Z180

typedef struct cpu_z80 {
    // 主レジスタ
    uint8_t a, f;
    uint8_t b, c, d, e, h, l;
    // 裏レジスタ（AF' / BC' / DE' / HL'）
    uint8_t a2, f2;
    uint8_t b2, c2, d2, e2, h2, l2;
    // 16 ビットレジスタ
    uint16_t ix, iy, sp, pc;
    uint8_t i, r;
    uint8_t iff1, iff2, im;
    uint8_t model; // cpu_z80_model_t
    bool halted;
    bool sleeping;   // Z180 の SLP（割り込みで次の命令から再開）
    bool trapped;    // Z180 の不正命令トラップが起きた
    uint8_t trap_len; // トラップした命令の長さ（2/3。Z180 の DD CB は 4）
    bool ei_pending; // EI の次の命令まで割り込みを遅らせる

    // Z80 の内部状態（テストと、SCF/CCF や BIT (HL) の非公式フラグに使う）
    uint16_t wz; // MEMPTR
    uint8_t q;   // 直前のフラグ更新結果（0 = 更新なし）
    uint8_t p;   // 直前が LD A,I / LD A,R か

    uint64_t cycles;
    bool stop_pc_en;
    uint16_t stop_pc;

    bool irq_level;
    bool nmi_pending;

    void *ctx;
    uint8_t (*read)(void *ctx, uint16_t addr);
    void (*write)(void *ctx, uint16_t addr, uint8_t v);
    uint8_t (*io_read)(void *ctx, uint16_t port);
    void (*io_write)(void *ctx, uint16_t port, uint8_t v);
    uint8_t (*int_ack)(void *ctx);
    // μPD9002 の Z80 互換モード: ネイティブ側の物理ページ 0（x86 の IVT）を読む。
    // 未設定なら IVT 読みは FFh を返す。
    uint8_t (*native_rd)(void *ctx, uint16_t addr);

    // 256 ページ（256 バイトずつ）の表。NULL のページだけ関数を呼ぶ
    const uint8_t *rd_page[256];
    uint8_t *wr_page[256];
} cpu_z80_t;

// フラグ
#define CPU_Z80_S 0x80u
#define CPU_Z80_Z 0x40u
#define CPU_Z80_Y 0x20u
#define CPU_Z80_H 0x10u
#define CPU_Z80_X 0x08u
#define CPU_Z80_PV 0x04u
#define CPU_Z80_N 0x02u
#define CPU_Z80_C 0x01u

void cpu_z80_init(cpu_z80_t *c, uint8_t (*rd)(void *, uint16_t),
                  void (*wr)(void *, uint16_t, uint8_t), void *ctx);
void cpu_z80_init_model(cpu_z80_t *c, cpu_z80_model_t model,
                        uint8_t (*rd)(void *, uint16_t),
                        void (*wr)(void *, uint16_t, uint8_t), void *ctx);
void cpu_z80_set_io(cpu_z80_t *c, uint8_t (*io_rd)(void *, uint16_t),
                    void (*io_wr)(void *, uint16_t, uint8_t));
void cpu_z80_set_int_ack(cpu_z80_t *c, uint8_t (*ack)(void *));
void cpu_z80_set_native_rd(cpu_z80_t *c, uint8_t (*rd)(void *, uint16_t));
void cpu_z80_reset(cpu_z80_t *c);
uint32_t cpu_z80_step(cpu_z80_t *c);
uint32_t cpu_z80_run(cpu_z80_t *c, uint32_t max_cycles);
void cpu_z80_set_irq(cpu_z80_t *c, bool level);
void cpu_z80_nmi(cpu_z80_t *c);

static inline uint8_t cpu_z80_rd(cpu_z80_t *c, uint16_t a) {
    const uint8_t *p = c->rd_page[(a >> 8)];
    return (p ? p[(a & 0xFFu)] : c->read(c->ctx, a));
}
static inline void cpu_z80_wr(cpu_z80_t *c, uint16_t a, uint8_t v) {
    uint8_t *p = c->wr_page[(a >> 8)];
    if (p)
        p[(a & 0xFFu)] = v;
    else
        c->write(c->ctx, a, v);
}
static inline uint8_t cpu_z80_io_rd(cpu_z80_t *c, uint16_t port) {
    return (c->io_read ? c->io_read(c->ctx, port) : 0xFFu);
}
static inline void cpu_z80_io_wr(cpu_z80_t *c, uint16_t port, uint8_t v) {
    if (c->io_write)
        c->io_write(c->ctx, port, v);
}

#endif
