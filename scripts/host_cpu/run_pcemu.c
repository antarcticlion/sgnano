// pcemu ホスト診断ランナー（MS-DOS 4.0 / FreeDOS 実イメージ検証用、2026-12-06）
// 使い方:
//   run_pcemu <fd.img> [max_cycles] [keys]
//     keys: 文字列、\n=Enter、|=1.2億サイクル待機
#include "pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *buf;
    uint32_t sectors;
} mem_disk_t;

static bool rd_disk(void *ctx, uint32_t lba, uint8_t *dst) {
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba >= d->sectors) {
        return false;
    }
    memcpy(dst, d->buf + lba * 512u, 512u);
    return true;
}

static bool wr_disk(void *ctx, uint32_t lba, const uint8_t *src) {
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba >= d->sectors) {
        return false;
    }
    memcpy(d->buf + lba * 512u, src, 512u);
    return true;
}

static void dump_text_screen(const pc_machine_t *pc) {
    printf("=== VGA TEXT (mode=%02Xh page=%u cursor=%u,%u) ===\n", pc->vga.mode,
           pc->vga.active_page, pc->vga.cursor_x[pc->vga.active_page],
           pc->vga.cursor_y[pc->vga.active_page]);
    for (uint8_t r = 0; r < pc->vga.rows; r++) {
        char line[81];
        int last = -1;
        for (uint8_t c = 0; c < pc->vga.cols && c < 80; c++) {
            uint8_t ch = 0, at = 0;
            vga_text_get_cell(&pc->vga, pc->vga.active_page, c, r, &ch, &at);
            if (ch < 0x20 || ch >= 0x7F) {
                ch = ' ';
            }
            line[c] = (char)ch;
            if (ch != ' ') {
                last = c;
            }
        }
        if (last >= 0) {
            line[last + 1] = 0;
            printf("%02u: %s\n", r, line);
        }
    }
    printf("=== END ===\n");
}

static uint8_t scancode_of(char c) {
    static const uint8_t k_alpha[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
        0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
        0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    static const uint8_t k_digit[10] = {0x0B, 0x02, 0x03, 0x04, 0x05,
                                        0x06, 0x07, 0x08, 0x09, 0x0A};
    if (c >= 'a' && c <= 'z') return k_alpha[c - 'a'];
    if (c >= 'A' && c <= 'Z') return k_alpha[c - 'A'];
    if (c >= '0' && c <= '9') return k_digit[c - '0'];
    if (c == '\r' || c == '\n') return 0x1Cu;
    if (c == 0x1B) return 0x01u;
    if (c == '\b') return 0x0Eu;
    if (c == '\t') return 0x0Fu;
    if (c == ' ') return 0x39u;
    if (c == '.') return 0x34u;
    if (c == '/') return 0x35u;
    if (c == '\\') return 0x2Bu;
    if (c == '-') return 0x0Cu;
    if (c == ':') return 0x27u;
    return 0x39u;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <fd.img> [max_cycles] [keys]\n", argv[0]);
        return 1;
    }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {
        perror("fopen");
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    mem_disk_t dk;
    dk.buf = (uint8_t *)calloc(1, (size_t)sz);
    dk.sectors = (uint32_t)(sz / 512);
    if (fread(dk.buf, 1, (size_t)sz, fp) != (size_t)sz) {
        perror("fread");
        return 1;
    }
    fclose(fp);

    uint32_t max_steps =
        (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 50000000u;
    const char *keys = (argc >= 4) ? argv[3] : NULL;

    uint32_t ram_sz = 2u * 1024u * 1024u;
    uint8_t *ram = (uint8_t *)calloc(1, ram_sz);
    uint8_t *vram = (uint8_t *)calloc(1, VGA_VRAM_SIZE);
    pc_machine_t *pc = (pc_machine_t *)calloc(1, sizeof(*pc));
    pc_init(pc, ram, ram_sz, vram);
    pc_attach_drive(pc, 0x00u, dk.sectors, false, rd_disk, wr_disk, &dk);
    pc_reset(pc, 0x00u);

    uint32_t ran = 0;
    size_t ki = 0;
    size_t klen = keys ? strlen(keys) : 0;
    uint32_t next_key_at = 45000000u;

    while (ran < max_steps) {
        if (keys && ki < klen && ran >= next_key_at) {
            char ch = keys[ki++];
            if (ch == '\\' && ki < klen && keys[ki] == 'n') {
                ki++;
                ch = '\r';
            }
            if (ch == '|') {
                next_key_at = ran + 120000000u;
            } else {
                pc_push_key(pc, scancode_of(ch), (uint8_t)ch);
                next_key_at = ran + 3000000u;
            }
        }
        uint32_t chunk = (max_steps - ran < 50000u) ? (max_steps - ran) : 50000u;
        uint32_t did = pc_run(pc, chunk);
        if (did == 0u) {
            did = chunk;
        }
        ran += did;
    }

    dump_text_screen(pc);

    free(pc);
    free(ram);
    free(vram);
    free(dk.buf);
    return 0;
}
