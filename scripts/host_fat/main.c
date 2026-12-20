// usbfat.c（FAT の読み書き）をホストで動かす。USB メモリの読み書きはディスクイメージのファイルへ。
// 完了の知らせは実機と同じく非同期（読み書きを預かり、主ループで行ってからコールバックを呼ぶ）。
//   fat <image> [w PATH SIZE SEED | m PATH | r PATH | f]...
//   w = 書く、m = フォルダを作る、r = パスで読んで大きさと CRC32 を出す、d PATH = 消す、n PATH NEWNAME = 名前を変える、
//   f = 失敗を期待（直前の w / m / d / n）、l EXT N = 拡張子で選んで N 番目を読む（名前・大きさ・CRC32 を出す）、
//   b = いちばん大きいファイルを読む（usbfat_read_largest。名前はログに出る）
//   L PATH = 一覧（"ENT <D|F> 大きさ 名前" を1行ずつ。PATH が "/" ならルート）、
//   S PATH = ストリーム読み出し（2回に1回止めて再開する。"STREAM 大きさ CRC32"）、
//   E PATH = 同じく、止めたらすぐ（受け手の中で）再開する（止める予約がまだ効いていない間の再開）、
//   s PATH SIZE SEED [f] = 流し書き（usbfat_write_stream、2026-10-09）。中身は w と同じ。引き取りは大きさをばらばらに、
//   ときどき「まだ無い」を返し、機器もときどき塞がっている（出し直しの道を通す）。
//   C N = 1回の読み出しの上限（usbfat_chunk_limit）、P LBA = 区画の先頭を指定する（usbfat_use_part_lba）
//   a PATH ATTR [f] = 属性を変える（usbfat_set_attr、2026-10-16）、T UTC = 書く日時の時計（1970 年からの秒。0 = 既定の日時）、
//   t PATH ATTR MTIME CTIME ATIME [f] = 属性と日時を変える（usbfat_set_meta。ATTR 0xFF・日時 0 はそのまま）、
//   X PATH = 置き場の一覧（usbfat_extents）を作り、usbfat_raw_read で読んで "EXT 大きさ 並びの数 CRC32"（2026-10-24）
//   LT PATH = 属性と日時つきの一覧（"ENTT <D|F> 大きさ 属性 書いた 作った 開いた 名前"）
//   HOST_SYSDISK: DF = デフラグ、EF = エンフラグ、DZ = 空きの 0 クリア、DS = 空きの数（2026-11-02）
//   【2026-10-24】fat -S FLASH ... = システムのドライブ S:（src/storage/sysdisk.c を別に組んでつなぐ。HOST_SYSDISK）。FLASH は 4MB の
//   フラッシュの像（無ければ消した状態 = 0xFF から。起動の確かめ・フォーマットをしてから）。終わりに像へ書き戻し、"SYSSTATS ..." を出す。
//   消さずに 0 -> 1 へ書こうとしたら誤り（実機のフラッシュと同じ決まり）
// 操作のたびに、借りたメモリ（app_alloc）がすべて返っていることも確かめる
#include "../../src/input/usbfat.c"
#include "../../src/input/msc512.c"   // 機器のセクタが 512 でないときの直し（2026-10-17）
#include "hostbs.h"
#include <stdlib.h>

static uint32_t clock_utc;              // T で決める時計（src/fs/fstime.h の rtc_now_utc）
uint32_t rtc_now_utc(void) { return clock_utc; }
static FILE *img;
static usbmsc_t drive = { .connected = true, .daddr = 1, .lun = 0, .block_size = 512 };
const usbmsc_t *usbmsc_get(unsigned i) { return i == 0 ? &drive : NULL; }
static int outstanding;                 // 返していない app_alloc の数
void *app_alloc(size_t bytes, size_t align, const char *name) { (void)align; (void)name; outstanding++; return malloc(bytes); }
bool usbufi_block_ready(uint8_t *daddr) { (void)daddr; return false; }     // フロッピーの経路はここでは使わない
bool usbufi_block_io(bool write, uint32_t lba, uint32_t n, uint8_t *buf, void (*done)(bool ok)) {
    (void)write; (void)lba; (void)n; (void)buf; (void)done; return false;
}
bool app_free(void *p) { if (p) outstanding--; free(p); return true; }
void usbata_bot_reset(uint8_t daddr) { (void)daddr; }    // 時間切れの立て直し（ホストでは起きない）

static struct { bool on, write; void *buf; uint32_t lba, n; tuh_msc_complete_cb_t cb; uintptr_t arg; } op;
static unsigned busy_every, busy_calls;  // 0 でなければ、その回数に 1 回「塞がっている」と答える（ほかの読み手がいるふり）
bool tuh_msc_ready(uint8_t daddr) { (void)daddr; if (busy_every && ++busy_calls % busy_every == 0) return false; return !op.on; }
static bool queue(bool write, void *buf, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) {
    if (op.on) { fprintf(stderr, "BUG: a second command while busy\n"); exit(3); }
    op.on = true; op.write = write; op.buf = buf; op.lba = lba; op.n = n; op.cb = cb; op.arg = a;
    return true;
}
bool tuh_msc_read10(uint8_t d, uint8_t l, void *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) { (void)d; (void)l; return queue(false, b, lba, n, cb, a); }
bool tuh_msc_write10(uint8_t d, uint8_t l, void const *b, uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t a) { (void)d; (void)l; return queue(true, (void *)b, lba, n, cb, a); }

#ifdef HOST_SYSDISK
#include "storage/sysdisk.h"
#ifdef SGNANO_SYSDISK_DYNAMIC
static uint8_t *flashmem;
static uint32_t *flash_erases;
static uint32_t flashmem_bytes;
#else
static uint8_t flashmem[SYSDISK_BYTES];
static uint32_t flash_erases[SYSDISK_BYTES / SYSDISK_BLOCK];
#define flashmem_bytes SYSDISK_BYTES
#endif
static uint32_t flash_bad;
const uint8_t *sysdisk_flash_map(uint32_t off) { return flashmem + off; }
void sysdisk_flash_read(uint32_t off, uint8_t *dst, uint32_t n) { memcpy(dst, flashmem + off, n); }
void sysdisk_flash_erase_block(uint32_t off) { memset(flashmem + off, 0xFF, SYSDISK_BLOCK); flash_erases[off / SYSDISK_BLOCK]++; }
void sysdisk_flash_program_block(uint32_t off, const uint8_t *src) {
    for (uint32_t i = 0; i < SYSDISK_BLOCK; i++) {
        if ((flashmem[off + i] & src[i]) != src[i]) flash_bad++;   // 消していない所の 0 を 1 にしようとした
        flashmem[off + i] &= src[i];
    }
}
static bool sys_mode;
#endif
// 分割と結合（2026-10-24、src/filer/fsplit.c）: SPL PATH SIZE = 分ける、JOI PATH.001 = つなぐ（"SPLITJOIN ok|failed 数 訳"）
#define FSPLIT_HOST 1
#include "fs/fsvol.h"
// exFAT・NTFS の道は、ここでは使わない（filer_drive_lookup がいつも FAT を返す）
fsvol_t *fs_vol(unsigned s) { (void)s; return NULL; }
fsvol_t *fs_open(unsigned s, unsigned m, uint32_t l, int t) { (void)s; (void)m; (void)l; (void)t; return NULL; }
void fs_close(fsvol_t *v) { (void)v; }
bool fs_vol_is(const fsvol_t *v, unsigned m, uint32_t l) { (void)v; (void)m; (void)l; return false; }
const char *fs_error(const fsvol_t *v) { (void)v; return "no fs"; }
bool fs_ready(const fsvol_t *v) { (void)v; return false; }
bool fs_busy(const fsvol_t *v) { (void)v; return false; }
void fs_cancel(fsvol_t *v) { (void)v; }
bool fs_extents(fsvol_t *v, const char *p, usbfat_extents_t *r, usbfat_extent_t *e, unsigned m, usbfat_write_done_fn d) { (void)v; (void)p; (void)r; (void)e; (void)m; (void)d; return false; }
bool fs_write(fsvol_t *v, const char *p, uint64_t s, fs_pull_fn pl, usbfat_write_done_fn d) { (void)v; (void)p; (void)s; (void)pl; (void)d; return false; }
bool fs_delete(fsvol_t *v, const char *p, usbfat_write_done_fn d) { (void)v; (void)p; (void)d; return false; }
bool fs_rename(fsvol_t *v, const char *p, const char *n, usbfat_write_done_fn d) { (void)v; (void)p; (void)n; (void)d; return false; }
#include "filer/filer.h"
bool filer_drive_lookup(char letter, filer_drive_t *out) { (void)letter; memset(out, 0, sizeof *out); out->ready = true; out->type = FDRV_FAT_MSC; return true; }
void *app_alloc_psram(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }
void *app_alloc_psram_high(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }   // ホストでは向きを区別しない
void *app_alloc_psram_any(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }
void *app_alloc_high(size_t b, size_t a, const char *n) { return app_alloc(b, a, n); }   // 同じく（2026-10-31）
bool app_sram_reclaim(void) { return false; }   // ホストでは返すものが無い（2026-10-31）
size_t app_sram_largest(void) { return (size_t)-1; }   // ホストでは SRAM の制限が無い（2026-11-05）
bool app_free_psram(void *p) { return app_free(p); }
void *vmem_alloc(size_t b, size_t a, vmem_life_t life, const char *n) { (void)life; return app_alloc(b, a, n); }
bool vmem_free(void *p) { return app_free(p); }
static bool fb_vis;
static bool vga_fb_visible(void) { return fb_vis; }
static void vga_set_fb_visible(bool v) { fb_vis = v; }
#include "../../src/filer/fsplit.c"
static void (*between_ops)(void);       // 読み書きを1つ終えるたびに呼ぶ（競合を作るため）
static void run(void) {
#ifdef HOST_SYSDISK
    if (sys_mode) {                     // アプリ時間の代わり: 操作が終わり、書き溜めを書き出すまで回す
        for (unsigned guard = 0; guard < 10000000u && (busy || sysdisk_busy()); guard++) sysdisk_app_time();
        return;
    }
#endif
    while (op.on) {
        if (between_ops) between_ops();
        op.on = false;
        fseek(img, (long)op.lba * (long)host_bs(), SEEK_SET);
        size_t r = op.write ? fwrite(op.buf, host_bs(), op.n, img) : fread(op.buf, host_bs(), op.n, img);
        msc_csw_t csw = { .status = r == op.n ? 0 : 1 };
        tuh_msc_complete_data_t cd = { .csw = &csw, .user_arg = op.arg };
        op.cb(1, &cd);
    }
}

static bool done_flag, done_ok;
// 流し書きの出し元（中身は w と同じ式）
static uint32_t ps_size, ps_seed, ps_off, ps_calls;
static uint32_t ps_pull(uint8_t *dst, uint32_t max) {
    if (++ps_calls % 4u == 0) return 0;                       // まだ無い
    uint32_t n = 1u + ps_calls * 7919u % 3000u;
    if (n > max) n = max;
    if (n > ps_size - ps_off) n = ps_size - ps_off;
    for (uint32_t i = 0; i < n; i++) { const uint32_t k = ps_off + i; dst[i] = (uint8_t)((k * ps_seed + (k >> 9) + ps_seed) & 255u); }
    ps_off += n;
    return n;
}
static void wdone(bool ok, const char *why) { (void)why; done_flag = true; done_ok = ok; }
static uint8_t *alloc_file(uint32_t size) { return malloc(size); }
static void ldone(bool ok, uint8_t *data, uint32_t size, const char *name) {
    done_flag = true; done_ok = ok;
    if (ok) printf("READ %u %08x %s\n", size, crc32_update(0, data, size), name);
    free(data);
}

static uint32_t st_crc, st_n, st_size, st_calls;
static bool st_paused, st_early;
static void st_start(uint32_t size) { st_size = size; st_crc = 0; st_n = 0; st_calls = 0; }
static int st_data(const uint8_t *p, uint32_t n) {
    st_crc = crc32_update(st_crc, p, n); st_n += n;
    if (++st_calls & 1u) {
        if (st_early) { st_paused = true; return 2; }         // 次の読み書き（FAT の読み出しなど）の前に再開する
        st_paused = true; return 2;                           // わざと止める（主ループから再開する）
    }
    return 1;
}
static void st_end(bool ok) { done_flag = true; done_ok = ok; }
// 止める予約が立ったあと、次の読み書きを始める前に再開する（実機: 大きいクラスタで次の FAT を読んでいる間に再開が来た）
static void early_resume(void) { if (st_paused) { st_paused = false; usbfat_stream_resume(); } }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
#ifdef HOST_SYSDISK
    const char *flash_path = NULL;
    if (!strcmp(argv[1], "-S") && argc >= 3) {
        sys_mode = true; flash_path = argv[2];
#ifdef SGNANO_SYSDISK_DYNAMIC
        const char *env_sz = getenv("SYSDISK_TEST_BYTES");
        uint32_t req = env_sz ? (uint32_t)strtoul(env_sz, NULL, 0) : (15u * 1024u * 1024u);
        sysdisk_configure(0x00100000u, req);
        flashmem_bytes = SYSDISK_BYTES;
        flashmem = malloc(flashmem_bytes);
        flash_erases = calloc(flashmem_bytes / SYSDISK_BLOCK, sizeof(uint32_t));
        if (!flashmem || !flash_erases) { fprintf(stderr, "oom\n"); return 2; }
#endif
        memset(flashmem, 0xFF, flashmem_bytes);
        FILE *f = fopen(flash_path, "rb");
        if (f) { if (fread(flashmem, 1, flashmem_bytes, f) != flashmem_bytes) { fprintf(stderr, "short flash image\n"); return 2; } fclose(f); }
        sysdisk_init();
        if (!sysdisk_ready()) { fprintf(stderr, "sysdisk did not get ready\n"); return 1; }
        usbfat_use_msc(USBFAT_SYS);
        argv++; argc--;
    } else
#endif
    {
    img = fopen(argv[1], "r+b");
    if (img) { fseek(img, 0, SEEK_END); drive.block_size = host_bs(); drive.block_count = (uint32_t)(ftell(img) / host_bs()); }   // 2026-10-17
    if (!img) return 2;
    }
    int rc = 0;
    for (int i = 2; i < argc; ) {
        done_flag = false;
        if (!strcmp(argv[i], "W")) {                // W PATH LOCAL = ローカルのファイルの中身をそのまま書く（2026-11-02）
            FILE *lf = fopen(argv[i + 2], "rb");
            if (!lf) { fprintf(stderr, "cannot open %s\n", argv[i + 2]); return 2; }
            fseek(lf, 0, SEEK_END); const long n = ftell(lf); fseek(lf, 0, SEEK_SET);
            uint8_t *data = malloc(n > 0 ? (size_t)n : 1u);
            if (!data || (n > 0 && fread(data, 1, (size_t)n, lf) != (size_t)n)) { fclose(lf); free(data); return 2; }
            fclose(lf);
            if (!usbfat_write_file(argv[i + 1], data, (uint32_t)n, wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "W %s did not finish\n", argv[i + 1]); free(data); return 1; }
            printf("WRITE %s %s\n", argv[i + 1], done_ok ? "ok" : "failed");
            free(data);
            i += 3;
        } else if (!strcmp(argv[i], "w")) {
            const char *name = argv[i + 1];
            const uint32_t size = (uint32_t)strtoul(argv[i + 2], NULL, 0), seed = (uint32_t)strtoul(argv[i + 3], NULL, 0);
            uint8_t *data = malloc(size ? size : 1);
            for (uint32_t k = 0; k < size; k++) data[k] = (uint8_t)((k * seed + (k >> 9) + seed) & 255u);
            const bool expect_fail = i + 4 < argc && !strcmp(argv[i + 4], "f");
            if (!usbfat_write_file(name, data, size, wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "write %s did not finish\n", name); return 1; }
            printf("WRITE %s %s\n", name, done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            free(data);
            i += expect_fail ? 5 : 4;
        } else if (!strcmp(argv[i], "s")) {
            const char *name = argv[i + 1];
            const uint32_t size = (uint32_t)strtoul(argv[i + 2], NULL, 0), seed = (uint32_t)strtoul(argv[i + 3], NULL, 0);
            const bool expect_fail = i + 4 < argc && !strcmp(argv[i + 4], "f");
            ps_size = size; ps_seed = seed; ps_off = 0; ps_calls = 0;
            busy_every = 3; busy_calls = 0;
            if (!usbfat_write_stream(name, size, ps_pull, wdone)) { done_flag = true; done_ok = false; }
            for (unsigned guard = 0; guard < 10000000u && !done_flag; guard++) { run(); usbfat_poll(); }
            busy_every = 0;
            if (!done_flag) { fprintf(stderr, "stream write %s did not finish\n", name); return 1; }
            if (done_ok && ps_off != size) { printf("STREAMWRITE %s took %u of %u bytes\n", name, ps_off, size); rc = 1; }
            printf("WRITE %s %s\n", name, done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            i += expect_fail ? 5 : 4;
        } else if (!strcmp(argv[i], "m")) {
            const bool expect_fail = i + 2 < argc && !strcmp(argv[i + 2], "f");
            if (!usbfat_mkdir(argv[i + 1], wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "mkdir %s did not finish\n", argv[i + 1]); return 1; }
            printf("MKDIR %s %s\n", argv[i + 1], done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            i += expect_fail ? 3 : 2;
        } else if (!strcmp(argv[i], "d") || !strcmp(argv[i], "n")) {
            const bool del = argv[i][0] == 'd';
            const int na = del ? 2 : 3;
            const bool expect_fail = i + na < argc && !strcmp(argv[i + na], "f");
            const bool started = del ? usbfat_delete(argv[i + 1], wdone) : usbfat_rename(argv[i + 1], argv[i + 2], wdone);
            if (!started) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "%s %s did not finish\n", argv[i], argv[i + 1]); return 1; }
            printf("%s %s %s\n", del ? "DELETE" : "RENAME", argv[i + 1], done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            i += na + (expect_fail ? 1 : 0);
        } else if (!strcmp(argv[i], "a")) {
            const bool expect_fail = i + 3 < argc && !strcmp(argv[i + 3], "f");
            if (!usbfat_set_attr(argv[i + 1], (uint8_t)strtoul(argv[i + 2], NULL, 0), wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "a %s did not finish\n", argv[i + 1]); return 1; }
            printf("ATTR %s %s\n", argv[i + 1], done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            i += expect_fail ? 4 : 3;
        } else if (!strcmp(argv[i], "t")) {
            const bool expect_fail = i + 6 < argc && !strcmp(argv[i + 6], "f");
            if (!usbfat_set_meta(argv[i + 1], (uint8_t)strtoul(argv[i + 2], NULL, 0), (uint32_t)strtoul(argv[i + 3], NULL, 0),
                                 (uint32_t)strtoul(argv[i + 4], NULL, 0), (uint32_t)strtoul(argv[i + 5], NULL, 0), wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag) { fprintf(stderr, "t %s did not finish\n", argv[i + 1]); return 1; }
            printf("META %s %s\n", argv[i + 1], done_ok ? "ok" : "failed");
            if (done_ok == expect_fail) rc = 1;
            i += expect_fail ? 7 : 6;
        } else if (!strcmp(argv[i], "T")) {
            clock_utc = (uint32_t)strtoul(argv[i + 1], NULL, 0);
            i += 2;
            continue;
        } else if (!strcmp(argv[i], "LT")) {
            static usbfat_dirent_t ents[1024];
            static char pool[65536];
            usbfat_list_t lst = { .ents = ents, .max = 1024, .pool = pool, .pool_size = sizeof pool };
            if (!usbfat_list(!strcmp(argv[i + 1], "/") ? "" : argv[i + 1], &lst, wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("LIST %s failed\n", argv[i + 1]); rc = 1; }
            else for (unsigned k = 0; k < lst.n; k++)
                printf("ENTT %c %u %02x %u %u %u %s\n", (ents[k].attr & USBFAT_ATTR_DIR) ? 'D' : 'F', ents[k].size, ents[k].attr,
                       ents[k].mtime, ents[k].ctime, ents[k].atime, pool + ents[k].name_off);
            i += 2;
        } else if (!strcmp(argv[i], "r")) {
            if (!usbfat_load_name(argv[i + 1], alloc_file, ldone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("READ %s failed\n", argv[i + 1]); rc = 1; }
            i += 2;
        } else if (!strcmp(argv[i], "l")) {
            if (!usbfat_load_nth(argv[i + 1], (unsigned)strtoul(argv[i + 2], NULL, 0), alloc_file, ldone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("LOAD %s %s failed\n", argv[i + 1], argv[i + 2]); rc = 1; }
            i += 3;
        } else if (!strcmp(argv[i], "L")) {
            static usbfat_dirent_t ents[1024];
            static char pool[65536];
            usbfat_list_t lst = { .ents = ents, .max = 1024, .pool = pool, .pool_size = sizeof pool };
            if (!usbfat_list(!strcmp(argv[i + 1], "/") ? "" : argv[i + 1], &lst, wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("LIST %s failed\n", argv[i + 1]); rc = 1; }
            else for (unsigned k = 0; k < lst.n; k++)
                printf("ENT %c %u %s\n", (ents[k].attr & USBFAT_ATTR_DIR) ? 'D' : 'F', ents[k].size, pool + ents[k].name_off);
            i += 2;
        } else if (!strcmp(argv[i], "C")) {
            usbfat_chunk_limit = (uint32_t)strtoul(argv[i + 1], NULL, 0);
            i += 2;
            continue;
        } else if (!strcmp(argv[i], "P")) {                 // P LBA = その区画を読み書きする（usbfat_use_part_lba、2026-10-09）
            usbfat_use_part_lba((uint32_t)strtoul(argv[i + 1], NULL, 0));
            i += 2;
            continue;
        } else if (!strcmp(argv[i], "S") || !strcmp(argv[i], "E")) {
            st_early = argv[i][0] == 'E';
            between_ops = st_early ? early_resume : NULL;
            const usbfat_stream_t st = { st_start, st_data, st_end };
            if (!usbfat_stream(argv[i + 1], &st)) { done_flag = true; done_ok = false; }
            for (unsigned guard = 0; guard < 1000000u && !done_flag; guard++) {
                run();
                if (st_paused && !done_flag) { st_paused = false; usbfat_stream_resume(); }
            }
            between_ops = NULL;
            if (!done_flag || !done_ok || st_n != st_size) { printf("STREAM %s failed\n", argv[i + 1]); rc = 1; }
            else printf("STREAM %u %08x\n", st_n, st_crc);
            i += 2;
        } else if (!strcmp(argv[i], "SPL") || !strcmp(argv[i], "JOI")) {
            const bool join = argv[i][0] == 'J';
            char abs[300]; snprintf(abs, sizeof abs, "A:/%s", argv[i + 1]);
            const char *why = NULL;
            if (!fsplit_start(abs, join, join ? 0u : (uint32_t)strtoul(argv[i + 2], NULL, 0), &why)) { printf("SPLITJOIN failed 0 %s\n", why); rc = 1; }
            else {
                for (unsigned guard = 0; guard < 100000000u && fsplit_active(); guard++) {
                    fsplit_app_time(); run(); usbfat_poll();
                    bool ok; char m[160];
                    if (fsplit_result(&ok, m, sizeof m)) { bool o2; unsigned parts; char m2[100]; fsplit_last(&o2, &parts, m2, sizeof m2); printf("SPLITJOIN %s %u %s\n", ok ? "ok" : "failed", parts, m); if (!ok) rc = 1; }
                }
                if (fsplit_active()) { printf("SPLITJOIN did not finish\n"); return 1; }
            }
            i += join ? 2 : 3;
        } else if (!strcmp(argv[i], "X")) {                 // X PATH = 置き場の一覧で読む（2026-10-24）: "EXT 大きさ 並びの数 CRC32"
            static usbfat_extent_t ext[512];
            usbfat_extents_t res;
            if (!usbfat_extents(argv[i + 1], &res, ext, 512, wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("EXT %s failed\n", argv[i + 1]); rc = 1; i += 2; continue; }
            uint32_t crc = 0, left = res.size;
            static uint8_t sec[8 * 512];
            for (unsigned k = 0; k < res.n && left; k++)
                for (uint32_t s = 0; s < ext[k].secs && left; ) {   // 長さをばらばらに（1〜8 セクタ）
                    uint32_t n = 1u + (s * 7u + k) % 8u;
                    if (n > ext[k].secs - s) n = ext[k].secs - s;
                    done_flag = false;
                    if (!usbfat_raw_read(ext[k].lba + s, n, sec, wdone)) { printf("EXT raw read did not start\n"); rc = 1; left = 0; break; }
                    run();
                    if (!done_flag || !done_ok) { printf("EXT raw read failed\n"); rc = 1; left = 0; break; }
                    const uint32_t m = n * 512u < left ? n * 512u : left;
                    crc = crc32_update(crc, sec, m); left -= m; s += n;
                }
            printf("EXT %u %u %08x\n", (unsigned)res.size, res.n, crc);
            i += 2;
#ifdef HOST_SYSDISK
        } else if (!strcmp(argv[i], "DF")) {                // DF = S: のデフラグ（2026-11-02）: "DEFRAG 済み 全体 ファイル 全体"
            uint32_t files, clusters;
            if (!sysdisk_defrag_start(&files, &clusters)) { printf("DEFRAG failed to start\n"); rc = 1; }
            else {
                uint32_t done = 0, total = 0, dfiles = 0, ftotal = 0; bool fin = false;
                for (unsigned guard = 0; guard < 1000000u && !fin; guard++)
                    if (!sysdisk_defrag_step(&done, &total, &dfiles, &ftotal, &fin)) { printf("DEFRAG step failed\n"); rc = 1; break; }
                if (!fin) { printf("DEFRAG did not finish\n"); rc = 1; }
                else printf("DEFRAG %u %u %u %u\n", done, total, dfiles, ftotal);
            }
            i += 1;
        } else if (!strcmp(argv[i], "DB")) {                // DB = S: のデフラグ（後ろ詰め、2026-11-03）: "DEFRAGB 済み 全体 ファイル 全体"
            uint32_t files, clusters;
            if (!sysdisk_defrag_start_dir(&files, &clusters, true)) { printf("DEFRAGB failed to start\n"); rc = 1; }
            else {
                uint32_t done = 0, total = 0, dfiles = 0, ftotal = 0; bool fin = false;
                for (unsigned guard = 0; guard < 1000000u && !fin; guard++)
                    if (!sysdisk_defrag_step(&done, &total, &dfiles, &ftotal, &fin)) { printf("DEFRAGB step failed\n"); rc = 1; break; }
                if (!fin) { printf("DEFRAGB did not finish\n"); rc = 1; }
                else printf("DEFRAGB %u %u %u %u\n", done, total, dfiles, ftotal);
            }
            i += 1;
        } else if (!strcmp(argv[i], "EF")) {                // EF = S: のエンフラグ（2026-11-02）: "ENFRAG 済み 全体 ファイル 全体"
            uint32_t files, clusters;
            sysdisk_enfrag_seed(0x12345678u);               // ホスト試験は同じ並びに
            if (!sysdisk_enfrag_start(&files, &clusters)) { printf("ENFRAG failed to start\n"); rc = 1; }
            else {
                uint32_t done = 0, total = 0, dfiles = 0, ftotal = 0; bool fin = false;
                for (unsigned guard = 0; guard < 1000000u && !fin; guard++)
                    if (!sysdisk_enfrag_step(&done, &total, &dfiles, &ftotal, &fin)) { printf("ENFRAG step failed\n"); rc = 1; break; }
                if (!fin) { printf("ENFRAG did not finish\n"); rc = 1; }
                else printf("ENFRAG %u %u %u %u\n", done, total, dfiles, ftotal);
            }
            i += 1;
        } else if (!strcmp(argv[i], "DZ")) {                // DZ = S: の空きを 0 で書く: "ZERO 済み 全体"
            uint32_t freec;
            if (!sysdisk_zero_start(&freec)) { printf("ZERO failed to start\n"); rc = 1; }
            else {
                uint32_t done = 0, total = 0; bool fin = false;
                for (unsigned guard = 0; guard < 1000000u && !fin; guard++)
                    if (!sysdisk_zero_step(&done, &total, &fin)) { printf("ZERO step failed\n"); rc = 1; break; }
                if (!fin) { printf("ZERO did not finish\n"); rc = 1; }
                else printf("ZERO %u %u\n", done, total);
            }
            i += 1;
        } else if (!strcmp(argv[i], "DS")) {                // DS = S: の空き: "DRIVE バイト 空きクラスタ 全体"
            printf("DRIVE %llu %u %u\n", (unsigned long long)sysdisk_free_bytes(), sysdisk_free_clusters(), sysdisk_clusters());
            i += 1;
        } else if (!strcmp(argv[i], "CK") || !strcmp(argv[i], "CKR")) {   // S: の FAT12 検査・修復（2026-11-12）
            sysdisk_check_t st;
            const bool repair = !strcmp(argv[i], "CKR");
            if (!sysdisk_check(repair, &st)) { printf("SYSFSCK failed\n"); rc = 1; }
            else printf("SYSFSCK %s files %lu dirs %lu size_fixed %lu freed %lu cross %lu bad %lu fat2 %lu\n",
                        repair ? "REPAIR" : "CHECK", (unsigned long)st.files, (unsigned long)st.dirs,
                        (unsigned long)st.size_fixed, (unsigned long)st.freed, (unsigned long)st.cross,
                        (unsigned long)st.bad, (unsigned long)st.fat2_fixed);
            i += 1;
#endif
        } else if (!strcmp(argv[i], "F")) {                 // F = 空き容量（2026-10-18）: "FREE バイト数"
            if (!usbfat_free(wdone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("FREE failed\n"); rc = 1; }
            else printf("FREE %llu\n", (unsigned long long)usbfat_free_result());
            i += 1;
        } else if (!strcmp(argv[i], "b")) {
            usbfat_read_largest();
            run();
            i += 1;
        } else return 2;
        if (busy) { fprintf(stderr, "still busy\n"); return 1; }
        msc512_release();                    // 2048 バイトセクタの受け場を返す（ホスト試験のリーク検査のため）
        if (outstanding) { fprintf(stderr, "LEAK: %d allocations were not returned\n", outstanding); return 1; }
    }
#ifdef HOST_SYSDISK
    if (sys_mode) {
        uint32_t maxe = 0, tot = 0;
        for (unsigned b = 0; b < flashmem_bytes / SYSDISK_BLOCK; b++) { tot += flash_erases[b]; if (flash_erases[b] > maxe) maxe = flash_erases[b]; }
        printf("SYSSTATS erases %u programs %u skipped %u formats %u fails %u bad %u max_block_erases %u\n", (unsigned)tot,
               (unsigned)sysdisk_stats.programs, (unsigned)sysdisk_stats.skipped, (unsigned)sysdisk_stats.formats, (unsigned)sysdisk_stats.fails,
               (unsigned)flash_bad, (unsigned)maxe);
        FILE *f = fopen(flash_path, "wb");
        if (!f || fwrite(flashmem, 1, flashmem_bytes, f) != flashmem_bytes) return 2;
        fclose(f);
        if (flash_bad) rc = 1;
        return rc;
    }
#endif
    fclose(img);
    return rc;
}
