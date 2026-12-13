// pcemu ホスト診断ランナー（FD+HD、ファイルへ書き戻し）
// 使い方: run_pcemu2 -a fd.img [-c hd.img] [-ram KB] [-cycles N] [-keys "文字列"]
//   keys: 文字列、\n=Enter、|=長い待ち
#include "pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *buf;
    uint32_t sectors;
    const char *path;
    bool dirty;
} mem_disk_t;

static bool rd_disk(void *ctx, uint32_t lba, uint8_t *dst) {
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba >= d->sectors) return false;
    memcpy(dst, d->buf + lba * 512u, 512u);
    return true;
}

static bool wr_disk(void *ctx, uint32_t lba, const uint8_t *src) {
    mem_disk_t *d = (mem_disk_t *)ctx;
    if (lba >= d->sectors) return false;
    memcpy(d->buf + lba * 512u, src, 512u);
    d->dirty = true;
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
            if (ch < 0x20 || ch >= 0x7F) ch = ' ';
            line[c] = (char)ch;
            if (ch != ' ') last = c;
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

static bool load_img(mem_disk_t *d, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return false; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    d->buf = (uint8_t *)calloc(1, (size_t)sz);
    d->sectors = (uint32_t)(sz / 512);
    d->path = path;
    if (fread(d->buf, 1, (size_t)sz, fp) != (size_t)sz) { perror("fread"); fclose(fp); return false; }
    fclose(fp);
    return true;
}

int main(int argc, char **argv) {
    const char *fd_path = NULL, *hd_path = NULL, *fd1_path = NULL, *hd1_path = NULL, *keys = NULL;
    uint32_t ram_kb = 4096u, max_steps = 200000000u;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-a") && i + 1 < argc) fd_path = argv[++i];
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) hd_path = argv[++i];
        else if (!strcmp(argv[i], "-fd1") && i + 1 < argc) fd1_path = argv[++i];
        else if (!strcmp(argv[i], "-hd1") && i + 1 < argc) hd1_path = argv[++i];
        else if (!strcmp(argv[i], "-ram") && i + 1 < argc) ram_kb = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-cycles") && i + 1 < argc) max_steps = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-keys") && i + 1 < argc) keys = argv[++i];
    }
    if (!fd_path && !hd_path) {
        fprintf(stderr, "usage: %s -a fd.img [-c hd.img] [-ram KB] [-cycles N] [-keys str]\n", argv[0]);
        return 1;
    }
    mem_disk_t fd = {0}, hd = {0}, fd1 = {0}, hd1 = {0};
    if (fd_path && !load_img(&fd, fd_path)) return 1;
    if (hd_path && !load_img(&hd, hd_path)) return 1;
    if (fd1_path && !load_img(&fd1, fd1_path)) return 1;
    if (hd1_path && !load_img(&hd1, hd1_path)) return 1;

    uint32_t ram_sz = ram_kb * 1024u;
    uint8_t *ram = (uint8_t *)calloc(1, ram_sz);
    uint8_t *vram = (uint8_t *)calloc(1, VGA_VRAM_SIZE);
    pc_machine_t *pc = (pc_machine_t *)calloc(1, sizeof(*pc));
    pc_init(pc, ram, ram_sz, vram);
    if (fd_path) pc_attach_drive(pc, 0x00u, fd.sectors, false, rd_disk, wr_disk, &fd);
    if (hd_path) pc_attach_drive(pc, 0x80u, hd.sectors, false, rd_disk, wr_disk, &hd);
    if (fd1_path) pc_attach_drive(pc, 0x01u, fd1.sectors, false, rd_disk, wr_disk, &fd1);
    if (hd1_path) pc_attach_drive(pc, 0x81u, hd1.sectors, false, rd_disk, wr_disk, &hd1);
    pc_reset(pc, fd_path ? 0x00u : 0x80u);

    uint32_t ran = 0;
    size_t ki = 0;
    size_t klen = keys ? strlen(keys) : 0;
    uint32_t next_key_at = 45000000u;
    while (ran < max_steps) {
        uint16_t kb_head = (uint16_t)(pc->ram[0x041Au] | (pc->ram[0x041Bu] << 8));
        uint16_t kb_tail = (uint16_t)(pc->ram[0x041Cu] | (pc->ram[0x041Du] << 8));
        uint16_t kb_start = (uint16_t)(pc->ram[0x0480u] | (pc->ram[0x0481u] << 8));
        uint16_t kb_end = (uint16_t)(pc->ram[0x0482u] | (pc->ram[0x0483u] << 8));
        if (kb_start < 0x1Eu || kb_end <= kb_start || kb_end > 0x100u) { kb_start = 0x1Eu; kb_end = 0x3Eu; }
        uint16_t kb_next = (uint16_t)(kb_tail + 2u);
        if (kb_next >= kb_end) kb_next = kb_start;
        bool kbd_room = (kb_next != kb_head);
        if (keys && ki < klen && kbd_room && (pc->cpu.halted || (ran >= next_key_at && kb_head == kb_tail))) {
            char ch = keys[ki++];
            if (ch == '\\' && ki < klen && keys[ki] == 'n') { ki++; ch = '\r'; }
            if (ch == '|') {
                next_key_at = ran + 80000000u;
            } else {
                pc_push_key(pc, scancode_of(ch), (uint8_t)ch);
                next_key_at = ran + 4000000u;
            }
        }
        uint32_t chunk = (max_steps - ran < 50000u) ? (max_steps - ran) : 50000u;
        uint32_t did = pc_run(pc, chunk);
        if (did == 0u) did = chunk;
        ran += did;
    }
    printf("[hostpc] stopped: steps=%lu halted=%d CS:EIP=%04X:%08lX\n",
           (unsigned long)ran, pc->cpu.halted, pc->cpu.sregs[1],
           (unsigned long)pc->cpu.eip);
    dump_text_screen(pc);

    if (fd.dirty && fd_path) {
        FILE *fp = fopen(fd_path, "wb");
        if (fp) { fwrite(fd.buf, 1, (size_t)fd.sectors * 512u, fp); fclose(fp); }
    }
    if (hd.dirty && hd_path) {
        FILE *fp = fopen(hd_path, "wb");
        if (fp) { fwrite(hd.buf, 1, (size_t)hd.sectors * 512u, fp); fclose(fp); }
    }
    free(fd.buf); free(hd.buf); free(fd1.buf); free(hd1.buf); free(ram); free(vram); free(pc);
    return 0;
}
