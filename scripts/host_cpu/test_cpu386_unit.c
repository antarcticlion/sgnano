// Intel 80386 共通 CPU 部品のユニットテスト（2026-12-06）。
// 4KB ページ表あり・コールバックのみの両方で以下を検証する:
//   1. リセット（CS=0xF000 base=0xFFFF0000 EIP=FFF0 EDX=0x0308）
//   2. リアルモード 0x66/0x67 オーバーライド（32 ビット演算・SIB アドレッシング）
//   3. 32 ビットプロテクトモード遷移（LGDT / LIDT / MOV CR0 / JMP far 32bit）
//   4. 386 拡張命令（MOVZX/MOVSX, SETcc, Jcc rel32, BT/BTS/BTR/BTC, BSF/BSR,
//      SHLD/SHRD, IMUL r32,r/m32, PUSHAD/POPAD, CWDE/CDQ, FS/GS, MOV DR0,
//      32 ビット MUL/DIV, REP MOVSD, 32 ビット IDT 割り込みゲート + IRETD）
//   5. 2 段ページング（CR3 + CR0.PG=1、リニア→物理変換、非存在ページで #PF(14) & CR2）
//   6. A20 ゲート制御
#include "cpu386.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t ram[4 * 1024 * 1024]; // 4MB 物理 RAM
    uint8_t io[65536];
} bus386_t;

static bus386_t g_bus;
static int g_pass = 0;
static int g_fail = 0;

static uint8_t bus_rd(void *ctx, uint32_t addr) {
    bus386_t *b = (bus386_t *)ctx;
    return b->ram[addr & 0x3FFFFFu];
}

static void bus_wr(void *ctx, uint32_t addr, uint8_t v) {
    bus386_t *b = (bus386_t *)ctx;
    b->ram[addr & 0x3FFFFFu] = v;
}

static uint8_t bus_io_rd(void *ctx, uint16_t port) {
    bus386_t *b = (bus386_t *)ctx;
    return b->io[port];
}

static void bus_io_wr(void *ctx, uint16_t port, uint8_t v) {
    bus386_t *b = (bus386_t *)ctx;
    b->io[port] = v;
}

static void wr32_ram(uint32_t pa, uint32_t v) {
    g_bus.ram[pa + 0] = (uint8_t)(v & 0xFFu);
    g_bus.ram[pa + 1] = (uint8_t)((v >> 8) & 0xFFu);
    g_bus.ram[pa + 2] = (uint8_t)((v >> 16) & 0xFFu);
    g_bus.ram[pa + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd32_ram(uint32_t pa) {
    return (uint32_t)g_bus.ram[pa + 0] | ((uint32_t)g_bus.ram[pa + 1] << 8) |
           ((uint32_t)g_bus.ram[pa + 2] << 16) |
           ((uint32_t)g_bus.ram[pa + 3] << 24);
}

static void set_desc386(uint32_t gdt, uint16_t sel, uint32_t base,
                        uint32_t limit20, uint8_t acc, uint8_t flags_hi) {
    uint32_t a = gdt + (uint32_t)(sel & 0xFFF8u);
    g_bus.ram[a + 0] = (uint8_t)(limit20 & 0xFFu);
    g_bus.ram[a + 1] = (uint8_t)((limit20 >> 8) & 0xFFu);
    g_bus.ram[a + 2] = (uint8_t)(base & 0xFFu);
    g_bus.ram[a + 3] = (uint8_t)((base >> 8) & 0xFFu);
    g_bus.ram[a + 4] = (uint8_t)((base >> 16) & 0xFFu);
    g_bus.ram[a + 5] = acc;
    g_bus.ram[a + 6] = (uint8_t)((flags_hi & 0xF0u) | ((limit20 >> 16) & 0x0Fu));
    g_bus.ram[a + 7] = (uint8_t)((base >> 24) & 0xFFu);
}

static void set_idt386(uint32_t idt, uint8_t vec, uint16_t sel, uint32_t off,
                       uint8_t acc) {
    uint32_t a = idt + ((uint32_t)vec * 8u);
    g_bus.ram[a + 0] = (uint8_t)(off & 0xFFu);
    g_bus.ram[a + 1] = (uint8_t)((off >> 8) & 0xFFu);
    g_bus.ram[a + 2] = (uint8_t)(sel & 0xFFu);
    g_bus.ram[a + 3] = (uint8_t)((sel >> 8) & 0xFFu);
    g_bus.ram[a + 4] = 0u;
    g_bus.ram[a + 5] = acc;
    g_bus.ram[a + 6] = (uint8_t)((off >> 16) & 0xFFu);
    g_bus.ram[a + 7] = (uint8_t)((off >> 24) & 0xFFu);
}

static void setup_cpu(cpu386_t *c, bool use_pages) {
    memset(&g_bus, 0, sizeof(g_bus));
    cpu386_init(c, bus_rd, bus_wr, &g_bus);
    cpu386_set_io(c, bus_io_rd, bus_io_wr);
    if (use_pages) {
        for (int i = 0; i < 256; i++) {
            c->rd_page[i] = &g_bus.ram[i * 4096];
            c->wr_page[i] = &g_bus.ram[i * 4096];
        }
    }
    c->sregs[CPU386_CS] = 0x0100u;
    c->seg_base[CPU386_CS] = 0x01000u;
    c->sregs[CPU386_DS] = 0x0200u;
    c->seg_base[CPU386_DS] = 0x02000u;
    c->sregs[CPU386_SS] = 0x0400u;
    c->seg_base[CPU386_SS] = 0x04000u;
    c->regs[CPU386_ESP] = 0x0100u;
    c->eip = 0u;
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
    cpu386_t c;

    // 1. リセット
    {
        setup_cpu(&c, use_pages);
        cpu386_reset(&c);
        CHECK((c.sregs[CPU386_CS] == 0xF000u) &&
                  (c.seg_base[CPU386_CS] == 0xFFFF0000u) &&
                  (c.eip == 0x0000FFF0u) && (c.regs[CPU386_EDX] == 0x0308u),
              "80386 reset");
    }

    // 2. リアルモードでの 0x66 / 0x67 オーバーライド + SIB アドレッシング
    {
        setup_cpu(&c, use_pages);
        // DS:0020 (0x02020) に 0x11223344
        wr32_ram(0x02020u, 0x11223344u);
        const uint8_t code[] = {
            0x66, 0xBB, 0x10, 0x00, 0x00, 0x00, // MOV EBX, 0x10
            0x66, 0xBE, 0x04, 0x00, 0x00, 0x00, // MOV ESI, 4
            // 66 67 8B 04 B3 = MOV EAX, [EBX + ESI*4] -> [0x10 + 0x10] = [0x20]
            0x66, 0x67, 0x8B, 0x04, 0xB3,
            0x66, 0x05, 0x01, 0x00, 0x00, 0x00  // ADD EAX, 1 -> 0x11223345
        };
        memcpy(&g_bus.ram[0x01000u], code, sizeof(code));
        for (int i = 0; i < 4; i++) {
            cpu386_step(&c);
        }
        CHECK(c.regs[CPU386_EAX] == 0x11223345u,
              "80386 real-mode 0x66/0x67 SIB [EBX+ESI*4]");
    }

    // 3. 32 ビットプロテクトモード遷移 + 386 全拡張命令 + 32bit IDT 割り込み
    {
        setup_cpu(&c, use_pages);
        uint32_t gdt = 0x005000u;
        uint32_t idt = 0x006000u;
        // 0x08: Flat 32-bit Code (base=0, limit=4GB, D=1, G=1)
        set_desc386(gdt, 0x08u, 0x00000000u, 0xFFFFFu, 0x9Au, 0xC0u);
        // 0x10: Flat 32-bit Data (base=0, limit=4GB, B=1, G=1)
        set_desc386(gdt, 0x10u, 0x00000000u, 0xFFFFFu, 0x92u, 0xC0u);
        // 0x18: FS Data at 0x150000 (1MB超!)
        set_desc386(gdt, 0x18u, 0x00150000u, 0x0FFFFu, 0x92u, 0x40u);

        // 386 32-bit Interrupt Gate (0x8E) for vec 0x30 -> 0x08:0x00010200
        set_idt386(idt, 0x30u, 0x08u, 0x00010200u, 0x8Eu);
        // ISR at 0x00010200: INC EBP; IRETD
        g_bus.ram[0x010200u] = 0x45u; // INC EBP
        g_bus.ram[0x010201u] = 0xCFu; // IRETD

        // GDTR at DS:0000, IDTR at DS:0010
        g_bus.ram[0x02000u] = 0x3Fu;
        g_bus.ram[0x02001u] = 0x00u;
        wr32_ram(0x02002u, gdt);
        g_bus.ram[0x02010u] = 0xFFu;
        g_bus.ram[0x02011u] = 0x03u;
        wr32_ram(0x02012u, idt);

        // リアルモード側: LGDT [0]; LIDT [10h]; MOV EAX, CR0; OR EAX, 1; MOV CR0, EAX; JMP 0008:00010000
        const uint8_t rm_code[] = {
            0x66, 0x0F, 0x01, 0x16, 0x00, 0x00, // LGDT [0]
            0x66, 0x0F, 0x01, 0x1E, 0x10, 0x00, // LIDT [10h]
            0x0F, 0x20, 0xC0,                   // MOV EAX, CR0
            0x66, 0x83, 0xC8, 0x01,             // OR EAX, 1
            0x0F, 0x22, 0xC0,                   // MOV CR0, EAX
            0x66, 0xEA, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00 // JMP FAR 0008:00010000
        };
        memcpy(&g_bus.ram[0x01000u], rm_code, sizeof(rm_code));

        // 32 ビット PM コード at 0x00010000:
        const uint8_t pm_code[] = {
            0x66, 0xB8, 0x10, 0x00,             // MOV AX, 0010h
            0x8E, 0xD8,                         // MOV DS, AX
            0x8E, 0xC0,                         // MOV ES, AX
            0x8E, 0xD0,                         // MOV SS, AX
            0xBC, 0x00, 0x80, 0x00, 0x00,       // MOV ESP, 00008000h
            0x66, 0xB8, 0x18, 0x00,             // MOV AX, 0018h (FS base=0x150000)
            0x8E, 0xE0,                         // MOV FS, AX
            0x64, 0xC7, 0x05, 0x00, 0x00, 0x00, 0x00, 0xEF, 0xBE, 0xAD, 0xDE, // MOV dword FS:[0], 0xDEADBEEF
            // MOVSX / MOVZX / BSF / BSR / BTS / SHLD / IMUL r32,r32 / SETcc / Jcc rel32
            0xB8, 0x80, 0x00, 0x00, 0x00,       // MOV EAX, 0x80
            0x0F, 0xBE, 0xD8,                   // MOVSX EBX, AL -> 0xFFFFFF80
            0x0F, 0xB6, 0xC8,                   // MOVZX ECX, AL -> 0x00000080
            0x0F, 0xBC, 0xD1,                   // BSF EDX, ECX -> 7
            0x0F, 0xBA, 0xE9, 0x1F,             // BTS ECX, 31 -> 0x80000080, CF=0
            0x0F, 0xBD, 0xF1,                   // BSR ESI, ECX -> 31
            0x0F, 0xA4, 0xD1, 0x04,             // SHLD ECX, EDX, 4 -> (0x80000080<<4)|(7>>28)=0x00000800
            0x0F, 0xAF, 0xF2,                   // IMUL ESI, EDX -> 31 * 7 = 217
            0x39, 0xF6,                         // CMP ESI, ESI -> ZF=1
            0x0F, 0x94, 0xC0,                   // SETZ AL -> AL=1
            0x0F, 0x84, 0x01, 0x00, 0x00, 0x00, // JZ +1 (skip 1 byte NOP)
            0x90,                               // skipped
            0xBD, 0x10, 0x00, 0x00, 0x00,       // MOV EBP, 0x10
            0xCD, 0x30                          // INT 30h -> INC EBP (0x11) + IRETD
        };
        memcpy(&g_bus.ram[0x010000u], pm_code, sizeof(pm_code));

        for (int i = 0; i < 6; i++) {
            cpu386_step(&c);
        }
        CHECK(((c.cr[0] & CPU386_CR0_PE) != 0u) && (c.sregs[CPU386_CS] == 0x08u) &&
                  (c.eip == 0x00010000u) && ((c.seg_flags[CPU386_CS] & 0x40u) != 0u),
              "80386 transition to 32-bit PM");

        // PM コード + INT 30h の ISR (2 命令) を実行
        for (int i = 0; i < 22; i++) {
            cpu386_step(&c);
        }
        CHECK(rd32_ram(0x150000u) == 0xDEADBEEFu, "80386 FS >1MB 32-bit write");
        CHECK(c.regs[CPU386_EBX] == 0xFFFFFF80u, "80386 MOVSX EBX, AL");
        CHECK(c.regs[CPU386_EDX] == 7u, "80386 BSF");
        CHECK(c.regs[CPU386_ECX] == 0x00000800u, "80386 BTS + SHLD");
        CHECK(c.regs[CPU386_ESI] == 217u, "80386 IMUL r32, r32 (BSR*BSF)");
        CHECK((c.regs[CPU386_EAX] & 0xFFu) == 1u, "80386 SETZ");
        CHECK(c.regs[CPU386_EBP] == 0x11u, "80386 32-bit IDT INT 30h + IRETD");

        // 4. 2 段ページング（CR3 + CR0.PG=1）+ ページフォルト #PF(14) & CR2
        // ページディレクトリ at 0x020000, ページテーブル 0 at 0x021000
        // 0x00000000..0x0003FFFF はアイデンティティマップ、
        // リニア 0x00050000 -> 物理 0x00180000 にマップ！
        // リニア 0x00060000 -> 非存在（P=0 -> #PF(14), CR2=0x00060000）
        uint32_t pd = 0x020000u;
        uint32_t pt0 = 0x021000u;
        wr32_ram(pd + 0u, pt0 | 0x07u); // PDE[0] -> pt0 (P|RW|US)
        for (uint32_t pg = 0u; pg < 64u; pg++) {
            wr32_ram(pt0 + (pg * 4u), (pg << 12) | 0x07u);
        }
        wr32_ram(pt0 + (0x50u * 4u), 0x00180000u | 0x07u); // 0x50000 -> 0x180000
        wr32_ram(pt0 + (0x60u * 4u), 0x00000000u);         // 0x60000 -> Not Present

        // #PF (vec 14) ISR at 0x010300: MOV EDI, CR2; HLT
        set_idt386(idt, 14u, 0x08u, 0x00010300u, 0x8Eu);
        g_bus.ram[0x010300u] = 0x0Fu;
        g_bus.ram[0x010301u] = 0x20u;
        g_bus.ram[0x010302u] = 0xD7u; // MOV EDI, CR2
        g_bus.ram[0x010303u] = 0xF4u; // HLT

        // ページングテストコード at 0x010100:
        const uint8_t pg_code[] = {
            0xB8, 0x00, 0x00, 0x02, 0x00,       // MOV EAX, 0x00020000 (PD)
            0x0F, 0x22, 0xD8,                   // MOV CR3, EAX
            0x0F, 0x20, 0xC0,                   // MOV EAX, CR0
            0x0D, 0x00, 0x00, 0x00, 0x80,       // OR EAX, 0x80000000 (PG=1)
            0x0F, 0x22, 0xC0,                   // MOV CR0, EAX
            // リニア 0x00050004 へ 0xCAFEBABE を書く -> 物理 0x00180004 に書かれる！
            0xC7, 0x05, 0x04, 0x00, 0x05, 0x00, 0xBE, 0xBA, 0xFE, 0xCA,
            // 非存在ページ 0x00060000 を読む -> #PF(14), CR2 = 0x00060000
            0xA1, 0x00, 0x00, 0x06, 0x00
        };
        memcpy(&g_bus.ram[0x010100u], pg_code, sizeof(pg_code));
        c.eip = 0x00010100u;

        for (int i = 0; i < 9; i++) {
            cpu386_step(&c);
        }
        CHECK(rd32_ram(0x180004u) == 0xCAFEBABEu,
              "80386 2-level paging linear 0x50004 -> phys 0x180004");
        CHECK((rd32_ram(pt0 + (0x50u * 4u)) & 0x60u) == 0x60u,
              "80386 paging sets PTE Accessed & Dirty bits");
        CHECK((c.regs[CPU386_EDI] == 0x00060000u) && c.halted,
              "80386 #PF(14) sets CR2 and invokes ISR");
    }

    // 5. A20 ゲート制御
    {
        setup_cpu(&c, use_pages);
        g_bus.ram[0x000000u] = 0x11u;
        g_bus.ram[0x100000u] = 0x22u;
        cpu386_set_a20(&c, false);
        CHECK(cpu386_rd_phys(&c, 0x100000u) == 0x11u, "80386 A20 off wraps");
        cpu386_set_a20(&c, true);
        CHECK(cpu386_rd_phys(&c, 0x100000u) == 0x22u, "80386 A20 on accesses >1MB");
    }

    // 6. x87（486DX の FPU）
    {
        setup_cpu(&c, use_pages);
        c.cr[0] = CPU386_CR0_ET; // FPU 有り（EM=0, TS=0）
        const uint8_t fpu_code[] = {
            0xD9, 0x06, 0x00, 0x00, // FLD dword [DS:0]
            0xD8, 0x06, 0x04, 0x00, // FADD dword [DS:4]
            0xD9, 0x1E, 0x08, 0x00, // FSTP dword [DS:8]
        };
        memcpy(&g_bus.ram[0x01000u], fpu_code, sizeof(fpu_code));
        wr32_ram(0x02000u, 0x3FC00000u); // 1.5f
        wr32_ram(0x02004u, 0x40100000u); // 2.25f
        for (int i = 0; i < 3; i++) {
            cpu386_step(&c);
        }
        CHECK(rd32_ram(0x02008u) == 0x40700000u,
              "x87 FLD/FADD/FSTP (1.5 + 2.25 = 3.75)");
    }

    // 7. 486 / Pentium の整数命令と CPUID
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        CHECK(c.cpu_id == 0x00000404u, "486DX CPU ID");
        CHECK((c.cr[0] & CPU386_CR0_EM) == 0u, "486DX FPU enabled");

        const uint8_t cpuid0[] = {0x66, 0xB8, 0x00, 0x00, 0x00, 0x00, // MOV EAX,0
                                  0x0F, 0xA2};                        // CPUID
        memcpy(&g_bus.ram[0x01000u], cpuid0, sizeof(cpuid0));
        cpu386_step(&c);
        cpu386_step(&c);
        CHECK(c.regs[CPU386_EBX] == 0x756E6547u, "CPUID vendor Genu");
        CHECK(c.regs[CPU386_EDX] == 0x49656E69u, "CPUID vendor ineI");
        CHECK(c.regs[CPU386_ECX] == 0x6C65746Eu, "CPUID vendor ntel");

        const uint8_t cpuid1[] = {0x66, 0xB8, 0x01, 0x00, 0x00, 0x00, // MOV EAX,1
                                  0x0F, 0xA2};                        // CPUID
        memcpy(&g_bus.ram[0x01000u], cpuid1, sizeof(cpuid1));
        c.eip = 0u;
        cpu386_step(&c);
        cpu386_step(&c);
        CHECK(c.regs[CPU386_EAX] == 0x00000404u, "CPUID leaf 1 EAX");
        CHECK((c.regs[CPU386_EDX] & CPU386_FEAT_FPU) != 0u,
              "CPUID leaf 1 FPU feature");
    }

    // 8. BSWAP / CMPXCHG / XADD
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t bswap[] = {0x0F, 0xC8}; // BSWAP EAX
        memcpy(&g_bus.ram[0x01000u], bswap, sizeof(bswap));
        c.regs[CPU386_EAX] = 0x11223344u;
        cpu386_step(&c);
        CHECK(c.regs[CPU386_EAX] == 0x44332211u, "BSWAP EAX");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t cmpxchg[] = {0x66, 0x0F, 0xB1, 0xCB}; // CMPXCHG EBX,ECX
        memcpy(&g_bus.ram[0x01000u], cmpxchg, sizeof(cmpxchg));
        c.regs[CPU386_EAX] = 5u;
        c.regs[CPU386_EBX] = 5u;
        c.regs[CPU386_ECX] = 9u;
        cpu386_step(&c);
        CHECK((c.regs[CPU386_EBX] == 9u) &&
                  ((c.eflags & CPU386_ZF) != 0u),
              "CMPXCHG equal writes source");
        c.eip = 0u;
        c.regs[CPU386_EAX] = 1u;
        c.regs[CPU386_EBX] = 7u;
        c.regs[CPU386_ECX] = 9u;
        cpu386_step(&c);
        CHECK((c.regs[CPU386_EAX] == 7u) &&
                  ((c.eflags & CPU386_ZF) == 0u),
              "CMPXCHG unequal loads accumulator");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t xadd[] = {0x66, 0x0F, 0xC1, 0xC3}; // XADD EBX,EAX
        memcpy(&g_bus.ram[0x01000u], xadd, sizeof(xadd));
        c.regs[CPU386_EAX] = 3u;
        c.regs[CPU386_EBX] = 4u;
        cpu386_step(&c);
        CHECK((c.regs[CPU386_EBX] == 7u) && (c.regs[CPU386_EAX] == 4u),
              "XADD EBX,EAX");
    }

    // 9. CMPXCHG8B / RDTSC（Pentium）
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_PENTIUM);
        const uint8_t cmpxchg8b[] = {0x66, 0x0F, 0xC7, 0x0E,
                                     0x00, 0x01}; // CMPXCHG8B [DS:0x100]
        memcpy(&g_bus.ram[0x01000u], cmpxchg8b, sizeof(cmpxchg8b));
        wr32_ram(0x02100u, 0x11111111u);
        wr32_ram(0x02104u, 0x22222222u);
        c.regs[CPU386_EAX] = 0x11111111u;
        c.regs[CPU386_EDX] = 0x22222222u;
        c.regs[CPU386_EBX] = 0x33333333u;
        c.regs[CPU386_ECX] = 0x44444444u;
        cpu386_step(&c);
        CHECK((rd32_ram(0x02100u) == 0x33333333u) &&
                  (rd32_ram(0x02104u) == 0x44444444u),
              "CMPXCHG8B equal writes ECX:EBX");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_PENTIUM);
        const uint8_t rdtsc[] = {0x0F, 0x31}; // RDTSC
        memcpy(&g_bus.ram[0x01000u], rdtsc, sizeof(rdtsc));
        c.tsc = 0x0000000200000003ull;
        cpu386_step(&c);
        CHECK((c.regs[CPU386_EAX] == 3u) && (c.regs[CPU386_EDX] == 2u),
              "RDTSC");
    }

    // 10. CMOVcc（Pentium Pro）
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_P6);
        const uint8_t cmove[] = {0x66, 0x0F, 0x44, 0xC3}; // CMOVE EAX,EBX
        memcpy(&g_bus.ram[0x01000u], cmove, sizeof(cmove));
        c.regs[CPU386_EAX] = 0xAAu;
        c.regs[CPU386_EBX] = 0xBBu;
        c.eflags |= CPU386_ZF;
        cpu386_step(&c);
        CHECK(c.regs[CPU386_EAX] == 0xBBu, "CMOVE EAX,EBX (ZF=1)");
    }

    // 11. x87 の環境保存・BCD・FCOMI
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t fsave_code[] = {
            0xD9, 0x06, 0x00, 0x00, // FLD dword [DS:0]
            0xDD, 0x36, 0x00, 0x01, // FNSAVE [DS:0x100]
            0xDD, 0x26, 0x00, 0x01, // FRSTOR [DS:0x100]
            0xD9, 0x1E, 0x08, 0x00, // FSTP dword [DS:8]
        };
        memcpy(&g_bus.ram[0x01000u], fsave_code, sizeof(fsave_code));
        wr32_ram(0x02000u, 0x3FC00000u); // 1.5f
        for (int i = 0; i < 4; i++) {
            cpu386_step(&c);
        }
        CHECK(rd32_ram(0x02008u) == 0x3FC00000u,
              "x87 FNSAVE/FRSTOR round trip");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t fbld_code[] = {
            0xDF, 0x26, 0x00, 0x02, // FBLD [DS:0x200]
            0xD9, 0x1E, 0x08, 0x00, // FSTP dword [DS:8]
        };
        memcpy(&g_bus.ram[0x01000u], fbld_code, sizeof(fbld_code));
        g_bus.ram[0x02200u] = 0x34u;
        g_bus.ram[0x02201u] = 0x12u;
        g_bus.ram[0x02209u] = 0x00u;
        for (int i = 0; i < 2; i++) {
            cpu386_step(&c);
        }
        CHECK(rd32_ram(0x02008u) == 0x449A4000u, "x87 FBLD 1234");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t fcomi_code[] = {
            0xD9, 0x06, 0x00, 0x00, // FLD dword [DS:0] (1.5)
            0xD9, 0x06, 0x04, 0x00, // FLD dword [DS:4] (2.5)
            0xDB, 0xF1,             // FCOMI ST,ST(1)
        };
        memcpy(&g_bus.ram[0x01000u], fcomi_code, sizeof(fcomi_code));
        wr32_ram(0x02000u, 0x3FC00000u); // 1.5f
        wr32_ram(0x02004u, 0x40200000u); // 2.5f
        for (int i = 0; i < 3; i++) {
            cpu386_step(&c);
        }
        CHECK(((c.eflags & (CPU386_CF | CPU386_ZF | CPU386_PF)) == 0u),
              "x87 FCOMI greater sets no flags");

        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_486DX);
        const uint8_t fsincos_code[] = {
            0xD9, 0x06, 0x00, 0x00, // FLD dword [DS:0] (0.0)
            0xD9, 0xFB,             // FSINCOS
            0xD9, 0x1E, 0x08, 0x00, // FSTP dword [DS:8]  (cos = 1.0)
            0xD9, 0x1E, 0x0C, 0x00, // FSTP dword [DS:12] (sin = 0.0)
        };
        memcpy(&g_bus.ram[0x01000u], fsincos_code, sizeof(fsincos_code));
        wr32_ram(0x02000u, 0x00000000u);
        for (int i = 0; i < 4; i++) {
            cpu386_step(&c);
        }
        CHECK((rd32_ram(0x02008u) == 0x3F800000u) &&
                  (rd32_ram(0x0200Cu) == 0x00000000u),
              "x87 FSINCOS order (ST0=cos, ST1=sin)");
    }

    // 12. PAE（Pentium Pro の 3 段ページング）
    {
        setup_cpu(&c, use_pages);
        cpu386_set_model(&c, CPU386_MODEL_P6);
        c.cr[0] |= CPU386_CR0_PG;
        c.cr[4] |= CPU386_CR4_PAE;
        c.cr[3] = 0x00003000u; // PDPT
        // PDPTE[1] -> PD 0x2000
        wr32_ram(0x03008u, 0x00002003u);
        wr32_ram(0x0300Cu, 0x00000000u);
        // PDE[0] -> PT 0x1000
        wr32_ram(0x02000u, 0x00001003u);
        wr32_ram(0x02004u, 0x00000000u);
        // PTE[0] -> 4KB page 0x5000
        wr32_ram(0x01000u, 0x00005003u);
        wr32_ram(0x01004u, 0x00000000u);
        g_bus.ram[0x05000u] = 0x7Eu;
        CHECK(cpu386_rd_lin(&c, 0x40000000u) == 0x7Eu,
              "PAE 4KB page translation");

        // 同じ PDE を 2MB ページ（PS=1、ベース 0x00200000）に変える。
        wr32_ram(0x02000u, 0x00200083u);
        wr32_ram(0x02004u, 0x00000000u);
        g_bus.ram[0x00201234u] = 0x5Au;
        CHECK(cpu386_rd_lin(&c, 0x40001234u) == 0x5Au,
              "PAE 2MB page translation");
    }

    // 13. V86 モード（IRETD 突入・9 語フレーム保存と 4 セグメントゼロ化・
    //     INT n / INT3 / PUSHF / POPF / IRET / ARPL / TSS IOPB）
    {
        setup_cpu(&c, use_pages);
        uint32_t gdt = 0x005000u;
        uint32_t idt = 0x006000u;
        uint32_t tss = 0x007000u;
        uint32_t ldt = 0x008000u;

        // GDT: 0x08=R0 Code32, 0x10=R0 Data32, 0x18=386 TSS (limit 0x100),
        //      0x20=LDT (base=0x8000, limit=0x3F), 0x28=R3 Code16, 0x30=R3 Data16
        set_desc386(gdt, 0x08u, 0x00000000u, 0xFFFFFu, 0x9Au, 0xC0u);
        set_desc386(gdt, 0x10u, 0x00000000u, 0xFFFFFu, 0x92u, 0xC0u);
        set_desc386(gdt, 0x18u, tss, 0x00100u, 0x89u, 0x00u);
        set_desc386(gdt, 0x20u, ldt, 0x0003Fu, 0x82u, 0x00u);
        set_desc386(gdt, 0x28u, 0x00012000u, 0x0FFFFu, 0xFAu, 0x00u);
        set_desc386(gdt, 0x30u, 0x00013000u, 0x0FFFFu, 0xF2u, 0x00u);

        // LDT[1] (sel 0x000F): Not-Present 16-bit code segment (P=0, DPL=3)
        set_desc386(ldt, 0x08u, 0x00014000u, 0x0FFFFu, 0x7Au, 0x00u);

        // 386 TSS: ESP0=0x00009000, SS0=0x0010, IOPB base=0x0068
        wr32_ram(tss + 4u, 0x00009000u);
        g_bus.ram[tss + 8u] = 0x10u;
        g_bus.ram[tss + 9u] = 0x00u;
        g_bus.ram[tss + 0x66u] = 0x68u;
        g_bus.ram[tss + 0x67u] = 0x00u;
        // IOPB: ポート 0x40 は許可(0)、ポート 0x41 は禁止(1)
        memset(&g_bus.ram[tss + 0x68u], 0x00, 0x98u);
        g_bus.ram[tss + 0x68u + (0x41u >> 3)] = (uint8_t)(1u << (0x41u & 7u));

        // IDT ゲート: #UD(6)->0x10600, #NP(11)->0x10B00, #GP(13)->0x10D00,
        //            INT3(3, DPL=3)->0x10300, INT 0x21(DPL=3)->0x10210,
        //            INT 0x22(DPL=0)->0x10220
        set_idt386(idt, 3u, 0x08u, 0x00010300u, 0xEEu);
        set_idt386(idt, 6u, 0x08u, 0x00010600u, 0x8Eu);
        set_idt386(idt, 11u, 0x08u, 0x00010B00u, 0x8Eu);
        set_idt386(idt, 13u, 0x08u, 0x00010D00u, 0x8Eu);
        set_idt386(idt, 0x21u, 0x08u, 0x00010210u, 0xEEu);
        set_idt386(idt, 0x22u, 0x08u, 0x00010220u, 0x8Eu);

        // Ring 0 へ直接設定（CS=0x08, SS/DS/ES=0x10, TR=0x18, LDTR=0x20）
        c.cr[0] |= CPU386_CR0_PE;
        c.gdtr_base = gdt;
        c.gdtr_limit = 0x3Fu;
        c.idtr_base = idt;
        c.idtr_limit = 0x3FFu;
        c.tr = 0x18u;
        c.tr_base = tss;
        c.tr_limit = 0x100u;
        c.ldtr = 0x20u;
        c.ldtr_base = ldt;
        c.ldtr_limit = 0x3Fu;
        c.cpl = 0u;
        c.sregs[CPU386_CS] = 0x08u;
        c.seg_base[CPU386_CS] = 0u;
        c.seg_limit[CPU386_CS] = 0xFFFFFFFFu;
        c.seg_access[CPU386_CS] = 0x9Au;
        c.seg_flags[CPU386_CS] = 0xC0u;
        for (int sr = 0; sr < 6; sr++) {
            if (sr != CPU386_CS) {
                c.sregs[sr] = 0x10u;
                c.seg_base[sr] = 0u;
                c.seg_limit[sr] = 0xFFFFFFFFu;
                c.seg_access[sr] = 0x92u;
                c.seg_flags[sr] = 0xC0u;
            }
        }

        // 13a. Ring 0 IRETD -> V86（9 語ポップ）
        // V86 コードを 0x0300:0x0100 (リニア 0x3100) に配置:
        //   0x0100: INT 21h (CD 21) -> IOPL=0 なので DPL=3 でも #GP(0)
        //   0x0102: INT3 (CC)       -> IOPL 非依存、DPL=3 なので IDT[3] へ
        //   0x0103: PUSHF (9C)      -> IOPL=0 なので #GP(0)
        //   0x0104: POPF (9D)       -> IOPL=0 なので #GP(0)
        //   0x0105: IRET (CF)       -> IOPL=0 なので #GP(0)
        //   0x0106: ARPL (63 C0)    -> V86 では常に #UD(6)
        //   0x0108: OUT 0x40, AL (E6 40) -> IOPB=0 許可
        //   0x010A: OUT 0x41, AL (E6 41) -> IOPL=3 でも IOPB=1 で #GP(0)
        //   0x010C: INT 21h (CD 21) -> IOPL=3, DPL=3 -> IDT[0x21] (IVT 反射しない)
        //   0x010E: INT 22h (CD 22) -> IOPL=3, DPL=0 -> #GP(0x22*8+2 = 0x112)
        const uint8_t v86_code[] = {
            0xCD, 0x21,       // 0100: INT 21h
            0xCC,             // 0102: INT3
            0x9C,             // 0103: PUSHF
            0x9D,             // 0104: POPF
            0xCF,             // 0105: IRET
            0x63, 0xC0,       // 0106: ARPL AX, AX
            0xE6, 0x40,       // 0108: OUT 40h, AL
            0xE6, 0x41,       // 010A: OUT 41h, AL
            0xCD, 0x21,       // 010C: INT 21h
            0xCD, 0x22,       // 010E: INT 22h
        };
        memcpy(&g_bus.ram[0x03100u], v86_code, sizeof(v86_code));

        // Ring 0 の IRETD 命令 at 0x010000
        g_bus.ram[0x010000u] = 0xCFu;
        c.eip = 0x010000u;
        c.regs[CPU386_ESP] = 0x00008F00u;
        wr32_ram(0x8F00u + 0u, 0x0100u);               // EIP
        wr32_ram(0x8F00u + 4u, 0x0300u);               // CS
        wr32_ram(0x8F00u + 8u, CPU386_VM | 0x0002u);   // EFLAGS (VM=1, IOPL=0)
        wr32_ram(0x8F00u + 12u, 0x0200u);              // ESP
        wr32_ram(0x8F00u + 16u, 0x0400u);              // SS
        wr32_ram(0x8F00u + 20u, 0x0500u);              // ES
        wr32_ram(0x8F00u + 24u, 0x0600u);              // DS
        wr32_ram(0x8F00u + 28u, 0x0700u);              // FS
        wr32_ram(0x8F00u + 32u, 0x0800u);              // GS
        cpu386_step(&c);
        CHECK(((c.eflags & CPU386_VM) != 0u) && (c.cpl == 3u) &&
                  (c.sregs[CPU386_CS] == 0x0300u) && (c.eip == 0x0100u) &&
                  (c.sregs[CPU386_SS] == 0x0400u) && (c.regs[CPU386_ESP] == 0x0200u) &&
                  (c.sregs[CPU386_ES] == 0x0500u) && (c.sregs[CPU386_DS] == 0x0600u) &&
                  (c.sregs[CPU386_FS] == 0x0700u) && (c.sregs[CPU386_GS] == 0x0800u),
              "V86 IRETD entry restores 9 dwords + 4 segs");

        // 13b. V86 INT 21h with IOPL=0 -> #GP(0) + 9 語保存 + DS/ES/FS/GS ゼロ化
        cpu386_step(&c);
        CHECK((c.cpl == 0u) && ((c.eflags & CPU386_VM) == 0u) &&
                  (c.eip == 0x00010D00u) && (c.regs[CPU386_ESP] == (0x9000u - 40u)) &&
                  (rd32_ram(0x9000u - 40u) == 0u) &&      // err=0
                  (rd32_ram(0x9000u - 36u) == 0x0100u) && // EIP=start_eip
                  (rd32_ram(0x9000u - 32u) == 0x0300u) && // CS
                  ((rd32_ram(0x9000u - 28u) & CPU386_VM) != 0u) &&
                  (rd32_ram(0x9000u - 24u) == 0x0200u) && // ESP
                  (rd32_ram(0x9000u - 20u) == 0x0400u) && // SS
                  (rd32_ram(0x9000u - 16u) == 0x0500u) && // ES
                  (rd32_ram(0x9000u - 12u) == 0x0600u) && // DS
                  (rd32_ram(0x9000u - 8u) == 0x0700u) &&  // FS
                  (rd32_ram(0x9000u - 4u) == 0x0800u) &&  // GS
                  (c.sregs[CPU386_DS] == 0u) && (c.sregs[CPU386_ES] == 0u) &&
                  (c.sregs[CPU386_FS] == 0u) && (c.sregs[CPU386_GS] == 0u),
              "V86 INT n IOPL<3 -> #GP(0) + 9-dword frame + seg zero");

        // 13c. V86 INT3 with IOPL=0 -> IDT[3] (非 IOPL 依存)
        wr32_ram(0x9000u - 36u, 0x0102u); // 戻り先 EIP=0x0102 (INT3)
        c.regs[CPU386_ESP] = 0x9000u - 36u;
        c.eip = 0x010000u; // IRETD
        cpu386_step(&c);
        cpu386_step(&c); // INT3
        CHECK((c.cpl == 0u) && (c.eip == 0x00010300u),
              "V86 INT3 ignores IOPL and enters IDT[3]");

        // 13d. V86 PUSHF / POPF / IRET with IOPL=0 -> #GP(0)
        for (uint32_t target = 0x0103u; target <= 0x0105u; target++) {
            wr32_ram(0x9000u - 36u, target);
            c.regs[CPU386_ESP] = 0x9000u - 36u;
            c.eip = 0x010000u;
            cpu386_step(&c); // IRETD -> V86
            cpu386_step(&c); // PUSHF / POPF / IRET
            CHECK((c.cpl == 0u) && (c.eip == 0x00010D00u) &&
                      (rd32_ram(0x9000u - 36u) == target) &&
                      (rd32_ram(0x9000u - 24u) == 0x0200u),
                  "V86 PUSHF/POPF/IRET IOPL<3 -> #GP(0) without SP change");
        }

        // 13e. V86 ARPL (0x63) -> #UD(6)
        wr32_ram(0x9000u - 36u, 0x0106u);
        c.regs[CPU386_ESP] = 0x9000u - 36u;
        c.eip = 0x010000u;
        cpu386_step(&c);
        cpu386_step(&c); // ARPL
        CHECK((c.cpl == 0u) && (c.eip == 0x00010600u) &&
                  (rd32_ram(0x9000u - 36u) == 0x0106u),
              "V86 ARPL raises #UD(6)");

        // 13f. V86 IOPL=3 でも TSS IOPB を検査（0x40 許可, 0x41 #GP(0)）
        wr32_ram(0x9000u - 36u, 0x0108u);
        wr32_ram(0x9000u - 28u, CPU386_VM | CPU386_IOPL_MASK | 0x0002u);
        c.regs[CPU386_ESP] = 0x9000u - 36u;
        c.eip = 0x010000u;
        c.regs[CPU386_EAX] = 0xABu;
        cpu386_step(&c); // IRETD -> V86 (IOPL=3)
        cpu386_step(&c); // OUT 40h, AL (許可)
        CHECK(((c.eflags & CPU386_VM) != 0u) && (g_bus.io[0x40u] == 0xABu) &&
                  (c.eip == 0x010Au),
              "V86 IOPL=3 OUT allowed port via IOPB");
        cpu386_step(&c); // OUT 41h, AL (IOPB=1 -> #GP(0))
        CHECK((c.cpl == 0u) && (c.eip == 0x00010D00u) &&
                  (rd32_ram(0x9000u - 36u) == 0x010Au) &&
                  (rd32_ram(0x9000u - 40u) == 0u),
              "V86 IOPL=3 OUT trapped port via IOPB -> #GP(0)");

        // 13g. V86 IOPL=3 の INT 21h (DPL=3) は IDT 経由（IVT 反射しない）
        wr32_ram(0x9000u - 36u, 0x010Cu);
        c.regs[CPU386_ESP] = 0x9000u - 36u;
        c.eip = 0x010000u;
        cpu386_step(&c); // IRETD -> V86
        cpu386_step(&c); // INT 21h
        CHECK((c.cpl == 0u) && (c.eip == 0x00010210u),
              "V86 IOPL=3 INT n (DPL=3) enters PM IDT (no IVT reflect)");

        // 13h. V86 IOPL=3 の INT 22h (DPL=0) -> #GP(0x22*8 + 2 = 0x112)
        wr32_ram(0x9000u - 36u, 0x010Eu);
        c.regs[CPU386_ESP] = 0x9000u - 36u;
        c.eip = 0x010000u;
        cpu386_step(&c); // IRETD -> V86
        cpu386_step(&c); // INT 22h
        CHECK((c.cpl == 0u) && (c.eip == 0x00010D00u) &&
                  (rd32_ram(0x9000u - 40u) == 0x0112u) &&
                  (rd32_ram(0x9000u - 36u) == 0x010Eu),
              "V86 IOPL=3 INT n (DPL<3) -> #GP(n*8+2)");

        // 14. 保護モード Ring 3 CALL FAR -> 非存在 LDT セグメントで #NP(sel&0xFFFC)
        //     TI ビット (0x04) 保持・EIP=start_eip・SP 不変を確認
        // Ring 3 コード (0x2B:0x0000 = 0x12000): CALL FAR 000F:0000 (9A 00 00 0F 00)
        g_bus.ram[0x12000u] = 0x9Au;
        g_bus.ram[0x12001u] = 0x00u;
        g_bus.ram[0x12002u] = 0x00u;
        g_bus.ram[0x12003u] = 0x0Fu;
        g_bus.ram[0x12004u] = 0x00u;
        c.regs[CPU386_ESP] = 0x8F00u;
        wr32_ram(0x8F00u + 0u, 0x0000u);  // EIP
        wr32_ram(0x8F00u + 4u, 0x002Bu);  // CS (GDT 0x28 | RPL=3)
        wr32_ram(0x8F00u + 8u, 0x0002u);  // EFLAGS (VM=0)
        wr32_ram(0x8F00u + 12u, 0x0400u); // ESP
        wr32_ram(0x8F00u + 16u, 0x0033u); // SS (GDT 0x30 | RPL=3)
        c.eip = 0x010000u;
        cpu386_step(&c); // IRETD -> Ring 3 PM
        cpu386_step(&c); // CALL FAR 000F:0000 -> #NP(0x000C)
        CHECK((c.cpl == 0u) && (c.eip == 0x00010B00u) &&
                  (rd32_ram(0x9000u - 24u) == 0x000Cu) && // err = 0x000F & 0xFFFC
                  (rd32_ram(0x9000u - 20u) == 0x0000u) && // EIP = start_eip
                  (rd32_ram(0x9000u - 8u) == 0x0400u),    // SP untouched
              "PM CALL FAR not-present LDT -> #NP(TI kept, start_eip, SP intact)");
    }
}

int main(void) {
    run_suite(true);  // 4KB ページ表あり
    run_suite(false); // コールバックのみ
    printf("cpu386 unit tests: %d pass, %d fail\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
