// 68000 共通 CPU 部品（apps/lib/cpu/cpu68000.c）のユニットテスト（2026-12-15）。
// リセット・基本実行・分岐・例外・アドレスエラー・STOP と割り込み・トレースを確かめる。
#include "cpu68000.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[1u << 24];
static int g_pass, g_fail;

static uint8_t rd(void *ctx, uint32_t a) {
    (void)ctx;
    return ram[a & 0xFFFFFFu];
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
    (void)ctx;
    ram[a & 0xFFFFFFu] = v;
}
static void w16(uint32_t a, uint16_t v) {
    ram[a & 0xFFFFFFu] = (uint8_t)(v >> 8);
    ram[(a + 1u) & 0xFFFFFFu] = (uint8_t)v;
}
static void w32(uint32_t a, uint32_t v) {
    w16(a, (uint16_t)(v >> 16));
    w16(a + 2u, (uint16_t)v);
}
static uint16_t r16(uint32_t a) {
    return (uint16_t)(((uint16_t)ram[a & 0xFFFFFFu] << 8) |
                      ram[(a + 1u) & 0xFFFFFFu]);
}
static uint32_t r32(uint32_t a) {
    return ((uint32_t)r16(a) << 16) | r16(a + 2u);
}

#define CHECK(cond, name)                                                      \
    do {                                                                       \
        if (cond)                                                              \
            g_pass++;                                                          \
        else {                                                                 \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL: %s (line %d)\n", (name), __LINE__);         \
        }                                                                      \
    } while (0)

static void setup(cpu68000_t *c) {
    memset(ram, 0, sizeof ram);
    cpu68000_init(c, rd, wr, NULL);
    c->ssp = 0x00020000u;
    c->usp = 0x00030000u;
    c->sr = 0x2700u;
}

static void start_at(cpu68000_t *c, uint32_t addr) {
    c->pc = addr;
    c->pf[0] = r16(addr);
    c->pf[1] = r16(addr + 2u);
}

int main(void) {
    cpu68000_t c;

    // 1. リセット
    setup(&c);
    w32(0, 0x00020000u);
    w32(4, 0x00001000u);
    w16(0x1000, 0x4E71u); // NOP
    w16(0x1002, 0x4E75u); // RTS
    cpu68000_reset(&c);
    CHECK(c.ssp == 0x00020000u && c.usp == 0u, "reset SSP/USP");
    CHECK(c.sr == 0x2700u, "reset SR = 0x2700");
    CHECK(c.pc == 0x1000u && c.pf[0] == 0x4E71u && c.pf[1] == 0x4E75u,
          "reset PC and prefetch");
    CHECK(c.cycles == 0u && !c.stopped && !c.halted && !c.faulted,
          "reset state");
    CHECK(c.d[0] == 0u && c.a[0] == 0u, "reset registers");

    // 2. 実行と分岐（5+4+3+2+1 = 15）
    setup(&c);
    w16(0x1000, 0x7005u); // MOVEQ #5,D0
    w16(0x1002, 0x7200u); // MOVEQ #0,D1
    w16(0x1004, 0xD280u); // ADD.L D0,D1
    w16(0x1006, 0x5380u); // SUBQ.L #1,D0
    w16(0x1008, 0x66FAu); // BNE.S 0x1004
    w16(0x100A, 0x4E71u); // NOP
    c.sr = 0x2000u; // S=1, I=0
    start_at(&c, 0x1000);
    c.stop_pc_en = true;
    c.stop_pc = 0x100A;
    uint32_t used = cpu68000_run(&c, 1000);
    CHECK(c.d[0] == 0u && c.d[1] == 15u, "loop accumulates 15");
    CHECK(c.pc == 0x100Au, "stop_pc stops before NOP");
    CHECK(used > 0u && c.cycles == used, "run cycles");

    // 3. TRAP #5 と RTE
    setup(&c);
    w32(37u * 4u, 0x00002000u); // TRAP #5 のベクタ
    w16(0x2000, 0x4E73u);       // RTE
    w16(0x1000, 0x4E45u);       // TRAP #5
    w16(0x1002, 0x4E71u);
    w16(0x1004, 0x4E71u);
    c.ssp = 0x8000u;
    c.usp = 0x9000u;
    c.sr = 0x0004u; // ユーザーモード、Z=1
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x2000u && c.pf[0] == 0x4E73u, "TRAP jumps to vector");
    CHECK(c.sr == 0x2004u, "TRAP sets S, keeps flags");
    CHECK(c.ssp == 0x7FFAu && c.usp == 0x9000u, "TRAP pushes on SSP");
    CHECK(r16(0x7FFAu) == 0x0004u && r32(0x7FFCu) == 0x00001002u,
          "TRAP frame SR and next PC");
    cpu68000_step(&c); // RTE
    CHECK(c.pc == 0x1002u && c.sr == 0x0004u && c.ssp == 0x8000u,
          "RTE restores SR/PC/SSP");
    CHECK(c.pf[0] == 0x4E71u, "RTE reloads prefetch");

    // 4. 特権違反（ユーザーモードの RESET）
    setup(&c);
    w32(8u * 4u, 0x00003000u);
    w16(0x3000, 0x4E71u);
    w16(0x1000, 0x4E70u); // RESET
    c.ssp = 0x8000u;
    c.usp = 0x9000u;
    c.sr = 0x0000u;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x3000u && c.sr == 0x2000u, "privilege vector/SR");
    CHECK(c.ssp == 0x7FFAu && r32(0x7FFCu) == 0x00001000u,
          "privilege frame keeps instruction PC");

    // 5. 不正命令
    setup(&c);
    w32(4u * 4u, 0x00004000u);
    w16(0x4000, 0x4E71u);
    w16(0x1000, 0x4E74u); // 68000 では未定義
    c.ssp = 0x8000u;
    c.sr = 0x2000u;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x4000u && c.ssp == 0x7FFAu &&
              r32(0x7FFCu) == 0x00001000u && r16(0x7FFAu) == 0x2000u,
          "illegal instruction exception");

    // 6. アドレスエラー（MOVE.W D0,(A0) で A0 が奇数）
    setup(&c);
    w32(3u * 4u, 0x00005000u);
    w16(0x5000, 0x4E71u);
    w16(0x1000, 0x3080u); // MOVE.W D0,(A0)
    c.d[0] = 0x1234u;
    c.a[0] = 0x2001u;
    c.ssp = 0x8000u;
    c.sr = 0x2004u;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x5000u && c.ssp == 0x7FF2u, "address error vector/SSP");
    CHECK(r16(0x7FF2u) == 0x3085u, "address error SSW (write, supervisor data)");
    CHECK(r32(0x7FF4u) == 0x00002001u, "address error fault address");
    // MOVE は書き込みの前に D0 から N/Z を更新する（0x1234 なので N=Z=0）
    CHECK(r16(0x7FF8u) == 0x3080u && r16(0x7FFAu) == 0x2000u &&
              c.sr == 0x2000u,
          "address error IR/SR");
    CHECK(c.d[0] == 0x1234u && c.a[0] == 0x2001u, "address error keeps regs");

    // 7. STOP と割り込み（レベル 3 の自動ベクタ 27）・RTE で次へ
    setup(&c);
    w32(27u * 4u, 0x00006000u);
    w16(0x6000, 0x4E73u); // RTE
    w16(0x1000, 0x4E72u); // STOP #$2000
    w16(0x1002, 0x2000u);
    w16(0x1004, 0x7001u); // MOVEQ #1,D0
    w16(0x1006, 0x4E71u);
    c.ssp = 0x8000u;
    c.sr = 0x2000u;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.stopped && c.sr == 0x2000u, "STOP stops with new SR");
    cpu68000_set_irq(&c, 3, 0);
    cpu68000_step(&c);
    CHECK(!c.stopped && c.pc == 0x6000u && c.sr == 0x2300u,
          "level 3 interrupt takes autovector 27");
    CHECK(c.ssp == 0x7FFAu && r16(0x7FFAu) == 0x2000u &&
              r32(0x7FFCu) == 0x00001004u,
          "STOP wake pushes next PC and old SR");
    cpu68000_step(&c); // RTE
    CHECK(c.pc == 0x1004u && c.sr == 0x2000u && c.ssp == 0x8000u,
          "RTE returns after STOP");
    cpu68000_step(&c);
    CHECK(c.d[0] == 1u && c.pc == 0x1006u, "instruction after STOP runs");

    // 8. トレース例外（trace_enable が true のとき）
    setup(&c);
    w32(9u * 4u, 0x00007000u);
    w16(0x7000, 0x4E71u);
    w16(0x1000, 0x4E71u);
    w16(0x1002, 0x4E71u);
    c.ssp = 0x8000u;
    c.sr = 0x8000u; // T=1, S=0
    c.trace_enable = true;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x7000u && c.sr == 0x2000u && c.ssp == 0x7FFAu,
          "trace exception clears T, sets S");
    CHECK(r16(0x7FFAu) == 0x8000u && r32(0x7FFCu) == 0x00001002u,
          "trace frame SR and next PC");

    // 9. 既定では T ビットでトレースしない（SingleStepTests と同じ）
    setup(&c);
    w16(0x1000, 0x4E71u);
    c.ssp = 0x8000u;
    c.sr = 0x8000u;
    start_at(&c, 0x1000);
    cpu68000_step(&c);
    CHECK(c.pc == 0x1002u && c.sr == 0x8000u && !c.faulted,
          "T bit ignored unless trace_enable");

    printf("test_cpu68000_unit: %d OK, %d NG\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
