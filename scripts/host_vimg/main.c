// vimg_fmt ホスト単体テスト（2026-12-06）
#include "storage/vimg_fmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name) {
    if (cond) {
        g_pass++;
    } else {
        fprintf(stderr, "FAIL: %s\n", name);
        g_fail++;
    }
}

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void make_std_bpb(uint8_t *b, uint16_t bps, uint16_t tot) {
    memset(b, 0, bps);
    b[0] = 0xEB;
    b[1] = 0x3C;
    b[2] = 0x90;
    wr16(b + 11, bps);
    b[13] = 1;
    wr16(b + 14, 1);
    b[16] = 2;
    wr16(b + 17, 112);
    wr16(b + 19, tot);
    b[21] = 0xF0;
    wr16(b + 22, 9);
    b[510] = 0x55;
    b[511] = 0xAA;
}

static void test_exts(void) {
    check(vimg_is_image_ext("dos40.img"), "ext img");
    check(vimg_is_image_ext("PC98.FDI"), "ext FDI");
    check(vimg_is_image_ext("disk.d88"), "ext d88");
    check(vimg_is_image_ext("x68k.dim"), "ext dim");
    check(vimg_is_image_ext("next.nfd"), "ext nfd");
    check(vimg_is_image_ext("x68k.xdf"), "ext xdf");
    check(vimg_is_image_ext("pc98.hdm"), "ext hdm");
    check(vimg_is_cd_ext("game.iso"), "ext iso");
    check(vimg_is_cd_ext("track.BIN"), "ext BIN");
    check(vimg_is_cd_ext("disc.cue"), "ext cue");
    check(!vimg_is_image_ext("readme.txt"), "ext txt false");
    check(!vimg_is_cd_ext("dos40.img"), "ext img not cd");
}

static void test_raw_and_human68k(void) {
    uint8_t raw[1440 * 1024];
    memset(raw, 0, sizeof(raw));
    make_std_bpb(raw, 512, 2880);
    raw[512] = 0xAB;

    vimg_info_t info;
    char err[64];
    check(vimg_fdd_probe(raw, sizeof(raw), "dos40.img", 0, &info, err,
                         sizeof(err)),
          "raw probe");
    check(info.fmt == VIMG_FMT_RAW_FDD && info.sec_size == 512 &&
              info.sectors512 == 2880 && !info.read_only,
          "raw info");

    uint8_t *dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(raw, sizeof(raw), &info, 0, dst, info.data_size, err,
                          sizeof(err)),
          "raw unpack");
    check(dst[512] == 0xAB, "raw data");
    free(dst);

    // Human68k X68000 2HD (.xdf, 1232KB, BPB at +0x12 BE)
    uint32_t xdf_sz = 77u * 2u * 8u * 1024u;
    uint8_t *xdf = (uint8_t *)calloc(1, xdf_sz);
    xdf[0] = 0x60; // 68000 BRA.S
    xdf[0x12] = 0x04;
    xdf[0x13] = 0x00; // bps=1024 BE
    xdf[0x14] = 1;
    xdf[0x15] = 2;
    xdf[0x16] = 0;
    xdf[0x17] = 1;
    xdf[0x18] = 0;
    xdf[0x19] = 192;
    xdf[0x1A] = 0x04;
    xdf[0x1B] = 0xD0; // 1232
    xdf[0x1C] = 0xFE;
    xdf[0x1D] = 2;

    check(vimg_fdd_probe(xdf, xdf_sz, "human.xdf", 0, &info, err, sizeof(err)),
          "xdf probe");
    check(info.sec_size == 1024 && info.sectors512 == 2464, "xdf geom");
    dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(xdf, xdf_sz, &info, 0, dst, info.data_size, err,
                          sizeof(err)),
          "xdf unpack");
    check(dst[11] == 0x00 && dst[12] == 0x04 && dst[510] == 0x55 &&
              dst[511] == 0xAA,
          "human68k virtual bpb patched");
    free(dst);
    free(xdf);
}

static void test_fdi(void) {
    uint32_t data_sz = 2u * 2u * 8u * 1024u; // 2 cyl, 2 head, 8 spt, 1024B
    uint32_t fdi_sz = 4096u + data_sz;
    uint8_t *fdi = (uint8_t *)calloc(1, fdi_sz);
    wr32(fdi + 8, 4096u);
    wr32(fdi + 12, data_sz);
    wr32(fdi + 16, 1024u);
    wr32(fdi + 20, 8u);
    wr32(fdi + 24, 2u);
    wr32(fdi + 28, 2u);
    make_std_bpb(fdi + 4096u, 1024, 32);
    fdi[4096u + 1024u] = 0x5A;

    vimg_info_t info;
    char err[64];
    check(vimg_fdd_probe(fdi, fdi_sz, "pc98.fdi", 0, &info, err, sizeof(err)),
          "fdi probe");
    check(info.fmt == VIMG_FMT_FDI && info.sec_size == 1024 &&
              info.data_off == 4096u && !info.read_only,
          "fdi info");
    uint8_t *dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(fdi, fdi_sz, &info, 0, dst, info.data_size, err,
                          sizeof(err)),
          "fdi unpack");
    check(dst[1024u] == 0x5A, "fdi payload");
    free(dst);
    free(fdi);
}

static void test_d88(void) {
    // 2 cyl, 2 head, 4 spt, 512B/sec の D88 イメージを合成（2 ディスク連結）
    const uint32_t trk_sz = 4u * (16u + 512u);
    const uint32_t disk_sz = 0x2B0u + 4u * trk_sz;
    uint8_t *d88 = (uint8_t *)calloc(1, disk_sz * 2u);

    for (unsigned d = 0; d < 2; d++) {
        uint8_t *base = d88 + d * disk_sz;
        snprintf((char *)base, 17, "DISK%u", d);
        base[0x1B] = 0x20; // 2HD
        wr32(base + 0x1C, disk_sz);
        for (unsigned t = 0; t < 4; t++) {
            uint32_t to = 0x2B0u + t * trk_sz;
            wr32(base + 0x20 + t * 4, to);
            uint8_t c = (uint8_t)(t / 2);
            uint8_t h = (uint8_t)(t % 2);
            for (unsigned s = 0; s < 4; s++) {
                // わざとセクタ順を逆順 (R=4,3,2,1) に並べて論理並べ替えを検証
                uint8_t r = (uint8_t)(4 - s);
                uint8_t *sh = base + to + s * (16u + 512u);
                sh[0] = c;
                sh[1] = h;
                sh[2] = r;
                sh[3] = 2; // 128<<2 = 512
                wr16(sh + 4, 4);
                wr16(sh + 14, 512);
                sh[16] = (uint8_t)((d << 6) | (c << 4) | (h << 3) | r);
            }
        }
    }

    vimg_info_t info;
    char err[64];
    check(vimg_fdd_probe(d88, disk_sz * 2u, "game.d88", 1, &info, err,
                         sizeof(err)),
          "d88 disk1 probe");
    check(info.fmt == VIMG_FMT_D88 && info.cyls == 2 && info.heads == 2 &&
              info.spt == 4 && info.sec_size == 512 && info.read_only &&
              strcmp(info.label, "DISK1") == 0,
          "d88 disk1 info");

    uint8_t *dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(d88, disk_sz * 2u, &info, 1, dst, info.data_size, err,
                          sizeof(err)),
          "d88 disk1 unpack");
    // C=1, H=1, R=3 -> LBA = ((1*2)+1)*4 + 2 = 14
    uint8_t want = (uint8_t)((1u << 6) | (1u << 4) | (1u << 3) | 3u);
    check(dst[14u * 512u] == want, "d88 sector reorder");
    free(dst);
    free(d88);
}

static void test_nfd(void) {
    // NFD R0: 1 cyl, 2 head, 2 spt, 1024B
    uint32_t hdr_sz = 0x120u + 163u * 26u * 16u;
    uint32_t nfd_sz = hdr_sz + 4u * 1024u;
    uint8_t *nfd = (uint8_t *)calloc(1, nfd_sz);
    memcpy(nfd, "T98FDDIMAGE.R0\0", 15);
    wr32(nfd + 0x110, hdr_sz);
    memset(nfd + 0x120, 0xFF, hdr_sz - 0x120u);
    uint32_t dpos = hdr_sz;
    for (uint8_t h = 0; h < 2; h++) {
        for (uint8_t r = 1; r <= 2; r++) {
            uint32_t idx = (uint32_t)h * 26u + (uint32_t)(r - 1u);
            uint8_t *e = nfd + 0x120u + idx * 16u;
            e[0] = 0;
            e[1] = h;
            e[2] = r;
            e[3] = 3; // 1024B
            nfd[dpos] = (uint8_t)(0x30u + h * 10u + r);
            dpos += 1024u;
        }
    }

    vimg_info_t info;
    char err[64];
    check(vimg_fdd_probe(nfd, nfd_sz, "t98.nfd", 0, &info, err, sizeof(err)),
          "nfd r0 probe");
    check(info.fmt == VIMG_FMT_NFD_R0 && info.sec_size == 1024 &&
              info.heads == 2 && info.spt == 2,
          "nfd r0 info");
    uint8_t *dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(nfd, nfd_sz, &info, 0, dst, info.data_size, err,
                          sizeof(err)),
          "nfd r0 unpack");
    // H=1, R=2 -> LBA 3
    check(dst[3u * 1024u] == 0x30u + 12u, "nfd r0 data");
    free(dst);
    free(nfd);
}

static void test_dim(void) {
    // X68000 DIM: media 0 (2HD: 77x2x8x1024), トラック 0 と 2 のみ格納
    uint32_t trk_sz = 8u * 1024u;
    uint32_t dim_sz = 256u + 2u * trk_sz;
    uint8_t *dim = (uint8_t *)calloc(1, dim_sz);
    dim[0] = 0; // 2HD
    dim[1 + 0] = 1;
    dim[1 + 2] = 1;
    memcpy(dim + 0xAB, "DIFC HEADER  ", 13);
    dim[256u] = 0x11;
    dim[256u + trk_sz] = 0x22;

    vimg_info_t info;
    char err[64];
    check(vimg_fdd_probe(dim, dim_sz, "disk.dim", 0, &info, err, sizeof(err)),
          "dim probe");
    check(info.fmt == VIMG_FMT_DIM && info.cyls == 77 && info.sec_size == 1024,
          "dim info");
    uint8_t *dst = (uint8_t *)malloc(info.data_size);
    check(vimg_fdd_unpack(dim, dim_sz, &info, 0, dst, info.data_size, err,
                          sizeof(err)),
          "dim unpack");
    check(dst[0] == 0x11 && dst[trk_sz] == 0x00 && dst[2u * trk_sz] == 0x22,
          "dim sparse tracks");
    free(dst);
    free(dim);
}

static void test_cd_and_cue(void) {
    // 1. ISO 2048
    uint32_t iso_sz = 20u * 2048u;
    uint8_t *iso = (uint8_t *)calloc(1, iso_sz);
    iso[16u * 2048u] = 1;
    memcpy(iso + 16u * 2048u + 1u, "CD001", 5);
    vimg_info_t info;
    char err[64];
    check(vimg_cd_probe(iso, iso_sz, iso_sz, &info, err, sizeof(err)),
          "iso 2048 probe");
    check(info.fmt == VIMG_FMT_ISO_2048 && info.cd_stride == 2048 &&
              info.cd_off == 0 && info.cd_sectors == 20,
          "iso 2048 info");
    free(iso);

    // 2. Raw BIN 2352 Mode 1
    uint32_t bin_sz = 18u * 2352u;
    uint8_t *bin = (uint8_t *)calloc(1, bin_sz);
    static const uint8_t k_sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                       0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    memcpy(bin + 16u * 2352u, k_sync, 12);
    bin[16u * 2352u + 16u] = 1;
    memcpy(bin + 16u * 2352u + 17u, "CD001", 5);
    check(vimg_cd_probe(bin, bin_sz, bin_sz, &info, err, sizeof(err)),
          "bin 2352 m1 probe");
    check(info.fmt == VIMG_FMT_BIN_2352_M1 && info.cd_stride == 2352 &&
              info.cd_off == 16 && info.cd_sectors == 18,
          "bin 2352 m1 info");
    free(bin);

    // 3. CUE parse
    const char *cue = "FILE \"MY GAME.BIN\" BINARY\r\n"
                      "  TRACK 01 MODE2/2352\r\n"
                      "    INDEX 01 00:00:00\r\n";
    char bname[64];
    uint16_t stride = 0, off = 0;
    vimg_fmt_t fmt = VIMG_FMT_UNKNOWN;
    check(vimg_cue_parse(cue, (uint32_t)strlen(cue), bname, sizeof(bname),
                         &stride, &off, &fmt),
          "cue parse");
    check(strcmp(bname, "MY GAME.BIN") == 0 && stride == 2352 && off == 24 &&
              fmt == VIMG_FMT_BIN_2352_M2,
          "cue values");
}

int main(void) {
    test_exts();
    test_raw_and_human68k();
    test_fdi();
    test_d88();
    test_nfd();
    test_dim();
    test_cd_and_cue();
    printf("vimg_fmt host tests: %d pass, %d fail\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
