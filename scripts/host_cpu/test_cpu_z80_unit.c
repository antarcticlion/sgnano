// Z80 共通 CPU 部品（apps/lib/cpu/cpu_z80.c）のユニットテスト（2026-12-15）。
// ページ表あり（page）とコールバックのみ（func）の両方で基本動作・割り込み・モデル差を確かめる。
#include "cpu_z80.h"

#include <stdio.h>
#include <string.h>

static uint8_t ram[65536];
static uint8_t io_in[65536];
static uint8_t io_out[65536];
static uint8_t native_page[256];
static int io_out_count;
static uint8_t g_ack;
static int g_ack_count;
static int g_pass;
static int g_fail;

static uint8_t rd(void *ctx, uint16_t a) { (void)ctx; return ram[a]; }
static void wr(void *ctx, uint16_t a, uint8_t v) { (void)ctx; ram[a] = v; }
static uint8_t io_rd(void *ctx, uint16_t p) { (void)ctx; return io_in[p]; }
static void io_wr(void *ctx, uint16_t p, uint8_t v) {
    (void)ctx;
    io_out[p] = v;
    io_out_count++;
}
static uint8_t int_ack(void *ctx) { (void)ctx; g_ack_count++; return g_ack; }
static uint8_t native_rd(void *ctx, uint16_t a) {
    (void)ctx;
    return native_page[a & 0xFFu];
}

static void setup(cpu_z80_t *c, bool use_pages, cpu_z80_model_t model) {
    memset(ram, 0, sizeof ram);
    memset(io_in, 0, sizeof io_in);
    memset(io_out, 0, sizeof io_out);
    memset(native_page, 0, sizeof native_page);
    io_out_count = 0;
    g_ack = 0xFF;
    g_ack_count = 0;
    cpu_z80_init_model(c, model, rd, wr, NULL);
    cpu_z80_set_io(c, io_rd, io_wr);
    cpu_z80_set_int_ack(c, int_ack);
    cpu_z80_set_native_rd(c, native_rd);
    if (use_pages) {
        for (unsigned i = 0; i < 256; i++) {
            c->rd_page[i] = ram + i * 256u;
            c->wr_page[i] = ram + i * 256u;
        }
    }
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

static void run_suite(bool use_pages) {
    cpu_z80_t c;

    // 1. リセット・基本命令・フラグ
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    cpu_z80_reset(&c);
    CHECK(c.pc == 0u && c.sp == 0xFFFFu && c.i == 0u && c.r == 0u &&
              c.iff1 == 0u && c.iff2 == 0u && c.im == 0u && !c.halted &&
              !c.ei_pending && c.wz == 0u && c.q == 0u && c.p == 0u &&
              c.cycles == 0u,
          "reset state");
    {
        const uint8_t code[] = {
            0x31, 0x00, 0x80, // LD SP,8000h
            0x3E, 0x12,       // LD A,12h
            0x06, 0x34,       // LD B,34h
            0x80,             // ADD A,B -> 46h
            0xF5,             // PUSH AF
            0xC1,             // POP BC
            0x76              // HALT
        };
        memcpy(ram + 0x0100, code, sizeof code);
        c.pc = 0x0100u;
        cpu_z80_run(&c, 53u);
        CHECK(c.a == 0x46u && c.b == 0x46u && c.c == 0x00u &&
                  c.sp == 0x8000u && c.halted && c.pc == 0x010Bu,
              "basic LD/ADD/PUSH/POP/HALT");
        CHECK(c.cycles == 10u + 7u + 7u + 4u + 11u + 10u + 4u,
              "basic cycles");
    }

    // 2. SCF/CCF の Q モデルと DAA
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    c.f = 0x3Fu; // A | F の X/Y が分かるように
    c.a = 0x01u;
    c.q = 0x00u;
    ram[0] = 0x37u; // SCF
    c.pc = 0;
    cpu_z80_step(&c);
    CHECK((c.f & 0x28u) == 0x28u && (c.f & CPU_Z80_C) && c.q == c.f,
          "SCF X/Y = A|F when Q==0");
    c.f = 0x28u;
    c.a = 0x00u;
    c.q = 0x28u;
    c.pc = 0;
    ram[0] = 0x37u;
    cpu_z80_step(&c);
    CHECK((c.f & 0x28u) == 0x00u, "SCF X/Y = A when Q!=0");
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    // DAA: 15h + 27h = 3Ch -> 42h
    const uint8_t daacode[] = {0x3E, 0x15, 0xC6, 0x27, 0x27};
    memcpy(ram, daacode, sizeof daacode);
    c.pc = 0;
    for (int i = 0; i < 3; i++) cpu_z80_step(&c);
    CHECK(c.a == 0x42u, "DAA 15h+27h=42h");

    // 3. I/O・CMOS モデル
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    ram[0] = 0xEDu;
    ram[1] = 0x71u;
    c.b = 0x12u;
    c.c = 0x34u;
    c.pc = 0;
    cpu_z80_step(&c);
    CHECK(io_out[0x1234] == 0x00u && io_out_count == 1, "NMOS OUT (C),0 = 00");
    setup(&c, use_pages, CPU_Z80_MODEL_CMOS);
    ram[0] = 0xEDu;
    ram[1] = 0x71u;
    c.b = 0x12u;
    c.c = 0x34u;
    c.pc = 0;
    cpu_z80_step(&c);
    CHECK(io_out[0x1234] == 0xFFu, "CMOS OUT (C),0 = FF");

    // 4. EI 遅延と割り込み（IM 1・IM 2・NMI）
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    // EI; NOP; NOP
    const uint8_t eicode[] = {0xFB, 0x00, 0x00};
    memcpy(ram + 0x0100, eicode, sizeof eicode);
    c.pc = 0x0100u;
    c.sp = 0x8000u;
    c.iff1 = c.iff2 = 0;
    cpu_z80_set_irq(&c, true);
    cpu_z80_step(&c); // EI
    CHECK(c.iff1 == 1u && c.iff2 == 1u && c.ei_pending, "EI sets IFF1/IFF2 and delay");
    uint32_t used = cpu_z80_step(&c); // NOP: 遅延中なので割り込みを取らない
    CHECK(c.pc == 0x0102u && !c.ei_pending && used == 4u, "EI delay consumes one instruction");
    c.im = 1u;
    used = cpu_z80_step(&c); // 次の段で IRQ 受理 -> 0038h
    CHECK(c.pc == 0x0038u && c.iff1 == 0u && c.iff2 == 0u && used == 13u,
          "IM 1 IRQ");
    CHECK(ram[0x7FFFu] == 0x01u && ram[0x7FFEu] == 0x02u, "IRQ pushes PC");
    cpu_z80_set_irq(&c, false);
    // NMI
    c.pc = 0x1234u;
    c.sp = 0x9000u;
    c.iff1 = 1u;
    c.iff2 = 0u;
    cpu_z80_nmi(&c);
    used = cpu_z80_step(&c);
    CHECK(c.pc == 0x0066u && used == 11u && c.iff1 == 0u && c.iff2 == 1u,
          "NMI vector/IFF/cycles");
    CHECK(ram[0x8FFFu] == 0x12u && ram[0x8FFEu] == 0x34u, "NMI pushes PC");
    // IM 2
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    c.pc = 0x2000u;
    c.sp = 0xA000u;
    c.iff1 = c.iff2 = 1u;
    c.im = 2u;
    c.i = 0x40u;
    g_ack = 0x10u;
    ram[0x4010] = 0x34u;
    ram[0x4011] = 0x12u;
    cpu_z80_set_irq(&c, true);
    used = cpu_z80_step(&c);
    CHECK(c.pc == 0x1234u && used == 19u && g_ack_count == 1 &&
              c.iff1 == 0u && c.iff2 == 0u,
          "IM 2 IRQ vector/cycles");
    cpu_z80_set_irq(&c, false);

    // 5. stop_pc と run の上限
    setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
    const uint8_t prog[] = {0x00, 0x00, 0x76}; // NOP; NOP; HALT
    memcpy(ram + 0x0100, prog, sizeof prog);
    c.pc = 0x0100u;
    c.stop_pc_en = true;
    c.stop_pc = 0x0102u;
    uint32_t total = cpu_z80_run(&c, 1000u);
    CHECK(total == 8u && c.pc == 0x0102u, "stop_pc stops run");
    c.stop_pc_en = false;
    used = cpu_z80_run(&c, 10u); // HALT: 4 T ずつ
    CHECK(used >= 10u, "run max_cycles limit");
}


static void load_code(cpu_z80_t *c, uint16_t addr, const uint8_t *code, size_t n) {
    memcpy(ram + addr, code, n);
    c->pc = addr;
}

static void run_variant_suite(bool use_pages) {
    cpu_z80_t c;

    // U880: OUTI はキャリーを保存する（Zilog NMOS は消す）
    {
        const uint8_t code[] = {0xED, 0xA3};
        setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
        load_code(&c, 0, code, sizeof code);
        c.b = 1u;
        c.c = 0x34u;
        c.h = 0xFFu;
        c.l = 0xFFu;
        c.f = CPU_Z80_C;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_C) == 0u, "NMOS OUTI clears C at B=1/HL=FFFF");
        setup(&c, use_pages, CPU_Z80_MODEL_U880);
        load_code(&c, 0, code, sizeof code);
        c.b = 1u;
        c.c = 0x34u;
        c.h = 0xFFu;
        c.l = 0xFFu;
        c.f = CPU_Z80_C;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_C) != 0u, "U880 OUTI preserves C");
    }

    // Z180: MLT / TST / IN0 / OUT0 / TSTIO / OTIM / SLP
    {
        const uint8_t mlt[] = {0xED, 0x4C};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, mlt, sizeof mlt);
        c.b = 0x12u;
        c.c = 0x34u;
        c.f = 0;
        cpu_z80_step(&c);
        CHECK(c.b == 0x03u && c.c == 0xA8u && c.f == 0u, "Z180 MLT BC");
    }
    {
        const uint8_t tst[] = {0xED, 0x04};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, tst, sizeof tst);
        c.a = 0xF0u;
        c.b = 0xFFu;
        c.f = 0;
        cpu_z80_step(&c);
        CHECK(c.a == 0xF0u && c.b == 0xFFu, "Z180 TST does not change operands");
        CHECK((c.f & CPU_Z80_H) != 0u && (c.f & CPU_Z80_C) == 0u &&
                  (c.f & CPU_Z80_N) == 0u && (c.f & CPU_Z80_S) != 0u &&
                  (c.f & CPU_Z80_PV) != 0u,
              "Z180 TST flags");
    }
    {
        const uint8_t in0[] = {0xED, 0x00, 0x34};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, in0, sizeof in0);
        io_in[0x34] = 0x5Au;
        c.f = CPU_Z80_C;
        cpu_z80_step(&c);
        CHECK(c.b == 0x5Au && (c.f & CPU_Z80_C) != 0u &&
                  (c.f & CPU_Z80_H) == 0u && (c.f & CPU_Z80_N) == 0u,
              "Z180 IN0 B,(n)");
    }
    {
        const uint8_t out0[] = {0xED, 0x39, 0x34};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, out0, sizeof out0);
        c.a = 0x77u;
        c.f = CPU_Z80_C | CPU_Z80_H;
        cpu_z80_step(&c);
        CHECK(io_out[0x34] == 0x77u && c.f == (CPU_Z80_C | CPU_Z80_H),
              "Z180 OUT0 (n),A");
    }
    {
        const uint8_t tstio[] = {0xED, 0x74, 0x0F};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, tstio, sizeof tstio);
        c.c = 0x34u;
        io_in[0x34] = 0xAAu;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_H) != 0u && (c.f & CPU_Z80_C) == 0u &&
                  (c.f & CPU_Z80_N) == 0u && (c.f & CPU_Z80_PV) != 0u,
              "Z180 TSTIO flags");
    }
    {
        const uint8_t otim[] = {0xED, 0x83};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, otim, sizeof otim);
        c.h = 0x02u;
        c.l = 0x00u;
        c.b = 0x02u;
        c.c = 0x34u;
        c.f = CPU_Z80_C;
        ram[0x0200] = 0x80u;
        cpu_z80_step(&c);
        CHECK(c.b == 0x01u && c.c == 0x35u && c.h == 0x02u && c.l == 0x01u,
              "Z180 OTIM pointers");
        CHECK(io_out[0x0134] == 0x80u && (c.f & CPU_Z80_C) != 0u &&
                  (c.f & CPU_Z80_N) != 0u && (c.f & CPU_Z80_Z) == 0u &&
                  (c.f & CPU_Z80_PV) == 0u,
              "Z180 OTIM flags/port");
    }
    {
        const uint8_t slp[] = {0xED, 0x76};
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, slp, sizeof slp);
        cpu_z80_step(&c);
        CHECK(c.sleeping && c.halted && c.pc == 2u, "Z180 SLP enters sleep");
        cpu_z80_set_irq(&c, true);
        c.iff1 = 0u; // 割り込み禁止でも次の命令から再開する
        cpu_z80_step(&c);
        CHECK(!c.sleeping && !c.halted && c.pc == 2u, "Z180 SLP wakes on INT");
    }
    {
        const uint8_t bad[] = {0xDD, 0x24}; // INC IXH は Z180 では不正
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, bad, sizeof bad);
        c.sp = 0x8000u;
        cpu_z80_step(&c);
        CHECK(c.trapped && c.trap_len == 2u && c.pc == 0u &&
                  c.sp == 0x7FFEu && ram[0x7FFE] == 0x01u &&
                  ram[0x7FFF] == 0x01u,
              "Z180 illegal DD opcode trap");
    }
    {
        const uint8_t bad[] = {0xCB, 0x30}; // SLL B
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, bad, sizeof bad);
        cpu_z80_step(&c);
        CHECK(c.trapped && c.pc == 0u, "Z180 SLL trap");
    }
    {
        const uint8_t bad[] = {0xDD, 0xCB, 0x00, 0x00}; // DDCB register form
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, bad, sizeof bad);
        cpu_z80_step(&c);
        CHECK(c.trapped && c.trap_len == 4u && c.pc == 0u,
              "Z180 DDCB register form trap");
    }
    {
        const uint8_t bad[] = {0xDD, 0xCB, 0x00, 0x36}; // SLL (IX+0)
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, bad, sizeof bad);
        cpu_z80_step(&c);
        CHECK(c.trapped && c.trap_len == 4u && c.pc == 0u,
              "Z180 DDCB SLL trap");
    }
    {
        const uint8_t bad[] = {0xED, 0x70}; // IN (C) は Z180 では不正
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, bad, sizeof bad);
        cpu_z80_step(&c);
        CHECK(c.trapped && c.trap_len == 2u && c.pc == 0u,
              "Z180 ED 70 trap");
    }
    {
        const uint8_t good[] = {0xDD, 0x7E, 0x05}; // LD A,(IX+5)
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0x0100, good, sizeof good);
        c.ix = 0x1000u;
        ram[0x1005] = 0x42u;
        cpu_z80_step(&c);
        CHECK(c.a == 0x42u && !c.trapped, "Z180 official DD opcode");
    }
    {
        const uint8_t dec_daa[] = {0x3D, 0x27}; // DEC A; DAA
        setup(&c, use_pages, CPU_Z80_MODEL_Z180);
        load_code(&c, 0, dec_daa, sizeof dec_daa);
        c.a = 0x00u;
        cpu_z80_step(&c);
        cpu_z80_step(&c);
        CHECK(c.a == 0xF9u, "Z180 DAA after DEC 00h = F9h");
        setup(&c, use_pages, CPU_Z80_MODEL_NMOS);
        load_code(&c, 0, dec_daa, sizeof dec_daa);
        c.a = 0x00u;
        cpu_z80_step(&c);
        cpu_z80_step(&c);
        CHECK(c.a == 0x99u, "Z80 DAA after DEC 00h = 99h");
    }

    // R800: SLL=SLA / MULUB / MULUW / DDCB no-op / DD no-op / ED no-op
    {
        const uint8_t sll[] = {0xCB, 0x30};
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, sll, sizeof sll);
        c.b = 0x81u;
        cpu_z80_step(&c);
        CHECK(c.b == 0x02u && (c.f & CPU_Z80_C) != 0u &&
                  (c.f & CPU_Z80_H) == 0u && (c.f & CPU_Z80_N) == 0u,
              "R800 SLL = SLA");
    }
    {
        const uint8_t mulub[] = {0xED, 0xC1};
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, mulub, sizeof mulub);
        c.a = 0x12u;
        c.b = 0x34u;
        c.f = CPU_Z80_H | CPU_Z80_N;
        cpu_z80_step(&c);
        CHECK(c.h == 0x03u && c.l == 0xA8u, "R800 MULUB A,B");
        CHECK((c.f & CPU_Z80_C) != 0u && (c.f & CPU_Z80_S) == 0u &&
                  (c.f & CPU_Z80_Z) == 0u && (c.f & CPU_Z80_PV) == 0u &&
                  (c.f & CPU_Z80_H) != 0u && (c.f & CPU_Z80_N) != 0u,
              "R800 MULUB flags");
    }
    {
        const uint8_t muluw[] = {0xED, 0xC3};
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, muluw, sizeof muluw);
        c.h = 0x12u;
        c.l = 0x34u;
        c.b = 0x56u;
        c.c = 0x78u;
        c.f = CPU_Z80_H | CPU_Z80_N;
        cpu_z80_step(&c);
        CHECK(c.d == 0x06u && c.e == 0x26u && c.h == 0x00u && c.l == 0x60u,
              "R800 MULUW HL,BC");
        CHECK((c.f & CPU_Z80_C) != 0u && (c.f & CPU_Z80_S) == 0u &&
                  (c.f & CPU_Z80_Z) == 0u && (c.f & CPU_Z80_PV) == 0u,
              "R800 MULUW flags");
    }
    {
        const uint8_t ddcb[] = {0xDD, 0xCB, 0x00, 0x30}; // SLL (IX+0),B
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0x0100, ddcb, sizeof ddcb);
        c.ix = 0x2000u;
        c.b = 0x11u;
        ram[0x2000] = 0x81u;
        cpu_z80_step(&c);
        CHECK(c.pc == 0x0104u && c.b == 0x11u && ram[0x2000] == 0x81u,
              "R800 DDCB register form is a 4-byte NOP");
    }
    {
        const uint8_t dd[] = {0xDD, 0x00};
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0x0100, dd, sizeof dd);
        c.a = 0x5Au;
        uint32_t used = cpu_z80_step(&c);
        CHECK(c.pc == 0x0102u && c.a == 0x5Au && used == 8u,
              "R800 meaningless DD is a 2-byte NOP");
    }
    {
        const uint8_t ed[] = {0xED, 0x71};
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, ed, sizeof ed);
        c.b = 0x12u;
        c.c = 0x34u;
        cpu_z80_step(&c);
        CHECK(io_out_count == 0, "R800 ED 71 is a NOP");
    }
    {
        const uint8_t ed[] = {0xED, 0x4C}; // R800 では NOP
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, ed, sizeof ed);
        c.a = 0x5Au;
        cpu_z80_step(&c);
        CHECK(c.a == 0x5Au && c.pc == 2u, "R800 ED 4C is a NOP");
    }
    {
        const uint8_t ed[] = {0xED, 0xF1}; // MULUB A,A
        setup(&c, use_pages, CPU_Z80_MODEL_R800);
        load_code(&c, 0, ed, sizeof ed);
        c.a = 0x10u;
        cpu_z80_step(&c);
        CHECK(c.h == 0x01u && c.l == 0x00u && (c.f & CPU_Z80_C) != 0u,
              "R800 MULUB A,A (ED F1)");
    }

    // μPD9002: フラグ規則 R1-R19 の代表
    {
        const uint8_t code[] = {0xE6, 0x0F}; // AND 0Fh
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0xFFu;
        cpu_z80_step(&c);
        CHECK(c.a == 0x0Fu && (c.f & CPU_Z80_H) == 0u &&
                  (c.f & CPU_Z80_C) == 0u && (c.f & CPU_Z80_PV) != 0u,
              "UPD9002 AND H=0");
    }
    {
        const uint8_t code[] = {0xCB, 0x40}; // BIT 0,B
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.b = 0x01u;
        c.f = CPU_Z80_C;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_H) == 0u && (c.f & CPU_Z80_Z) == 0u &&
                  (c.f & CPU_Z80_C) != 0u,
              "UPD9002 BIT H=0");
    }
    {
        const uint8_t code[] = {0x07}; // RLCA
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x80u;
        c.f = CPU_Z80_H | CPU_Z80_N;
        cpu_z80_step(&c);
        CHECK(c.a == 0x01u && (c.f & CPU_Z80_C) != 0u &&
                  (c.f & CPU_Z80_H) != 0u && (c.f & CPU_Z80_N) != 0u,
              "UPD9002 RLCA keeps H/N");
    }
    {
        const uint8_t code[] = {0xED, 0xA0}; // LDI
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.h = 0x01u;
        c.l = 0x00u;
        c.d = 0x02u;
        c.e = 0x00u;
        c.b = 0x00u;
        c.c = 0x01u;
        c.f = CPU_Z80_H | CPU_Z80_N;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_H) != 0u && (c.f & CPU_Z80_N) != 0u &&
                  (c.f & CPU_Z80_PV) == 0u,
              "UPD9002 LDI keeps H/N");
    }
    {
        const uint8_t code[] = {0x09}; // ADD HL,BC
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.h = 0x0Fu;
        c.l = 0xFFu;
        c.b = 0x00u;
        c.c = 0x01u;
        c.f = CPU_Z80_H;
        cpu_z80_step(&c);
        CHECK(c.h == 0x10u && c.l == 0x00u && (c.f & CPU_Z80_H) != 0u,
              "UPD9002 ADD HL keeps H");
    }
    {
        const uint8_t code[] = {0xED, 0x4A}; // ADC HL,BC
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.h = 0x00u;
        c.l = 0x0Fu;
        c.b = 0x00u;
        c.c = 0x01u;
        c.f = 0;
        cpu_z80_step(&c);
        CHECK(c.h == 0x00u && c.l == 0x10u && (c.f & CPU_Z80_H) != 0u &&
                  (c.f & CPU_Z80_C) == 0u,
              "UPD9002 ADC HL H from bit 3");
    }
    {
        const uint8_t code[] = {0x2F}; // CPL
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x0Fu;
        c.f = CPU_Z80_H | CPU_Z80_N;
        cpu_z80_step(&c);
        CHECK(c.a == 0xF0u && c.f == (CPU_Z80_H | CPU_Z80_N),
              "UPD9002 CPL keeps flags");
    }
    {
        const uint8_t code[] = {0x37, 0x3F}; // SCF; CCF
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.f = 0;
        cpu_z80_step(&c);
        CHECK(c.f == CPU_Z80_C, "UPD9002 SCF only sets C");
        cpu_z80_step(&c);
        CHECK(c.f == 0u, "UPD9002 CCF only toggles C");
    }
    {
        const uint8_t code[] = {0x27}; // DAA
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x9Au;
        c.f = CPU_Z80_H;
        cpu_z80_step(&c);
        CHECK(c.a == 0xA0u && (c.f & CPU_Z80_H) != 0u &&
                  (c.f & CPU_Z80_C) == 0u,
              "UPD9002 DAA 9Ah+F10h=A0h");
    }
    {
        const uint8_t code[] = {0xF1}; // POP AF
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.sp = 0x8000u;
        ram[0x8000] = 0xFFu;
        ram[0x8001] = 0xFFu;
        cpu_z80_step(&c);
        CHECK(c.a == 0xFFu && c.f == 0xD7u, "UPD9002 POP AF cannot store Y/X");
    }
    {
        const uint8_t code[] = {0xDD, 0xCB, 0x00, 0x40}; // BIT 0,B (register)
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.ix = 0x2000u;
        c.b = 0x01u;
        ram[0x2000] = 0x00u;
        cpu_z80_step(&c);
        CHECK((c.f & CPU_Z80_Z) == 0u && (c.f & CPU_Z80_H) == 0u,
              "UPD9002 DDCB BIT tests register");
    }
    {
        const uint8_t code[] = {0xDD, 0xCB, 0x00, 0x80}; // RES 0,B
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.ix = 0x2000u;
        c.b = 0x01u;
        ram[0x2000] = 0xFFu;
        cpu_z80_step(&c);
        CHECK(c.b == 0x00u && ram[0x2000] == 0xFFu,
              "UPD9002 DDCB RES only changes register");
    }
    {
        const uint8_t code[] = {0xED, 0x4C}; // RETN duplicate
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.sp = 0x8000u;
        ram[0x8000] = 0x34u;
        ram[0x8001] = 0x12u;
        c.iff2 = 1u;
        cpu_z80_step(&c);
        CHECK(c.pc == 0x1234u && c.iff1 == 1u, "UPD9002 ED 4C = RETN");
    }
    {
        const uint8_t code[] = {0xED, 0x64}; // RRD variant
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x5Au;
        c.h = 0x02u;
        c.l = 0x00u;
        ram[0x0200] = 0x34u;
        ram[0x0201] = 0x35u;
        cpu_z80_step(&c);
        CHECK(c.a == 0x54u && ram[0x0200] == 0xA3u && ram[0x0201] == 0x34u,
              "UPD9002 ED 64 RRD variant");
    }
    {
        const uint8_t code[] = {0xED, 0x6C}; // RLD variant
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x5Au;
        c.h = 0x02u;
        c.l = 0x00u;
        ram[0x0200] = 0x34u;
        ram[0x0201] = 0x35u;
        cpu_z80_step(&c);
        CHECK(c.a == 0x53u && ram[0x0200] == 0x4Au && ram[0x0201] == 0xA3u,
              "UPD9002 ED 6C RLD variant");
    }
    {
        const uint8_t code[] = {0xED, 0x7C}; // word LDI
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.h = 0x02u;
        c.l = 0x00u;
        c.d = 0x03u;
        c.e = 0x00u;
        c.b = 0x00u;
        c.c = 0x01u;
        ram[0x0200] = 0x34u;
        ram[0x0201] = 0x12u;
        cpu_z80_step(&c);
        CHECK(ram[0x0300] == 0x34u && ram[0x0301] == 0x12u &&
                  c.h == 0x02u && c.l == 0x02u &&
                  c.d == 0x03u && c.e == 0x02u &&
                  c.b == 0x00u && c.c == 0x00u,
              "UPD9002 ED 7C word LDI");
    }
    {
        const uint8_t code[] = {0xED, 0xBC, 0xAA}; // 3-byte NOP
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x5Au;
        cpu_z80_step(&c);
        CHECK(c.pc == 3u && c.a == 0x5Au, "UPD9002 ED BC consumes operand");
    }
    {
        const uint8_t code[] = {0xED, 0x00}; // IVT word load BC
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.c = 0x30u;
        native_page[0x30] = 0x28u;
        native_page[0x31] = 0x00u;
        cpu_z80_step(&c);
        CHECK(c.b == 0x00u && c.c == 0x28u &&
                  (c.f & CPU_Z80_PV) != 0u && (c.f & CPU_Z80_S) == 0u &&
                  (c.f & CPU_Z80_H) == 0u && (c.f & CPU_Z80_N) == 0u &&
                  (c.f & CPU_Z80_C) == 0u,
              "UPD9002 ED 00 IVT load");
    }
    {
        const uint8_t code[] = {0xED, 0x54}; // mode exit -> NOP in this core
        setup(&c, use_pages, CPU_Z80_MODEL_UPD9002);
        load_code(&c, 0, code, sizeof code);
        c.a = 0x5Au;
        cpu_z80_step(&c);
        CHECK(c.a == 0x5Au && c.pc == 2u, "UPD9002 ED 54 is a NOP here");
    }
}

int main(void) {
    run_suite(true);
    run_suite(false);
    run_variant_suite(true);
    run_variant_suite(false);
    printf("cpu_z80_unit: %d OK, %d NG\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
