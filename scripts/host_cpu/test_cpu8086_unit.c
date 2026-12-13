// 8086 / 80186 / NEC V30 共通 CPU 部品のユニットテスト（2026-12-06）。
// ページ表あり（fast）とコールバックのみ（cb）の両方で全項目を検証する。
#include "cpu8086.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t ram[4 * 1024 * 1024]; // 4MB（80286 の 1MB 超アクセスもテスト）
    uint8_t io[65536];
    uint8_t ack_vec;
    int ack_count;
} test_bus_t;

static test_bus_t g_bus;
static int g_pass = 0;
static int g_fail = 0;

static uint8_t bus_rd(void *ctx, uint32_t addr) {
    test_bus_t *b = (test_bus_t *)ctx;
    uint32_t a = (addr & 0x3FFFFFu);
    return b->ram[a];
}

static void bus_wr(void *ctx, uint32_t addr, uint8_t v) {
    test_bus_t *b = (test_bus_t *)ctx;
    uint32_t a = (addr & 0x3FFFFFu);
    b->ram[a] = v;
}

static uint8_t bus_io_rd(void *ctx, uint16_t port) {
    test_bus_t *b = (test_bus_t *)ctx;
    return b->io[port];
}

static void bus_io_wr(void *ctx, uint16_t port, uint8_t v) {
    test_bus_t *b = (test_bus_t *)ctx;
    b->io[port] = v;
}

static uint8_t bus_int_ack(void *ctx) {
    test_bus_t *b = (test_bus_t *)ctx;
    b->ack_count++;
    return b->ack_vec;
}

static void setup_cpu(cpu8086_t *c, cpu8086_model_t model, bool use_pages) {
    memset(&g_bus, 0, sizeof(g_bus));
    cpu8086_init_model(c, model, bus_rd, bus_wr, &g_bus);
    cpu8086_set_io(c, bus_io_rd, bus_io_wr);
    cpu8086_set_int_ack(c, bus_int_ack);
    if (use_pages) {
        for (int i = 0; i < 256; i++) {
            c->rd_page[i] = &g_bus.ram[i * 4096];
            c->wr_page[i] = &g_bus.ram[i * 4096];
        }
    }
    c->sregs[CPU8086_CS] = 0x0100u;
    c->sregs[CPU8086_DS] = 0x0200u;
    c->sregs[CPU8086_ES] = 0x0300u;
    c->sregs[CPU8086_SS] = 0x0400u;
    c->seg_base[CPU8086_CS] = 0x01000u;
    c->seg_base[CPU8086_DS] = 0x02000u;
    c->seg_base[CPU8086_ES] = 0x03000u;
    c->seg_base[CPU8086_SS] = 0x04000u;
    c->regs[CPU8086_SP] = 0x0100u;
    c->ip = 0x0000u;
}

static void load_code(cpu8086_t *c, const uint8_t *code, size_t len) {
    uint32_t base = cpu8086_phys(c->sregs[CPU8086_CS], c->ip);
    memcpy(&g_bus.ram[base], code, len);
}

static void set_ivt(uint8_t vec, uint16_t cs, uint16_t ip) {
    uint32_t a = (uint32_t)vec * 4u;
    g_bus.ram[a + 0] = (uint8_t)(ip & 0xFFu);
    g_bus.ram[a + 1] = (uint8_t)(ip >> 8);
    g_bus.ram[a + 2] = (uint8_t)(cs & 0xFFu);
    g_bus.ram[a + 3] = (uint8_t)(cs >> 8);
}

#define CHECK(cond, name)                                                      \
    do {                                                                       \
        if (cond) {                                                            \
            g_pass++;                                                          \
        } else {                                                               \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL: %s (line %d)\n", (name), __LINE__);         \
        }                                                                      \
    } while (0)

static void run_suite(bool use_pages) {
    cpu8086_t c;

    // 1. 8086 リセット・基本 ALU・PUSH SP・SALC・POP CS・シフトマスクなし
    {
        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        cpu8086_reset(&c);
        CHECK((c.sregs[CPU8086_CS] == 0xFFFFu) && (c.ip == 0x0000u) &&
                  (c.flags == 0xF002u),
              "8086 reset");

        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        // MOV AX, 0x1234; ADD AX, 0x0006; PUSH SP; POP BX; STC; SALC (D6)
        const uint8_t code[] = {
            0xB8, 0x34, 0x12, // MOV AX, 1234h
            0x05, 0x06, 0x00, // ADD AX, 6
            0x54,             // PUSH SP (8086: pushes SP-2 = 0x00FE)
            0x5B,             // POP BX
            0xF9,             // STC
            0xD6,             // SALC -> AL = 0xFF
            0xB1, 0x21,       // MOV CL, 33
            0xBA, 0x01, 0x00, // MOV DX, 1
            0xD3, 0xE2        // SHL DX, CL (8086: no mask -> 33 shifts -> 0)
        };
        load_code(&c, code, sizeof(code));
        for (int i = 0; i < 9; i++) {
            cpu8086_step(&c);
        }
        CHECK(c.regs[CPU8086_AX] == 0x12FFu, "8086 MOV/ADD/SALC");
        CHECK(c.regs[CPU8086_BX] == 0x00FEu, "8086 PUSH SP pushes SP-2");
        CHECK(c.regs[CPU8086_DX] == 0x0000u, "8086 SHL CL=33 no mask");

        // 8086 0x0F = POP CS
        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        const uint8_t code2[] = {0xB8, 0x34, 0x12, 0x50, 0x0F}; // MOV AX,1234; PUSH AX; POP CS
        load_code(&c, code2, sizeof(code2));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK(c.sregs[CPU8086_CS] == 0x1234u, "8086 0x0F POP CS");
    }

    // 2. 8086 DIV 0 戻り IP（次命令）vs 80186 DIV 0 戻り IP（当該命令）
    {
        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        set_ivt(0, 0x0500u, 0x0010u);
        const uint8_t code[] = {0xB8, 0x05, 0x00, 0xB3, 0x00, 0xF6, 0xF3}; // MOV AX,5; MOV BL,0; DIV BL
        load_code(&c, code, sizeof(code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        uint16_t ret_ip = (uint16_t)(g_bus.ram[cpu8086_phys(0x0400, c.regs[CPU8086_SP])] |
                                     ((uint16_t)g_bus.ram[cpu8086_phys(0x0400, (uint16_t)(c.regs[CPU8086_SP] + 1u))] << 8));
        CHECK((c.sregs[CPU8086_CS] == 0x0500u) && (c.ip == 0x0010u) && (ret_ip == 0x0007u),
              "8086 DIV 0 pushes next IP");

        setup_cpu(&c, CPU8086_MODEL_80186, use_pages);
        set_ivt(0, 0x0500u, 0x0010u);
        load_code(&c, code, sizeof(code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        ret_ip = (uint16_t)(g_bus.ram[cpu8086_phys(0x0400, c.regs[CPU8086_SP])] |
                            ((uint16_t)g_bus.ram[cpu8086_phys(0x0400, (uint16_t)(c.regs[CPU8086_SP] + 1u))] << 8));
        CHECK((c.sregs[CPU8086_CS] == 0x0500u) && (c.ip == 0x0010u) && (ret_ip == 0x0005u),
              "80186 DIV 0 pushes faulting IP");
    }

    // 3. 8086 BCD / ASCII 調整（DAA, DAS, AAA, AAS, AAM, AAD）
    {
        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        const uint8_t code[] = {
            0xB0, 0x15,       // MOV AL, 15h
            0x04, 0x27,       // ADD AL, 27h -> 3Ch
            0x27,             // DAA -> 42h
            0xB0, 0x55,       // MOV AL, 55h
            0xD4, 0x0A,       // AAM 10 -> AH=8, AL=5 (0x55=85)
            0xD5, 0x0A        // AAD 10 -> AX=0055h
        };
        load_code(&c, code, sizeof(code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x42u, "8086 DAA 15h+27h=42h");
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK(c.regs[CPU8086_AX] == 0x0805u, "8086 AAM 85 -> 0805h");
        cpu8086_step(&c);
        CHECK(c.regs[CPU8086_AX] == 0x0055u, "8086 AAD 0805h -> 0055h");
    }

    // 4. ストリング命令 + REP + 割り込み + stop_pc
    {
        setup_cpu(&c, CPU8086_MODEL_8086, use_pages);
        memcpy(&g_bus.ram[cpu8086_phys(0x0200, 0x0010)], "HELLO", 5);
        const uint8_t code[] = {
            0xBE, 0x10, 0x00, // MOV SI, 0010h
            0xBF, 0x20, 0x00, // MOV DI, 0020h
            0xB9, 0x05, 0x00, // MOV CX, 5
            0xF3, 0xA4,       // REP MOVSB
            0xF4              // HLT
        };
        load_code(&c, code, sizeof(code));
        c.stop_pc_en = true;
        c.stop_pc = cpu8086_phys(0x0100, 11);
        cpu8086_run(&c, 1000u);
        CHECK(memcmp(&g_bus.ram[cpu8086_phys(0x0300, 0x0020)], "HELLO", 5) == 0,
              "8086 REP MOVSB");
        CHECK((c.regs[CPU8086_CX] == 0u) && (c.ip == 11u), "8086 stop_pc");

        // IRQ + int_ack + HLT 復帰
        set_ivt(0x21, 0x0600u, 0x0000u);
        g_bus.ram[cpu8086_phys(0x0600, 0x0000)] = 0xCFu; // IRET
        c.stop_pc_en = false;
        c.flags |= CPU8086_IF;
        cpu8086_step(&c); // HLT
        CHECK(c.halted, "8086 HLT sets halted");
        g_bus.ack_vec = 0x21u;
        cpu8086_set_irq(&c, true);
        cpu8086_step(&c); // IRQ accepted
        CHECK((!c.halted) && (c.sregs[CPU8086_CS] == 0x0600u) && (g_bus.ack_count == 1),
              "8086 IRQ wakes HLT via int_ack");
        cpu8086_step(&c); // IRET
        CHECK((c.sregs[CPU8086_CS] == 0x0100u) && (c.ip == 12u), "8086 IRET returns");
    }

    // 5. 80186 拡張命令（PUSHA/POPA, BOUND, PUSH imm, IMUL imm, INS/OUTS, C0/C1, ENTER/LEAVE, INT 6）
    {
        setup_cpu(&c, CPU8086_MODEL_80186, use_pages);
        // PUSHA -> 変更 -> POPA
        c.regs[CPU8086_AX] = 0x1111u;
        c.regs[CPU8086_CX] = 0x2222u;
        c.regs[CPU8086_DX] = 0x3333u;
        c.regs[CPU8086_BX] = 0x4444u;
        c.regs[CPU8086_BP] = 0x5555u;
        c.regs[CPU8086_SI] = 0x6666u;
        c.regs[CPU8086_DI] = 0x7777u;
        const uint8_t code[] = {
            0x60,             // PUSHA
            0x31, 0xC0,       // XOR AX, AX
            0x31, 0xDB,       // XOR BX, BX
            0x61,             // POPA
            0x68, 0x34, 0x12, // PUSH 1234h
            0x6A, 0xFE,       // PUSH -2 (0xFFFE)
            0x69, 0xC0, 0x03, 0x00, // IMUL AX, AX, 3 (0x1111 * 3 = 0x3333)
            0x6B, 0xCB, 0xFE, // IMUL CX, BX, -2 (0x4444 * -2 = -0x8888 -> 0x7778, OF/CF=1)
            0xC1, 0xE2, 0x21, // SHL DX, 33 -> mask & 31 = 1 -> 0x6666
            0xC8, 0x08, 0x00, 0x00, // ENTER 8, 0
            0xC9              // LEAVE
        };
        load_code(&c, code, sizeof(code));
        for (int i = 0; i < 4; i++) {
            cpu8086_step(&c);
        }
        CHECK((c.regs[CPU8086_AX] == 0x1111u) && (c.regs[CPU8086_BX] == 0x4444u) &&
                  (c.regs[CPU8086_SP] == 0x0100u),
              "80186 PUSHA/POPA");
        cpu8086_step(&c); // PUSH 1234h
        cpu8086_step(&c); // PUSH -2
        CHECK(g_bus.ram[cpu8086_phys(0x0400, 0x00FC)] == 0xFEu &&
                  g_bus.ram[cpu8086_phys(0x0400, 0x00FD)] == 0xFFu &&
                  g_bus.ram[cpu8086_phys(0x0400, 0x00FE)] == 0x34u,
              "80186 PUSH imm16 / imm8 sign-ext");
        cpu8086_step(&c); // IMUL AX, AX, 3
        CHECK((c.regs[CPU8086_AX] == 0x3333u) && ((c.flags & CPU8086_CF) == 0u),
              "80186 IMUL r16, r/m16, imm16");
        cpu8086_step(&c); // IMUL CX, BX, -2
        CHECK((c.regs[CPU8086_CX] == 0x7778u) && ((c.flags & CPU8086_OF) != 0u),
              "80186 IMUL r16, r/m16, imm8 overflow");
        cpu8086_step(&c); // SHL DX, 33 (masked to 1)
        CHECK(c.regs[CPU8086_DX] == 0x6666u, "80186 C1 imm8 masked & 0x1F");
        uint16_t sp_before = c.regs[CPU8086_SP];
        uint16_t bp_before = c.regs[CPU8086_BP];
        cpu8086_step(&c); // ENTER 8, 0
        CHECK((c.regs[CPU8086_BP] == (uint16_t)(sp_before - 2u)) &&
                  (c.regs[CPU8086_SP] == (uint16_t)(sp_before - 10u)),
              "80186 ENTER 8, 0");
        cpu8086_step(&c); // LEAVE
        CHECK((c.regs[CPU8086_SP] == sp_before) && (c.regs[CPU8086_BP] == bp_before),
              "80186 LEAVE");

        // BOUND (範囲内 & 範囲外 INT 5) + INSB/OUTSB + #UD (INT 6)
        setup_cpu(&c, CPU8086_MODEL_80186, use_pages);
        set_ivt(5, 0x0700u, 0x0000u);
        set_ivt(6, 0x0800u, 0x0000u);
        // DS:0000 に [lo=-5, hi=10]
        g_bus.ram[cpu8086_phys(0x0200, 0)] = 0xFBu;
        g_bus.ram[cpu8086_phys(0x0200, 1)] = 0xFFu;
        g_bus.ram[cpu8086_phys(0x0200, 2)] = 0x0Au;
        g_bus.ram[cpu8086_phys(0x0200, 3)] = 0x00u;
        g_bus.io[0x0050] = 0xA5u;
        const uint8_t code2[] = {
            0xB8, 0x05, 0x00,       // MOV AX, 5 (in bounds)
            0x62, 0x06, 0x00, 0x00, // BOUND AX, [0000h]
            0xBA, 0x50, 0x00,       // MOV DX, 0050h
            0xBF, 0x00, 0x00,       // MOV DI, 0
            0x6C,                   // INSB -> ES:[0] = 0xA5
            0xB8, 0x14, 0x00,       // MOV AX, 20 (out of bounds!)
            0x62, 0x06, 0x00, 0x00  // BOUND AX, [0000h] -> INT 5
        };
        load_code(&c, code2, sizeof(code2));
        for (int i = 0; i < 6; i++) {
            cpu8086_step(&c);
        }
        CHECK((c.sregs[CPU8086_CS] == 0x0100u) &&
                  (g_bus.ram[cpu8086_phys(0x0300, 0)] == 0xA5u),
              "80186 BOUND pass & INSB");
        cpu8086_step(&c); // BOUND -> INT 5
        CHECK(c.sregs[CPU8086_CS] == 0x0700u, "80186 BOUND out-of-range -> INT 5");

        // 80186 0x0F -> INT 6 (#UD)
        setup_cpu(&c, CPU8086_MODEL_80186, use_pages);
        set_ivt(6, 0x0800u, 0x0000u);
        const uint8_t ud_code[] = {0x0F};
        load_code(&c, ud_code, sizeof(ud_code));
        cpu8086_step(&c);
        CHECK(c.sregs[CPU8086_CS] == 0x0800u, "80186 0x0F -> INT 6 (#UD)");
    }

    // 6. NEC V30 拡張命令（TEST1/SET1/CLR1/NOT1, ADD4S/SUB4S/CMP4S, ROL4/ROR4, INS/EXT, REPC/REPNC）
    {
        setup_cpu(&c, CPU8086_MODEL_V30, use_pages);
        CHECK((c.flags & CPU8086_MD) != 0u, "V30 init MD=1");

        // TEST1 / SET1 / CLR1 / NOT1
        const uint8_t bit_code[] = {
            0xB0, 0x00,             // MOV AL, 0
            0x0F, 0x1C, 0xC0, 0x03, // SET1 AL, 3 -> 0x08
            0x0F, 0x18, 0xC0, 0x03, // TEST1 AL, 3 -> ZF=0
            0x0F, 0x1E, 0xC0, 0x00, // NOT1 AL, 0 -> 0x09
            0x0F, 0x1A, 0xC0, 0x03, // CLR1 AL, 3 -> 0x01
            0x0F, 0x18, 0xC0, 0x03  // TEST1 AL, 3 -> ZF=1
        };
        load_code(&c, bit_code, sizeof(bit_code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x08u, "V30 SET1");
        cpu8086_step(&c);
        CHECK((c.flags & CPU8086_ZF) == 0u, "V30 TEST1 bit=1 -> ZF=0");
        cpu8086_step(&c);
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x09u, "V30 NOT1");
        cpu8086_step(&c);
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x01u, "V30 CLR1");
        cpu8086_step(&c);
        CHECK((c.flags & CPU8086_ZF) != 0u, "V30 TEST1 bit=0 -> ZF=1");

        // ADD4S / SUB4S / ROL4 / ROR4
        setup_cpu(&c, CPU8086_MODEL_V30, use_pages);
        // 4 桁 BCD: ES:[0] = 1234 (34h, 12h), DS:[0] = 5678 (78h, 56h) -> 和 = 6912 (12h, 69h)
        g_bus.ram[cpu8086_phys(0x0300, 0)] = 0x34u;
        g_bus.ram[cpu8086_phys(0x0300, 1)] = 0x12u;
        g_bus.ram[cpu8086_phys(0x0200, 0)] = 0x78u;
        g_bus.ram[cpu8086_phys(0x0200, 1)] = 0x56u;
        const uint8_t bcd_code[] = {
            0xB1, 0x04,       // MOV CL, 4
            0x0F, 0x20,       // ADD4S -> ES:[0..1] = 12h, 69h
            0x0F, 0x22,       // SUB4S -> ES:[0..1] = 34h, 12h (元に戻る)
            0xB0, 0x0Au,      // MOV AL, 0Ah
            0xB3, 0xBCu,      // MOV BL, 0BCh
            0x0F, 0x28, 0xC3, // ROL4 BL -> BL=CAh, AL=0Bh
            0x0F, 0x2A, 0xC3  // ROR4 BL -> BL=BCh, AL=0Ah
        };
        load_code(&c, bcd_code, sizeof(bcd_code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK((g_bus.ram[cpu8086_phys(0x0300, 0)] == 0x12u) &&
                  (g_bus.ram[cpu8086_phys(0x0300, 1)] == 0x69u) &&
                  ((c.flags & CPU8086_CF) == 0u),
              "V30 ADD4S 1234+5678=6912");
        cpu8086_step(&c);
        CHECK((g_bus.ram[cpu8086_phys(0x0300, 0)] == 0x34u) &&
                  (g_bus.ram[cpu8086_phys(0x0300, 1)] == 0x12u),
              "V30 SUB4S 6912-5678=1234");
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK(((c.regs[CPU8086_BX] & 0xFFu) == 0xCAu) &&
                  ((c.regs[CPU8086_AX] & 0xFFu) == 0x0Bu),
              "V30 ROL4");
        cpu8086_step(&c);
        CHECK(((c.regs[CPU8086_BX] & 0xFFu) == 0xBCu) &&
                  ((c.regs[CPU8086_AX] & 0xFFu) == 0x0Au),
              "V30 ROR4");

        // INS / EXT ビットフィールド
        setup_cpu(&c, CPU8086_MODEL_V30, use_pages);
        const uint8_t bf_code[] = {
            0xB8, 0x15, 0x00,       // MOV AX, 0x15 (5 bits: 10101b)
            0xB1, 0x03,             // MOV CL, 3 (bit offset 3)
            0x0F, 0x39, 0xC1, 0x04, // INS CL, 4 (len = 4+1 = 5 bits -> ES:[0] bits 3..7 = 10101 -> 0xA8)
            0xB8, 0x00, 0x00,       // MOV AX, 0
            0xB1, 0x03,             // MOV CL, 3
            0x0F, 0x3B, 0xC1, 0x04  // EXT CL, 4 (from DS:[0] -> 事前にコピー)
        };
        load_code(&c, bf_code, sizeof(bf_code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK((g_bus.ram[cpu8086_phys(0x0300, 0)] == 0xA8u) &&
                  ((c.regs[CPU8086_CX] & 0xFFu) == 8u),
              "V30 INS bitfield");
        g_bus.ram[cpu8086_phys(0x0200, 0)] = g_bus.ram[cpu8086_phys(0x0300, 0)];
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK(c.regs[CPU8086_AX] == 0x0015u, "V30 EXT bitfield");

        // V30 REPC (0x65) + SCASB（CF=1 の間、つまり AL < ES:[DI] の間続ける）
        setup_cpu(&c, CPU8086_MODEL_V30, use_pages);
        g_bus.ram[cpu8086_phys(0x0300, 0)] = 10u;
        g_bus.ram[cpu8086_phys(0x0300, 1)] = 20u;
        g_bus.ram[cpu8086_phys(0x0300, 2)] = 3u; // AL(5) >= 3 -> CF=0 で停止
        g_bus.ram[cpu8086_phys(0x0300, 3)] = 30u;
        const uint8_t repc_code[] = {
            0xB0, 0x05,       // MOV AL, 5
            0xB9, 0x04, 0x00, // MOV CX, 4
            0x65, 0xAE        // REPC SCASB
        };
        load_code(&c, repc_code, sizeof(repc_code));
        cpu8086_step(&c);
        cpu8086_step(&c);
        cpu8086_step(&c);
        CHECK((c.regs[CPU8086_DI] == 3u) && (c.regs[CPU8086_CX] == 1u),
              "V30 REPC SCASB");
    }

    // 7. NEC V30 8080 エミュレーションモード（BRKEM -> 8080 命令 -> CALLN -> IRET -> RETEM）
    {
        setup_cpu(&c, CPU8086_MODEL_V30, use_pages);
        // ベクタ 0x80: 8080 モードコード (0x0500:0x0000)
        // ベクタ 0x81: CALLN 先のネイティブコード (0x0600:0x0000)
        set_ivt(0x80, 0x0500u, 0x0000u);
        set_ivt(0x81, 0x0600u, 0x0000u);

        // ネイティブ側: BRKEM 80h; NOP
        const uint8_t nat_code[] = {0x0F, 0xFF, 0x80, 0x90};
        load_code(&c, nat_code, sizeof(nat_code));

        // 8080 側 (CS=0x0500, DS=0x0200):
        // MVI A, 10h; MVI B, 25h; ADD B (A=35h); CALLN 81h (ネイティブが AL+=1 -> 36h); RETEM
        const uint8_t i80_code[] = {
            0x3E, 0x10,       // MVI A, 10h
            0x06, 0x25,       // MVI B, 25h
            0x80,             // ADD B -> A = 35h
            0xED, 0xED, 0x81, // CALLN 81h
            0xED, 0xFD        // RETEM
        };
        memcpy(&g_bus.ram[cpu8086_phys(0x0500, 0x0000)], i80_code, sizeof(i80_code));

        // CALLN 先のネイティブコード: INC AL; IRET
        const uint8_t calln_code[] = {0xFE, 0xC0, 0xCF};
        memcpy(&g_bus.ram[cpu8086_phys(0x0600, 0x0000)], calln_code, sizeof(calln_code));

        cpu8086_step(&c); // BRKEM 80h
        CHECK(((c.flags & CPU8086_MD) == 0u) && (c.sregs[CPU8086_CS] == 0x0500u),
              "V30 BRKEM enters 8080 mode (MD=0)");
        cpu8086_step(&c); // MVI A, 10h
        cpu8086_step(&c); // MVI B, 25h
        cpu8086_step(&c); // ADD B
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x35u, "V30 8080 MVI/ADD");
        cpu8086_step(&c); // CALLN 81h
        CHECK(((c.flags & CPU8086_MD) != 0u) && (c.sregs[CPU8086_CS] == 0x0600u),
              "V30 CALLN switches to native (MD=1)");
        cpu8086_step(&c); // INC AL -> 36h
        cpu8086_step(&c); // IRET -> 8080 モードに戻る (MD=0)
        CHECK(((c.flags & CPU8086_MD) == 0u) && (c.sregs[CPU8086_CS] == 0x0500u) &&
                  ((c.regs[CPU8086_AX] & 0xFFu) == 0x36u),
              "V30 IRET returns to 8080 mode (MD=0)");
        cpu8086_step(&c); // RETEM -> ネイティブモードへ復帰 (MD=1, CS=0x0100, IP=3)
        CHECK(((c.flags & CPU8086_MD) != 0u) && (c.sregs[CPU8086_CS] == 0x0100u) &&
                  (c.ip == 3u) && ((c.regs[CPU8086_AX] & 0xFFu) == 0x36u),
              "V30 RETEM returns to native mode (MD=1)");
    }

    // 8. Intel 80286（リセット・PUSH SP・LGDT/SGDT・LMSW・プロテクトモード 24bit・ARPL/LAR/LSL/VERR/VERW/LLDT/LTR・IDT・LOADALL・A20）
    {
        setup_cpu(&c, CPU8086_MODEL_80286, use_pages);
        cpu8086_reset(&c);
        CHECK((c.sregs[CPU8086_CS] == 0xF000u) && (c.seg_base[CPU8086_CS] == 0xFF0000u) &&
                  (c.ip == 0xFFF0u) && (c.msw == 0xFFF0u) && (c.flags == 0x0002u),
              "80286 reset state");

        // 80286 PUSH SP（デクリメント前の SP を積む）+ SMSW / LMSW / CLTS / LGDT / SGDT
        setup_cpu(&c, CPU8086_MODEL_80286, use_pages);
        // DS:0000 に GDTR (limit=0x003F, base=0x005000)
        g_bus.ram[0x02000] = 0x3Fu;
        g_bus.ram[0x02001] = 0x00u;
        g_bus.ram[0x02002] = 0x00u;
        g_bus.ram[0x02003] = 0x50u;
        g_bus.ram[0x02004] = 0x00u;
        // DS:0010 に IDTR (limit=0x01FF, base=0x006000)
        g_bus.ram[0x02010] = 0xFFu;
        g_bus.ram[0x02011] = 0x01u;
        g_bus.ram[0x02012] = 0x00u;
        g_bus.ram[0x02013] = 0x60u;
        g_bus.ram[0x02014] = 0x00u;

        // GDT at 0x005000:
        //  0x08: Data seg, base=0x120000 (1MB超!), limit=0x0FFF, access=0x92 (P=1,DPL=0,Data,RW)
        uint32_t gdt = 0x005000u;
        g_bus.ram[gdt + 0x08 + 0] = 0xFFu;
        g_bus.ram[gdt + 0x08 + 1] = 0x0Fu;
        g_bus.ram[gdt + 0x08 + 2] = 0x00u;
        g_bus.ram[gdt + 0x08 + 3] = 0x00u;
        g_bus.ram[gdt + 0x08 + 4] = 0x12u;
        g_bus.ram[gdt + 0x08 + 5] = 0x92u;
        //  0x10: Code seg, base=0x001000, limit=0xFFFF, access=0x9A (P=1,DPL=0,Code,RX)
        g_bus.ram[gdt + 0x10 + 0] = 0xFFu;
        g_bus.ram[gdt + 0x10 + 1] = 0xFFu;
        g_bus.ram[gdt + 0x10 + 2] = 0x00u;
        g_bus.ram[gdt + 0x10 + 3] = 0x10u;
        g_bus.ram[gdt + 0x10 + 4] = 0x00u;
        g_bus.ram[gdt + 0x10 + 5] = 0x9Au;
        //  0x18: Stack seg, base=0x004000, limit=0xFFFF, access=0x92
        g_bus.ram[gdt + 0x18 + 0] = 0xFFu;
        g_bus.ram[gdt + 0x18 + 1] = 0xFFu;
        g_bus.ram[gdt + 0x18 + 2] = 0x00u;
        g_bus.ram[gdt + 0x18 + 3] = 0x40u;
        g_bus.ram[gdt + 0x18 + 4] = 0x00u;
        g_bus.ram[gdt + 0x18 + 5] = 0x92u;
        //  0x20: LDT desc, base=0x007000, limit=0x001F, access=0x82
        g_bus.ram[gdt + 0x20 + 0] = 0x1Fu;
        g_bus.ram[gdt + 0x20 + 1] = 0x00u;
        g_bus.ram[gdt + 0x20 + 2] = 0x00u;
        g_bus.ram[gdt + 0x20 + 3] = 0x70u;
        g_bus.ram[gdt + 0x20 + 4] = 0x00u;
        g_bus.ram[gdt + 0x20 + 5] = 0x82u;
        //  0x28: TSS desc, base=0x008000, limit=0x002B, access=0x81 (Available 286 TSS)
        g_bus.ram[gdt + 0x28 + 0] = 0x2Bu;
        g_bus.ram[gdt + 0x28 + 1] = 0x00u;
        g_bus.ram[gdt + 0x28 + 2] = 0x00u;
        g_bus.ram[gdt + 0x28 + 3] = 0x80u;
        g_bus.ram[gdt + 0x28 + 4] = 0x00u;
        g_bus.ram[gdt + 0x28 + 5] = 0x81u;

        // IDT at 0x006000: vec 0x20 -> 286 Interrupt Gate (0x86) to 0x0010:0x0080
        uint32_t idt20 = 0x006000u + (0x20u * 8u);
        g_bus.ram[idt20 + 0] = 0x80u;
        g_bus.ram[idt20 + 1] = 0x00u;
        g_bus.ram[idt20 + 2] = 0x10u;
        g_bus.ram[idt20 + 3] = 0x00u;
        g_bus.ram[idt20 + 5] = 0x86u;
        // ISR at 0x001080: INC BX; IRET
        g_bus.ram[0x001080] = 0x43u; // INC BX
        g_bus.ram[0x001081] = 0xCFu; // IRET

        const uint8_t code286[] = {
            0x54,                   // PUSH SP (286: pushes 0x0100!)
            0x5B,                   // POP BX -> 0x0100
            0x0F, 0x01, 0x16, 0x00, 0x00, // LGDT [0000h]
            0x0F, 0x01, 0x1E, 0x10, 0x00, // LIDT [0010h]
            0xB8, 0x09, 0x00,       // MOV AX, 0009h (PE=1, TS=1)
            0x0F, 0x01, 0xF0,       // LMSW AX
            0x0F, 0x06,             // CLTS (TS=0)
            0xB8, 0x00, 0x00,       // MOV AX, 0
            0x0F, 0x01, 0xF0,       // LMSW AX (PE は 1->0 に戻せない!)
            0xEA, 0x20, 0x00, 0x10, 0x00 // JMP FAR 0010h:0020h
        };
        load_code(&c, code286, sizeof(code286));

        // プロテクトモード側コード (0x001020):
        const uint8_t pm_code[] = {
            0xB8, 0x18, 0x00,       // MOV AX, 0018h
            0x8E, 0xD0,             // MOV SS, AX
            0xB8, 0x08, 0x00,       // MOV AX, 0008h (base=0x120000)
            0x8E, 0xD8,             // MOV DS, AX
            0xC7, 0x06, 0x04, 0x00, 0xAD, 0xDE, // MOV word [0004h], DEADh -> phys 0x120004!
            0x0F, 0x02, 0xC8,       // LAR CX, AX -> 0x9200, ZF=1
            0x0F, 0x03, 0xD0,       // LSL DX, AX -> 0x0FFF, ZF=1
            0x0F, 0x00, 0xE0,       // VERR AX -> ZF=1
            0x0F, 0x00, 0xE8,       // VERW AX -> ZF=1
            0xB8, 0x20, 0x00,       // MOV AX, 0020h (LDT)
            0x0F, 0x00, 0xD0,       // LLDT AX
            0xB8, 0x28, 0x00,       // MOV AX, 0028h (TSS)
            0x0F, 0x00, 0xD8,       // LTR AX
            0xB8, 0x09, 0x00,       // MOV AX, 0009h (RPL=1)
            0xBE, 0x0B, 0x00,       // MOV SI, 000Bh (RPL=3)
            0x63, 0xF0,             // ARPL AX, SI -> AX=000Bh, ZF=1
            0xCD, 0x20              // INT 20h -> 0x001080 (INC BX; IRET)
        };
        memcpy(&g_bus.ram[0x001020], pm_code, sizeof(pm_code));

        for (int i = 0; i < 10; i++) {
            cpu8086_step(&c);
        }
        CHECK(c.regs[CPU8086_BX] == 0x0100u, "80286 PUSH SP pushes pre-dec SP");
        CHECK(((c.msw & CPU80286_MSW_PE) != 0u) && ((c.msw & CPU80286_MSW_TS) == 0u),
              "80286 LMSW PE sticky & CLTS");
        CHECK((c.sregs[CPU8086_CS] == 0x0010u) && (c.ip == 0x0020u),
              "80286 JMP far into PM");
        for (int i = 0; i < 19; i++) {
            cpu8086_step(&c);
        }
        CHECK((g_bus.ram[0x120004] == 0xADu) && (g_bus.ram[0x120005] == 0xDEu),
              "80286 PM 24-bit >1MB write (0x120004)");
        CHECK((c.regs[CPU8086_CX] == 0x9200u) && (c.regs[CPU8086_DX] == 0x0FFFu),
              "80286 LAR & LSL");
        CHECK((c.ldtr == 0x0020u) && (c.tr == 0x0028u) &&
                  ((g_bus.ram[gdt + 0x28 + 5] & 0x02u) != 0u),
              "80286 LLDT & LTR (busy bit)");
        CHECK((c.regs[CPU8086_AX] == 0x000Bu) && (c.regs[CPU8086_BX] == 0x0101u),
              "80286 ARPL & PM INT 20h + IRET");

        // 80286 LOADALL (0F 05) + A20 ゲート制御
        setup_cpu(&c, CPU8086_MODEL_80286, use_pages);
        // 物理 0x0800 の LOADALL テーブルを設定（DS base = 0x200000, CS base = 0x001000, IP = 0x0010）
        g_bus.ram[0x081A] = 0x10u; // IP = 0x0010
        g_bus.ram[0x083C + 1] = 0x10u; // CS base = 0x001000
        g_bus.ram[0x0848 + 2] = 0x20u; // DS base = 0x200000
        g_bus.ram[0x200000] = 0x5Au;
        const uint8_t la_code[] = {0x0F, 0x05}; // LOADALL
        load_code(&c, la_code, sizeof(la_code));
        g_bus.ram[0x001010] = 0xA0u; // MOV AL, [0000h] -> reads 0x200000!
        g_bus.ram[0x001011] = 0x00u;
        g_bus.ram[0x001012] = 0x00u;
        cpu8086_step(&c); // LOADALL
        cpu8086_step(&c); // MOV AL, [0000h]
        CHECK((c.regs[CPU8086_AX] & 0xFFu) == 0x5Au, "80286 LOADALL 24-bit base");

        // A20 OFF で 0x100000 が 0x000000 にラップする
        g_bus.ram[0x000000] = 0x77u;
        g_bus.ram[0x100000] = 0x88u;
        cpu80286_set_a20(&c, false);
        CHECK(cpu8086_rd(&c, 0x100000u) == 0x77u, "80286 A20 disabled wraps");
        cpu80286_set_a20(&c, true);
        CHECK(cpu8086_rd(&c, 0x100000u) == 0x88u, "80286 A20 enabled accesses >1MB");
    }
}

int main(void) {
    run_suite(true);  // 4KB ページ表あり
    run_suite(false); // コールバックのみ
    printf("cpu8086 unit tests: %d pass, %d fail\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
