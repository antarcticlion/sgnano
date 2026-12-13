// pc98emu ホスト診断ランナー（FreeDOS(98) 実イメージ検証用、2026-12-06）
#include "pc98.h"
#include "disk98.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *buf;
    uint32_t sectors;
    uint16_t sec_size;
} mem98_disk_t;

static bool rd98(void *ctx, uint32_t lba, uint8_t *dst, uint16_t ssz) {
    mem98_disk_t *d = (mem98_disk_t *)ctx;
    if (lba >= d->sectors || ssz != d->sec_size) {
        return false;
    }
    memcpy(dst, d->buf + lba * ssz, ssz);
    return true;
}

static bool wr98(void *ctx, uint32_t lba, const uint8_t *src, uint16_t ssz) {
    mem98_disk_t *d = (mem98_disk_t *)ctx;
    if (lba >= d->sectors || ssz != d->sec_size) {
        return false;
    }
    memcpy(d->buf + lba * ssz, src, ssz);
    return true;
}

typedef struct {
    uint8_t *buf;
    uint32_t size;
    uint32_t data_off;
    uint16_t sec_size;
    uint32_t sectors;
    uint16_t cylinders;
    uint8_t heads;
    uint8_t spt;
} mem98_hdd_t;

static uint32_t g_hd_reads = 0;
static uint32_t g_hd_max_lba = 0;
static bool hd_rd98(void *ctx, uint32_t lba, uint8_t *dst, uint16_t ssz) {
    mem98_hdd_t *d = (mem98_hdd_t *)ctx;
    g_hd_reads++;
    if (lba > g_hd_max_lba) {
        g_hd_max_lba = lba;
    }
    if (lba >= d->sectors || ssz != d->sec_size) {
        return false;
    }
    memcpy(dst, d->buf + d->data_off + lba * ssz, ssz);
    return true;
}

static bool hd_wr98(void *ctx, uint32_t lba, const uint8_t *src,
                    uint16_t ssz) {
    mem98_hdd_t *d = (mem98_hdd_t *)ctx;
    if (lba >= d->sectors || ssz != d->sec_size) {
        return false;
    }
    memcpy(d->buf + d->data_off + lba * ssz, src, ssz);
    return true;
}

static void dump_tvram(const pc98_machine_t *pc) {
    printf("=== PC-98 TEXT VRAM (cur=%u,%u text=%d gfx=%d egc=%d) ===\n",
           pc->vid.cur_x, pc->vid.cur_y, pc->vid.text_on, pc->vid.gfx_on,
           pc->vid.egc_on);
    for (uint32_t r = 0; r < 25; r++) {
        char line[81];
        int last = -1;
        for (uint32_t c = 0; c < 80; c++) {
            uint32_t off = (r * 80u + c) * 2u;
            uint8_t lo = pc->vid.tvram[off];
            uint8_t hi = pc->vid.tvram[off + 1u];
            char ch = ' ';
            if (hi == 0 && lo >= 0x20 && lo < 0x7F) {
                ch = (char)lo;
            } else if (hi != 0) {
                ch = '#'; // 漢字セル（ホスト ASCII 表示用）
            }
            line[c] = ch;
            if (ch != ' ') {
                last = (int)c;
            }
        }
        if (last >= 0) {
            line[last + 1] = 0;
            printf("%02u: %s\n", r, line);
        }
    }
    printf("=== END ===\n");
}

static void write_ppm(const char *path, const pc98_machine_t *pc, int w, int h,
                      int page) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror("fopen ppm");
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t c = pc->pegc_fb[page][(long)y * w + x];
            uint8_t rgb[3];
            rgb[0] = pc->vid.pegc_pal[c][0];
            rgb[1] = pc->vid.pegc_pal[c][1];
            rgb[2] = pc->vid.pegc_pal[c][2];
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
    printf("wrote %s (%dx%d)\n", path, w, h);
}

static void write_gvram_ppm(const char *path, const pc98_machine_t *pc,
                            int bank) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror("fopen gvram ppm");
        return;
    }
    fprintf(f, "P6\n640 400\n255\n");
    const uint8_t *gv = pc->vid.gvram + (bank ? PC98_GVRAM_BANK_SIZE : 0u);
    for (int y = 0; y < 400; y++) {
        for (int x = 0; x < 640; x++) {
            int off = y * 80 + x / 8;
            int bit = 7 - (x & 7);
            uint8_t c = 0;
            for (int p = 0; p < 4; p++) {
                if (((gv[p * 32768 + off] >> bit) & 1u) != 0u) {
                    c |= (uint8_t)(1u << p);
                }
            }
            uint8_t rgb[3];
            rgb[0] = (uint8_t)((pc->vid.pal_rgb[c][0] & 0x0Fu) * 17u);
            rgb[1] = (uint8_t)((pc->vid.pal_rgb[c][1] & 0x0Fu) * 17u);
            rgb[2] = (uint8_t)((pc->vid.pal_rgb[c][2] & 0x0Fu) * 17u);
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
    printf("wrote %s (640x400 GVRAM)\n", path);
}

static uint8_t pc98_scan(char c) {
    if (c == '\r' || c == '\n') return 0x1Cu;
    if (c == 0x1B) return 0x00u;
    if (c == ' ') return 0x34u;
    return 0x1Du;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <fd98.img|-> [max_cycles] [keys] [ppm] "
                        "[out_img] [hd_img] [fd|hd] [ram_mb]\n", argv[0]);
        return 1;
    }
    const char *fd_path = argv[1];
    const bool have_fd = (strcmp(fd_path, "-") != 0);
    uint32_t max_steps =
        (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 50000000u;
    const char *keys = (argc >= 4) ? argv[3] : NULL;
    const char *ppm = (argc >= 5) ? argv[4] : NULL;
    const char *out_img = (argc >= 6) ? argv[5] : NULL;
    const char *hd_path = (argc >= 7) ? argv[6] : NULL;
    const char *boot = (argc >= 8) ? argv[7] : NULL;
    uint32_t ram_mb = (argc >= 9) ? (uint32_t)strtoul(argv[8], NULL, 0) : 2u;
    if (ram_mb < 2u) {
        ram_mb = 2u;
    }
    if (ram_mb > 14u) {
        ram_mb = 14u;
    }

    mem98_disk_t dk;
    memset(&dk, 0, sizeof(dk));
    long sz = 0;
    uint8_t daua = 0x90u;
    if (have_fd) {
        FILE *fp = fopen(fd_path, "rb");
        if (!fp) {
            perror("fopen fd");
            return 1;
        }
        fseek(fp, 0, SEEK_END);
        sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        dk.buf = (uint8_t *)calloc(1, (size_t)sz);
        if (fread(dk.buf, 1, (size_t)sz, fp) != (size_t)sz) {
            perror("fread fd");
            return 1;
        }
        fclose(fp);
        dk.sec_size = (sz == 1261568) ? 1024u : 512u;
        dk.sectors = (uint32_t)(sz / dk.sec_size);
        daua = (dk.sec_size == 1024u) ? 0x90u : 0x30u;
    }

    mem98_hdd_t hd;
    memset(&hd, 0, sizeof(hd));
    if (hd_path) {
        FILE *hf = fopen(hd_path, "rb");
        if (!hf) {
            perror("fopen hd");
            return 1;
        }
        fseek(hf, 0, SEEK_END);
        long hsz = ftell(hf);
        fseek(hf, 0, SEEK_SET);
        hd.buf = (uint8_t *)calloc(1, (size_t)hsz);
        if (fread(hd.buf, 1, (size_t)hsz, hf) != (size_t)hsz) {
            perror("fread hd");
            return 1;
        }
        fclose(hf);
        uint8_t head[4096];
        uint8_t tail[512];
        uint32_t hlen = (hsz < 4096) ? (uint32_t)hsz : 4096u;
        memcpy(head, hd.buf, hlen);
        bool has_tail = (hsz >= 512);
        if (has_tail) {
            memcpy(tail, hd.buf + (hsz - 512), 512u);
        }
        disk98_hdd_info_t info;
        char perr[128];
        if (!disk98_hdd_probe(head, hlen, (has_tail ? tail : NULL), (uint32_t)hsz,
                              hd_path, &info, perr, sizeof(perr))) {
            fprintf(stderr, "hd probe failed: %s\n", perr);
            return 1;
        }
        printf("hd: %s off=%u sec=%u cyl=%u heads=%u spt=%u total=%u\n",
               disk98_hdd_fmt_name(info.fmt), info.data_off, info.sec_size,
               info.cylinders, info.heads, info.sectors_per_track,
               info.total_sectors);
        hd.size = (uint32_t)hsz;
        hd.data_off = info.data_off;
        hd.sec_size = info.sec_size;
        hd.sectors = info.total_sectors;
        hd.cylinders = info.cylinders;
        hd.heads = info.heads;
        hd.spt = info.sectors_per_track;
    }
    if ((!have_fd) && (!hd_path)) {
        fprintf(stderr, "no disk image\n");
        return 1;
    }

    uint32_t ram_sz = ram_mb * 1024u * 1024u;
    printf("[host98] ram=%uMB\n", (unsigned)ram_mb);
    uint8_t *ram = (uint8_t *)calloc(1, ram_sz);
    uint8_t *tvram = (uint8_t *)calloc(1, PC98_TVRAM_SIZE);
    uint8_t *gvram = (uint8_t *)calloc(1, PC98_GVRAM_SIZE);
    uint8_t *rom96 = (uint8_t *)calloc(1, PC98_BIOS_ROM_SIZE);
    uint8_t *pcm86 = (uint8_t *)calloc(1, PC98_PCM86_FIFO_SIZE);
    pc98_machine_t *pc = (pc98_machine_t *)calloc(1, sizeof(*pc));
    pc98_init(pc, ram, ram_sz, tvram, gvram, rom96, pcm86, true);
    uint8_t *pegc0 = (uint8_t *)calloc(1, 640u * 480u);
    uint8_t *pegc1 = (uint8_t *)calloc(1, 640u * 480u);
    pc->pegc_fb[0] = pegc0;
    pc->pegc_fb[1] = pegc1;
    if (have_fd) {
        pc98_attach_drive(pc, daua, dk.sec_size, dk.sectors, false, rd98, wr98,
                          &dk);
    }
    if (hd_path) {
        pc98_attach_hdd(pc, 0x80u, hd.sec_size, hd.cylinders, hd.heads, hd.spt,
                        hd.sectors, false, hd_rd98, hd_wr98, &hd);
    }
    uint8_t boot_daua = (have_fd ? daua : 0x80u);
    if ((boot) && (strcmp(boot, "hd") == 0)) {
        boot_daua = 0x80u;
    } else if ((boot) && (strcmp(boot, "fd") == 0)) {
        if (!have_fd) {
            fprintf(stderr, "boot fd without fd image\n");
            return 1;
        }
        boot_daua = daua;
    } else if (hd_path) {
        boot_daua = 0x80u;
    }
    pc98_reset(pc, boot_daua);
    const bool no_vsync = (getenv("PC98_NO_VSYNC") != NULL);
    if (no_vsync) {
        pc->vsync_external = true;
    }
    const bool fpu = (getenv("PC98_FPU") != NULL);
    if (fpu) {
        pc->cpu.cr[0] &= (~CPU386_CR0_EM);
    }

    uint32_t ran = 0;
    size_t ki = 0;
    size_t klen = keys ? strlen(keys) : 0;
    uint32_t next_key_at = 40000000u;
    uint32_t vsync_period = (16000000u / 60u);
    uint32_t next_vsync = vsync_period;

    while (ran < max_steps) {
        if (keys && ki < klen && (pc->cpu.halted || ran >= next_key_at)) {
            char ch = keys[ki++];
            if (ch == '\\' && ki < klen && keys[ki] == 'n') {
                ki++;
                ch = '\r';
            }
            if (ch == '|') {
                next_key_at = ran + 80000000u;
            } else {
                pc98_push_key(pc, pc98_scan(ch), (uint8_t)ch);
                next_key_at = ran + 2000000u;
            }
        }
        uint32_t chunk = (max_steps - ran < 50000u) ? (max_steps - ran) : 50000u;
        uint32_t did = pc98_run(pc, chunk);
        if (did == 0u) {
            did = chunk;
        }
        ran += did;
        if (fpu) {
            pc->cpu.cr[0] &= (~CPU386_CR0_EM);
        }
        if ((!no_vsync) && (ran >= next_vsync)) {
            pc98_vsync_irq(pc);
            next_vsync += vsync_period;
            if (next_vsync <= ran) {
                next_vsync = ran + vsync_period;
            }
        }
    }

    printf("[host98] stopped: steps=%lu halted=%d CS:EIP=%04X:%08lX "
           "AX=%04X BX=%04X CX=%04X DX=%04X IF=%d\n",
           (unsigned long)ran, pc->cpu.halted, pc->cpu.sregs[1],
           (unsigned long)pc->cpu.eip, (unsigned)(pc->cpu.regs[0] & 0xFFFFu),
           (unsigned)(pc->cpu.regs[3] & 0xFFFFu),
           (unsigned)(pc->cpu.regs[1] & 0xFFFFu),
           (unsigned)(pc->cpu.regs[2] & 0xFFFFu),
           (pc->cpu.eflags & CPU386_IF) ? 1 : 0);
    {
        uint32_t csb = pc->cpu.seg_base[1];
        uint32_t ssb = pc->cpu.seg_base[2];
        uint32_t lin = csb + pc->cpu.eip;
        uint32_t sp = (ssb + (pc->cpu.regs[4] & 0xFFFFu));
        printf("cpu: CR0=%08X CR3=%08X CPL=%u EFLAGS=%08X CS.base=%08X "
               "lin=%08X SS.base=%08X ESP=%08X\n",
               (unsigned)pc->cpu.cr[0], (unsigned)pc->cpu.cr[3],
               (unsigned)pc->cpu.cpl, (unsigned)pc->cpu.eflags,
               (unsigned)csb, (unsigned)lin, (unsigned)ssb,
               (unsigned)(pc->cpu.regs[4] & 0xFFFFu));
        printf("pic: m0 irr=%02X isr=%02X imr=%02X m1 irr=%02X isr=%02X "
               "imr=%02X armed=%d irq_level=%d vec=%02X shadow=%02X\n",
               (unsigned)pc->pic[0].irr, (unsigned)pc->pic[0].isr,
               (unsigned)pc->pic[0].imr, (unsigned)pc->pic[1].irr,
               (unsigned)pc->pic[1].isr, (unsigned)pc->pic[1].imr,
               (int)pc->vsync_armed, (int)pc->cpu.irq_level,
               (unsigned)pc->cpu.irq_vector, (unsigned)pc->cpu.int_shadow);
        printf("code @%08X:", (unsigned)lin);
        for (int i = 0; i < 32; i++) {
            printf(" %02X", (unsigned)cpu386_rd_lin((&pc->cpu), lin + (uint32_t)i));
        }
        printf("\nstack @%08X:", (unsigned)sp);
        for (int i = 0; i < 16; i++) {
            uint32_t a = sp + (uint32_t)(i * 4);
            uint32_t v = (uint32_t)cpu386_rd_lin((&pc->cpu), a) |
                         ((uint32_t)cpu386_rd_lin((&pc->cpu), a + 1u) << 8) |
                         ((uint32_t)cpu386_rd_lin((&pc->cpu), a + 2u) << 16) |
                         ((uint32_t)cpu386_rd_lin((&pc->cpu), a + 3u) << 24);
            printf(" %08X", (unsigned)v);
        }
        printf("\nidt: base=%08X limit=%04X vec0A=",
               (unsigned)pc->cpu.idtr_base, (unsigned)pc->cpu.idtr_limit);
        {
            uint32_t a = pc->cpu.idtr_base + 0x0Au * 8u;
            for (int i = 0; i < 8; i++) {
                printf("%02X", (unsigned)cpu386_rd_lin((&pc->cpu), a + (uint32_t)i));
            }
        }
        printf(" vec08=");
        {
            uint32_t a = pc->cpu.idtr_base + 0x08u * 8u;
            for (int i = 0; i < 8; i++) {
                printf("%02X", (unsigned)cpu386_rd_lin((&pc->cpu), a + (uint32_t)i));
            }
        }
        printf("\n");
        printf("gdt: base=%08X limit=%04X\n", (unsigned)pc->cpu.gdtr_base,
               (unsigned)pc->cpu.gdtr_limit);
        for (uint32_t sel = 0x50u; sel <= 0x90u; sel += 8u) {
            uint32_t a = pc->cpu.gdtr_base + sel;
            uint8_t g[8];
            for (int i = 0; i < 8; i++) {
                g[i] = cpu386_rd_lin((&pc->cpu), a + (uint32_t)i);
            }
            uint32_t base = ((uint32_t)g[2] | ((uint32_t)g[3] << 8) |
                             ((uint32_t)g[4] << 16) |
                             ((uint32_t)g[7] << 24));
            uint32_t lim = ((uint32_t)g[0] | ((uint32_t)g[1] << 8) |
                            ((uint32_t)(g[6] & 0x0Fu) << 16));
            if ((g[5] & 0x80u) != 0u) {
                printf("gdt[%02X]: base=%08X limit=%05X access=%02X "
                       "flags=%02X\n",
                       (unsigned)sel, (unsigned)base, (unsigned)lim,
                       (unsigned)g[5], (unsigned)g[6]);
            }
        }
    }
    printf("video: egc=%d grcg=%02X draw_bank=%u disp_bank=%u text=%d gfx=%d "
           "analog16=%d pegc256=%d single=%d packed=%d linear=%d line=%u "
           "bankA=%u bankB=%u pal_idx=%u\n",
           (int)pc->vid.egc_on, (unsigned)pc->vid.grcg_mode,
           (unsigned)pc->vid.draw_bank, (unsigned)pc->vid.disp_bank,
           (int)pc->vid.text_on, (int)pc->vid.gfx_on,
           (int)pc->vid.analog_16, (int)pc->vid.pegc_256,
           (int)pc->vid.pegc_single, (int)pc->vid.pegc_packed,
           (int)pc->vid.pegc_linear, (unsigned)pc->vid.pegc_line,
           (unsigned)pc->vid.pegc_bank_a, (unsigned)pc->vid.pegc_bank_b,
           (unsigned)pc->vid.pegc_pal_idx);
    printf("egc: access=%04X fgbg=%04X ope=%04X fgc=%04X bgc=%04X "
           "mask=%04X sft=%04X leng=%04X\n",
           (unsigned)pc->vid.egc_access, (unsigned)pc->vid.egc_fgbg,
           (unsigned)pc->vid.egc_ope, (unsigned)pc->vid.egc_fgc,
           (unsigned)pc->vid.egc_bgc, (unsigned)pc->vid.egc_mask,
           (unsigned)pc->vid.egc_sft, (unsigned)pc->vid.egc_leng);
    for (int i = 0; i < 16; i++) {
        printf("pal[%d]=%u,%u,%u pegcpal=%u,%u,%u\n", i,
               (unsigned)pc->vid.pal_rgb[i][0],
               (unsigned)pc->vid.pal_rgb[i][1],
               (unsigned)pc->vid.pal_rgb[i][2],
               (unsigned)pc->vid.pegc_pal[i][0],
               (unsigned)pc->vid.pegc_pal[i][1],
               (unsigned)pc->vid.pegc_pal[i][2]);
    }
    dump_tvram(pc);
    printf("[hd] reads=%u max_lba=%u\n", g_hd_reads, g_hd_max_lba);
    if (ppm && ppm[0]) {
        int pg = (pc->vid.pegc_single ? 0 : (pc->vid.disp_bank & 1));
        if (pc->pegc_fb[pg]) {
            write_ppm(ppm, pc, 640, 480, pg);
            char p1[1024];
            snprintf(p1, sizeof(p1), "%s.p1", ppm);
            write_ppm(p1, pc, 640, 480, (pg ^ 1));
        }
        int gb = (pc->vid.disp_bank & 1);
        char gpath[1024];
        snprintf(gpath, sizeof(gpath), "%s.gvram.ppm", ppm);
        write_gvram_ppm(gpath, pc, gb);
        char g1[1024];
        snprintf(g1, sizeof(g1), "%s.gvram1.ppm", ppm);
        write_gvram_ppm(g1, pc, (gb ^ 1));
    }
    if ((out_img) && out_img[0] && (have_fd)) {
        FILE *of = fopen(out_img, "wb");
        if (!of) {
            perror("fopen out_img");
        } else {
            fwrite(dk.buf, 1, (size_t)sz, of);
            fclose(of);
            printf("wrote %s\n", out_img);
        }
    }
    {
        const char *hd_save = getenv("PC98_HD_SAVE");
        if ((hd_save) && hd_save[0] && hd.buf) {
            FILE *of = fopen(hd_save, "wb");
            if (!of) {
                perror("fopen hd_save");
            } else {
                fwrite(hd.buf, 1, (size_t)hd.size, of);
                fclose(of);
                printf("wrote %s\n", hd_save);
            }
        }
    }

    free(pc);
    free(ram);
    free(tvram);
    free(gvram);
    free(pegc0);
    free(pegc1);
    free(dk.buf);
    free(hd.buf);
    return 0;
}
