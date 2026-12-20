// システムのドライブ S:（2026-10-24、ユーザー指示。2026-11-02 に 4MB へ移した）。内蔵フラッシュの 0x00800000 から 4MB を FAT12 のボリュームにする。
//
// - 形: 512 B のセクタ 8,192 個、クラスタ 4KB（= フラッシュの消去の単位。1 つのクラスタを書くと 1 つのブロックだけを消す）、1,021 クラスタ。
//   予約 8 セクタ（ブートセクタ）・FAT 4 セクタ x 2・ルート 128 項目（8 セクタ）で、データの始まり（セクタ 24）も 4KB にそろう。区画の表は無い
// - ルートに消せないシステムのフォルダ SystemSettings・SystemFiles・SystemLogs（属性はシステム）。usbfat がこの 3 つの削除・名前の変更を断る
// - 読む: アプリ時間に XIP のキャッシュを通らない窓（0x14...）から写す。アプリ時間の外でフラッシュを読むと、FB の取得（PSRAM、同じ QMI）と取り合う
// - 書く: 4KB の書き溜め（SRAM）に集め、ほかのブロックへ移るとき・usbfat の操作が終わったときに書き出す。中身が同じなら書かず、
//   1 -> 0 だけの変化なら消さずに書くだけ。消して書く間（約 45 + 11ms）は QMI が PSRAM を出せないので、FB を隠し、
//   core1 は BASEPRI 0x80 で USB と低い割り込み（Ruby の tick はフラッシュの mruby を走らせる）・タスクの切り替えを止める。
//   core0（ライン割り込み・描画）は SRAM だけで動き、FB を隠していれば PSRAM も読まない
// - 起動時（表示を始める前）にブートセクタを確かめ、だめならフォーマットする（先頭の 6 ブロックだけ。データの所は使うときに消す）
#define FS_CIVIL_UTC_STRONG // 暦の計算の弱いシンボルをここに作らない（usbfat.c のを使う）
#include "storage/sysdisk.h"
#ifndef SGNANO_HOST_TEST
#include "core0/c0task.h"
#endif
#include "fs/fstime.h"
#include <stdio.h>
#include <string.h>
#ifndef SGNANO_HOST_TEST
#include "pico.h"
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/watchdog.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/sync.h"
#include "mem/vmem.h"
#include "video/vga.h"
#include "video/video.h"
#include "video/bitmap8.h"
#include "video/render.h"
#else
#include <stdlib.h>
#define __not_in_flash_func(f) f
static inline uint32_t video_app_us_left(void) {
    return 100000u;
}
#endif

#define SEC 512u
#define SPB (SYSDISK_BLOCK / SEC) // 1 ブロックのセクタ（8）
#define RSVD_SECS 8u
#define ROOT_ENTS 128u
#define ROOT_SECS (ROOT_ENTS * 32u / SEC)
#define FAT12_MAX_CLUSTERS 4084u // FAT12 の仕様上限
#ifdef SGNANO_SYSDISK_DYNAMIC
// 起動時にフラッシュ容量から決める（FAT 1 枚、1 ブロック = 2,728 クラスタまで、
// 2 ブロック = FAT12 上限 4,084 クラスタ ≒ 15.95 MB まで）
#define NFATS 1u
#define NFATS_IS_2 0
static uint32_t dyn_offset = 0x00100000u;
static uint32_t dyn_bytes;
static uint32_t dyn_sectors;
static uint32_t dyn_fat_blocks = 1u;
static uint32_t dyn_fat_secs = 8u;
static uint32_t dyn_root_block = 2u;
static uint32_t dyn_data_block = 3u;
static uint32_t dyn_data_sec = 24u;
static uint32_t dyn_clusters;
#define FAT_BLOCKS dyn_fat_blocks
#define FAT_SECS dyn_fat_secs
#define ROOT_BLOCK dyn_root_block
#define DATA_BLOCK dyn_data_block
#define DATA_SEC dyn_data_sec
#define DF_CLUSTERS dyn_clusters
#define DF_CLUSTERS_MAX FAT12_MAX_CLUSTERS

void sysdisk_configure(uint32_t offset, uint32_t bytes) {
    dyn_offset = offset;
    uint32_t blks = (bytes / SYSDISK_BLOCK);
    if ((blks < 16u)) { // 64 KB 未満は S: を作らない
        dyn_bytes = 0;
        dyn_sectors = 0;
        dyn_fat_blocks = 1u;
        dyn_fat_secs = 8u;
        dyn_root_block = 2u;
        dyn_data_block = 3u;
        dyn_data_sec = 24u;
        dyn_clusters = 0;
        return;
    }
    // 1 ブロック（4096 B）の FAT12 は 2,730 エントリ = 2,728 クラスタまで
    const uint32_t fblks = (((blks - 3u) <= 2728u) ? 1u : 2u);
    const uint32_t dblk = (2u + fblks); // 0: boot, 1..fblks: FAT, 1+fblks: root
    if (((blks - dblk) > FAT12_MAX_CLUSTERS))
        blks = (dblk + FAT12_MAX_CLUSTERS);
    dyn_fat_blocks = fblks;
    dyn_fat_secs = (fblks * SPB);
    dyn_root_block = (1u + fblks);
    dyn_data_block = dblk;
    dyn_data_sec = (dblk * SPB);
    dyn_bytes = (blks * SYSDISK_BLOCK);
    dyn_sectors = (blks * SPB);
    dyn_clusters = (blks - dblk);
}
uint32_t sysdisk_offset(void) {
    return dyn_offset;
}
uint32_t sysdisk_bytes(void) {
    return dyn_bytes;
}
uint32_t sysdisk_sectors(void) {
    return dyn_sectors;
}
#else
#ifdef SGNANO_SYSDISK_8M
#define FAT_SECS 8u
#define NFATS 1u
#define NFATS_IS_2 0
#else
#define FAT_SECS 4u
#define NFATS 2u
#define NFATS_IS_2 1
#endif
#define FAT_BLOCKS 1u
#define ROOT_BLOCK 2u
#define DATA_BLOCK 3u
#define DATA_SEC (RSVD_SECS + NFATS * FAT_SECS + ROOT_SECS) // 24
#define DF_CLUSTERS ((SYSDISK_SECTORS - DATA_SEC) / SPB)
#define DF_CLUSTERS_MAX DF_CLUSTERS
#define OLD_OFFSET 0x00A00000u // 2026-11-02 以前の S:（2MB）
#define OLD_SECTORS 4096u
#define OLD_REL (OLD_OFFSET - SYSDISK_OFFSET) // 新しい S: からの相対（2MB）
#endif
#define READ_MIN_US 150u // 1 セクタを写すのに残しておくアプリ時間
#define FLUSH_MIN_US                                                           \
    300u // 書き出しを始めるのに残しておくアプリ時間（始まったら 56ms ほど戻らない）

const char *const sysdisk_dirs[SYSDISK_DIRS] = {"SystemSettings", "SystemFiles",
                                                "SystemLogs"};
const char *const sysdisk_cmd_dirs[SYSDISK_CMD_DIRS] = {"bin", "sbin"};
sysdisk_stats_t sysdisk_stats;

static bool ready;
// デフラグ・0 クリアの書き込みは、Ruby のタスク（スタックが PSRAM）ではなく、メインループのアプリ時間
// （SRAM のスタック）で行う。ここに 1 つだけ預ける（2026-11-02。PSRAM のスタックでフラッシュを書くと固まった）
static struct {
    volatile bool on, done;
    uint32_t no;
    const uint8_t *src;
} wq;
static bool work_waiting;
static struct {
    bool on, write, map;
    uint32_t lba, n, done_n;
    uint8_t *p;
    const uint8_t **map_out;
    sysdisk_done_fn done;
} rq;
static uint8_t *
    blk; // 書き溜め（4KB、SRAM。フラッシュに書くとき QMI は PSRAM を出せないので SRAM でなければならない）
static uint8_t *
    blk_keep; // 起動時に取っておいた書き溜め（2026-11-13、#78: ほかが SRAM を使い切っても S: に書けるように。返さない）
static uint32_t blk_no = UINT32_MAX; // 書き溜めているブロックの番号
static bool blk_dirty;

bool sysdisk_ready(void) {
    return ready;
}
bool sysdisk_busy(void) {
    return ((rq.on || blk_dirty));
}

// ---- 名前 ----
static bool name_eq(const char *a, const char *b,
                    unsigned n) { // ASCII の大文字小文字を区別しない
    for (unsigned i = 0; (i < n); (i++)) {
        char x = a[i], y = b[i];
        if (((x >= 'a') && (x <= 'z')))
            x = (char)(x - 32);
        if (((y >= 'a') && (y <= 'z')))
            y = (char)(y - 32);
        if ((x != y))
            return false;
    }
    return true;
}
// 消せない・名前を変えられないシステムのフォルダ（SystemSettings・SystemFiles・SystemLogs と bin・sbin）か
bool sysdisk_protected(const char *path) {
    if ((!path))
        return false;
    while ((((*path) == '/') || ((*path) == '\\')))
        path++;
    unsigned n = 0;
    while (((path[n] && (path[n] != '/')) && (path[n] != '\\')))
        n++;
    for (unsigned k = n; path[k]; (k++))
        if (((path[k] != '/') && (path[k] != '\\')))
            return false; // もっと下の項目（中のファイルは守らない）
    for (unsigned i = 0; (i < SYSDISK_DIRS); (i++))
        if (((strlen(sysdisk_dirs[i]) == n) &&
             name_eq(path, sysdisk_dirs[i], n)))
            return true;
    for (unsigned i = 0; (i < SYSDISK_CMD_DIRS); (i++))
        if (((strlen(sysdisk_cmd_dirs[i]) == n) &&
             name_eq(path, sysdisk_cmd_dirs[i], n)))
            return true;
    return false;
}

// ---- フラッシュ（実機）----
#ifndef SGNANO_HOST_TEST
#define XIP_NOCACHE                                                            \
    0x14000000u // XIP のキャッシュを通らない窓（読み書きのあと、キャッシュを捨てなくてよい）
const uint8_t *sysdisk_flash_map(uint32_t off) {
    return (const uint8_t *)(uintptr_t)((XIP_NOCACHE + SYSDISK_OFFSET) + off);
}
// S: の中の位置 off から読む（キャッシュを通らない窓から。書いたあとにキャッシュを捨てなくてよい）
void sysdisk_flash_read(uint32_t off, uint8_t *dst, uint32_t n) {
    memcpy(dst, (const void *)(uintptr_t)((XIP_NOCACHE + SYSDISK_OFFSET) + off),
           n);
}
#ifndef SGNANO_SGCORE // sgcore は両コアで RTOS が走るので、書く口は sgcore/flash.c
// 消す・書く間は QMI が PSRAM（M1）を出せない。SDK の flash_range_* は CS1 の読みの設定は戻すが書きの設定（wfmt・wcmd）は戻さないので、
// 全部を覚えて戻す。core1 は BASEPRI 0x80 で USB・Ruby の tick・タスクの切り替え（PendSV）を止める（0x40 の doorbell・アラームと 0x60 の UART は SRAM だけで動く）
static __attribute__((noinline)) void __not_in_flash_func(qmi_op)(
    bool erase, uint32_t off,
    const uint8_t *
        src) { // 展開させない（フラッシュの呼び手に展開されると、消している間にフラッシュから走ることになる）
    c0task_pause_qmi(); // Core 0 サブタスクを SRAM 側へ一時退避（2026-11-24）
    const uint32_t m1_timing = qmi_hw->m[1].timing, m1_rfmt = qmi_hw->m[1].rfmt,
                   m1_rcmd = qmi_hw->m[1].rcmd;
    const uint32_t m1_wfmt = qmi_hw->m[1].wfmt, m1_wcmd = qmi_hw->m[1].wcmd,
                   m0_timing = qmi_hw->m[0].timing, xctrl = xip_ctrl_hw->ctrl;
    uint32_t bp;
    __asm volatile("mrs %0, basepri" : "=r"(bp));
    const uint32_t mask = 0x80u;
    __asm volatile("msr basepri_max, %0" ::"r"(mask) : "memory");
    render_flash_help(true); // この間の描画は doorbell の割り込みの中で手伝う
    if (erase)
        flash_range_erase((SYSDISK_OFFSET + off), SYSDISK_BLOCK);
    else
        flash_range_program((SYSDISK_OFFSET + off), src, SYSDISK_BLOCK);
    qmi_hw->m[0].timing = m0_timing;
    qmi_hw->m[1].timing = m1_timing;
    qmi_hw->m[1].rfmt = m1_rfmt;
    qmi_hw->m[1].rcmd = m1_rcmd;
    qmi_hw->m[1].wfmt = m1_wfmt;
    qmi_hw->m[1].wcmd = m1_wcmd;
    xip_ctrl_hw->ctrl = xctrl;
    render_flash_help(false);
    __asm volatile("msr basepri, %0" ::"r"(bp) : "memory");
    c0task_resume_qmi();
}
void sysdisk_flash_erase_block(uint32_t off) {
    qmi_op(true, off, NULL);
}
void sysdisk_flash_program_block(uint32_t off, const uint8_t *src) {
    qmi_op(false, off, src);
}
#endif // SGNANO_SGCORE
static uint8_t *blk_alloc(void) {
    return vmem_alloc(SYSDISK_BLOCK, 4, VMEM_PLANE, "sysdisk block");
}
static void blk_free(uint8_t *p) {
    vmem_free(p);
}
// FB を隠す（消して書く間、PSRAM の取得を止める）。アプリ時間に呼ぶ（描画は終わっていて、次のフレームの取得はまだ）
// 消して書く間は PSRAM を読ませない。FB だけでなく、モード 7 のビットマップ面（SRAM が足りなければ PSRAM）も隠す。
// 隠したものの印（bit0 = FB、bit1 = ビットマップ）を返し、書き終えたら戻す。1 行（32µs）が終わるのを待ってから消す
static unsigned hide_fb(void) {
    unsigned s = 0;
    if (vga_fb_visible()) {
        vga_set_fb_visible(false);
        s |= 1u;
    }
    if (bm8_enabled()) {
        bm8_enable(false);
        s |= 2u;
    }
    if (s)
        sleep_us(60);
    return s;
}
static void show_fb(unsigned s) {
    if ((s & 1u))
        vga_set_fb_visible(true);
    if ((s & 2u))
        bm8_enable(true);
}
#else
static uint8_t *blk_alloc(void) {
    return malloc(SYSDISK_BLOCK);
}
static void blk_free(uint8_t *p) {
    free(p);
}
static unsigned hide_fb(void) {
    return 0;
}
static void show_fb(unsigned v) {
    (void)v;
}
#endif

// デフラグ・0 クリアは Ruby のタスクの中で何百回も続けて書く。その間メインのループが回らないことがあるので、
// 書き込みの前後でウォッチドッグを撫でる（2026-11-02。0 クリアが 2 秒で再起動した）
static void feed_wd(void) {
#ifndef SGNANO_HOST_TEST
    watchdog_update();
#endif
}

// デフラグ・0 クリアの間は、表示面（FB・モード 7 のビットマップ）をまとめて隠す。1 ブロックごとに隠すと、
// 描画が PSRAM を読んでいる途中にフラッシュの QMI が入り、メインのループが 2 秒止まってウォッチドッグになる
// （2026-11-02）。始めに 2 フレーム待って描画を追い出し、終わったら戻す。
static bool work_display_off;
static unsigned work_display_mask;
static bool work_live; // true = 表示を隠さない（SGX の地図。2026-11-03）
#ifndef SGNANO_HOST_TEST
static bool work_live_park; // live の前の render_park_on（終わったら戻す）
#endif
// デフラグ・0 クリアの間も表示を隠さない（モード 7 の地図を描き続ける SGX から）
void sysdisk_work_live(bool live) {
#ifndef SGNANO_HOST_TEST
    // FB を使わないモード 7 の地図では、core1 を core0 に待たせない。待たせると、フラッシュを
    // 消している 45ms の間 core1 が止まり、表示が乱れる（2026-11-03 の実機報告）。
    if ((live && (!work_live))) {
        work_live_park = render_park_on;
        render_park_on = false;
    } else if (((!live) && work_live))
        render_park_on = work_live_park;
#endif
    work_live = live;
}
// デフラグ・0 クリアの始めに表示面（FB・ビットマップ）をまとめて隠す（1 ブロックごとに隠すと 2 秒止まった）
static void work_display_hide(void) {
    if ((work_live || work_display_off))
        return;
    work_display_mask = hide_fb();
    work_display_off = true;
#ifndef SGNANO_HOST_TEST
    if (work_display_mask)
        sleep_ms(40);
#endif
}
// 隠した表示面を戻す
static void work_display_show(void) {
    if ((!work_display_off))
        return;
    show_fb(work_display_mask);
    work_display_off = false;
    work_display_mask = 0;
}

static void free_invalidate(void); // 下で定義（空きクラスタの数え直し）

// 1 ブロックを書く: 同じなら書かない、1 -> 0 だけなら消さずに書く。比べるのは 64 B ずつ（スタックを大きく使わない）
// 【訂正 2026-11-06】以前のコメントは「512 B ずつ」だったが、比べる受け場（cur）は 64 B
static void write_block(uint32_t no, const uint8_t *src) {
    free_invalidate();
    feed_wd();
    uint8_t cur[64];
    bool same = true, prog_only = true;
    for (uint32_t o = 0; ((o < SYSDISK_BLOCK) && (same || prog_only));
         (o += sizeof cur)) {
        sysdisk_flash_read(((no * SYSDISK_BLOCK) + o), cur, sizeof cur);
        for (unsigned i = 0; (i < sizeof cur); (i++)) {
            if ((cur[i] != src[(o + i)]))
                same = false;
            if (((cur[i] & src[(o + i)]) != src[(o + i)]))
                prog_only = false;
        }
    }
    if (same) {
        sysdisk_stats.skipped++;
        return;
    }
    const unsigned fbv = (((work_display_off || work_live) ? 0u : hide_fb()));
    if ((!prog_only)) {
        sysdisk_flash_erase_block((no * SYSDISK_BLOCK));
        sysdisk_stats.erases++;
    }
    sysdisk_flash_program_block((no * SYSDISK_BLOCK), src);
    sysdisk_stats.programs++;
    if (((!work_display_off) && (!work_live)))
        show_fb(fbv);
    feed_wd();
}

// 書き込みをアプリ時間へ預ける。ホスト試験はその場で書く（メインループが無い）
static void work_write(uint32_t no, const uint8_t *src) {
#ifdef SGNANO_HOST_TEST
    write_block(no, src);
#else
    wq.no = no;
    wq.src = src;
    wq.done = false;
    work_waiting = true;
    __dmb();
    wq.on = true;
#endif
}
// アプリ時間に預けた 1 ブロックの書き込みが終わったか（終わっていれば次を預けてよい）
static bool work_ready(void) {
#ifdef SGNANO_HOST_TEST
    return true;
#else
    if ((wq.on || (!wq.done)))
        return false;
    wq.done = false;
    work_waiting = false;
    return true;
#endif
}
static void work_cancel(void) {
    wq.on = false;
    wq.done = false;
    work_waiting = false;
}

// 書き溜めの 4KB を書く（同じなら書かない: write_block）
static void flush_blk(void) {
    if (((!blk) || (!blk_dirty)))
        return;
    write_block(blk_no, blk);
    blk_dirty = false;
}
void sysdisk_flush(void) {
    flush_blk();
}

// ---- フォーマット ----
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    put16(p, (uint16_t)v);
    put16((p + 2), (uint16_t)(v >> 16));
}
static uint16_t get16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t get32(const uint8_t *p) {
    return (((uint32_t)get16(p) | ((uint32_t)get16((p + 2)) << 16)));
}
static void fat12_set(uint8_t *fat, unsigned c, unsigned v) {
    uint8_t *e = (((fat + c) + (c / 2u)));
    if ((c & 1u)) {
        e[0] = (uint8_t)((e[0] & 0x0Fu) | ((v & 0x0Fu) << 4));
        e[1] = (uint8_t)(v >> 4);
    } else {
        e[0] = (uint8_t)v;
        e[1] = (uint8_t)((e[1] & 0xF0u) | ((v >> 8) & 0x0Fu));
    }
}
static unsigned fat12_get(const uint8_t *fat, unsigned c) {
    const uint8_t *e = (((fat + c) + (c / 2u)));
    return (((c & 1u) ? (unsigned)((e[0] >> 4) | (e[1] << 4))
                      : (unsigned)(e[0] | ((e[1] & 0x0Fu) << 8))));
}
static void sfn_entry(uint8_t *e, const char sfn[11], uint8_t attr,
                      uint16_t clus, uint32_t dos) {
    memcpy(e, sfn, 11);
    e[11] = attr;
    put16((e + 14), (uint16_t)dos);
    put16((e + 16), (uint16_t)(dos >> 16)); // 作った時刻・日付
    put16((e + 18), (uint16_t)(dos >> 16)); // 開いた日付
    put16((e + 22), (uint16_t)dos);
    put16((e + 24), (uint16_t)(dos >> 16)); // 書いた時刻・日付
    put16((e + 26), clus);
}
static uint8_t sfn_sum(const char sfn[11]) {
    uint8_t s = 0;
    for (unsigned i = 0; (i < 11u); (i++))
        s = (uint8_t)((((s & 1u) ? 0x80u : 0u) + (s >> 1)) + (uint8_t)sfn[i]);
    return s;
}
// 長い名前の項目（後ろの部分から並べる）。戻り値は使った項目の数
static unsigned lfn_entries(uint8_t *e, const char *name, const char sfn[11]) {
    static const uint8_t pos[13] = {1,  3,  5,  7,  9,  14, 16,
                                    18, 20, 22, 24, 28, 30};
    const unsigned len = (unsigned)strlen(name), n = (((len + 12u) / 13u));
    const uint8_t sum = sfn_sum(sfn);
    for (unsigned k = 0; (k < n); (k++)) {
        const unsigned part = ((n - k)); // 1 から（最後の部分を先に）
        uint8_t *d = ((e + (k * 32u)));
        memset(d, 0, 32);
        d[0] = (uint8_t)(part | ((k == 0) ? 0x40u : 0u));
        d[11] = 0x0F;
        d[13] = sum;
        for (unsigned i = 0; (i < 13u); (i++)) {
            const unsigned ci = ((((part - 1u) * 13u) + i));
            const uint16_t ch =
                (((ci < len) ? (uint8_t)name[ci]
                             : ((ci == len) ? 0x0000u : 0xFFFFu)));
            put16((d + pos[i]), ch);
        }
    }
    return n;
}
// ブロック no のフォーマットの中身を b へ
// （0: ブートセクタ、1..FAT_BLOCKS: FAT、ROOT_BLOCK: ルート、DATA_BLOCK..: システムのフォルダ）
static void format_block(unsigned no, uint8_t *b, uint32_t dos) {
    memset(b, 0, SYSDISK_BLOCK);
    if ((no == 0)) {
        static const uint8_t jmp[3] = {0xEB, 0x3C, 0x90};
        memcpy(b, jmp, 3);
        memcpy((b + 3), "SGNANO  ", 8);
        put16((b + 11), SEC);
        b[13] = SPB;
        put16((b + 14), RSVD_SECS);
        b[16] = NFATS;
        put16((b + 17), ROOT_ENTS);
        put16((b + 19), (uint16_t)SYSDISK_SECTORS);
        b[21] = 0xF8;
        put16((b + 22), (uint16_t)FAT_SECS);
        put16((b + 24), 32);
        put16((b + 26), 2);
        b[36] = 0x80;
        b[38] = 0x29;
        put32((b + 39), dos);
        memcpy((b + 43), "SYSTEM     ", 11);
        memcpy((b + 54), "FAT12   ", 8);
        b[510] = 0x55;
        b[511] = 0xAA;
    } else if ((no == 1)) {
        for (unsigned f = 0; (f < NFATS); (f++)) {
            uint8_t *fat = ((b + ((f * FAT_SECS) * SEC)));
            fat12_set(fat, 0, 0xFF8);
            fat12_set(fat, 1, 0xFFF);
            for (unsigned i = 0; (i < SYSDISK_DIRS); (i++))
                fat12_set(fat, (2u + i), 0xFFF);
            for (unsigned i = 0; (i < SYSDISK_CMD_DIRS); (i++))
                fat12_set(fat, ((2u + SYSDISK_DIRS) + i), 0xFFF);
        }
    } else if ((no < ROOT_BLOCK)) {
        // FAT の 2 ブロック目以降: 初期状態はすべて 0（空き）
    } else if ((no == ROOT_BLOCK)) {
        unsigned k = 0;
        sfn_entry(b, "SYSTEM     ", 0x08, 0, dos);
        k++; // ボリュームの名前
        for (unsigned i = 0; (i < SYSDISK_DIRS); (i++)) {
            char sfn[11];
            memcpy(sfn, "SYSTEM~1   ", 11);
            sfn[7] = (char)('1' + i);
            k += lfn_entries((b + (k * 32u)), sysdisk_dirs[i], sfn);
            sfn_entry((b + (k * 32u)), sfn, (0x10 | 0x04), (uint16_t)(2u + i),
                      dos);
            k++; // フォルダ・システム
        }
        for (unsigned i = 0; (i < SYSDISK_CMD_DIRS); (i++)) {
            char sfn[11];
            memcpy(sfn, "BIN        ", 11);
            if ((i == 1))
                memcpy(sfn, "SBIN       ", 11);
            k += lfn_entries((b + (k * 32u)), sysdisk_cmd_dirs[i], sfn);
            sfn_entry((b + (k * 32u)), sfn, 0x10,
                      (uint16_t)((2u + SYSDISK_DIRS) + i), dos);
            k++; // 普通のフォルダ（小文字で見せる長い名前を付ける）
        }
    } else {
        const uint16_t c = (uint16_t)(2u + (no - DATA_BLOCK));
        sfn_entry(b, ".          ", 0x10, c, dos);
        sfn_entry((b + 32), "..         ", 0x10, 0, dos);
    }
}

// S: の中の位置 rel に、この大きさ（総セクタ数）の FAT12 のブートセクタがあるか
static bool looks_formatted_at(uint32_t rel, uint32_t sectors) {
    uint8_t b[64];
    sysdisk_flash_read(rel, b, sizeof b);
    uint8_t sig[2];
    sysdisk_flash_read((rel + 510), sig, 2);
    return (((((((((((sig[0] == 0x55) && (sig[1] == 0xAA)) && (b[11] == 0x00)) &&
                   (b[12] == 0x02)) &&
                  (b[13] == SPB)) &&
                 (b[16] == NFATS)) &&
                ((uint32_t)(b[19] | (b[20] << 8)) == sectors)) &&
               ((uint32_t)(b[22] | (b[23] << 8)) == FAT_SECS)) &&
              ((b[14] | (b[15] << 8)) == RSVD_SECS)) &&
             (!memcmp((b + 54), "FAT12", 5))));
}

// 2026-11-02: 2MB の S:（0xA00000）を 2MB 下の 0x800000 へ丸ごと写し、ブートセクタの総セクタを 8192 にして
// 4MB に広げる。写したものを読み返して確かめてから、元の 0xA00000〜0xBFFFFF を消す（新しい 4MB の上半分になる）。
#if !defined(SGNANO_SYSDISK_8M) && !defined(SGNANO_SYSDISK_DYNAMIC)
static bool migrate_2m(void) {
    uint8_t *b = blk_alloc(), *v = blk_alloc();
    if (((!b) || (!v))) {
        if (b)
            blk_free(b);
        if (v)
            blk_free(v);
        printf("[sysdisk] S: no memory to migrate\n");
        return false;
    }
    const uint32_t blocks = (((OLD_SECTORS * SEC) / SYSDISK_BLOCK)); // 512
    bool ok = true;
    for (uint32_t no = 0; (no < blocks); (no++)) {
        sysdisk_flash_read((OLD_REL + (no * SYSDISK_BLOCK)), b, SYSDISK_BLOCK);
        write_block(no, b);
        sysdisk_flash_read((no * SYSDISK_BLOCK), v, SYSDISK_BLOCK);
        if (memcmp(b, v, SYSDISK_BLOCK)) {
            ok = false;
            break;
        }
    }
    if (ok) { // 増えたクラスタの FAT の項目を 0（空き）に
        sysdisk_flash_read(((uint32_t)RSVD_SECS * SEC), b, SYSDISK_BLOCK);
        const uint32_t old_clusters = (((OLD_SECTORS - DATA_SEC) / SPB));
        const uint32_t new_clusters = (((SYSDISK_SECTORS - DATA_SEC) / SPB));
        for (unsigned f = 0; (f < NFATS); (f++)) {
            uint8_t *fat = ((b + ((f * FAT_SECS) * SEC)));
            for (uint32_t c = (2u + old_clusters); (c < (2u + new_clusters));
                 (c++))
                fat12_set(fat, c, 0);
        }
        write_block(1, b);
        sysdisk_flash_read(SYSDISK_BLOCK, v, SYSDISK_BLOCK);
        if (memcmp(b, v, SYSDISK_BLOCK))
            ok = false;
    }
    if (ok) { // 最後にブートセクタの総セクタを 4MB に
        sysdisk_flash_read(0, b, SYSDISK_BLOCK);
        put16((b + 19), SYSDISK_SECTORS);
        write_block(0, b);
        sysdisk_flash_read(0, v, SYSDISK_BLOCK);
        if (memcmp(b, v, SYSDISK_BLOCK))
            ok = false;
    }
    if (ok) { // 元の 0xA00000〜0xBFFFFF を消す
        for (uint32_t no = 0; (no < blocks); (no++)) {
            sysdisk_flash_erase_block((OLD_REL + (no * SYSDISK_BLOCK)));
            sysdisk_stats.erases++;
        }
        ok = looks_formatted_at(0, SYSDISK_SECTORS);
    }
    blk_free(b);
    blk_free(v);
    return ok;
}
#endif

// ルートの bin / sbin を小文字で見せる（2026-12-18、ユーザー指示）。
// 昔のフォーマットは BIN / SBIN の短い名前だけなので、前に長い名前（LFN）の
// bin / sbin を足したルートへ書き直す（データのクラスタには触れない）。
static bool root_cmd_dirs_lower(void) {
    uint8_t *src = blk_alloc();
    uint8_t *dst = blk_alloc();
    if (((!src) || (!dst))) {
        if (src)
            blk_free(src);
        if (dst)
            blk_free(dst);
        return false;
    }
    sysdisk_flash_read((ROOT_BLOCK * SYSDISK_BLOCK), src, SYSDISK_BLOCK);
    memset(dst, 0, SYSDISK_BLOCK);
    unsigned out = 0;
    bool have_lfn = false;
    bool changed = false;
    bool ok = true;
    for (unsigned i = 0; ((i < ROOT_ENTS) && ok); (i++)) {
        const uint8_t *e = ((src + (i * 32u)));
        if ((e[0] == 0x00))
            break;
        if ((e[0] == 0xE5)) {
            have_lfn = false;
            continue;
        }
        if ((e[11] == 0x0F)) {
            if ((out >= ROOT_ENTS)) {
                ok = false;
                break;
            }
            memcpy((dst + (out * 32u)), e, 32u);
            out++;
            have_lfn = true;
            continue;
        }
        const char *lower = NULL;
        if ((e[11] & 0x10u)) {
            if ((!memcmp(e, "BIN        ", 11u)))
                lower = sysdisk_cmd_dirs[0];
            else if ((!memcmp(e, "SBIN       ", 11u)))
                lower = sysdisk_cmd_dirs[1];
        }
        if ((lower && (!have_lfn))) {
            char sfn[11];
            memcpy(sfn, e, 11);
            const unsigned n = lfn_entries((dst + (out * 32u)), lower, sfn);
            if (((out + n) >= ROOT_ENTS)) {
                ok = false;
                break;
            }
            out += n;
            changed = true;
        }
        if ((out >= ROOT_ENTS)) {
            ok = false;
            break;
        }
        memcpy((dst + (out * 32u)), e, 32u);
        out++;
        have_lfn = false;
    }
    if ((ok && changed))
        write_block(ROOT_BLOCK, dst);
    blk_free(src);
    blk_free(dst);
    return ((ok && changed));
}

// 起動時: 4MB の S: があればそのまま、旧 2MB の S: があれば 4MB へ移し、どちらも無ければフォーマットする
// 起動時に書き溜めを取っておく（2026-11-13、#78）。上の端から
void sysdisk_reserve(void) {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    if ((!blk_keep))
        blk_keep = vmem_alloc(SYSDISK_BLOCK, 4, VMEM_PLANE_HIGH,
                              "sysdisk block (reserved)");
#endif
}

void sysdisk_init(void) {
    if ((!SYSDISK_BYTES)) {
        ready = false;
        printf("[sysdisk] S: no space after firmware\n");
        return;
    }
    if (looks_formatted_at(0, SYSDISK_SECTORS)) {
        ready = true;
        if (root_cmd_dirs_lower())
            printf("[sysdisk] S: bin/sbin directories set to lowercase\n");
        printf("[sysdisk] S: flash 0x%08lx, %u.%u MB, FAT12\n",
               (unsigned long)SYSDISK_OFFSET,
               (unsigned)(SYSDISK_BYTES >> 20),
               (unsigned)(((SYSDISK_BYTES & 0xFFFFFu) * 10u) >> 20));
        return;
    }
#if !defined(SGNANO_SYSDISK_8M) && !defined(SGNANO_SYSDISK_DYNAMIC)
    if (looks_formatted_at(
            OLD_REL,
            OLD_SECTORS)) { // 旧 2MB の S: があれば、起動時に一度だけ移す
        printf("[sysdisk] S: migrating 2 MB at 0x%08lx to 4 MB at 0x%08lx\n",
               (unsigned long)OLD_OFFSET, (unsigned long)SYSDISK_OFFSET);
        if (migrate_2m()) {
            ready = true;
            if (root_cmd_dirs_lower())
                printf("[sysdisk] S: bin/sbin directories set to lowercase\n");
            printf("[sysdisk] S: migrated, 4 MB, FAT12\n");
        } else
            printf("[sysdisk] S: migration failed; S: is not ready\n");
        return;
    }
#endif
    uint8_t *b = blk_alloc();
    if ((!b)) {
        printf("[sysdisk] S: no memory to format\n");
        return;
    }
    const uint32_t dos = fs_dos_from_utc(fs_now_utc());
    for (unsigned no = 0; (no < ((DATA_BLOCK + SYSDISK_DIRS) + SYSDISK_CMD_DIRS));
         (no++)) {
        format_block(no, b, dos);
        write_block(no, b);
    }
    blk_free(b);
    sysdisk_stats.formats++;
    ready = looks_formatted_at(0, SYSDISK_SECTORS);
    printf(
        "[sysdisk] S: formatted (0x%08lx, %u.%u MB, FAT12, %u clusters)%s\n",
        (unsigned long)SYSDISK_OFFSET, (unsigned)(SYSDISK_BYTES >> 20),
        (unsigned)(((SYSDISK_BYTES & 0xFFFFFu) * 10u) >> 20),
        (unsigned)DF_CLUSTERS, (ready ? "" : " -- FAILED"));
}

// ---- 空き容量とデフラグ（2026-11-02）----
// FAT をじかに読み、ファイルのクラスタを低い所へ写す。フォルダは動かさない（中のファイルだけ）。1 回の step で 4KB の
// ブロックを 1 つだけ書くので、Ruby の画面を止めずに進められる。順番は:
//   1. 中身を写す（写し終えるまで、元のファイルはそのまま） 2. 行き先の鎖を FAT に書く（元の鎖はまだ残す）
//   3. フォルダの項目の先頭クラスタを行き先へ 4. 元の鎖を FAT で空きにする
// 途中で電源が切れても、2 の後は行き先が使われないだけ、3 の後は元の鎖が使われないだけで、ファイルは壊れない。
#define DF_MAX_FILES 512u
#define DF_EOC 0xFFFu
#define DF_FIRST_FREE (2u + SYSDISK_DIRS + SYSDISK_CMD_DIRS)

// ---- S: の FAT12 検査・修復（2026-11-12、実機で回す）----
// ファイルの大きさと実際のクラスタ鎖を照らし、短ければ大きさを切り、長ければ余分を空きにする。
// ディレクトリの `.`/`..` を直し、どのファイルにも繋がっていないクラスタを空きにする。FAT2 は FAT1 から作り直す。
// 走査は 4KB のブロックを 1 つずつ読み、直した所だけ書く。ファイルの中身は動かさない（失われた鎖は戻せない）。
typedef struct {
    uint8_t *fat;  // FAT 領域（FAT_BLOCKS x 4KB）
    uint8_t *dirb; // 4KB のディレクトリ用
    sysdisk_check_t *o;
    bool repair, fat_changed;
    bool
        incomplete; // たどれなかったフォルダがある: どこにも繋がっていないクラスタを空きにしない
    uint8_t used[(DF_CLUSTERS_MAX + 2u + 7u) / 8u];
    uint8_t seen[(DF_CLUSTERS_MAX + 2u + 7u) / 8u];
} ck_t;

static bool ck_used(const ck_t *c, unsigned cl) {
    return (((c->used[(cl >> 3)] & (1u << (cl & 7u))) != 0));
}
static bool ck_seen(const ck_t *c, unsigned cl) {
    return (((c->seen[(cl >> 3)] & (1u << (cl & 7u))) != 0));
}
static void ck_mark(uint8_t *b, unsigned cl) {
    b[(cl >> 3)] |= (uint8_t)(1u << (cl & 7u));
}

// start から鎖をたどり、keep 個を超えた分を空きにする。keep 個目は終端にする（2026-11-13 精査: 終端にしないと
// 残した鎖の最後が空きにしたクラスタを指したままだった）。keep = 0 なら全部（呼び手が項目の始まりを 0 にする）。
// 戻り値は鎖の長さ（上限 DF_CLUSTERS）
static unsigned ck_free_extra(ck_t *c, uint16_t start, unsigned keep) {
    unsigned n = 0;
    uint16_t cur = start;
    while ((((cur >= 2u) && (cur < (DF_CLUSTERS + 2u))) && (n < DF_CLUSTERS))) {
        const uint16_t nx = (uint16_t)fat12_get(c->fat, cur);
        if ((n >= keep)) {
            fat12_set(c->fat, cur, 0);
            c->o->freed++;
            c->fat_changed = true;
        } else if ((((n + 1u) == keep) && (nx < 0xFF8u))) {
            fat12_set(c->fat, cur, DF_EOC);
            c->fat_changed = true;
        }
        n++;
        if ((((nx >= 0xFF8u) || (nx == 0u)) || (nx == cur)))
            break;
        cur = nx;
    }
    return n;
}

// サブディレクトリのクラスタ cur に入ってよいか（範囲・同じクラスタの 2 度目・
// 共有を数え、使った印を付ける）
static bool ck_enter_cluster(ck_t *c, uint16_t cur) {
    if (((cur < 2u) || (cur >= (DF_CLUSTERS + 2u)))) {
        c->o->bad++;
        c->incomplete = true;
        return false;
    }
    if (ck_seen(c, cur)) {
        c->incomplete = true;
        return false;
    }
    ck_mark(c->seen, cur);
    if (ck_used(c, cur))
        c->o->cross++; // ほかのファイルと共有している
    ck_mark(c->used, cur);
    return true;
}

// サブディレクトリの頭の `.` と `..` を確かめ、直すなら書き直す。
// 直したら true（c->dirb を書き戻す）
static bool ck_fix_dots(ck_t *c, uint16_t cur, uint16_t parent) {
    const uint8_t *e0 = c->dirb;
    const uint8_t *e1 = ((c->dirb + 32u));
    const bool dot_ok = (((((e0[0] == '.') && (e0[1] == ' ')) &&
                           (e0[11] & 0x10u)) &&
                          (get16((e0 + 26)) == cur)));
    const bool dotdot_ok = (((((e1[0] == '.') && (e1[1] == '.')) &&
                              (e1[11] & 0x10u)) &&
                             (get16((e1 + 26)) == parent)));
    if ((dot_ok && dotdot_ok))
        return false;
    c->o->bad++;
    if ((!c->repair))
        return false;
    bool changed = false;
    const uint32_t dos = fs_dos_from_utc(fs_now_utc());
    if ((!dot_ok)) {
        memset(c->dirb, 0, 32);
        sfn_entry(c->dirb, ".          ", 0x10, cur, dos);
        changed = true;
    }
    if ((!dotdot_ok)) {
        memset((c->dirb + 32u), 0, 32);
        sfn_entry((c->dirb + 32u), "..         ", 0x10, parent, dos);
        changed = true;
    }
    for (unsigned j = 2; (j < 128u); (j++)) {
        uint8_t *ej = ((c->dirb + (j * 32u)));
        if ((ej[0] == 0xFF)) {
            bool all_ff = true;
            for (unsigned m = j; (m < 128u); (m++)) {
                if ((c->dirb[(m * 32u)] != 0xFF)) {
                    all_ff = false;
                    break;
                }
            }
            if (all_ff) {
                memset(ej, 0, ((128u - j) * 32u));
                changed = true;
                break;
            } else {
                ej[0] = 0xE5;
                changed = true;
            }
        }
    }
    return changed;
}

// ファイルの項目 e の鎖をたどって確かめる
// （共有・切れた鎖・大きさとの食い違い）。
// 項目を直したら true
static bool ck_file(ck_t *c, uint8_t *e) {
    bool changed = false;
    const uint16_t start = get16((e + 26));
    c->o->files++;
    uint32_t size = get32((e + 28));
    if ((start == 0u)) {
        if (size) {
            c->o->bad++;
            if (c->repair) {
                put32((e + 28), 0);
                changed = true;
            }
        }
        return changed;
    }
    if (((start < 2u) || (start >= (DF_CLUSTERS + 2u)))) {
        c->o->bad++;
        if (c->repair) {
            put16((e + 26), 0);
            put32((e + 28), 0);
            changed = true;
        }
        return changed;
    }
    unsigned ncl = 0;
    uint16_t p = start, prev = 0;
    bool cross = false;
    while ((((p >= 2u) && (p < (DF_CLUSTERS + 2u))) && (ncl < DF_CLUSTERS))) {
        if (ck_used(c, p)) {
            cross = true;
            break;
        }
        ck_mark(c->used, p);
        ncl++;
        const uint16_t nx = (uint16_t)fat12_get(c->fat, p);
        if ((nx >= 0xFF8u))
            break;
        if ((nx == 0u)) { // 鎖が途中で切れている: 終端にする
            if (c->repair) {
                fat12_set(c->fat, p, DF_EOC);
                c->fat_changed = true;
            }
            break;
        }
        prev = p;
        p = nx;
    }
    if (cross) {
        c->o->cross++;
        if (c->repair) {
            if (prev) {
                fat12_set(c->fat, prev, DF_EOC);
                c->fat_changed = true;
            } else {
                put16((e + 26), 0);
            } // 始まりから共有: このファイルは空にする
            size = (((uint32_t)ncl * SYSDISK_BLOCK));
            put32((e + 28), size);
            changed = true;
        }
        return changed; // 切った後の鎖は ncl 個ちょうど
    }
    const unsigned need = ((((size + SYSDISK_BLOCK) - 1u) / SYSDISK_BLOCK));
    if ((ncl < need)) { // 鎖が短い: 読める分までに切り詰める
        c->o->size_fixed++;
        if (c->repair) {
            put32((e + 28), ((uint32_t)ncl * SYSDISK_BLOCK));
            changed = true;
        }
    } else if ((ncl > need)) {
        ck_free_extra(c, start, need);
        if (((need == 0u) && c->repair)) {
            put16((e + 26), 0);
            changed = true;
        } // 大きさ 0: 鎖は全部空きにした
    }
    return changed;
}

// c->dirb の 128 項目を確かめる。*nchild に降りる子のフォルダの数。
// 直したら true
static bool ck_entries(ck_t *c, uint16_t first, uint16_t cur, uint16_t parent,
                       unsigned *nchild) {
    bool changed = false;
    for (unsigned k = 0; (k < 128u); (k++)) {
        uint8_t *e = ((c->dirb + (k * 32u)));
        if ((e[0] == 0x00))
            break;
        if ((e[0] == 0xE5))
            continue;
        const uint8_t attr = e[11];
        if (((attr == 0x0F) || (attr & 0x08u)))
            continue;        // 長い名前・ボリュームの名前
        if ((e[0] == '.')) { // `.` と `..`（壊れていることがある）
            const uint16_t self = (((first == 0u) ? 0u : cur));
            const uint16_t par = (((e[1] == '.') ? parent : self));
            if ((c->repair &&
                 ((get16((e + 26)) != par) || (get32((e + 28)) != 0u)))) {
                put16((e + 26), par);
                put32((e + 28), 0);
                changed = true;
            }
            continue;
        }
        if ((attr & 0x10u)) { // フォルダ
            const uint16_t start = get16((e + 26));
            c->o->dirs++;
            if (((start < 2u) || (start >= (DF_CLUSTERS + 2u)))) {
                c->o->bad++;
                continue;
            }
            (*nchild)++;
            continue;
        }
        if (ck_file(c, e))
            changed = true;
    }
    return changed;
}

static bool ck_dir(ck_t *c, uint16_t first, uint16_t parent, unsigned depth);

// ブロック block の子のフォルダ（nchild 個）へ降りる
static void ck_descend(ck_t *c, uint32_t block, unsigned nchild,
                       uint16_t first, unsigned depth) {
    for (unsigned k = 0, seen_dirs = 0; ((k < 128u) && (seen_dirs < nchild));
         (k++)) {
        sysdisk_flash_read(
            (block * SYSDISK_BLOCK), c->dirb,
            SYSDISK_BLOCK); // 降りる前に毎回（子が c->dirb を使う）
        const uint8_t *e = ((c->dirb + (k * 32u)));
        if ((e[0] == 0x00))
            break;
        if ((((((e[0] == 0xE5) || (e[0] == '.')) || (e[11] == 0x0F)) ||
              (e[11] & 0x08u)) ||
             (!(e[11] & 0x10u))))
            continue;
        seen_dirs++;
        const uint16_t child = get16((e + 26));
        if (((child < 2u) || (child >= (DF_CLUSTERS + 2u))))
            continue;
        (void)ck_dir(c, child, first, (depth + 1u)); // 途中の異常は数えて続ける
    }
}

// 子のフォルダへは、自分のブロックを読み直して k 番目の項目から降りる（2026-11-13 精査: 子の一覧 256 バイトを
// 段ごとにスタックへ積んでいて、32 段で 8KB を越えた）。降りたあとは c->dirb が子の中身になるので、毎回読み直す
static bool ck_dir(ck_t *c, uint16_t first, uint16_t parent, unsigned depth) {
    if ((depth > 32u)) {
        c->incomplete = true;
        return false;
    }
    uint16_t cur = first;
    unsigned guard = 0;
    for (;;) {
        // サブディレクトリのクラスタ
        if (((first != 0u) && (!ck_enter_cluster(c, cur))))
            return false;
        const uint32_t block =
            (((first == 0u) ? ROOT_BLOCK
                            : ((DATA_BLOCK + (uint32_t)cur) - 2u)));
        sysdisk_flash_read((block * SYSDISK_BLOCK), c->dirb, SYSDISK_BLOCK);
        bool changed = false;
        if (((first != 0u) && (cur == first)))
            changed = ck_fix_dots(c, cur, parent);
        unsigned nchild = 0;
        if (ck_entries(c, first, cur, parent, (&nchild)))
            changed = true;
        if ((c->repair && changed))
            write_block(block, c->dirb);
        ck_descend(c, block, nchild, first, depth);
        if ((first == 0u))
            break; // ルートは 1 ブロック
        if (((guard++) > DF_CLUSTERS))
            break;
        const uint16_t nx = (uint16_t)fat12_get(c->fat, cur);
        if ((((nx >= 0xFF8u) || (nx == 0u)) || (nx == cur)))
            break;
        cur = nx;
    }
    return true;
}

bool sysdisk_check(bool repair, sysdisk_check_t *out) {
    if (((!ready) || (!out)))
        return false;
    sysdisk_flush();
    if (sysdisk_busy())
        return false;
    memset(out, 0, sizeof *out);
    // 【2026-11-13】FAT が 1 ブロックなら起動時に取っておいた書き溜め（blk_keep）を借りる
    const bool use_keep =
        ((((FAT_BLOCKS == 1u) && blk_keep) && (!blk_dirty)) &&
         ((!blk) || (blk == blk_keep)));
    if (use_keep) {
        blk = NULL;
        blk_no = UINT32_MAX;
    }
    const uint32_t fat_bytes = (FAT_BLOCKS * SYSDISK_BLOCK);
#ifdef SGNANO_HOST_TEST
    uint8_t *fatb = ((use_keep ? blk_keep : (uint8_t *)malloc(fat_bytes)));
#else
    uint8_t *fatb =
        ((use_keep ? blk_keep
                   : (uint8_t *)vmem_alloc(fat_bytes, 4, VMEM_PLANE,
                                           "sysdisk fat")));
#endif
    uint8_t *dirb = blk_alloc();
    if (((!fatb) || (!dirb))) {
        if ((fatb && (!use_keep)))
            blk_free(fatb);
        if (dirb)
            blk_free(dirb);
        return false;
    }
    sysdisk_flash_read(SYSDISK_BLOCK, fatb, fat_bytes);
    ck_t c;
    memset((&c), 0, sizeof c);
    c.fat = fatb;
    c.dirb = dirb;
    c.o = out;
    c.repair = repair;
#if NFATS_IS_2
    const uint8_t *fat2 = ((fatb + (FAT_SECS * SEC)));
    if (memcmp(fatb, fat2, (FAT_SECS * SEC))) {
        out->fat2_fixed = 1;
        c.fat_changed = true;
        if (repair)
            memcpy((fatb + (FAT_SECS * SEC)), fatb, (FAT_SECS * SEC));
    }
#endif
    (void)ck_dir((&c), 0, 0, 0);
    // 走査が欠けたら、たどれなかったフォルダの中身を消さないよう、繋がっていないクラスタは残す。
    // システムの固定フォルダ（2〜6: SystemSettings, SystemFiles, SystemLogs, bin, sbin）は消さない
    if ((!c.incomplete))
        for (unsigned cl = DF_FIRST_FREE; (cl < (DF_CLUSTERS + 2u)); (cl++)) {
            if (((!ck_used((&c), cl)) && (fat12_get(c.fat, cl) != 0u))) {
                fat12_set(c.fat, cl, 0);
                out->freed++;
                c.fat_changed = true;
            }
        }
    if (repair) {
        for (unsigned cl = 2; (cl < DF_FIRST_FREE); (cl++)) {
            if ((fat12_get(fatb, cl) == 0u)) {
                fat12_set(fatb, cl, DF_EOC);
                c.fat_changed = true;
                out->bad++;
            }
        }
#if NFATS_IS_2
        memcpy((fatb + (FAT_SECS * SEC)), fatb, (FAT_SECS * SEC));
#endif
        if ((c.fat_changed || out->fat2_fixed)) {
            for (unsigned fb = 0; (fb < FAT_BLOCKS); (fb++))
                write_block((1u + fb), (fatb + (fb * SYSDISK_BLOCK)));
        }
        free_invalidate();
    }
    if ((!use_keep))
        blk_free(fatb);
    blk_free(dirb);
    return true;
}

typedef struct {
    uint32_t ent;
    uint16_t start, ncl, chain;
} df_file_t; // ent = フォルダの項目の位置（S: の先頭から）

static uint8_t *
    df_fat; // ブロック 1（FAT 2 つ）の写し（SRAM。フラッシュに書く間 XIP を止めるため）
static uint8_t *df_io; // 4KB の作業場（SRAM）
static df_file_t *df_files;
static bool df_on, zf_on;
static bool df_enfrag; // true = エンフラグ（鎖をランダムに組み直す）
static bool df_back;   // true = 高いクラスタ側へ寄せる（デフラグの向き）
static unsigned df_nfiles, df_cur, df_done_files, df_phase, df_budget;
static uint32_t df_done_clus, df_total_clus;
static uint32_t df_src, df_dst, df_left, df_new_start, df_ent, df_old_start,
    df_chain;
static uint16_t *df_free,
    *df_pick; // 空きクラスタの一覧・このファイルの行き先（エンフラグ）
static uint32_t df_nfree, df_pick_n, df_copy_i, df_rng;
static unsigned df_fat_blk; // 複数ブロック FAT を 1 ブロックずつ書くカウンタ
static uint32_t zf_next, zf_total, zf_done;
// 空きクラスタの数。FAT を書いたときだけ捨てる（2026-11-04: ファイラーが 1 秒ごとに
// 4.5KB をフラッシュから読み直していて、RGB555 の表示中に fifo_stall が出ていた）
static uint32_t free_cache;
static bool free_valid;
static void free_invalidate(void) {
    free_valid = false;
}

#ifdef SGNANO_HOST_TEST
static void *df_sram_alloc_n(size_t n) {
    return malloc(n);
}
static void df_sram_free(void *p) {
    free(p);
}
static void *df_list_alloc(size_t n) {
    return malloc(n);
}
static void df_list_free(void *p) {
    free(p);
}
#else
static void *df_sram_alloc_n(size_t n) {
    return vmem_alloc(n, 4, VMEM_PLANE, "S: defrag buffer");
}
static void df_sram_free(void *p) {
    vmem_free(p);
}
static void *df_list_alloc(size_t n) {
    return pmem_alloc(n, 4, VMEM_PLANE, "S: defrag files");
}
static void df_list_free(void *p) {
    pmem_free(p);
}
#endif

static uint32_t df_free_count(const uint8_t *fat) {
    uint32_t n = 0;
    for (uint32_t c = DF_FIRST_FREE; (c < (DF_CLUSTERS + 2u)); (c++))
        if ((!fat12_get(fat, c)))
            n++;
    return n;
}
uint32_t sysdisk_clusters(void) {
    return DF_CLUSTERS;
}
// 256 クラスタ（= 384 B、3 バイト境界に揃う）ずつ FAT12 を読む（静的バッファ不要）
#define FAT_CHUNK_CLUS 256u
#define FAT_CHUNK_BYTES ((FAT_CHUNK_CLUS * 3u) / 2u)
uint32_t sysdisk_free_clusters(void) {
    if ((!ready))
        return 0;
    if ((!free_valid)) {
        uint8_t buf[FAT_CHUNK_BYTES];
        uint32_t n = 0;
        const uint32_t end = (DF_CLUSTERS + 2u);
        for (uint32_t base = 0; (base < end); (base += FAT_CHUNK_CLUS)) {
            const uint32_t lim = (((base + FAT_CHUNK_CLUS) < end)
                                      ? FAT_CHUNK_CLUS
                                      : (end - base));
            const uint32_t bytes = ((((lim * 3u) + 1u) / 2u));
            sysdisk_flash_read((((uint32_t)RSVD_SECS * SEC) +
                                ((base * 3u) / 2u)),
                               buf, bytes);
            for (uint32_t i = 0; (i < lim); (i++)) {
                if ((((base + i) >= DF_FIRST_FREE) && (!fat12_get(buf, i))))
                    n++;
            }
        }
        free_cache = n;
        free_valid = true;
    }
    return free_cache;
}
uint64_t sysdisk_free_bytes(void) {
    return (((uint64_t)sysdisk_free_clusters() * SYSDISK_BLOCK));
}
bool sysdisk_cluster_map(uint8_t *out, unsigned max) {
    if ((((!ready) || (!out)) || (max < DF_CLUSTERS)))
        return false;
    uint8_t buf[FAT_CHUNK_BYTES];
    const uint32_t end = (DF_CLUSTERS + 2u);
    for (uint32_t base = 0; (base < end); (base += FAT_CHUNK_CLUS)) {
        const uint32_t lim = (((base + FAT_CHUNK_CLUS) < end) ? FAT_CHUNK_CLUS
                                                              : (end - base));
        const uint32_t bytes = ((((lim * 3u) + 1u) / 2u));
        sysdisk_flash_read((((uint32_t)RSVD_SECS * SEC) + ((base * 3u) / 2u)),
                           buf, bytes);
        for (uint32_t i = 0; (i < lim); (i++)) {
            if (((base + i) >= 2u))
                out[((base + i) - 2u)] = ((fat12_get(buf, i) ? 1u : 0u));
        }
    }
    return true;
}

static void df_drop_cache(void) {
    sysdisk_flush();
    if (blk) {
        if (blk_dirty)
            sysdisk_flush();
        if ((blk != blk_keep))
            blk_free(blk);
        blk = NULL;
    }
    blk_no = UINT32_MAX;
}
static bool df_work_open(void) {
    if (rq.on)
        return false;
    df_drop_cache();
    const uint32_t fat_bytes = (FAT_BLOCKS * SYSDISK_BLOCK);
    if ((!df_fat))
        df_fat = (uint8_t *)df_sram_alloc_n(fat_bytes);
    if ((!df_io))
        df_io = (uint8_t *)df_sram_alloc_n(SYSDISK_BLOCK);
    if (((!df_fat) || (!df_io))) {
        if (df_fat) {
            df_sram_free(df_fat);
            df_fat = NULL;
        }
        if (df_io) {
            df_sram_free(df_io);
            df_io = NULL;
        }
        return false;
    }
    sysdisk_flash_read(((uint32_t)RSVD_SECS * SEC), df_fat, fat_bytes);
    return true;
}
static void df_work_close(void) {
    if ((df_on || zf_on))
        return;
    work_cancel();
    work_display_show();
    sysdisk_work_live(false); // 次の作業（Ruby など）は従来どおり表示を隠す
    if (df_fat) {
        df_sram_free(df_fat);
        df_fat = NULL;
    }
    if (df_io) {
        df_sram_free(df_io);
        df_io = NULL;
    }
    if (df_files) {
        df_list_free(df_files);
        df_files = NULL;
    }
    if (df_free) {
        df_list_free(df_free);
        df_free = NULL;
    }
    if (df_pick) {
        df_list_free(df_pick);
        df_pick = NULL;
    }
}
bool sysdisk_work_active(void) {
    return ((df_on || zf_on));
}
void sysdisk_work_abort(void) {
    df_on = false;
    zf_on = false;
    df_work_close();
}

// ファイルの鎖を確かめ、データのクラスタ数と鎖の長さを覚える。壊れていれば触らない（true を返すが加えない）
static bool df_add(uint32_t ent, uint32_t start, uint32_t size) {
    if ((((!size) || (start < 2u)) || (start >= (DF_CLUSTERS + 2u))))
        return true;
    if ((df_nfiles >= DF_MAX_FILES))
        return false;
    const uint32_t ncl = ((((size + SYSDISK_BLOCK) - 1u) / SYSDISK_BLOCK));
    if ((ncl > DF_CLUSTERS))
        return true;
    uint32_t c = start, len = 0;
    bool eoc = false;
    while ((((c >= 2u) && (c < (DF_CLUSTERS + 2u))) && (len <= DF_CLUSTERS))) {
        const unsigned v = fat12_get(df_fat, c);
        if ((!v))
            return true; // 空きを指す鎖: 触らない
        len++;
        if ((v >= 0xFF8u)) {
            eoc = true;
            break;
        }
        c = v;
    }
    if (((!eoc) || (len < ncl)))
        return true;
    df_files[df_nfiles].ent = ent;
    df_files[df_nfiles].start = (uint16_t)start;
    df_files[df_nfiles].ncl = (uint16_t)ncl;
    df_files[df_nfiles].chain = (uint16_t)len;
    df_nfiles++;
    return true;
}

// 1 つのフォルダの塊を読み、中のフォルダをたどり、ファイルを集める。子を読むと df_io が変わるので、戻ったら親を読み直す
static bool df_scan_block(uint32_t block, unsigned depth) {
    if (((depth > 16u) || (!df_budget)))
        return false;
    df_budget--;
    sysdisk_flash_read((block * SYSDISK_BLOCK), df_io, SYSDISK_BLOCK);
    uint32_t off = 0;
    while ((off < SYSDISK_BLOCK)) {
        const uint8_t *e = ((df_io + off));
        if ((e[0] == 0))
            return true;
        if (((((e[0] != 0xE5) && (e[11] != 0x0F)) && (!(e[11] & 0x08))) &&
             (e[0] != '.'))) {
            const uint32_t c = get16((e + 26));
            const uint32_t size = get32((e + 28));
            if ((e[11] &
                 0x10)) { // フォルダ: 中をたどる（フォルダ自身は動かさない）
                if (((c >= 2u) && (c < (DF_CLUSTERS + 2u)))) {
                    const uint32_t next = ((off + 32u));
                    uint32_t cc = c;
                    while (((cc >= 2u) && (cc < (DF_CLUSTERS + 2u)))) {
                        if ((!df_scan_block(((DATA_BLOCK + cc) - 2u),
                                            (depth + 1u))))
                            return false;
                        const unsigned v = fat12_get(df_fat, cc);
                        if (((!v) || (v >= 0xFF8u)))
                            break;
                        cc = v;
                    }
                    sysdisk_flash_read((block * SYSDISK_BLOCK), df_io,
                                       SYSDISK_BLOCK);
                    if ((next >= SYSDISK_BLOCK))
                        return true;
                    off = next;
                    continue;
                }
            } else if ((!df_add(((block * SYSDISK_BLOCK) + off), c, size)))
                return false;
        }
        off += 32u;
    }
    return true;
}

static void df_sort(void) {
    for (unsigned i = 1; (i < df_nfiles); (i++)) {
        const df_file_t t = df_files[i];
        unsigned j = i;
        while ((j && (df_files[(j - 1u)].start > t.start))) {
            df_files[j] = df_files[(j - 1u)];
            j--;
        }
        df_files[j] = t;
    }
}

// ファイルより上（start より大きい側）に、n クラスタの続いた空きがあるか。あれば先頭（低い側）を *out に
static bool df_find_run_back(uint32_t n, uint32_t above, uint32_t *out) {
    uint32_t run = 0;
    for (uint32_t c = (DF_CLUSTERS + 1u); ((c > above) && (c >= DF_FIRST_FREE));
         (c--)) {
        if ((!fat12_get(df_fat, c))) {
            if (((++run) == n)) {
                *out = c;
                return true;
            } // c がこの連続空きの先頭（低い側）
        } else
            run = 0;
    }
    return false;
}

static bool df_find_run(uint32_t n, uint32_t below, uint32_t *out) {
    uint32_t run = 0, start = 0;
    for (uint32_t c = DF_FIRST_FREE; ((c < (DF_CLUSTERS + 2u)) && (c < below));
         (c++)) {
        if ((!fat12_get(df_fat, c))) {
            if ((!run))
                start = c;
            if (((++run) == n)) {
                *out = start;
                return true;
            }
        } else
            run = 0;
    }
    return false;
}

static bool df_enfrag_seeded;
static bool df_start(bool enfrag, bool back, uint32_t *files,
                     uint32_t *clusters) {
    feed_wd();
    if ((((!ready) || (!files)) || (!clusters))) {
        sysdisk_work_live(false);
        return false;
    }
    if ((df_on || zf_on))
        sysdisk_work_abort(); // ESC で止めた前の仕事が残っていたら片付ける
    if ((!df_work_open())) {
        sysdisk_work_live(false);
        return false;
    }
    if ((!df_files))
        df_files =
            (df_file_t *)df_list_alloc((DF_MAX_FILES * sizeof(df_file_t)));
    if ((!df_files)) {
        df_work_close();
        return false;
    }
    df_nfiles = 0;
    df_budget = ((DF_CLUSTERS + 2u));
    if ((!df_scan_block(ROOT_BLOCK, 0u))) {
        df_work_close();
        return false;
    }
    df_sort();
    if ((back && (!enfrag))) { // 高いクラスタのファイルから順に、上へ寄せる
        for (unsigned i = 0, j = df_nfiles; ((i + 1u) < j); (i++), (j--)) {
            const df_file_t t = df_files[i];
            df_files[i] = df_files[(j - 1u)];
            df_files[(j - 1u)] = t;
        }
    }
    df_enfrag = enfrag;
    df_back = back;
    df_nfree = 0;
    if (enfrag) {
        if ((!df_free))
            df_free =
                (uint16_t *)df_list_alloc((DF_CLUSTERS * sizeof(uint16_t)));
        if ((!df_pick))
            df_pick =
                (uint16_t *)df_list_alloc((DF_CLUSTERS * sizeof(uint16_t)));
        if (((!df_free) || (!df_pick))) {
            df_work_close();
            return false;
        }
        for (uint32_t c = DF_FIRST_FREE; (c < (DF_CLUSTERS + 2u)); (c++))
            if ((!fat12_get(df_fat, c)))
                df_free[(df_nfree++)] = (uint16_t)c;
        if ((!df_enfrag_seeded)) {
#ifdef SGNANO_HOST_TEST
            df_rng = 0x12345678u;
#else
            df_rng = ((time_us_32() | 1u));
#endif
        }
    }
    df_total_clus = 0;
    for (unsigned i = 0; (i < df_nfiles); (i++))
        if (((!enfrag) || (df_files[i].ncl >= 2u)))
            df_total_clus += df_files[i].ncl;
    df_done_clus = ((df_done_files = ((df_cur = ((df_phase = 0))))));
    df_on = true;
    work_display_hide();
    *files = df_nfiles;
    *clusters = df_total_clus;
    return true;
}
bool sysdisk_defrag_start_dir(uint32_t *files, uint32_t *clusters, bool back) {
    return df_start(false, back, files, clusters);
}
bool sysdisk_defrag_start(uint32_t *files, uint32_t *clusters) {
    return df_start(false, false, files, clusters);
}
bool sysdisk_enfrag_start(uint32_t *files, uint32_t *clusters) {
    return df_start(true, false, files, clusters);
}
void sysdisk_enfrag_seed(uint32_t seed) {
    df_rng = ((seed ? seed : 1u));
    df_enfrag_seeded = true;
}

static uint32_t df_rand(void) {
    df_rng ^= ((df_rng << 13));
    df_rng ^= ((df_rng >> 17));
    df_rng ^= ((df_rng << 5));
    return df_rng;
}
static void df_progress(uint32_t *done, uint32_t *total, uint32_t *done_files,
                        uint32_t *files) {
    *done = df_done_clus;
    *total = df_total_clus;
    *done_files = df_done_files;
    *files = df_nfiles;
}

bool sysdisk_defrag_step(uint32_t *done, uint32_t *total, uint32_t *done_files,
                         uint32_t *files, bool *finished) {
    feed_wd();
    if ((((((!done) || (!total)) || (!done_files)) || (!files)) || (!finished)))
        return false;
    *finished = false;
    if ((!df_on)) {
        *finished = true;
        return false;
    }
    if (work_waiting) {
        if ((!work_ready())) {
            df_progress(done, total, done_files, files);
            return true;
        }
    }
    if ((df_cur >= df_nfiles)) {
        *done = df_total_clus;
        *total = df_total_clus;
        *done_files = df_nfiles;
        *files = df_nfiles;
        *finished = true;
        df_on = false;
        df_work_close();
        return true;
    }
    const df_file_t *f = (&df_files[df_cur]);
    if ((df_phase == 0u)) {
        df_new_start = 0;
        if (df_enfrag) { // 空きから n クラスタをランダムに選ぶ（重複なし）
            if ((f->ncl < 2u)) {
                df_done_files++;
                df_cur++; // 1 クラスタのファイルは対象外
            } else if ((df_nfree < f->ncl)) {
                df_done_clus += f->ncl;
                df_done_files++;
                df_cur++; // 空きが足りない: そのまま
            } else {
                df_pick_n = f->ncl;
                for (uint32_t i = 0; (i < df_pick_n); (i++)) {
                    const uint32_t j = ((df_rand() % df_nfree));
                    df_pick[i] = df_free[j];
                    df_free[j] =
                        df_free[(--df_nfree)]; // 選んだ所を空きの一覧から外す
                }
                df_src = f->start;
                df_copy_i = 0;
                df_old_start = f->start;
                df_chain = f->chain;
                df_ent = f->ent;
                df_new_start = df_pick[0];
                df_phase = 1u;
            }
        } else if ((f->ncl &&
                    (df_back
                         ? df_find_run_back(f->ncl, f->start, (&df_new_start))
                         : df_find_run(f->ncl, f->start, (&df_new_start))))) {
            df_src = f->start;
            df_dst = df_new_start;
            df_left = f->ncl;
            df_old_start = f->start;
            df_chain = f->chain;
            df_ent = f->ent;
            df_phase = 1u;
        } else { // もう下へ寄せられない: そのまま
            df_done_clus += f->ncl;
            df_done_files++;
            df_cur++;
        }
    } else if ((df_phase == 1u)) { // 中身を 1 クラスタ写す
        if (df_enfrag)
            df_dst = df_pick[df_copy_i];
        sysdisk_flash_read((((DATA_BLOCK + df_src) - 2u) * SYSDISK_BLOCK),
                           df_io, SYSDISK_BLOCK);
        work_write(((DATA_BLOCK + df_dst) - 2u), df_io);
        df_src = fat12_get(df_fat, df_src);
        df_done_clus++;
        if (df_enfrag) {
            df_copy_i++;
            if ((df_copy_i == df_pick_n)) {
                df_fat_blk = 0;
                df_phase = 2u;
            }
        } else {
            df_dst++;
            df_left--;
            if ((!df_left)) {
                df_fat_blk = 0;
                df_phase = 2u;
            }
        }
    } else if ((df_phase == 2u)) { // 行き先の鎖を FAT に（元の鎖は残す）
        if ((df_fat_blk == 0u)) {
            for (unsigned fno = 0; (fno < NFATS); (fno++)) {
                uint8_t *fat = ((df_fat + ((fno * FAT_SECS) * SEC)));
                if (df_enfrag) {
                    for (uint32_t i = 0; (i < df_pick_n); (i++)) {
                        const unsigned v =
                            ((((i + 1u) < df_pick_n)
                                  ? (unsigned)df_pick[(i + 1u)]
                                  : DF_EOC));
                        fat12_set(fat, df_pick[i], v);
                    }
                } else {
                    for (uint32_t i = 0; (i < f->ncl); (i++)) {
                        const unsigned v =
                            ((((i + 1u) < f->ncl)
                                  ? (unsigned)((df_new_start + i) + 1u)
                                  : DF_EOC));
                        fat12_set(fat, (df_new_start + i), v);
                    }
                }
            }
        }
        work_write((1u + df_fat_blk), (df_fat + (df_fat_blk * SYSDISK_BLOCK)));
        if (((++df_fat_blk) >= FAT_BLOCKS)) {
            df_fat_blk = 0;
            df_phase = 3u;
        }
    } else if ((df_phase == 3u)) { // フォルダの項目の先頭クラスタを行き先へ
        const uint32_t no = ((df_ent / SYSDISK_BLOCK)),
                       off = ((df_ent % SYSDISK_BLOCK));
        sysdisk_flash_read((no * SYSDISK_BLOCK), df_io, SYSDISK_BLOCK);
        put16(((df_io + off) + 26u), (uint16_t)df_new_start);
        work_write(no, df_io);
        df_fat_blk = 0;
        df_phase = 4u;
    } else { // 元の鎖を空きに（ファイルはもう行き先を指している）
        if ((df_fat_blk == 0u)) {
            uint32_t c = df_old_start;
            for (uint32_t i = 0; (i < df_chain); (i++)) {
                const unsigned v = fat12_get(df_fat, c);
                fat12_set(df_fat, c, 0);
#if NFATS_IS_2
                fat12_set((df_fat + (FAT_SECS * SEC)), c, 0);
#endif
                if ((df_enfrag && (df_nfree < DF_CLUSTERS)))
                    df_free[(df_nfree++)] = (uint16_t)c; // 次に使える空きへ
                if ((((v >= 0xFF8u) || (v < 2u)) ||
                     (v >= (DF_CLUSTERS + 2u))))
                    break;
                c = v;
            }
        }
        work_write((1u + df_fat_blk), (df_fat + (df_fat_blk * SYSDISK_BLOCK)));
        if (((++df_fat_blk) >= FAT_BLOCKS)) {
            df_fat_blk = 0;
            df_done_clus += f->ncl;
            df_done_files++;
            df_cur++;
            df_phase = 0u;
        }
    }
    *done = df_done_clus;
    *total = df_total_clus;
    *done_files = df_done_files;
    *files = df_nfiles;
    return true;
}

bool sysdisk_enfrag_step(uint32_t *done, uint32_t *total, uint32_t *done_files,
                         uint32_t *files, bool *finished) {
    return sysdisk_defrag_step(done, total, done_files, files, finished);
}

bool sysdisk_zero_start(uint32_t *clusters) {
    feed_wd();
    if (((!ready) || (!clusters))) {
        sysdisk_work_live(false);
        return false;
    }
    if ((df_on || zf_on))
        sysdisk_work_abort(); // 同上
    if ((!df_work_open())) {
        sysdisk_work_live(false);
        return false;
    }
    zf_total = df_free_count(df_fat);
    zf_next = DF_FIRST_FREE;
    zf_done = 0;
    zf_on = true;
    work_display_hide();
    *clusters = zf_total;
    return true;
}

bool sysdisk_zero_step(uint32_t *done, uint32_t *total, bool *finished) {
    feed_wd();
    if ((((!done) || (!total)) || (!finished)))
        return false;
    *finished = false;
    if ((!zf_on)) {
        *finished = true;
        return false;
    }
    if (work_waiting) {
        if ((!work_ready())) {
            *done = zf_done;
            *total = zf_total;
            return true;
        }
    }
    while (((zf_next < (DF_CLUSTERS + 2u)) &&
            ((zf_next < DF_FIRST_FREE) || fat12_get(df_fat, zf_next))))
        zf_next++;
    if ((zf_next >= (DF_CLUSTERS + 2u))) {
        *done = zf_total;
        *total = zf_total;
        *finished = true;
        zf_on = false;
        df_work_close();
        return true;
    }
    const uint32_t c = (zf_next++);
    if ((c < DF_FIRST_FREE))
        return true;
    memset(df_io, 0, SYSDISK_BLOCK);
    work_write(((DATA_BLOCK + c) - 2u), df_io);
    *done = (++zf_done);
    *total = zf_total;
    return true;
}

// ---- ファイルの場所をフォルダの並びから直に探す（2026-11-16、時刻の記録 app/rtcsave.c）----
// usbfat を通さない（どのタスクのアプリ時間からでも、usbfat が塞がっていても引ける）。書き溜め（blk）があればそちらを読む。
// path は "SystemSettings/TIMEIDX.DAT" の形（長い名前・8.3 の名前のどちらとも、大文字小文字を区別しない。ASCII だけ）
static void sf_sec_read(uint32_t lba, uint8_t *dst) {
    if (((blk && blk_dirty) && ((lba / SPB) == blk_no)))
        memcpy(dst, (blk + ((lba % SPB) * SEC)), SEC);
    else
        sysdisk_flash_read((lba * SEC), dst, SEC);
}
static unsigned sf_fat_next(unsigned c) { // FAT12 の次のクラスタ
    const uint32_t off = (((c * 3u) / 2u));
    uint8_t b[SEC];
    sf_sec_read((RSVD_SECS + (off / SEC)), b);
    uint8_t lo = b[(off % SEC)], hi;
    if (((off % SEC) == (SEC - 1u))) {
        sf_sec_read(((RSVD_SECS + (off / SEC)) + 1u), b);
        hi = b[0];
    } else
        hi = b[((off % SEC) + 1u)];
    const unsigned v = (((unsigned)lo | ((unsigned)hi << 8)));
    return (((c & 1u) ? (v >> 4) : (v & 0xFFFu)));
}
static char sf_lc(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}
static bool sf_name_eq(const char *a, unsigned an, const char *b) {
    unsigned i = 0;
    for (; ((i < an) && b[i]); (i++))
        if ((sf_lc(a[i]) != sf_lc(b[i])))
            return false;
    return (((i == an) && (!b[i])));
}
// フォルダ（first = 0 ならルート）の中で名前 nm（長さ n）を探す
static bool sf_dir_find(unsigned first, const char *nm, unsigned n,
                        unsigned *clus, uint32_t *size, bool *is_dir) {
    char lfn[64];
    bool have_lfn = false;
    uint8_t b[SEC];
    unsigned c = first, guard = 0;
    for (;;) {
        const uint32_t lba0 = ((first ? (DATA_SEC + ((c - 2u) * SPB))
                                      : (RSVD_SECS + (NFATS * FAT_SECS))));
        const uint32_t secs = ((first ? SPB : ROOT_SECS));
        for (uint32_t k = 0; (k < secs); (k++)) {
            sf_sec_read((lba0 + k), b);
            for (unsigned o = 0; (o < SEC); (o += 32u)) {
                const uint8_t *e = ((b + o));
                if ((e[0] == 0))
                    return false;
                if ((e[0] == 0xE5)) {
                    have_lfn = false;
                    continue;
                }
                if ((e[11] == 0x0F)) { // 長い名前の断片（後ろから並ぶ）
                    const unsigned seq = ((e[0] & 0x1Fu));
                    if ((e[0] & 0x40u)) {
                        memset(lfn, 0, sizeof lfn);
                        have_lfn = true;
                    }
                    static const uint8_t at[13] = {1,  3,  5,  7,  9,  14, 16,
                                                   18, 20, 22, 24, 28, 30};
                    for (unsigned i = 0; (i < 13u); (i++)) {
                        const unsigned pos = ((((seq - 1u) * 13u) + i));
                        const uint16_t ch =
                            (uint16_t)(e[at[i]] | (e[(at[i] + 1u)] << 8));
                        if ((((pos < (sizeof lfn - 1u)) && ch) &&
                             (ch != 0xFFFFu)))
                            lfn[pos] = (((ch < 0x80u) ? (char)ch : '?'));
                    }
                    continue;
                }
                if ((e[11] & 0x08u)) {
                    have_lfn = false;
                    continue;
                } // ボリュームの名前
                char sn[13];
                unsigned k2 = 0;
                for (unsigned i = 0; ((i < 8u) && (e[i] != ' ')); (i++))
                    sn[(k2++)] = (char)e[i];
                if ((e[8] != ' ')) {
                    sn[(k2++)] = '.';
                    for (unsigned i = 8; ((i < 11u) && (e[i] != ' ')); (i++))
                        sn[(k2++)] = (char)e[i];
                }
                sn[k2] = 0;
                const bool hit = ((sf_name_eq(nm, n, sn) ||
                                   (have_lfn && sf_name_eq(nm, n, lfn))));
                have_lfn = false;
                if (hit) {
                    *clus = (unsigned)(e[26] | (e[27] << 8));
                    *size = (((((uint32_t)e[28] | ((uint32_t)e[29] << 8)) |
                               ((uint32_t)e[30] << 16)) |
                              ((uint32_t)e[31] << 24)));
                    *is_dir = (((e[11] & 0x10u) != 0));
                    return true;
                }
            }
        }
        if ((!first))
            return false;
        c = sf_fat_next(c);
        if ((((c < 2u) || (c >= 0xFF8u)) || ((++guard) > DF_CLUSTERS)))
            return false;
    }
}
bool sysdisk_find(const char *path, uint32_t *lba, uint32_t *size) {
    if (((!ready) || (!path)))
        return false;
    unsigned c = 0;
    uint32_t sz = 0;
    bool dir = true;
    while ((*path)) {
        const char *e = strchr(path, '/');
        const unsigned n =
            ((e ? (unsigned)(e - path) : (unsigned)strlen(path)));
        if (((!dir) || (!sf_dir_find(c, path, n, (&c), (&sz), (&dir)))))
            return false;
        path += n;
        if (((*path) == '/'))
            path++;
    }
    if ((dir || (c < 2u)))
        return false;
    *lba = ((DATA_SEC + ((c - 2u) * SPB)));
    *size = sz;
    return true;
}
bool sysdisk_file_lba(const char *path, uint32_t off, uint32_t *lba) {
    uint32_t first, size;
    if ((((!sysdisk_find(path, (&first), (&size))) || (off >= size)) ||
         (off % SEC)))
        return false;
    unsigned c = (unsigned)(((first - DATA_SEC) / SPB) + 2u);
    for (uint32_t k = (off / SYSDISK_BLOCK); k; (k--)) {
        c = sf_fat_next(c);
        if (((c < 2u) || (c >= 0xFF0u)))
            return false;
    }
    *lba = (((DATA_SEC + ((c - 2u) * SPB)) + ((off % SYSDISK_BLOCK) / SEC)));
    return true;
}
bool sysdisk_file_read(const char *path, uint32_t off, uint8_t *dst,
                       uint32_t len) {
    uint32_t lba;
    if ((!sysdisk_file_lba(path, off, (&lba))))
        return false;
    for (uint32_t o = 0; (o < len); (o += SEC)) {
        if ((o && (((off + o) % SYSDISK_BLOCK) == 0u))) { // 次のクラスタ
            const unsigned c =
                sf_fat_next((unsigned)((((lba - 1u) - DATA_SEC) / SPB) + 2u));
            if (((c < 2u) || (c >= 0xFF0u)))
                return false;
            lba = ((DATA_SEC + ((c - 2u) * SPB)));
        }
        sf_sec_read((lba++), (dst + o));
    }
    return true;
}
// lba から 4KB（1 クラスタ）を読む（書き溜めも見る）
void sysdisk_read_block(uint32_t lba, uint8_t *dst) {
    for (uint32_t k = 0; (k < SPB); (k++))
        sf_sec_read((lba + k), (dst + (k * SEC)));
}

// ---- 読み書き（usbfat から）----
bool sysdisk_io(bool write, uint32_t lba, uint32_t n, uint8_t *p,
                sysdisk_done_fn done) {
    if (((((rq.on || (!ready)) || (!n)) || (lba >= SYSDISK_SECTORS)) ||
         (n > (SYSDISK_SECTORS - lba))))
        return false;
    rq.write = write;
    rq.map = false;
    rq.lba = lba;
    rq.n = n;
    rq.done_n = 0;
    rq.p = p;
    rq.done = done;
    rq.on = true;
    return true;
}

// 読むだけなら、フラッシュの像をそのまま指す（写さない）。usbfat の読み出しの受け場をタダにするため（2026-10-28）。
// 書き溜め（blk）が残っていたら、先に書き出してから指す（古い中身を指さない）
bool sysdisk_map(uint32_t lba, uint32_t n, const uint8_t **p,
                 sysdisk_done_fn done) {
    if ((((((rq.on || (!ready)) || (!n)) || (!p)) ||
          (lba >= SYSDISK_SECTORS)) ||
         (n > (SYSDISK_SECTORS - lba))))
        return false;
    rq.write = false;
    rq.map = true;
    rq.lba = lba;
    rq.n = n;
    rq.done_n = 0;
    rq.p = NULL;
    rq.map_out = p;
    rq.done = done;
    rq.on = true;
    return true;
}

static void finish(bool ok) {
    rq.on = false;
    if ((!ok))
        sysdisk_stats.fails++;
    const sysdisk_done_fn d = rq.done;
    rq.done = NULL;
    if (d)
        d(ok); // 中で次の読み書きを預けることがある
}

// 1 セクタを進める。書き出しを始めたら（56ms ほどかかった）true を返し、このフレームはここまで
static bool step(void) {
    const uint32_t lba = ((rq.lba + rq.done_n)), no = ((lba / SPB)),
                   in = (((lba % SPB) * SEC));
    uint8_t *dst = ((rq.p + (rq.done_n * SEC)));
    if ((!rq.write)) {
        if (((blk && blk_dirty) && (no == blk_no)))
            memcpy(dst, (blk + in), SEC); // 書き溜めの中
        else
            sysdisk_flash_read((lba * SEC), dst, SEC);
        sysdisk_stats.reads++;
    } else {
        if ((!blk)) {
            blk = ((blk_keep ? blk_keep : blk_alloc()));
            if ((!blk)) {
                finish(false);
                return false;
            }
        }
        if ((blk_dirty && (no != blk_no))) {
            flush_blk();
            return true;
        }
        if (((no != blk_no) || (!blk_dirty))) {
            if ((no != blk_no)) {
                sysdisk_flash_read((no * SYSDISK_BLOCK), blk, SYSDISK_BLOCK);
                blk_no = no;
            }
        }
        memcpy((blk + in), dst, SEC);
        blk_dirty = true;
        sysdisk_stats.writes++;
    }
    if (((++rq.done_n) == rq.n))
        finish(true);
    return false;
}

bool usbfat_busy(void);
void sysdisk_app_time(void) {
    for (unsigned guard = 0; (guard < 4096u); (guard++)) {
        if (wq.on) { // デフラグ・0 クリアの書き込み（メインループのスタックで）
            const uint32_t no = wq.no;
            const uint8_t *src = wq.src;
            write_block(no, src);
            wq.on = false;
            wq.done = true;
            return;
        }
        if (rq.on) {
            if (rq.map) { // 読むだけ: フラッシュの中をそのまま指す（2026-10-28）
                if (blk_dirty) { // まだ書き出していない中身がある: 先に書いてから
                    if ((video_app_us_left() < FLUSH_MIN_US))
                        return;
                    flush_blk();
                    return; // 次のアプリ時間に指す
                }
                *rq.map_out = sysdisk_flash_map((rq.lba * SEC));
                finish(true);
                return;
            }
            const bool flushing = (((rq.write && blk_dirty) &&
                                    (((rq.lba + rq.done_n) / SPB) != blk_no)));
            if ((video_app_us_left() < (flushing ? FLUSH_MIN_US : READ_MIN_US)))
                return;
            if (step())
                return;
            continue;
        }
        // 預かりが無く、usbfat の操作も終わった: 書き溜めを書き出し、受け場を返す
        if ((blk_dirty && (!usbfat_busy()))) {
            if ((video_app_us_left() < FLUSH_MIN_US))
                return;
            flush_blk();
            return;
        }
        if (((blk && (!blk_dirty)) && (!usbfat_busy()))) {
            if ((blk != blk_keep))
                blk_free(blk);
            blk = NULL;
            blk_no = UINT32_MAX;
        }
        return;
    }
}
