// pc98emu ホスト単体テスト（IPL / INT 18h / INT 1Bh / INT 1Ch / EGC / YM2608B、2026-12-06）
#include "cfg98.h"
#include "disk98.h"
#include "netdrv98.h"
#include "opna_synth.h"
#include "pc98.h"
#include "sgx_file_select.h"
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

typedef struct {
    uint8_t img[1024 * 8];
} test98_dk_t;

static bool dk_rd(void *ctx, uint32_t lba, uint8_t *dst, uint16_t ssz) {
    test98_dk_t *d = (test98_dk_t *)ctx;
    if (lba >= 8 || ssz != 1024) return false;
    memcpy(dst, d->img + lba * 1024u, 1024u);
    return true;
}

static void *test_alloc(uint32_t sz) { return malloc(sz); }
static void test_free(void *p) { free(p); }

// モック SGX API（sgx_file_select_run 単体テスト用）
static int g_mock_keys[8];
static int g_mock_kpos = 0;
static const char *mock_set_mode(int m) { (void)m; return NULL; }
static void mock_set_tv(bool on) { (void)on; }
static void mock_tclear(uint32_t a) { (void)a; }
static unsigned mock_tcols(void) { return 80u; }
static unsigned mock_trows(void) { return 28u; }
static unsigned mock_tputs(unsigned c, unsigned r, const char *s, uint32_t a) {
    (void)c; (void)r; (void)s; (void)a; return 0u;
}
static bool mock_stop(void) { return false; }
static int mock_key(bool wait) { (void)wait; return g_mock_keys[g_mock_kpos++]; }
static unsigned mock_drives(sgx_drive_t *o, unsigned max) {
    if (max < 1) return 0;
    o[0].letter = 'A'; o[0].type = 3; o[0].ready = true;
    return 1u;
}
static int mock_stat(const char *p, sgx_stat_t *st) {
    memset(st, 0, sizeof(*st));
    if (strcmp(p, "A:/pc98emu") == 0) { st->is_dir = true; return 0; }
    return -1;
}
static int mock_list(const char *dir, sgx_dirent_fn fn, void *u) {
    (void)dir;
    sgx_dirent_t d1 = {"readme.txt", 10, false, 0x20, 100, 0};
    sgx_dirent_t d2 = {"pmd.e98", 7, false, 0x20, 256, 0};
    sgx_dirent_t d3 = {"fd98.img", 8, false, 0x20, 1261568, 0};
    fn(&d1, u); fn(&d2, u); fn(&d3, u);
    return 0;
}

static void pegc_reset(pc98_machine_t *pc) {
    pc->vid.pegc_planar_remain = 0;
    pc->vid.pegc_planar_first_w = true;
    pc->vid.pegc_planar_first_r = true;
    pc->vid.pegc_planar_shift_cnt = 0;
}

static void pegc_write_word(pc98_machine_t *pc, uint32_t a, uint16_t w) {
    pc98_bus_wr(pc, a, (uint8_t)(w & 0xFF));
    pc98_bus_wr(pc, (a + 1), (uint8_t)(w >> 8));
}

static uint16_t pegc_read_word(pc98_machine_t *pc, uint32_t a) {
    uint8_t lo = pc98_bus_rd(pc, a);
    uint8_t hi = pc98_bus_rd(pc, (a + 1));
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

int main(void) {
    uint8_t *ram = (uint8_t *)calloc(1, 1024 * 1024);
    uint8_t *tvram = (uint8_t *)calloc(1, PC98_TVRAM_SIZE);
    uint8_t *gvram = (uint8_t *)calloc(1, PC98_GVRAM_SIZE);
    pc98_machine_t *pc = (pc98_machine_t *)calloc(1, sizeof(*pc));
    test98_dk_t dk;
    memset(&dk, 0, sizeof(dk));

    // IPL セクタ 0 (1FC0:0000 へロード):
    //   1. A000:0000 へ '9', '8' を書く
    //   2. INT 1Bh AH=06h AL=90h でセクタ 1 (C=0,H=0,R=2) を 2000:0000 へ 1024B 読み込み
    //   3. INT 1Ch AH=00h で RTC 6B を 2000:0500 へ読み込み
    //   4. INT 18h AH=00h でキー待ち -> A000:0004 へ表示
    //   5. HLT
    static const uint8_t ipl[] = {
        0xB8, 0x00, 0xA0,       // MOV AX, A000h
        0x8E, 0xC0,             // MOV ES, AX
        0x26, 0xC7, 0x06, 0x00, 0x00, '9', 0x00, // MOV WORD ES:[0], '9'
        0x26, 0xC7, 0x06, 0x02, 0x00, '8', 0x00, // MOV WORD ES:[2], '8'
        // INT 1Bh Read sec 2 -> 2000:0000
        0xB8, 0x00, 0x20,       // MOV AX, 2000h
        0x8E, 0xC0,             // MOV ES, AX
        0xBD, 0x00, 0x00,       // MOV BP, 0
        0xBB, 0x00, 0x04,       // MOV BX, 1024
        0xB9, 0x00, 0x03,       // MOV CX, 0300h (N=3, C=0)
        0xBA, 0x02, 0x00,       // MOV DX, 0002h (H=0, R=2)
        0xB8, 0x90, 0x06,       // MOV AX, 0690h (Read, DA/UA=90h)
        0xCD, 0x1B,             // INT 1Bh
        // INT 1Ch Get RTC -> 2000:0500
        0xBB, 0x00, 0x05,       // MOV BX, 0500h
        0xB4, 0x00,             // MOV AH, 0
        0xCD, 0x1C,             // INT 1Ch
        // INT 18h Wait Key -> ES=A000:[4]
        0xB4, 0x00,             // MOV AH, 0
        0xCD, 0x18,             // INT 18h
        0xBB, 0x00, 0xA0,       // MOV BX, A000h
        0x8E, 0xC3,             // MOV ES, BX
        0x26, 0xA2, 0x04, 0x00, // MOV ES:[4], AL
        0xFA,                   // CLI
        0xF4,                   // HLT
    };
    memcpy(dk.img, ipl, sizeof(ipl));
    dk.img[1024] = 0x5Au;
    dk.img[2047] = 0xA5u;

    static uint8_t rom96_buf[PC98_BIOS_ROM_SIZE];
    static uint8_t pcm86_buf[PC98_PCM86_FIFO_SIZE];
    pc98_init(pc, ram, 1024 * 1024, tvram, gvram, rom96_buf, pcm86_buf, true);
    pc98_attach_drive(pc, 0x90u, 1024u, 8u, true, dk_rd, NULL, &dk);
    pc98_reset(pc, 0x90u);

    pc98_run(pc, 100000u);
    check(tvram[0] == '9' && tvram[2] == '8', "IPL text VRAM write");
    check(ram[0x20000] == 0x5Au && ram[0x203FF] == 0xA5u, "INT 1Bh 1024B read");
    check(ram[0x20500] == 0x26u, "INT 1Ch RTC BCD year");
    check(pc->cpu.halted, "INT 18h blocking wait");

    pc98_push_key(pc, 0x1Du, 'K');
    pc98_run(pc, 100000u);
    check(tvram[4] == 'K', "INT 18h key wake and echo");

    // EGC テスト: アナログ16色 + EGC 有効 + FGC=0x05 (B=1, R=0, G=1, I=0) + ROP=0xAA (パターン塗り)
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x01u); // analog16 ON
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x05u); // EGC ON
    pc98_egc_io_wr16(&pc->vid, 0x04A0u, 0xFFF0u); // all 4 planes writable
    pc98_egc_io_wr16(&pc->vid, 0x04A2u, 0x4000u); // FGC pattern
    pc98_egc_io_wr16(&pc->vid, 0x04A4u, 0x0CAAu); // shift + CPU data + ROP=0xAA
    pc98_egc_io_wr16(&pc->vid, 0x04A6u, 0x0005u); // FGC=5 (plane 0 & 2)
    pc98_egc_io_wr16(&pc->vid, 0x04A8u, 0x00FFu); // mask=FF
    pc98_egc_io_wr16(&pc->vid, 0x04ACu, 0x0000u); // sft=0 (src/dst bit 0)
    pc98_egc_io_wr16(&pc->vid, 0x04AEu, 0x0007u); // 8 bits
    pc98_vid_mem_wr(&pc->vid, 0xA8000u, 0xFFu);
    check(gvram[0] == 0xFFu && gvram[32768] == 0x00u &&
              gvram[65536] == 0xFFu && gvram[98304] == 0x00u,
          "EGC 4-plane FGC ROP write");

    // YM2608B (OPNA) テスト: ID 確認 + SSG 発音ミキシング
    check(pc98_opna_io_rd(&pc->opna, 0xA460u) == 0x40u, "YM2608B 86-board ID");
    pc98_opna_io_wr(&pc->opna, 0x188u, 0xFFu);
    check(pc98_opna_io_rd(&pc->opna, 0x18Au) == 0x01u, "YM2608B reg 0xFF ID");
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x00u);
    pc98_opna_io_wr(&pc->opna, 0x18Au, 0x80u); // ch A period
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x07u);
    pc98_opna_io_wr(&pc->opna, 0x18Au, 0x3Eu); // ch A tone ON
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x08u);
    pc98_opna_io_wr(&pc->opna, 0x18Au, 0x0Fu); // ch A vol max
    int16_t pcm[128 * 2];
    pc98_opna_mix(&pc->opna, pcm, 128u, 44100u);
    bool nonzero = false;
    for (int i = 0; i < 256; i++) {
        if (pcm[i] != 0) nonzero = true;
    }
    check(nonzero, "YM2608B SSG audio mix non-zero");

    // PC-9801-86 PCM FIFO + reg 0x0E (INT5=IRQ12) テスト
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x0Eu);
    check(pc98_opna_io_rd(&pc->opna, 0x18Au) == 0xFFu, "OPNA reg 0x0E INT5 jumper");
    pc98_opna_io_wr(&pc->opna, 0xA468u, 0x08u); // FIFO reset
    pc98_opna_io_wr(&pc->opna, 0xA468u, 0x02u); // 22050Hz, IRQ off
    pc98_opna_io_wr(&pc->opna, 0xA46Au, 0x72u); // 8-bit stereo
    pc98_opna_io_wr(&pc->opna, 0xA468u, 0x22u); // IRQ on
    pc98_opna_io_wr(&pc->opna, 0xA46Au, 0x01u); // watermark = 256B
    pc98_opna_io_wr(&pc->opna, 0xA466u, 0xA0u); // PCM vol max
    for (int i = 0; i < 320; i++) {
        pc98_opna_io_wr(&pc->opna, 0xA46Cu, 0x40u);
    }
    pc98_opna_io_wr(&pc->opna, 0xA468u, 0xA2u); // FIFO play + IRQ on
    int16_t pcm86[128 * 2];
    pc98_opna_mix(&pc->opna, pcm86, 128u, 22050u);
    bool pcm86_ok = false;
    for (int i = 0; i < 256; i++) {
        if (pcm86[i] > 1000) pcm86_ok = true;
    }
    check(pcm86_ok, "PC-9801-86 PCM FIFO audio output");
    check(pc->opna.pcm86_irq_flag && pc->opna.pcm86_irq_pending,
          "PC-9801-86 PCM FIFO watermark IRQ");

    // 1. 軽量ネイティブ 22.05kHz OPNA シンセ (FM + リズム)
    pc98_synth_t *syn = pc98_synth_create(true, 22050u, test_alloc, test_free);
    pc98_synth_attach(syn, &pc->opna);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x29u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x80u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x30u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x01u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x4Cu); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x08u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x5Cu); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x1Fu);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0xB0u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x07u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0xB4u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0xC0u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0xA4u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x22u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0xA0u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x69u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x28u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0xF0u);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x11u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x3Fu);
    pc98_opna_io_wr(&pc->opna, 0x188u, 0x10u); pc98_opna_io_wr(&pc->opna, 0x18Au, 0x01u);
    pc->opna.pcm86_ctrl = 0u;
    int16_t spcm[256 * 2];
    pc98_opna_mix(&pc->opna, spcm, 256u, 22050u);
    int32_t speak = 0;
    for (int i = 0; i < 512; i++) {
        int32_t v = spcm[i] < 0 ? -spcm[i] : spcm[i];
        if (v > speak) speak = v;
    }
    check(speak > 500, "opna_synth native 22kHz FM+Rhythm peak > 500");
    pc98_synth_attach(NULL, &pc->opna);
    pc98_synth_destroy(syn);

    // 2. uPD7220 GDC コマンド (CSRW / CSRR / SCROLL / WDAT / START)
    pc98_vid_io_wr(&pc->vid, 0xA2u, 0x0Du); // START
    check(pc->vid.gfx_on, "GDC START enables gfx_on");
    pc98_vid_io_wr(&pc->vid, 0xA2u, 0x49u); // CSRW
    pc98_vid_io_wr(&pc->vid, 0xA0u, 0x34u);
    pc98_vid_io_wr(&pc->vid, 0xA0u, 0x12u);
    pc98_vid_io_wr(&pc->vid, 0xA2u, 0xE0u); // CSRR
    uint8_t r0 = pc98_vid_io_rd(&pc->vid, 0xA2u);
    uint8_t r1 = pc98_vid_io_rd(&pc->vid, 0xA2u);
    check(r0 == 0x34u && r1 == 0x12u, "GDC CSRW/CSRR roundtrip");
    pc98_vid_io_wr(&pc->vid, 0xA2u, 0x70u); // SCROLL
    pc98_vid_io_wr(&pc->vid, 0xA0u, 0x50u);
    pc98_vid_io_wr(&pc->vid, 0xA0u, 0x00u);
    check(pc->vid.gdc_g.scroll_addr == 0x0050u, "GDC SCROLL addr");

    // 3. PC-98 バスマウス (0x7FD9..0x7FDF HC ラッチ + 負論理ボタン)
    pc98_mouse_update(pc, 0x25, -16, 0x01u); // dx=+37(0x25), dy=-16(0xF0), Left
    pc->cpu.io_write(pc, 0x7FDFu, 0x0Fu); // BSR bit7=1 (HC 0->1 ラッチ)
    pc->cpu.io_write(pc, 0x7FDDu, 0x80u); // X low nibble
    uint8_t mx_lo = pc->cpu.io_read(pc, 0x7FD9u);
    pc->cpu.io_write(pc, 0x7FDDu, 0xA0u); // X high nibble
    uint8_t mx_hi = pc->cpu.io_read(pc, 0x7FD9u);
    pc->cpu.io_write(pc, 0x7FDDu, 0xC0u); // Y low nibble
    uint8_t my_lo = pc->cpu.io_read(pc, 0x7FD9u);
    pc->cpu.io_write(pc, 0x7FDDu, 0xE0u); // Y high nibble
    uint8_t my_hi = pc->cpu.io_read(pc, 0x7FD9u);
    int8_t got_x = (int8_t)((mx_lo & 0x0Fu) | ((mx_hi & 0x0Fu) << 4));
    int8_t got_y = (int8_t)((my_lo & 0x0Fu) | ((my_hi & 0x0Fu) << 4));
    check(got_x == 37 && got_y == -16 && ((mx_lo & 0x80u) == 0u) &&
              ((mx_lo & 0x60u) == 0x60u),
          "PC-98 bus mouse latch + active-low buttons");

    // 4. 多形式 HDD イメージ解析 (.hdi / .nhd / .thd / .vhd / raw)
    uint8_t hbuf[4096];
    uint8_t tbuf[512];
    disk98_hdd_info_t hi;
    char herr[64];
    memset(hbuf, 0, sizeof(hbuf));
    // HDI
    hbuf[8] = 0x00; hbuf[9] = 0x10; // hsz=4096
    hbuf[16] = 0x00; hbuf[17] = 0x02; // ssz=512
    hbuf[20] = 17; hbuf[24] = 8; hbuf[28] = 100;
    check(disk98_hdd_probe(hbuf, 4096u, NULL, 4096u + 512u * 13600u,
                           "test.hdi", &hi, herr, sizeof(herr)) &&
              hi.fmt == DISK98_FMT_HDI && hi.data_off == 4096u && hi.sec_size == 512u,
          "HDD probe HDI (Anex86)");
    // NHD
    memset(hbuf, 0, sizeof(hbuf));
    memcpy(hbuf, "T98HDDIMAGE.R0", 14u);
    hbuf[0x110] = 0x00; hbuf[0x111] = 0x02; // hsz=512
    hbuf[0x114] = 80; hbuf[0x118] = 8; hbuf[0x11A] = 17; hbuf[0x11C] = 0x00; hbuf[0x11D] = 0x02;
    check(disk98_hdd_probe(hbuf, 512u, NULL, 512u + 512u * 10880u,
                           "test.nhd", &hi, herr, sizeof(herr)) &&
              hi.fmt == DISK98_FMT_NHD && hi.cylinders == 80u,
          "HDD probe NHD (T98-Next)");
    // THD
    memset(hbuf, 0, sizeof(hbuf));
    hbuf[0] = 60;
    check(disk98_hdd_probe(hbuf, 256u, NULL, 256u + 256u * 8u * 33u * 60u,
                           "test.thd", &hi, herr, sizeof(herr)) &&
              hi.fmt == DISK98_FMT_THD && hi.sec_size == 256u && hi.heads == 8u,
          "HDD probe THD (T98)");
    // Fixed VHD
    memset(hbuf, 0, 512u);
    memset(tbuf, 0, sizeof(tbuf));
    memcpy(tbuf, "conectix", 8u);
    tbuf[63] = 2u; // Fixed VHD (BE u32=2)
    tbuf[57] = 100u; tbuf[58] = 16u; tbuf[59] = 63u;
    check(disk98_hdd_probe(hbuf, 512u, tbuf, 1024u * 1024u + 512u,
                           "test.vhd", &hi, herr, sizeof(herr)) &&
              hi.fmt == DISK98_FMT_VHD && hi.data_off == 0u && hi.sec_size == 512u,
          "HDD probe Fixed VHD");

    // 5. .e98 設定パーサ
    cfg98_t cfg;
    cfg98_init_default(&cfg);
    const char *e98 = "[pc98]\nsound = 26k\nram_kb = 2048\nfd0 = fd98.img\nhd0 = A:/hd.hdi\nnet_drive = z\nnet_root = share\n";
    check(cfg98_is_e98_path("A:/pc98emu/pmd.e98") &&
              cfg98_parse(&cfg, e98, "A:/pc98emu") &&
              !cfg.is_opna && cfg.ram_kb == 2048u &&
              strcmp(cfg.fd[0], "A:/pc98emu/fd98.img") == 0 &&
              strcmp(cfg.hd[0], "A:/hd.hdi") == 0 &&
              cfg.net_drive == 'Z' &&
              strcmp(cfg.net_root, "A:/pc98emu/share") == 0,
          ".e98 config parser + relative path resolution");

    // 6. ファームウェア共通ファイル選択 (sgx_file_select_run)
    sgx_api_t mapi;
    memset(&mapi, 0, sizeof(mapi));
    mapi.set_mode = mock_set_mode;
    mapi.set_text_visible = mock_set_tv;
    mapi.text_clear = mock_tclear;
    mapi.text_cols = mock_tcols;
    mapi.text_rows = mock_trows;
    mapi.text_puts = mock_tputs;
    mapi.stop_requested = mock_stop;
    mapi.key = mock_key;
    mapi.drives = mock_drives;
    mapi.stat = mock_stat;
    mapi.list = mock_list;
    g_mock_kpos = 0;
    g_mock_keys[0] = SGX_KEY_DOWN;  // ".." -> fd98.img
    g_mock_keys[1] = SGX_KEY_DOWN;  // fd98.img -> pmd.e98
    g_mock_keys[2] = SGX_KEY_ENTER; // select pmd.e98
    char picked[260];
    int prc = sgx_file_select_run(&mapi, "Test", "A:/pc98emu", ".e98,.img", 0u,
                                  picked, sizeof(picked), test_alloc, test_free);
    check(prc == 1 && strcmp(picked, "A:/pc98emu/pmd.e98") == 0,
          "firmware common file_select filter + selection");

    // 7. PEGC 256色パックトピクセル（リニア FB / バンク窓 / 1画面・2画面）
    static uint8_t pegc_page0[640u * 480u];
    static uint8_t pegc_page1[640u * 480u];
    memset(pegc_page0, 0, sizeof(pegc_page0));
    memset(pegc_page1, 0, sizeof(pegc_page1));
    pc->pegc_fb[0] = pegc_page0;
    pc->pegc_fb[1] = pegc_page1;
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x21u); // PEGC 256色
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x68u); // 2画面
    pc98_bus_wr(pc, 0xE0100u, 0x00u); // パックトピクセル
    pc98_bus_wr(pc, 0xE0102u, 0x01u); // リニア FB 有効
    pc98_bus_wr(pc, 0xE0004u, 0x00u); // 窓 A = バンク 0
    pc98_bus_wr(pc, 0xE0006u, 0x08u); // 窓 B = バンク 8 (ページ 1 の先頭)
    check(pc->vid.pegc_packed, "PEGC E0100=0 packed mode");
    check(pc98_bus_rd(pc, 0xE0100u) == 0x00u, "PEGC E0100 readback packed");
    pc98_bus_wr(pc, 0xF00000u, 0x12u);
    pc98_bus_wr(pc, 0xF40000u, 0x34u);
    check(pegc_page0[0] == 0x12u && pegc_page1[0] == 0x34u,
          "PEGC linear FB 2-screen page 0/1");
    pc98_bus_wr(pc, 0xA8000u, 0x56u);
    pc98_bus_wr(pc, 0xB0000u, 0x78u);
    check(pegc_page0[0] == 0x56u && pegc_page1[0] == 0x78u,
          "PEGC bank window A/B");
    check(pc98_bus_rd(pc, 0xF00000u) == 0x56u, "PEGC linear FB readback");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x69u); // 1画面
    pc98_bus_wr(pc, 0xF00000u, 0x9Au);
    pc98_bus_wr(pc, 0xF77E7Fu, 0xBCu); // 1画面は 1024B/行。480行目の最終画素
    check(pegc_page0[0] == 0x9Au && pegc_page0[0x4AFFFu] == 0xBCu,
          "PEGC linear FB 1-screen 640x480");
    pc98_bus_wr(pc, 0xF00280u, 0xDEu); // 行内の右余白 (x=640) は画面に出ない
    check(pegc_page0[0] == 0x9Au && pegc_page1[0] == 0x78u,
          "PEGC 1-screen right padding is not stored");
    pc98_bus_wr(pc, 0xE0100u, 0x01u); // プレーンモード
    check(!pc->vid.pegc_packed && pc98_bus_rd(pc, 0xE0100u) == 0x01u,
          "PEGC E0100=1 planar mode");
    pc98_bus_wr(pc, 0xE0100u, 0x00u);
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x20u); // 16色モードへ
    check(!pc->vid.pegc_256, "PEGC 0x6A=0x20 disables 256-color");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x21u);
    pc98_vid_io_wr(&pc->vid, 0xA8u, 0x10u);
    pc98_vid_io_wr(&pc->vid, 0xAAu, 0x22u);
    pc98_vid_io_wr(&pc->vid, 0xACu, 0x33u);
    pc98_vid_io_wr(&pc->vid, 0xAEu, 0x44u);
    check(pc->vid.pegc_pal[0x10][0] == 0x33u &&
              pc->vid.pegc_pal[0x10][1] == 0x22u &&
              pc->vid.pegc_pal[0x10][2] == 0x44u,
          "PEGC 8-bit palette G/R/B");
    pc98_vid_io_wr(&pc->vid, 0x9A8u, 0x01u);
    check(pc98_vid_io_rd(&pc->vid, 0x9A8u) == 0x01u, "PEGC 0x9A8 480-line readback");

    // 0x6A / 0x9A0 / 0xA4 / 0xA6 / 0x43B（Web Technology の資料を参照）
    // 0x68/0x69 は画面数（2/1画面）を選ぶ。ライン数は BIOS AH=30h か
    // 0x9A8 で決める（0x68/0x69 では変えない）。
    pc->vid.pegc_line = 0;
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x68u);
    check((!pc->vid.pegc_single) && (pc->vid.pegc_line == 0),
          "PEGC 0x6A=0x68 2-screen (line unchanged)");
    pc->vid.pegc_line = 1;
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x69u);
    check(pc->vid.pegc_single && (pc->vid.pegc_line == 1),
          "PEGC 0x6A=0x69 1-screen (line unchanged)");
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x0Au);
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x21u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 0Ah 256-color");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x20u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 0Ah 16-color");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x21u);
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x0Du);
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x69u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 0Dh 1-screen");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x68u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 0Dh 2-screen");
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x09u);
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x83u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 09h GDC 5MHz");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x82u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 09h GDC 2.5MHz");
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x03u);
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x0Fu); // 表示 ON
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 03h display on");
    check((!pc->vid.display_off) && pc->vid.text_on,
          "PEGC 0x68 0Fh display on keeps text");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x0Eu); // 表示 OFF
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 03h display off");
    check(pc->vid.display_off && pc->vid.text_on,
          "PEGC 0x68 0Eh display off keeps text state");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x0Fu); // 表示 ON に戻す
    pc98_vid_io_wr(&pc->vid, 0xA4u, 0x01u);
    check(pc98_vid_io_rd(&pc->vid, 0xA4u) == 1u, "PEGC 0xA4 readback");
    pc98_vid_io_wr(&pc->vid, 0xA4u, 0x00u);
    pc98_vid_io_wr(&pc->vid, 0xA6u, 0x01u);
    check(pc98_vid_io_rd(&pc->vid, 0xA6u) == 1u, "PEGC 0xA6 readback");
    pc98_vid_io_wr(&pc->vid, 0xA6u, 0x00u);
    check(pc->cpu.io_read(pc, 0x43Bu) == 0u, "0x43B default system use");
    pc->cpu.io_write(pc, 0x43Bu, 0x04u);
    check(pc->cpu.io_read(pc, 0x43Bu) == 0x04u, "0x43B normal memory");
    pc->cpu.io_write(pc, 0x43Bu, 0x00u);

    // 0x68/0x6A の読み出し、0x9A2、0x9A0 の追加ステータス
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x01u); // ATR SEL
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x03u); // モノクロ
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x05u); // 40桁
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x0Du); // NVMW 許可
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x0Bu); // ドットアクセス
    check(pc98_vid_io_rd(&pc->vid, 0x68u) == 0xCDu,
          "PEGC 0x68 status readback");
    check(pc98_vid_io_rd(&pc->vid, 0x6Au) == 0u, "PEGC 0x6A readback");
    pc98_vid_io_wr(&pc->vid, 0x9A2u, 0xC0u);
    check(pc98_vid_io_rd(&pc->vid, 0x9A2u) == 0xC0u, "PEGC 0x9A2 DPMS");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x02u); // 200ライン カラー
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x01u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 01h color");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x03u); // 200ライン モノクロ
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 01h mono");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x08u); // 奇数ラスタ表示
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x02u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 02h odd raster on");
    pc98_vid_io_wr(&pc->vid, 0x68u, 0x09u); // 奇数ラスタ非表示
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 02h odd raster off");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x40u); // CRT
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x05u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 05h CRT");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x41u); // プラズマ
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 05h plasma");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x04u); // GRCG
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x07u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 07h GRCG");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x05u); // EGC
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 07h EGC");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x45u); // hi-res
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x06u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 06h hi-res");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x44u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 06h normal");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x07u); // F/F protect release
    pc98_vid_io_wr(&pc->vid, 0x9A0u, 0x08u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 1u,
          "PEGC 0x9A0 08h protect release");
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x06u);
    check((pc98_vid_io_rd(&pc->vid, 0x9A0u) & 1u) == 0u,
          "PEGC 0x9A0 08h protect");

    // 8. PEGC 256色プレーンモード（16 ビット = 16 ピクセル）
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x21u);
    pc98_vid_io_wr(&pc->vid, 0x6Au, 0x68u); // 2画面
    pc98_bus_wr(pc, 0xE0100u, 0x01u); // プレーン
    pc98_bus_wr(pc, 0xE0104u, 0x00u); // 全プレーン有効
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x01u); // bit8=1: CPU データ
    pc98_bus_wr(pc, 0xE010Cu, 0xFFu); // ピクセルマスク 0xFFFF
    pc98_bus_wr(pc, 0xE010Du, 0xFFu);
    pc98_bus_wr(pc, 0xE010Eu, 0x00u);
    pc98_bus_wr(pc, 0xE010Fu, 0x00u);
    pc98_bus_wr(pc, 0xE0110u, 0x0Fu); // ブロック長 16
    pc98_bus_wr(pc, 0xE0111u, 0x00u);
    pc98_bus_wr(pc, 0xE0112u, 0x00u); // 読みシフト
    pc98_bus_wr(pc, 0xE0113u, 0x00u); // 書きシフト
    pc98_bus_wr(pc, 0xE0114u, 0x00u); // C1
    pegc_reset(pc);
    pegc_write_word(pc, 0xA8000u, 0xFFFFu);
    check(pegc_page0[0] == 0xFFu && pegc_page0[15] == 0xFFu,
          "PEGC planar word 0xFFFF writes 16 pixels 0xFF");
    pegc_write_word(pc, 0xA8000u, 0x0000u);
    check(pegc_page0[0] == 0x00u && pegc_page0[15] == 0x00u,
          "PEGC planar word 0x0000 writes 16 pixels 0x00");
    pc98_bus_wr(pc, 0xE0104u, 0xF0u); // 上位 4 ビットを保護
    pegc_write_word(pc, 0xA8000u, 0xFFFFu);
    check(pegc_page0[0] == 0x0Fu, "PEGC planar plane mask 0xF0");
    check(pc98_bus_rd(pc, 0xE0110u) == 0x0Fu, "PEGC E0110 length readback");
    check(pc98_bus_rd(pc, 0xE0112u) == 0x00u, "PEGC E0112 read shift readback");
    pc98_bus_wr(pc, 0xE0104u, 0x00u);

    // パターン モード 1（1 パレット x 32 ピクセル）: 0xAA
    // E0120h 以降は 4 バイト単位（E0120, E0124, ... に 1 ピクセル）
    for (int i = 0; i < 32; i++)
        pc98_bus_wr(pc, (uint32_t)(0xE0120u + ((uint32_t)i * 4u)), 0xAAu);
    pc98_bus_wr(pc, 0xE0108u, 0xA0u); // ROP=0xA0 (S and P)
    pc98_bus_wr(pc, 0xE0109u, 0x91u); // bit8 CPU, bit12 ROP, bit15 mode 1
    pc98_bus_wr(pc, 0xE0104u, 0x00u);
    pc98_bus_wr(pc, 0xE0114u, 0x00u);
    pegc_reset(pc);
    pegc_write_word(pc, 0xA8000u, 0xFFFFu);
    check(pegc_page0[0] == 0xAAu && pegc_page0[15] == 0xAAu,
          "PEGC planar ROP 0xA0 with 1-palette pattern 0xAA");

    // 読み出し（VRAM-to-VRAM の比較）: 16 ピクセルが C1=0xAA
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x00u);
    pc98_bus_wr(pc, 0xE0114u, 0xAAu);
    pegc_reset(pc);
    check(pegc_read_word(pc, 0xA8000u) == 0xFFFFu,
          "PEGC planar read 16 pixels == C1");

    // パターン モード 0（8 プレーン x 32 ピクセル）: 0x55 = プレーン 0/2/4/6
    pc98_bus_wr(pc, 0xE0108u, 0xA0u);
    pc98_bus_wr(pc, 0xE0109u, 0x11u); // bit8, bit12, mode 0
    pc98_bus_wr(pc, 0xE0104u, 0x00u);
    pc98_bus_wr(pc, 0xE0114u, 0x00u);
    for (int plane = 0; plane < 8; plane++) {
        uint8_t v = ((plane & 1) == 0) ? 0xFFu : 0x00u;
        for (int b = 0; b < 4; b++)
            pc98_bus_wr(pc, (uint32_t)(0xE0120u + (uint32_t)(plane * 4 + b)), v);
    }
    pegc_reset(pc);
    pegc_write_word(pc, 0xA8000u, 0xFFFFu);
    check(pegc_page0[0] == 0x55u && pegc_page0[15] == 0x55u,
          "PEGC planar pattern mode 0 (8 planes x 32 pixels)");

    // VRAM-to-VRAM（読みでシフトバッファを満たし、書きで使う）
    for (int i = 0; i < 16; i++)
        pegc_page0[0x1000 + i] = (uint8_t)(0x10 + i);
    memset(&pegc_page0[0x2000], 0, 16);
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x00u);
    pc98_bus_wr(pc, 0xE0104u, 0x00u);
    pc98_bus_wr(pc, 0xE0110u, 0x0Fu);
    pc98_bus_wr(pc, 0xE0112u, 0x00u);
    pc98_bus_wr(pc, 0xE0113u, 0x00u);
    pegc_reset(pc);
    (void)pegc_read_word(pc, (0xA8000u + 0x200u)); // src 0x1000
    pegc_write_word(pc, (0xA8000u + 0x400u), 0xFFFFu); // dst 0x2000
    {
        bool ok = true;
        for (int i = 0; i < 16; i++) {
            if (pegc_page0[0x2000 + i] != (uint8_t)(0x10 + i))
                ok = false;
        }
        check(ok, "PEGC planar VRAM-to-VRAM copy");
    }

    // ブロック長 8: 8 ピクセルだけ書き、残りは元のまま
    for (int i = 0; i < 16; i++)
        pegc_page0[0x3000 + i] = (uint8_t)(0x20 + i);
    memset(&pegc_page0[0x4000], 0xEE, 16);
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x00u);
    pc98_bus_wr(pc, 0xE0110u, 0x07u); // 8 ピクセル
    pegc_reset(pc);
    (void)pegc_read_word(pc, (0xA8000u + 0x600u)); // src 0x3000
    pegc_write_word(pc, (0xA8000u + 0x800u), 0xFFFFu); // dst 0x4000
    {
        bool ok = true;
        for (int i = 0; i < 8; i++) {
            if (pegc_page0[0x4000 + i] != (uint8_t)(0x20 + i))
                ok = false;
        }
        for (int i = 8; i < 16; i++) {
            if (pegc_page0[0x4000 + i] != 0xEEu)
                ok = false;
        }
        check(ok, "PEGC planar block length 8");
    }

    // 読みシフト 8: ソースの 8..15 をデストの 0..7 に
    for (int i = 0; i < 16; i++)
        pegc_page0[0x5000 + i] = (uint8_t)(0x30 + i);
    memset(&pegc_page0[0x6000], 0, 16);
    pc98_bus_wr(pc, 0xE0110u, 0x0Fu);
    pc98_bus_wr(pc, 0xE0112u, 0x08u); // 読みシフト 8
    pc98_bus_wr(pc, 0xE0113u, 0x00u);
    pegc_reset(pc);
    (void)pegc_read_word(pc, (0xA8000u + 0xA00u)); // src 0x5000
    pegc_write_word(pc, (0xA8000u + 0xC00u), 0xFFFFu); // dst 0x6000
    {
        bool ok = true;
        for (int i = 0; i < 8; i++) {
            if (pegc_page0[0x6000 + i] != (uint8_t)(0x38 + i))
                ok = false;
        }
        for (int i = 8; i < 16; i++) {
            if (pegc_page0[0x6000 + i] != 0x00u)
                ok = false;
        }
        check(ok, "PEGC planar read shift 8");
    }

    // 書きシフト 8: ソースの 0..7 をデストの 8..15 に
    for (int i = 0; i < 16; i++)
        pegc_page0[0x7000 + i] = (uint8_t)(0x40 + i);
    memset(&pegc_page0[0x8000], 0, 16);
    pc98_bus_wr(pc, 0xE0110u, 0x0Fu);
    pc98_bus_wr(pc, 0xE0112u, 0x00u);
    pc98_bus_wr(pc, 0xE0113u, 0x08u); // 書きシフト 8
    pegc_reset(pc);
    (void)pegc_read_word(pc, (0xA8000u + 0xE00u)); // src 0x7000
    pegc_write_word(pc, (0xA8000u + 0x1000u), 0xFFFFu); // dst 0x8000
    {
        bool ok = true;
        for (int i = 0; i < 8; i++) {
            if (pegc_page0[0x8000 + i] != 0x00u)
                ok = false;
        }
        for (int i = 8; i < 16; i++) {
            if (pegc_page0[0x8000 + i] != (uint8_t)(0x40 + i - 8))
                ok = false;
        }
        check(ok, "PEGC planar write shift 8");
    }

    // E010A は読み出しの比較だけに効き、書き込みの条件には使わない
    for (int i = 0; i < 16; i++)
        pegc_page0[0x9000 + i] = 0xFFu;
    pc98_bus_wr(pc, 0xE010Au, 0x01u);
    pc98_bus_wr(pc, 0xE0104u, 0xFFu); // AP: 全プレーン保護
    pc98_bus_wr(pc, 0xE0114u, 0xAAu); // C1
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x01u); // CPU データ
    pc98_bus_wr(pc, 0xE0110u, 0x0Fu);
    pc98_bus_wr(pc, 0xE0112u, 0x00u);
    pc98_bus_wr(pc, 0xE0113u, 0x00u);
    pegc_reset(pc);
    pegc_write_word(pc, (0xA8000u + 0x1200u), 0xFFFFu); // dst 0x9000
    check(pegc_page0[0x9000] == 0xFFu,
          "PEGC E010A does not change write result");
    check(pc98_bus_rd(pc, 0xE010Au) == 0x01u, "PEGC E010A readback");
    // E010A=1 の読み出し比較: VRAM 0xAA と C1=0xAA は全ビット一致
    for (int i = 0; i < 16; i++)
        pegc_page0[0x9000 + i] = 0xAAu;
    pc98_bus_wr(pc, 0xE0104u, 0x00u);
    pc98_bus_wr(pc, 0xE0114u, 0xAAu);
    pc98_bus_wr(pc, 0xE0108u, 0x00u);
    pc98_bus_wr(pc, 0xE0109u, 0x00u);
    pegc_reset(pc);
    check(pegc_read_word(pc, (0xA8000u + 0x1200u)) == 0xFFFFu,
          "PEGC E010A read compare C1=0xAA");
    pc98_bus_wr(pc, 0xE010Au, 0x00u);
    pc98_bus_wr(pc, 0xE0104u, 0x00u);

    // RAM を 2 つのブロックに分ける（2026-12-09、実機の 4MB）: 境界の前後が
    // それぞれのブロックへ行くことを確かめる
    {
        uint8_t *ram4 = (uint8_t *)calloc(1, 4 * 1024 * 1024);
        uint8_t *tv2 = (uint8_t *)calloc(1, PC98_TVRAM_SIZE);
        uint8_t *gv2 = (uint8_t *)calloc(1, PC98_GVRAM_SIZE);
        uint8_t *rom2 = (uint8_t *)calloc(1, PC98_BIOS_ROM_SIZE);
        uint8_t *pcm2 = (uint8_t *)calloc(1, PC98_PCM86_FIFO_SIZE);
        pc98_machine_t *p2 = (pc98_machine_t *)calloc(1, sizeof(*p2));
        pc98_init(p2, ram4, 4 * 1024 * 1024, tv2, gv2, rom2, pcm2, true);
        pc98_set_ram_split(p2, ram4 + (3 * 1024 * 1024), 3 * 1024 * 1024);
        pc98_bus_wr(p2, 0x2FFFFFu, 0x5Au);
        pc98_bus_wr(p2, 0x300000u, 0xA5u);
        pc98_bus_wr(p2, 0x3FFFFFu, 0x3Cu);
        check(pc98_bus_rd(p2, 0x2FFFFFu) == 0x5Au, "split RAM below");
        check(pc98_bus_rd(p2, 0x300000u) == 0xA5u, "split RAM above");
        check(pc98_bus_rd(p2, 0x3FFFFFu) == 0x3Cu, "split RAM top");
        check(ram4[0x2FFFFF] == 0x5Au && ram4[0x300000] == 0xA5u,
              "split RAM blocks");
        free(p2);
        free(ram4);
        free(tv2);
        free(gv2);
        free(rom2);
        free(pcm2);
    }

    free(pc);
    free(ram);
    free(tvram);
    free(gvram);
    printf("pc98emu host tests: %d pass, %d fail\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
