// exFAT・NTFS（src/fs/）をホストで動かす（2026-10-09）。USB の読み出しはイメージのファイルへ（実機と同じく非同期: 頼まれたら預かり、
// 主ループで読んで完了を知らせる）。
//   fs <image> exfat|ntfs <part_lba> L <path>       一覧（"ENT D|F 大きさ 名前"）
//   fs <image> exfat|ntfs <part_lba> S <path>       ストリーム（2 回に 1 回止めて再開する。"STREAM 大きさ CRC32 エクステント数"）
//   fs <image> exfat <part_lba> W <path> <size> <seed>   書く（中身は seed からの擬似乱数。"WROTE 大きさ CRC32"）。2026-10-09
//   fs <image> exfat <part_lba> D <path>            消す（"DELETED"）
//   fs <image> exfat|ntfs <part_lba> A <path> <attr>     属性を変える（"ATTRS"）。2026-10-16
//   fs <image> exfat|ntfs <part_lba> AT <path> <attr> <mtime> <ctime> <atime>   属性と日時を変える（attr 0xFF・日時 0 はそのまま。"META"）
//   fs <image> exfat|ntfs <part_lba> T <utc>             書く日時の時計（1970 年からの秒。0 = 合わせていない = 既定の日時）
//   fs <image> exfat|ntfs <part_lba> X <path>            置き場の一覧（fs_extents）でイメージを直に読む（"EXT 大きさ 並び CRC32"。2026-10-24）
//   fs <image> exfat|ntfs <part_lba> LT <path>           属性と日時つきの一覧（"ENTT D|F 大きさ 属性 書いた 作った 開いた 名前"）
// 操作はいくつ並べてもよい（W・D は 3 つ、ほかは 2 つの引数）
// 借りたメモリがすべて返っていることも確かめる
#include "fs/fs_int.h"
#include "input/msc512.c"   // 機器のセクタが 512 でないときの直し（2026-10-17）
#include "hostbs.h"
#include "input/usbmsc.h"
#include "tusb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t clock_utc;              // T で決める時計（src/fs/fstime.h の rtc_now_utc）
uint32_t rtc_now_utc(void) { return clock_utc; }
static FILE *img;
static usbmsc_t drive = { .connected = true, .daddr = 1, .lun = 0, .block_size = 512 };
const usbmsc_t *usbmsc_get(unsigned i) { return i == 0 ? &drive : NULL; }
static int outstanding;
void *app_alloc(size_t n, size_t a, const char *name) { (void)a; (void)name; outstanding++; return calloc(1, n); }
bool app_free(void *p) { if (p) outstanding--; free(p); return true; }
void *app_alloc_psram(size_t n, size_t a, const char *name) { return app_alloc(n, a, name); }
void *app_alloc_psram_high(size_t n, size_t a, const char *name) { return app_alloc(n, a, name); }   // ホストでは向きを区別しない
void *app_alloc_psram_any(size_t n, size_t a, const char *name) { return app_alloc(n, a, name); }
void *app_alloc_high(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }   // 同じく（2026-10-31）
bool app_sram_reclaim(void) { return false; }   // ホストでは返すものが無い（2026-10-31）
size_t app_sram_largest(void) { return (size_t)-1; }   // ホストでは SRAM の制限が無い（2026-11-05）
bool app_free_psram(void *p) { return app_free(p); }
uint32_t video_app_us_left(void) { return 100000u; }
void usbata_bot_reset(uint8_t d) { (void)d; }

static struct { bool on, write; void *buf; uint32_t lba, n; tuh_msc_complete_cb_t cb; uintptr_t arg; } op;
static unsigned writes;
static unsigned reads;
bool tuh_msc_ready(uint8_t d) { (void)d; return !op.on; }
bool tuh_msc_read10(uint8_t d, uint8_t l, void *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) {
    (void)d; (void)l;
    if (op.on) { fprintf(stderr, "BUG: a second command while busy\n"); exit(3); }
    op.on = true; op.buf = b; op.lba = lba; op.n = n; op.cb = cb; op.arg = a;
    return true;
}
bool tuh_msc_write10(uint8_t d, uint8_t l, void const *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) {
    (void)d; (void)l;
    if (op.on) { fprintf(stderr, "BUG: a second command while busy\n"); exit(3); }
    op.on = true; op.write = true; op.buf = (void *)b; op.lba = lba; op.n = n; op.cb = cb; op.arg = a;
    return true;
}
static void run_io(void) {
    if (!op.on) return;
    op.on = false;
    size_t r;
    fseek(img, (long)op.lba * (long)host_bs(), SEEK_SET);
    if (op.write) {
        op.write = false; writes++;
        if (op.lba + op.n > drive.block_count) { fprintf(stderr, "BUG: write past the end\n"); exit(3); }
        r = fwrite(op.buf, host_bs(), op.n, img);
    } else {
        reads++;
        memset(op.buf, 0, host_bs() * op.n);
        r = fread(op.buf, host_bs(), op.n, img);
    }
    msc_csw_t csw = { .status = r == op.n ? 0 : 1 };
    tuh_msc_complete_data_t cd = { .csw = &csw, .user_arg = op.arg };
    op.cb(1, &cd);
}

static uint32_t crc32_update(uint32_t c, const uint8_t *p, uint32_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}

static bool done, ok, paused;
static uint32_t st_size, st_n, st_crc, st_calls;
static void ldone(bool k, const char *why) { done = true; ok = k; if (!k) printf("ERR %s\n", why ? why : "?"); }
static void s_start(uint32_t size) { st_size = size; st_n = 0; st_crc = 0; st_calls = 0; }
static int s_data(const uint8_t *p, uint32_t n) {
    st_crc = crc32_update(st_crc, p, n); st_n += n;
    if (++st_calls & 1u) { paused = true; return 2; }       // わざと止める（主ループから再開する）
    return 1;
}
static void s_end(bool k) { done = true; ok = k; }

// 書く中身: seed からの擬似乱数。引き取りは大きさをばらばらに、ときどき「まだ無い」（0）を返す
static uint32_t w_rng, w_left, w_crc, w_calls;
static uint32_t rnd(uint32_t *s) { *s = *s * 1103515245u + 12345u; return *s >> 8; }
static uint32_t pull(uint8_t *dst, uint32_t max) {
    if (++w_calls % 5u == 0) return 0;
    uint32_t n = 1u + w_calls * 7919u % 9000u;
    if (n > max) n = max;
    if (n > w_left) n = w_left;
    for (uint32_t i = 0; i < n; i++) dst[i] = (uint8_t)rnd(&w_rng);
    w_crc = crc32_update(w_crc, dst, n); w_left -= n;
    return n;
}
static void wdone(bool k, const char *why) { done = true; ok = k; if (!k) printf("ERR %s\n", why ? why : "?"); }
static const usbfat_stream_t scb = { s_start, s_data, s_end };

static bool spin(fsvol_t *v) {
    for (unsigned g = 0; g < 2000000u; g++) {
        fs_poll();
        if (paused) { paused = false; fs_stream_resume(v); }
        run_io();
        if (done) return true;
        if (!fs_busy(v) && !op.on && fs_ready(v) && !done && g > 2) { /* 待ち */ }
    }
    printf("ERR stuck\n");
    return false;
}

int main(int argc, char **argv) {
    if (argc < 6) return 2;
    img = fopen(argv[1], "r+b");
    if (!img) return 2;
    fseek(img, 0, SEEK_END);
    drive.block_count = (uint32_t)(ftell(img) / host_bs()); drive.block_size = host_bs();
    const int type = !strcmp(argv[2], "exfat") ? FSV_EXFAT : FSV_NTFS;
    fsvol_t *v = fs_open(0, 0, (uint32_t)strtoul(argv[3], NULL, 0), type);
    if (!v) { printf("ERR open\n"); return 1; }
    for (unsigned g = 0; g < 100000u && !fs_ready(v) && !fs_error(v); g++) { fs_poll(); run_io(); }
    if (!fs_ready(v)) { printf("ERR mount: %s\n", fs_error(v) ? fs_error(v) : "?"); return 1; }
    printf("LABEL %s\n", fs_label(v));
    int rc = 0;
    for (int i = 4; i + 1 < argc; i += 2) {
        done = ok = false;
        if (!strcmp(argv[i], "W") && i + 3 < argc) {
            const uint32_t size = (uint32_t)strtoul(argv[i + 2], NULL, 0);
            w_rng = (uint32_t)strtoul(argv[i + 3], NULL, 0); w_left = size; w_crc = 0; w_calls = 0;
            if (!fs_write(v, argv[i + 1], size, pull, wdone)) { printf("ERR busy\n"); rc = 1; i += 2; continue; }
            if (!spin(v) || !ok) rc = 1;
            else if (w_left) { printf("ERR %u bytes not taken\n", w_left); rc = 1; }
            else printf("WROTE %u %08x\n", size, w_crc);
            i += 2; fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "M")) {                        // フォルダを作る（2026-10-11）
            if (!fs_mkdir(v, argv[i + 1], wdone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) rc = 1; else printf("MADE\n");
            fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "R") && i + 2 < argc) {        // 名前を変える: R パス 新しい名前
            if (!fs_rename(v, argv[i + 1], argv[i + 2], wdone)) { printf("ERR busy\n"); rc = 1; i++; continue; }
            if (!spin(v) || !ok) rc = 1; else printf("RENAMED\n");
            i++; fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "A") && i + 2 < argc) {        // 属性を変える: A パス 印
            if (!fs_set_attr(v, argv[i + 1], (uint8_t)strtoul(argv[i + 2], NULL, 0), wdone)) { printf("ERR busy\n"); rc = 1; i++; continue; }
            if (!spin(v) || !ok) rc = 1; else printf("ATTRS\n");
            i++; fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "AT") && i + 5 < argc) {      // 属性と日時を変える
            if (!fs_set_meta(v, argv[i + 1], (uint8_t)strtoul(argv[i + 2], NULL, 0), (uint32_t)strtoul(argv[i + 3], NULL, 0),
                             (uint32_t)strtoul(argv[i + 4], NULL, 0), (uint32_t)strtoul(argv[i + 5], NULL, 0), wdone)) { printf("ERR busy\n"); rc = 1; i += 4; continue; }
            if (!spin(v) || !ok) rc = 1; else printf("META\n");
            i += 4; fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "T")) { clock_utc = (uint32_t)strtoul(argv[i + 1], NULL, 0); continue; }
        if (!strcmp(argv[i], "X")) {                        // 置き場の一覧（2026-10-24、fs_extents）: イメージをその LBA から直に読む。"EXT 大きさ 並び CRC32"
            static usbfat_extent_t ext[1024];
            usbfat_extents_t res;
            if (!fs_extents(v, argv[i + 1], &res, ext, 1024, wdone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) { printf("ERR extents: %s\n", fs_error(v) ? fs_error(v) : "?"); rc = 1; continue; }
            uint32_t crc = 0, left = res.size;
            static uint8_t sec[512];
            for (unsigned k = 0; k < res.n && left; k++)
                for (uint32_t s = 0; s < ext[k].secs && left; s++) {
                    fseek(img, (long)(ext[k].lba + s) * 512L, SEEK_SET);
                    if (fread(sec, 1, 512, img) != 512) { printf("ERR short image\n"); rc = 1; left = 0; break; }
                    const uint32_t m = left < 512u ? left : 512u;
                    crc = crc32_update(crc, sec, m); left -= m;
                }
            printf("EXT %u %u %08x\n", res.size, res.n, crc);
            fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "XW") && i + 2 < argc) {      // 置き場の一覧を聞いて、イメージへ直に書く（実機の rbfs_ra_write と同じ、2026-11-15）: XW パス 種。"XWROTE 大きさ CRC32"
            static usbfat_extent_t ext[1024];
            usbfat_extents_t res;
            const uint32_t seed = (uint32_t)strtoul(argv[i + 2], NULL, 0);
            if (!fs_extents(v, argv[i + 1], &res, ext, 1024, wdone)) { printf("ERR busy\n"); rc = 1; i++; continue; }
            if (!spin(v) || !ok) { printf("ERR extents: %s\n", fs_error(v) ? fs_error(v) : "?"); rc = 1; i++; continue; }
            uint32_t crc = 0, left = res.size, rng = seed;
            static uint8_t sec[512];
            for (unsigned k = 0; k < res.n && left; k++)
                for (uint32_t s2 = 0; s2 < ext[k].secs && left; s2++) {
                    const uint32_t m = left < 512u ? left : 512u;
                    for (uint32_t b = 0; b < 512u; b++) { rng = rng * 1103515245u + 12345u; sec[b] = (uint8_t)(rng >> 16); }
                    fseek(img, (long)(ext[k].lba + s2) * 512L, SEEK_SET);
                    if (fwrite(sec, 1, 512, img) != 512) { printf("ERR short image\n"); rc = 1; left = 0; break; }
                    crc = crc32_update(crc, sec, m); left -= m;
                }
            fflush(img);
            printf("XWROTE %u %u %08x\n", res.size, res.n, crc);
            i++; fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "D")) {
            if (!fs_delete(v, argv[i + 1], wdone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) rc = 1; else printf("DELETED\n");
            fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "F")) {                        // 空き容量（2026-10-18）: "FREE バイト数"
            if (!fs_free(v, wdone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) { printf("ERR free: %s\n", fs_error(v) ? fs_error(v) : "?"); rc = 1; continue; }
            printf("FREE %llu\n", (unsigned long long)fs_free_result(v));
            fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "LT")) {
            usbfat_dirent_t ents[256]; char pool[16384];
            usbfat_list_t lst = { .ents = ents, .max = 256, .pool = pool, .pool_size = sizeof pool };
            if (!fs_list(v, argv[i + 1], &lst, ldone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) { rc = 1; continue; }
            for (unsigned k = 0; k < lst.n; k++)
                printf("ENTT %c %u %02x %u %u %u %s\n", (ents[k].attr & USBFAT_ATTR_DIR) ? 'D' : 'F', ents[k].size, ents[k].attr,
                       ents[k].mtime, ents[k].ctime, ents[k].atime, pool + ents[k].name_off);
            fflush(stdout); continue;
        }
        if (!strcmp(argv[i], "L")) {
            usbfat_dirent_t ents[256]; char pool[16384];
            usbfat_list_t lst = { .ents = ents, .max = 256, .pool = pool, .pool_size = sizeof pool };
            if (!fs_list(v, argv[i + 1], &lst, ldone)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v) || !ok) { rc = 1; continue; }
            for (unsigned k = 0; k < lst.n; k++)
                printf("ENT %c %u %s\n", (ents[k].attr & USBFAT_ATTR_DIR) ? 'D' : 'F', ents[k].size, pool + ents[k].name_off);
        } else if (!strcmp(argv[i], "S")) {
            if (!fs_stream(v, argv[i + 1], &scb)) { printf("ERR busy\n"); rc = 1; continue; }
            if (!spin(v)) { rc = 1; continue; }
            if (ok) printf("STREAM %u %08x %u\n", st_n, st_crc, v->n_ext);
            else { printf("ERR stream: %s\n", fs_error(v) ? fs_error(v) : "?"); rc = 1; }
        }
    }
    fs_close(v);
    if (outstanding != 3) { printf("LEAK %d (cache 3 expected)\n", outstanding); rc = 1; }   // キャッシュの 3 つは持ったまま
    printf("READS %u WRITES %u\n", reads, writes);
    return rc;
}
