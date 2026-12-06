// 時刻を S: に残す部品（src/app/rtcsave.c・rtc.c）をホストで試す（2026-11-16、scripts/test_rtcsave.py）。
// S: のフラッシュは 3 クラスタ（TIMEIDX・TIME1・TIME2）だけをまねる: 書くのは 1 -> 0 だけ、0 -> 1 が要れば消して（0xFF）から、消した回数を数える
// （本物の sysdisk の write_block と同じ決まり）。1 回の実行 = 1 回の起動で、像はファイルに残して起動をまたぐ。
//   rt <像> new                     消した S:（ファイルは無い）
//   rt <像> boot                    起動: ファイルが無ければ作る・残した時刻から戻す（"BOOT restored <utc_s>" か "BOOT none"）
//   rt <像> set <utc_s>             手で合わせて書くまで回す
//   rt <像> run <分>                15 分ごとの書き込みを、分だけ時間を進めて回す
//   rt <像> half <utc_s>            手で合わせ、時刻のファイルを書いたところで電源が切れる（インデックスは書かない）
//   rt <像> tear <0|1|2> <バイト>   そのファイルの次の空きに、書きかけの記録（頭の <バイト> だけ）を置く
//   rt <像> dump                    記録の数と消した回数
#include "app/rtcsave.h"
#include "app/rtc.h"
#include "ruby/rbfs.h"
#include "storage/sysdisk.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t host_now_us = 5000000u;
typedef struct { uint8_t blk[3][4096]; uint8_t made[3]; uint32_t erases[3], programs[3]; } img_t;
static img_t I;
static const char *const NAMES[3] = { "SystemSettings/TIMEIDX.DAT", "SystemSettings/TIME1.DAT", "SystemSettings/TIME2.DAT" };
static const uint32_t LBA[3] = { 24u, 32u, 40u };
static int which_lba(uint32_t lba) { for (int i = 0; i < 3; i++) if (LBA[i] == lba) return i; return -1; }
static int which_path(const char *p) { for (int i = 0; i < 3; i++) if (strstr(p, NAMES[i])) return i; return -1; }

bool sysdisk_ready(void) { return true; }
bool sysdisk_busy(void) { return false; }
bool sysdisk_find(const char *path, uint32_t *lba, uint32_t *size) { const int i = which_path(path); if (i < 0 || !I.made[i]) return false; *lba = LBA[i]; *size = 4096u; return true; }
void sysdisk_read_block(uint32_t lba, uint8_t *dst) { const int i = which_lba(lba); if (i >= 0) memcpy(dst, I.blk[i], 4096u); else memset(dst, 0xFF, 4096u); }
static void flash_write(int i, const uint8_t *src) {                  // write_block と同じ: 同じなら書かない・1 -> 0 だけなら消さない
    bool same = true, prog = true;
    for (unsigned k = 0; k < 4096u; k++) { if (I.blk[i][k] != src[k]) same = false; if ((I.blk[i][k] & src[k]) != src[k]) prog = false; }
    if (same) return;
    if (!prog) { memset(I.blk[i], 0xFF, 4096u); I.erases[i]++; }
    for (unsigned k = 0; k < 4096u; k++) I.blk[i][k] &= src[k];
    I.programs[i]++;
}
bool sysdisk_io(bool write, uint32_t lba, uint32_t n, uint8_t *p, sysdisk_done_fn done) {
    const int i = which_lba(lba);
    if (!write || i < 0 || n != 8u) return false;
    flash_write(i, p);
    if (done) done(true);
    return true;
}
const char *rbfs_strerror(rbfs_err_t e) { return e ? "error" : "ok"; }
rbfs_err_t rbfs_stat(const char *p, bool *d, uint32_t *s) { const int i = which_path(p); if (i < 0 || !I.made[i]) return RBFS_ENOENT; *d = false; *s = 4096u; return RBFS_OK; }
rbfs_err_t rbfs_read(const char *p, uint8_t *b, uint32_t n, uint32_t *got) { (void)p; (void)b; (void)n; *got = 0; return RBFS_EIO; }
rbfs_err_t rbfs_write(const char *p, const uint8_t *b, uint32_t n) { const int i = which_path(p); if (i < 0 || n != 4096u) return RBFS_EIO; flash_write(i, b); I.made[i] = 1; return RBFS_OK; }
void rbfs_finish(void) {}

static void pump(unsigned n) { for (unsigned k = 0; k < n; k++) { host_now_us += 20000u; rtcsave_app_time(); if (rtcsave_want_create()) rtcsave_create_work(); } }
static void load(const char *f) { FILE *fp = fopen(f, "rb"); if (!fp || fread(&I, sizeof I, 1, fp) != 1) { fprintf(stderr, "cannot read %s\n", f); exit(2); } fclose(fp); }
static void save(const char *f) { FILE *fp = fopen(f, "wb"); if (!fp || fwrite(&I, sizeof I, 1, fp) != 1) exit(2); fclose(fp); }
static unsigned records(int i) { unsigned n = 0; for (unsigned r = 0; r < 128u; r++) { bool ff = true; for (unsigned k = 0; k < 32u; k++) if (I.blk[i][r * 32u + k] != 0xFF) ff = false; if (!ff) n++; } return n; }

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const char *img = argv[1], *cmd = argv[2];
    if (!strcmp(cmd, "new")) { memset(&I, 0, sizeof I); memset(I.blk, 0xFF, sizeof I.blk); save(img); return 0; }
    load(img);
    rtcsave_boot();                                        // どのコマンドも起動から
    if (rtcsave_want_create()) rtcsave_create_work();
    if (!strcmp(cmd, "boot")) {
        if (rtc_valid()) printf("BOOT restored %llu\n", (unsigned long long)(rtc_utc_us() / 1000000u)); else printf("BOOT none\n");
    } else if (!strcmp(cmd, "set") && argc > 3) {
        rtc_set_manual((uint64_t)strtoull(argv[3], NULL, 10) * 1000000u);
        pump(20);
    } else if (!strcmp(cmd, "run") && argc > 3) {
        const unsigned minutes = (unsigned)atoi(argv[3]);
        for (unsigned m = 0; m < minutes; m++) { host_now_us += 60000000u; pump(3); }
    } else if (!strcmp(cmd, "half") && argc > 3) {
        rtc_set_manual((uint64_t)strtoull(argv[3], NULL, 10) * 1000000u);
        host_now_us += 20000u; rtcsave_app_time();         // 時刻のファイルを書く（インデックスの前で止める）
    } else if (!strcmp(cmd, "tear") && argc > 4) {
        const int i = atoi(argv[3]); const unsigned nb = (unsigned)atoi(argv[4]);
        unsigned r = 0; while (r < 128u && I.blk[i][r * 32u] != 0xFF) r++;
        for (unsigned k = 0; k < nb && k < 32u && r < 128u; k++) I.blk[i][r * 32u + k] = (uint8_t)(0x5A ^ k);   // 半端な中身（CRC は合わない）
    } else if (!strcmp(cmd, "dump")) {
        printf("DUMP records %u %u %u erases %u %u %u\n", records(0), records(1), records(2), I.erases[0], I.erases[1], I.erases[2]);
    } else return 2;
    save(img);
    return 0;
}
