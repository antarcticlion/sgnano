// usbpart.c（USB ストレージの区画の一覧）をホストで動かす（2026-10-09）。読み出しはディスクイメージのファイルへ、
// 完了の知らせは実機と同じく非同期（預かって主ループで行ってからコールバック）。
//   part <image>  -> "SCHEME n" と、区画ごとに "PART lba sectors fs mbr_type label"
// 借りたメモリ（app_alloc）がすべて返っていることも確かめる
#define __not_in_flash_func(f) f
#include "../../src/input/usbpart.c"
#include "../../src/input/msc512.c"   // 機器のセクタが 512 でないときの直し（2026-10-17）
#include "hostbs.h"
volatile uint32_t usbhost_last_mount_ms = 0xFFFF0000u;   // usbhost.c（実機）: ホストでは 0（ずっと前にマウントされた）（usbpart は「最後のマウントから 3 秒」を見るので、ずっと前の値にする）
bool tuh_msc_write10(uint8_t d, uint8_t l, void const *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) { (void)d; (void)l; (void)b; (void)lba; (void)n; (void)cb; (void)a; return false; }   // 区画の試験は読むだけ
#include <stdio.h>
#include <stdlib.h>

static FILE *img;
static usbmsc_t drive = { .connected = true, .daddr = 1, .lun = 0, .block_size = 512 };
const usbmsc_t *usbmsc_get(unsigned i) { return i == 0 ? &drive : NULL; }
static int outstanding;
void *app_alloc(size_t bytes, size_t align, const char *name) { (void)align; (void)name; outstanding++; return malloc(bytes); }
bool app_free(void *p) { if (p) outstanding--; free(p); return true; }
void *app_alloc_high(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }   // msc512 の受け場（2026-11-07）
// 区画の表は PSRAM の固定（返さない）から取る（2026-10-10）。ホストでは malloc で（数えない）
void *pmem_alloc(size_t bytes, size_t align, vmem_life_t life, const char *name) { (void)align; (void)life; (void)name; return malloc(bytes); }

static struct { bool on; void *buf; uint32_t lba, n; tuh_msc_complete_cb_t cb; uintptr_t arg; } op;
static unsigned reads;
bool tuh_msc_ready(uint8_t daddr) { (void)daddr; return !op.on; }
bool tuh_msc_read10(uint8_t d, uint8_t l, void *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) {
    (void)d; (void)l;
    if (op.on) { fprintf(stderr, "BUG: a second command while busy\n"); exit(3); }
    op.on = true; op.buf = b; op.lba = lba; op.n = n; op.cb = cb; op.arg = a;
    return true;
}

bool tuh_msc_read_capacity(uint8_t d, uint8_t l, scsi_read_capacity10_resp_t *r, tuh_msc_complete_cb_t cb, uintptr_t a) {
    (void)d; (void)l;
    r->last_lba = tu_htonl(drive.block_count - 1u); r->block_size = tu_htonl(host_bs());
    msc_csw_t csw = { .status = 0 };
    tuh_msc_complete_data_t cd = { .csw = &csw, .user_arg = a };
    return cb(1, &cd);                      // その場で印を立てる（処理は次の usbpart_poll）
}
bool tuh_msc_request_sense(uint8_t d, uint8_t l, void *r, tuh_msc_complete_cb_t cb, uintptr_t a) { (void)d; (void)l; (void)r; (void)cb; (void)a; return false; }
void usbata_bot_reset(uint8_t daddr) { (void)daddr; }
void usbmsc_set_capacity(unsigned i, uint32_t blocks, uint32_t bsize) { if (!i) { drive.block_count = blocks; drive.block_size = bsize; } }
void usbmsc_poll(void) {}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    img = fopen(argv[1], "rb");
    if (!img) return 2;
    fseek(img, 0, SEEK_END);
    drive.block_count = (uint32_t)(ftell(img) / host_bs()); drive.block_size = host_bs();
    for (unsigned guard = 0; guard < 1000; guard++) {
        usbpart_poll(true);                 // 届いた完了を処理し、次のコマンドを出す
        if (!op.on) { if (!usbpart_busy() && guard) break; continue; }
        op.on = false;
        reads++;
        memset(op.buf, 0, host_bs() * op.n);
        fseek(img, (long)op.lba * (long)host_bs(), SEEK_SET);
        const size_t r = fread(op.buf, host_bs(), op.n, img);
        msc_csw_t csw = { .status = r == op.n ? 0 : 1 };
        tuh_msc_complete_data_t cd = { .csw = &csw, .user_arg = op.arg };
        op.cb(1, &cd);
    }
    const usbpart_t *p; uint8_t scheme;
    const int n = usbpart_get(0, &p, &scheme);
    if (n < 0) { printf("NOT DONE\n"); return 1; }
    printf("SCHEME %s %d (reads %u)\n", scheme == PSCHEME_GPT ? "GPT" : scheme == PSCHEME_MBR ? "MBR" : "NONE", n, reads);
    for (int k = 0; k < n; k++)
        printf("PART %u %llu %s %02x %s\n", p[k].lba, (unsigned long long)p[k].sectors, usbpart_fs_name(p[k].fs), p[k].mbr_type,
               p[k].label[0] ? p[k].label : "-");
    if (outstanding) { printf("LEAK %d\n", outstanding); return 1; }
    return 0;
}
