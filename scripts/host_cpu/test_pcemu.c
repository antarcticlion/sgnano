// 386SX PC エミュレータ（apps/pcemu/）のホスト自動テスト（2026-12-06）。
// リセット -> INT 19h ブート -> INT 13h セクタ読込 -> INT 10h テキスト出力 ->
// INT 12h/15h/1Ah -> INT 16h キー待ち＆エコー -> VGA Mode 13h / Mode 12h を検証。
#include "pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_ram[2 * 1024 * 1024]; // 2MB (640KB + 1MB 拡張)
static uint8_t g_vram[VGA_VRAM_SIZE];
static uint8_t g_disk[2880 * 512]; // 1.44MB FD イメージ
static pc_machine_t g_pc;
static int g_pass = 0;
static int g_fail = 0;

static bool disk_rd(void *ctx, uint32_t lba, uint8_t *buf) {
    (void)ctx;
    if (lba >= 2880u) {
        return false;
    }
    memcpy(buf, &g_disk[lba * 512u], 512u);
    return true;
}

static bool disk_wr(void *ctx, uint32_t lba, const uint8_t *buf) {
    (void)ctx;
    if (lba >= 2880u) {
        return false;
    }
    memcpy(&g_disk[lba * 512u], buf, 512u);
    return true;
}

static void fake_time(void *ctx, uint16_t *year, uint8_t *mon, uint8_t *day,
                      uint8_t *hour, uint8_t *min, uint8_t *sec) {
    (void)ctx;
    *year = 2026u;
    *mon = 12u;
    *day = 6u;
    *hour = 15u;
    *min = 30u;
    *sec = 45u;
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

int main(void) {
    memset(g_ram, 0, sizeof(g_ram));
    memset(g_vram, 0, sizeof(g_vram));
    memset(g_disk, 0, sizeof(g_disk));

    // LBA 0 (ブートセクタ): INT 13h AH=02h で LBA 1 (CHS 0/0/2) を 0000:7E00 へ読み込み、JMP 7E00h
    const uint8_t bootsec[] = {
        0xB8, 0x01, 0x02, // MOV AX, 0201h (AH=02 read, AL=1 sec)
        0xBB, 0x00, 0x7E, // MOV BX, 7E00h
        0xB9, 0x02, 0x00, // MOV CX, 0002h (cyl 0, sec 2)
        0xB6, 0x00,       // MOV DH, 0 (head 0, DL=boot drive)
        0xCD, 0x13,       // INT 13h
        0xEA, 0x00, 0x7E, 0x00, 0x00 // JMP FAR 0000:7E00
    };
    memcpy(&g_disk[0], bootsec, sizeof(bootsec));
    g_disk[510] = 0x55u;
    g_disk[511] = 0xAAu;

    // LBA 1 (ステージ 2 at 0000:7E00):
    //  - "HI" を INT 10h AH=0Eh で出力
    //  - INT 12h -> [0500h] に保存 (640)
    //  - INT 15h AH=88h -> [0502h] に保存 (1024)
    //  - INT 1Ah AH=04h -> [0504h]=CX (2026 BCD), [0506h]=DX (1206 BCD)
    //  - INT 16h AH=00h (キー待ち) -> 受け取った文字を INT 10h AH=0Eh で出力
    //  - HLT
    const uint8_t stage2[] = {
        0xB4, 0x0E,             // MOV AH, 0Eh
        0xB0, 'H',              // MOV AL, 'H'
        0xCD, 0x10,             // INT 10h
        0xB0, 'I',              // MOV AL, 'I'
        0xCD, 0x10,             // INT 10h
        0xCD, 0x12,             // INT 12h -> AX = 640
        0xA3, 0x00, 0x05,       // MOV [0500h], AX
        0xB4, 0x88,             // MOV AH, 88h
        0xCD, 0x15,             // INT 15h -> AX = 1024
        0xA3, 0x02, 0x05,       // MOV [0502h], AX
        0xB4, 0x04,             // MOV AH, 04h
        0xCD, 0x1A,             // INT 1Ah -> CX=2026h, DX=1206h
        0x89, 0x0E, 0x04, 0x05, // MOV [0504h], CX
        0x89, 0x16, 0x06, 0x05, // MOV [0506h], DX
        0xB4, 0x00,             // MOV AH, 00h
        0xCD, 0x16,             // INT 16h (blocks until key!)
        0xB4, 0x0E,             // MOV AH, 0Eh
        0xCD, 0x10,             // INT 10h (echo key!)
        0xF4                    // HLT
    };
    memcpy(&g_disk[512], stage2, sizeof(stage2));

    pc_init(&g_pc, g_ram, sizeof(g_ram), g_vram);
    g_pc.get_time = fake_time;
    pc_attach_drive(&g_pc, 0x00u, 2880u, false, disk_rd, disk_wr, NULL);
    pc_reset(&g_pc, 0x00u);

    // 1. ブート〜INT 16h キー待ちで halted になるまで実行
    pc_run(&g_pc, 50000u);
    CHECK(g_pc.cpu.halted, "booted & halted waiting for INT 16h key");
    uint8_t ch0, at0, ch1, at1;
    vga_text_get_cell(&g_pc.vga, 0u, 0u, 0u, &ch0, &at0);
    vga_text_get_cell(&g_pc.vga, 0u, 1u, 0u, &ch1, &at1);
    CHECK((ch0 == 'H') && (ch1 == 'I'), "INT 10h teletype output 'HI'");

    uint16_t conv_kb = (uint16_t)(g_ram[0x0500] | ((uint16_t)g_ram[0x0501] << 8));
    uint16_t ext_kb = (uint16_t)(g_ram[0x0502] | ((uint16_t)g_ram[0x0503] << 8));
    uint16_t date_cx = (uint16_t)(g_ram[0x0504] | ((uint16_t)g_ram[0x0505] << 8));
    uint16_t date_dx = (uint16_t)(g_ram[0x0506] | ((uint16_t)g_ram[0x0507] << 8));
    CHECK(conv_kb == 640u, "INT 12h returns 640KB");
    CHECK(ext_kb == 1024u, "INT 15h AH=88h returns 1024KB extended");
    CHECK((date_cx == 0x2026u) && (date_dx == 0x1206u), "INT 1Ah AH=04h BCD date");

    // 2. キー '!' を送って起床・エコー・最終 HLT
    pc_push_key(&g_pc, 0x02u, '!');
    pc_run(&g_pc, 50000u);
    uint8_t ch2, at2;
    vga_text_get_cell(&g_pc.vga, 0u, 2u, 0u, &ch2, &at2);
    CHECK((ch2 == '!') && g_pc.cpu.halted, "INT 16h woke up & echoed '!'");

    // 3. VGA Mode 13h (320x200x256) & DAC レジスタ
    vga_set_mode(&g_pc.vga, 0x13u, true);
    vga_mem_write(&g_pc.vga, 0xA0000u + 100u, 0x5Au);
    CHECK(vga_mem_read(&g_pc.vga, 0xA0000u + 100u) == 0x5Au, "VGA Mode 13h VRAM R/W");
    vga_io_write(&g_pc.vga, 0x3C8u, 5u);
    vga_io_write(&g_pc.vga, 0x3C9u, 63u);
    vga_io_write(&g_pc.vga, 0x3C9u, 32u);
    vga_io_write(&g_pc.vga, 0x3C9u, 16u);
    CHECK((g_pc.vga.dac[15] == 63u) && (g_pc.vga.dac[16] == 32u) &&
              (g_pc.vga.dac[17] == 16u),
          "VGA DAC 0x3C8/0x3C9 write");

    // 4. VGA Mode 12h (4 プレーン Map Mask 書き込み)
    vga_set_mode(&g_pc.vga, 0x12u, true);
    vga_io_write(&g_pc.vga, 0x3C4u, 0x02u); // Sequencer Map Mask
    vga_io_write(&g_pc.vga, 0x3C5u, 0x05u); // Plane 0 & Plane 2 のみ
    vga_mem_write(&g_pc.vga, 0xA0000u, 0xAAu);
    CHECK((g_vram[0] == 0xAAu) && (g_vram[65536] == 0x00u) &&
              (g_vram[131072] == 0xAAu) && (g_vram[196608] == 0x00u),
          "VGA Mode 12h 4-plane Map Mask");

    printf("pcemu host tests: %d pass, %d fail\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
