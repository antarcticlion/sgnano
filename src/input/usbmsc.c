// USB メモリ（マスストレージ、ホスト）。仕様は usbmsc.h を参照。
//
// TinyUSB の MSC ホストドライバ（`CFG_TUH_MSC`）を使う。
//
// 【重要・2026-09-26 実測】**バルク転送も、あの「8本の枠」を消費する。**
// RP2350 のホストは EP0 以外のすべてのエンドポイントを `int_ep_addr_ctrl[8]` で
// 扱うので、種別（割り込み/バルク）に関わらず1本ずつ取る。
// USB メモリは IN と OUT で **2本**使う。`U` の `[hw] intep` 行の `ep_ctrl` の
// bit27-26 が種別（2=バルク、3=割り込み）で、実測は `a8...` = バルクだった。
// 「バルクなら枠を使わない」は誤り。
//
// 【重要】読み出しの完了はコールバックで来る。バッファは転送中も生きている必要が
// あるので静的に置き、DMA の都合で 4 バイト境界に載せる。
// **バッファは1つを共用している**ので、同時に2台以上へ読み出しを投げてはいけない
// （`usbmsc_read_sector()` は先頭の1台だけに投げる）。

#include "input/usbmsc.h"
#include "input/msc512.h"

#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "pico/stdlib.h"
#include "mem/appmem.h"
#include "input/usbfat.h"
#include "input/usbata.h"
#include "input/usbata_int.h"
#include "input/usbkbd.h"

#if CFG_TUH_MSC

static usbmsc_t drives[USBMSC_MAX];

// 実機の試し用（2026-11-05、積み残し 52）。本物の「最初のコマンドに答えない USB メモリ」を
// 用意できないので、時間切れの見張りから先（bulk の取り下げ・BOT の立て直し・blacklist・
// ホストの作り直し）を、つながっている機器を相手に短い時間で通す。通常は使わない。
static bool msc_test_no_answer;
void usbmsc_test_no_answer(bool on) {
    msc_test_no_answer = on;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    for (unsigned i = 0; (i < USBMSC_MAX); (i++))
        if (drives[i].connected) {
            drives[i].last_ms = now;
            drives[i].stall_count = 0;
        }
    printf("[msc] test: %s\n",
           (on ? "pretending the device does not answer" : "back to normal"));
}

// 転送中も生きている必要があるので静的に置く
CFG_TUH_MEM_SECTION static uint8_t sector_buf[512] CFG_TUH_MEM_ALIGN;
CFG_TUH_MEM_SECTION static scsi_inquiry_resp_t inquiry_resp CFG_TUH_MEM_ALIGN;

static int find_drive(uint8_t daddr) {
    for (unsigned i = 0; (i < USBMSC_MAX); (i++))
        if ((drives[i].connected && (drives[i].daddr == daddr)))
            return (int)i;
    return -1;
}

// ---- 異常な機器をこの起動の間だけ覚える（2026-11-04）----
// 最初のコマンドに答えない USB メモリは、転送を残したままホストを作り直すと TinyUSB の
// 「ep 80 was already available」などで panic し、再起動を繰り返す。時間切れを2回見たら
// その VID:PID を覚え、ホストを作り直したあとはマウントしても INQUIRY を出さない。
// 同じ型番の正常な機器もこの起動の間だけ無視されるが、panic の堂々巡りよりはよい。
#define MSC_BAD_MAX 4
static struct {
    uint16_t vid, pid;
} bad_list[MSC_BAD_MAX];
static unsigned bad_n;

static bool bad_match(uint16_t vid, uint16_t pid) {
    for (unsigned i = 0; (i < bad_n); (i++))
        if (((bad_list[i].vid == vid) && (bad_list[i].pid == pid)))
            return true;
    return false;
}
static void bad_add(uint16_t vid, uint16_t pid) {
    if (bad_match(vid, pid))
        return;
    if ((bad_n < MSC_BAD_MAX)) {
        bad_list[bad_n].vid = vid;
        bad_list[bad_n].pid = pid;
        bad_n++;
    }
    printf("[msc] %04X:%04X will be ignored until the next reset\n", vid, pid);
}

static void abort_bulk(uint8_t daddr) {
    if ((daddr >= USBATA_ADDR_MAX))
        return;
    const usbata_bot_t *b = (&usbata_bot[daddr]);
    if (b->ep_in)
        (void)usbkbd_cancel_xfer(daddr, b->ep_in);
    if (b->ep_out)
        (void)usbkbd_cancel_xfer(daddr, b->ep_out);
}

// 転送が1つ終わった（usbata_hook.c の msch_xfer_cb の包みから。SRAM）
void usbmsc_note_xfer(uint8_t daddr) {
    const int i = find_drive(daddr);
    if ((i < 0))
        return;
    drives[i].last_ms = to_ms_since_boot(get_absolute_time());
    drives[i].stall_count = 0;
}

// 時間切れの見張り。usbpart_poll からアプリ時間に呼ぶ。
// tuh_msc_ready() が false のまま 8 秒（2048 バイトの MO は 25 秒）たったら、
// bulk の転送をハードウェアと TinyUSB の両方から取り下げ、BOT の Reset Recovery を出す。
// 2 回続いたらその機器を諦めてホストを作り直す（マウントし直しても INQUIRY を出さない）。
void usbmsc_poll(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
        usbmsc_t *d = (&drives[i]);
        if (((!d->connected) || (d->stall_count >= 2)))
            continue;
        if (((!msc_test_no_answer) && tuh_msc_ready(d->daddr))) {
            d->last_ms = now;
            d->stall_count = 0;
            continue;
        }
        if ((!d->last_ms)) {
            d->last_ms = now;
            continue;
        }
        // HDD (especially a spinning JMS578) can take longer than 8 s to answer
        // under load; 60 s still bounds a truly stuck device (2026-11-11: 25 s was
        // too short for a 40 GB JMS578 during a folder copy).
        const uint32_t limit = ((msc_test_no_answer ? 1000u : 60000u));
        if (((uint32_t)(now - d->last_ms) < limit))
            continue;

        printf(
            "[msc] %d (%04X:%04X): no answer for %u ms -- aborting its bulk transfers\n",
            i, d->vid, d->pid, (unsigned)limit);
        abort_bulk(d->daddr);
        d->stall_count++;
        d->last_ms = now;
        if ((d->stall_count >= 2)) {
            bad_add(d->vid, d->pid);
            d->connected =
                false; // 以後 usbpart も触らない（マウントし直しても blacklist で無視）
            msc_test_no_answer =
                false; // 試しは1回で終える（作り直したあとの機器まで巻き込まない）
            printf(
                "[msc] %d: giving up on this device; restarting the USB host\n",
                i);
            (void)usbkbd_request_restart("a USB memory did not answer");
        } else {
            usbata_bot_reset(
                d->daddr); // Mass Storage Reset（返事は usbwatch が見張る）
        }
    }
}

unsigned usbmsc_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < USBMSC_MAX); (i++))
        if (drives[i].connected)
            n++;
    return n;
}

const usbmsc_t *usbmsc_get(unsigned i) {
    return (((i < USBMSC_MAX) ? (&drives[i]) : NULL));
}

// 容量を読み直した（usbpart.c、2026-10-09）。USB-SATA 変換器は中の HDD を入れ替えてもつながったままで、マウントのときの値が残る
void usbmsc_set_capacity(unsigned i, uint32_t blocks, uint32_t bsize) {
    if ((i < USBMSC_MAX)) {
        drives[i].block_count = blocks;
        drives[i].block_size = bsize;
    }
}

void usbmsc_reset(void) {
    memset(drives, 0, sizeof drives);
    msc_test_no_answer = false;
}

// ---- 読み出しの速さを測る（2026-10-04、Ctrl-G）----
// 1台目を先頭から BENCH_BYTES まで、BENCH_CHUNK ずつ READ(10) で読む（いつもの読み出しは1セクタずつなので
// epx の効果がほとんど出ない）。バッファはアプリの作業領域（app_alloc）から取り、終わったら返す。
// 読むだけなので中身は変わらない
#define BENCH_CHUNK 16384u
#define BENCH_BYTES (1024u * 1024u)
static uint8_t *bench_buf;
static int bench_drive = -1;
static uint32_t bench_lba, bench_done_bytes, bench_t0;

static void bench_finish(const char *why) {
    const uint32_t us = ((time_us_32() - bench_t0));
    printf(
        "[msc] bench: %s -- %lu KB in %lu ms = %lu KB/s\n", why,
        (unsigned long)(bench_done_bytes / 1024u), (unsigned long)(us / 1000u),
        (unsigned long)(us ? (((uint64_t)bench_done_bytes * 1000u) / us) : 0u));
    app_free(bench_buf);
    bench_buf = NULL;
    bench_drive = -1;
}

static bool bench_next(void);
// 【2026-10-05】フラッシュに置く関数の印（% の一覧・セクタの読み出し・速さの測定・情報の表示。テスト用アプリでだけ動く）。
// マウントのとき（アプリ時間の外）に動く部分は SRAM に残す。リンカの .text.flashcold*
#define USBMSC_COLD __attribute__((section(".text.flashcold.usbmsc"), noinline))
USBMSC_COLD static bool bench_done(uint8_t daddr,
                                   tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((bench_drive < 0))
        return false;
    if ((cb->csw->status != 0)) {
        bench_finish("read FAILED");
        return false;
    }
    const usbmsc_t *d = (&drives[bench_drive]);
    bench_done_bytes += BENCH_CHUNK;
    bench_lba += ((BENCH_CHUNK / d->block_size));
    if ((bench_done_bytes >= BENCH_BYTES)) {
        bench_finish("done");
        return true;
    }
    bench_next();
    return true;
}

static bool bench_next(void) {
    const usbmsc_t *d = (&drives[bench_drive]);
    if ((!tuh_msc_read10(d->daddr, d->lun, bench_buf, bench_lba,
                         (uint16_t)(BENCH_CHUNK / d->block_size), bench_done,
                         0))) {
        bench_finish("could not start a read");
        return false;
    }
    return true;
}

USBMSC_COLD void usbmsc_bench(void) {
    if ((bench_drive >= 0)) {
        printf("[msc] bench: already running\n");
        return;
    }
    int i = -1;
    for (unsigned k = 0; (k < USBMSC_MAX); (k++))
        if (drives[k].connected) {
            i = (int)k;
            break;
        }
    if ((i < 0)) {
        printf("[msc] bench: no USB memory\n");
        return;
    }
    const usbmsc_t *d = (&drives[i]);
    if (((d->block_size != 512u) || (!tuh_msc_ready(d->daddr)))) {
        printf("[msc] bench: drive %d is busy or not 512 B/block\n", i);
        return;
    }
    bench_buf = app_alloc(BENCH_CHUNK, 32, "msc bench");
    if ((!bench_buf)) {
        printf("[msc] bench: no room for a %u B buffer\n", BENCH_CHUNK);
        return;
    }
    bench_drive = i;
    bench_lba = 0;
    bench_done_bytes = 0;
    bench_t0 = time_us_32();
    printf("[msc] bench: reading %u KB from drive %d in %u KB chunks\n",
           (BENCH_BYTES / 1024u), i, (BENCH_CHUNK / 1024u));
    bench_next();
}

// SCSI の文字列は空白で埋められているので、末尾の空白を落として 0 終端にする
static void trim_copy(char *dst, const uint8_t *src, unsigned n) {
    unsigned e = n;
    while (((e > 0) && ((src[(e - 1)] == ' ') || (src[(e - 1)] == 0))))
        e--;
    for (unsigned i = 0; (i < e); (i++)) {
        const uint8_t c = src[i];
        dst[i] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c
                                               : '?')); // ログは ASCII のみ
    }
    dst[e] = 0;
}

static bool inquiry_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    const int i = find_drive(daddr);
    if ((i < 0))
        return false;
    usbmsc_t *d = (&drives[i]);
    if ((cb->csw->status != 0)) {
        printf("[msc] %d: INQUIRY failed\n", i);
        return false;
    }
    trim_copy(d->vendor, inquiry_resp.vendor_id, 8);
    trim_copy(d->product, inquiry_resp.product_id, 16);
    printf("[msc] %d: %s %s  %lu blocks x %lu B = %lu MB\n", i, d->vendor,
           d->product, (unsigned long)d->block_count,
           (unsigned long)d->block_size,
           (unsigned long)(((uint64_t)d->block_count * d->block_size) /
                           (1024 * 1024)));
    return true;
}

void tuh_msc_mount_cb(uint8_t daddr) {
    int slot = -1;
    for (unsigned i = 0; (i < USBMSC_MAX); (i++))
        if ((!drives[i].connected)) {
            slot = (int)i;
            break;
        }
    if ((slot < 0)) {
        printf("[msc] no free slot (max %u)\n", (unsigned)USBMSC_MAX);
        return;
    }

    usbmsc_t *d = (&drives[slot]);
    memset(d, 0, sizeof *d);
    d->daddr = daddr;
    d->lun = 0;
    tuh_vid_pid_get(daddr, (&d->vid), (&d->pid));
    if (bad_match(d->vid, d->pid)) {
        printf("[msc] %d: ignoring %04X:%04X (it did not answer before)\n",
               slot, d->vid, d->pid);
        return;
    }
    d->connected = true;
    d->last_ms = to_ms_since_boot(get_absolute_time());
    d->block_count = tuh_msc_get_block_count(daddr, d->lun);
    d->block_size = tuh_msc_get_block_size(daddr, d->lun);
    printf("[msc] %d: mounted addr=%u VID=%04X PID=%04X\n", slot, daddr, d->vid,
           d->pid);

    // 機種名を取る（容量は既にドライバが読んでいる）
    if ((!tuh_msc_inquiry(daddr, d->lun, (&inquiry_resp), inquiry_done, 0)))
        printf("[msc] %d: could not start INQUIRY\n", slot);
}

void tuh_msc_umount_cb(uint8_t daddr) {
    {
        uint8_t mda = 0;
        uint32_t mlba = 0, mleft = 0;
        msc512_debug(&mda, &mlba, &mleft);
        if (msc512_busy() && (mda == daddr))
            msc512_abort();
    }
    usbfat_device_gone(daddr); // ファイルの読み出し中なら取りやめる（usbfat.c）
    const int i = find_drive(daddr);
    if ((i < 0))
        return;
    printf("[msc] %d removed (addr=%u)\n", i, daddr);
    if ((bench_drive == i))
        bench_finish("drive removed");
    drives[i].connected = false;
}

// MBR のよくあるパーティション種別だけ名前を出す（ASCII のみ）
static const char *mbr_type_name(uint8_t t) {
    switch (t) {
    case 0x01:
        return "FAT12";
    case 0x04:
    case 0x06:
    case 0x0E:
        return "FAT16";
    case 0x0B:
    case 0x0C:
        return "FAT32";
    case 0x07:
        return "NTFS/exFAT";
    case 0x05:
    case 0x0F:
        return "extended";
    case 0x83:
        return "Linux";
    case 0xEF:
        return "EFI system";
    case 0xEE:
        return "GPT protective";
    default:
        return "other";
    }
}

static void scan_step(void);

static bool read_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    const int i = find_drive(daddr);
    if ((i < 0))
        return false;
    usbmsc_t *d = (&drives[i]);
    if ((cb->csw->status != 0)) {
        d->reads_fail++;
        printf("[msc] %d: read LBA %lu failed\n", i,
               (unsigned long)d->last_lba);
        scan_step(); // 失敗しても次の台へ進む
        return false;
    }
    d->reads_ok++;
    d->have_sector = true;
    memcpy(d->sector, sector_buf, sizeof d->sector);
    d->mbr_signature =
        (((sector_buf[510] == 0x55) && (sector_buf[511] == 0xAA)));
    printf("[msc] %d: read LBA %lu OK%s\n", i, (unsigned long)d->last_lba,
           (((d->last_lba == 0) && d->mbr_signature)
                ? " (MBR signature 55 AA found)"
                : ""));
    printf("[msc]  ");
    for (unsigned k = 0; (k < 32); (k++))
        printf(" %02x", d->sector[k]);
    printf("\n");

    // セクタ0なら MBR のパーティション表（オフセット 446 から 16 バイト x 4）を読む
    if (((d->last_lba == 0) && d->mbr_signature)) {
        d->parts = 0;
        for (unsigned k = 0; (k < 4); (k++)) {
            const uint8_t *e = (&sector_buf[(446 + (k * 16))]);
            const uint8_t type = e[4];
            if ((!type))
                continue; // 空きの枠
            const uint32_t lba = (((((uint32_t)e[8] | ((uint32_t)e[9] << 8)) |
                                    ((uint32_t)e[10] << 16)) |
                                   ((uint32_t)e[11] << 24)));
            const uint32_t n = (((((uint32_t)e[12] | ((uint32_t)e[13] << 8)) |
                                  ((uint32_t)e[14] << 16)) |
                                 ((uint32_t)e[15] << 24)));
            d->part[d->parts].type = type;
            d->part[d->parts].lba = lba;
            d->part[d->parts].blocks = n;
            d->parts++;
            printf(
                "[msc]  partition %u: type %02x (%s) start LBA %lu, %lu blocks (%lu MB)%s\n",
                k, type, mbr_type_name(type), (unsigned long)lba,
                (unsigned long)n,
                (unsigned long)(((uint64_t)n * d->block_size) / (1024 * 1024)),
                ((e[0] & 0x80) ? " [bootable]" : ""));
        }
        if ((!d->parts))
            printf("[msc]  no partition entry (maybe a superfloppy)\n");
    }
    scan_step(); // 走査中なら次の台へ
    return true;
}

// 【重要】転送用のバッファは1つを共用しているので、**同時に2台以上へ投げてはいけない**。
// 全台を読むときは、完了のたびに次の1台へ進む（`scan_lba` が有効なら継続する）。
static int8_t scan_next = -1; // 次に読む台（-1 = 走査していない）
static uint32_t scan_lba;

static bool start_read(unsigned i, uint32_t lba) {
    usbmsc_t *d = (&drives[i]);
    if ((!d->connected))
        return false;
    if ((!tuh_msc_ready(d->daddr))) {
        printf("[msc] %u: busy\n", i);
        return false;
    }
    d->last_lba = lba;
    if ((!msc512_read(
            d->daddr, d->lun, sector_buf, lba, 1, read_done,
            0))) { // 512 単位（MO の 2048 バイトのセクタであふれないよう、2026-10-17）
        printf("[msc] %u: could not start the read\n", i);
        return false;
    }
    return true;
}

// 次につながっている台へ進む。もう無ければ走査を終える
USBMSC_COLD static void scan_step(void) {
    while (((scan_next >= 0) && (scan_next < (int8_t)USBMSC_MAX))) {
        const unsigned i = (unsigned)(scan_next++);
        if (start_read(i, scan_lba))
            return;
    }
    scan_next = -1;
}

void usbmsc_read_sector(uint32_t lba) {
    if ((!usbmsc_count())) {
        printf("[msc] no drive\n");
        return;
    }
    printf("[msc] reading LBA %lu from every drive (%u connected)\n",
           (unsigned long)lba, usbmsc_count());
    scan_lba = lba;
    scan_next = 0;
    scan_step();
}

// ---- FAT の解析（2026-09-26） ----
//
// MBR -> パーティションの先頭セクタ（ブートセクタ）-> BPB -> ルートディレクトリ、と辿る。
// **MBR を持たない「スーパーフロッピー」形式**もあるので、セクタ0がいきなり
// ブートセクタのこともある。末尾の `55 AA` はどちらにもあるため、署名では区別できない。
// **先頭がジャンプ命令（EB xx 90 か E9）かどうか**で見分ける。
//
// 完了はコールバックで来るので、状態機械で1セクタずつ進める。
// バッファは共用なので、同時に複数の読み出しを投げてはいけない。
enum { FS_IDLE = 0, FS_MBR, FS_VBR, FS_ROOT };
static uint8_t fs_state;
static unsigned fs_drive;
static uint32_t fs_lba;  // 次に読むセクタ
static uint32_t fs_left; // ルートで読み残しているセクタ数
static uint32_t fs_part_lba;

static bool fs_read(uint32_t lba);

// ---- 読み出し元の切り替え（2026-09-26） ----
//
// FAT の解析は USB メモリ（BOT）でもフロッピー（UFI/CBI）でも同じなので、
// **セクタを1つ読む手段だけ**を差し替えられるようにする。
// フロッピー側は `usbufi.c` がこの受け口に読んだ中身を渡してくる。
typedef bool (*fs_reader_t)(uint32_t lba);
static fs_reader_t fs_reader;        // NULL なら USB メモリから読む
static uint8_t *fs_buf = sector_buf; // 読んだ中身の置き場

// リトルエンディアンの取り出し
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

// ブートセクタらしいか（先頭がジャンプ命令）
static bool looks_like_vbr(const uint8_t *b) {
    if ((!(((b[0] == 0xEB) && (b[2] == 0x90)) || (b[0] == 0xE9))))
        return false;
    const uint16_t bps = rd16((b + 11));
    return (((((((bps == 512) || (bps == 1024)) || (bps == 2048)) ||
               (bps == 4096)) &&
              (b[13] != 0)) &&
             ((b[16] == 1) || (b[16] == 2))));
}

// 8.3 の名前を "NAME.EXT" に直す。
// 【重要】短縮名にも**シフトJIS の日本語が入る**（実機で `<dir> ...~1` が化けた）。
// このプロジェクトのログは ASCII のみと決めてあるので、範囲外は '?' に置き換える。
// 先頭の 0x05 は「本当は 0xE5」の意味（消された項目と区別するための決まり）。
static void fat_name(char *dst, const uint8_t *e) {
    unsigned n = 0;
    for (unsigned i = 0; ((i < 8) && (e[i] != ' ')); (i++)) {
        uint8_t c = e[i];
        if (((i == 0) && (c == 0x05)))
            c = 0xE5;
        dst[(n++)] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c : '?'));
    }
    if ((e[8] != ' ')) {
        dst[(n++)] = '.';
        for (unsigned i = 8; ((i < 11) && (e[i] != ' ')); (i++)) {
            const uint8_t c = e[i];
            dst[(n++)] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c : '?'));
        }
    }
    dst[n] = 0;
}

USBMSC_COLD static void fs_parse_vbr(usbmsc_t *d, const uint8_t *b) {
    const uint16_t bps = rd16((b + 11));
    const uint8_t spc = b[13];
    const uint16_t rsvd = rd16((b + 14));
    const uint8_t nfats = b[16];
    const uint16_t root_ent = rd16((b + 17));
    const uint16_t tot16 = rd16((b + 19));
    const uint16_t fatsz16 = rd16((b + 22));
    const uint32_t tot32 = rd32((b + 32));
    const uint32_t fatsz32 = rd32((b + 36));

    const uint32_t fatsz = ((fatsz16 ? fatsz16 : fatsz32));
    const uint32_t total = ((tot16 ? tot16 : tot32));
    const uint32_t rootsec = ((((((uint32_t)root_ent * 32) + bps) - 1) / bps));
    const uint32_t datasec = ((total - ((rsvd + (nfats * fatsz)) + rootsec)));
    const uint32_t clusters = ((spc ? (datasec / spc) : 0));

    d->fs_type = (((clusters < 4085) ? 12 : ((clusters < 65525) ? 16 : 32)));
    d->fs_clusters = clusters;
    d->fs_bytes_per_clus = (((uint32_t)bps * spc));
    for (unsigned i = 0; (i < 8); (i++)) {
        const uint8_t c = b[(3 + i)];
        d->fs_oem[i] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c : ' '));
    }
    d->fs_oem[8] = 0;

    // ボリュームラベルは FAT12/16 は 43、FAT32 は 71 の位置
    const uint8_t *lab = (((d->fs_type == 32) ? (b + 71) : (b + 43)));
    unsigned e = 11;
    while (((e > 0) && ((lab[(e - 1)] == ' ') || (lab[(e - 1)] == 0))))
        e--;
    for (unsigned i = 0; (i < e); (i++)) {
        const uint8_t c = lab[i];
        d->fs_label[i] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c : '?'));
    }
    d->fs_label[e] = 0;
    d->fs_ok = true;
    d->fs_files = 0;

    printf("[fat] %u: FAT%u  OEM \"%s\"  label \"%s\"\n", fs_drive, d->fs_type,
           d->fs_oem, d->fs_label);
    printf(
        "[fat]  %u B/sector, %u sectors/cluster (%lu B), %lu clusters, %lu sectors total\n",
        bps, spc, (unsigned long)d->fs_bytes_per_clus, (unsigned long)clusters,
        (unsigned long)total);

    // ルートディレクトリの位置
    const uint32_t fat_start = ((fs_part_lba + rsvd));
    const uint32_t root_start = ((fat_start + ((uint32_t)nfats * fatsz)));
    if ((d->fs_type == 32)) {
        const uint32_t root_clus = rd32((b + 44));
        fs_lba = ((root_start + ((root_clus - 2) * spc)));
        fs_left = spc; // 最初の1クラスタぶんだけ見る
        printf("[fat]  root directory: cluster %lu -> LBA %lu (%lu sectors)\n",
               (unsigned long)root_clus, (unsigned long)fs_lba,
               (unsigned long)fs_left);
    } else {
        fs_lba = root_start;
        fs_left = rootsec;
        printf("[fat]  root directory: LBA %lu, %u entries (%lu sectors)\n",
               (unsigned long)fs_lba, root_ent, (unsigned long)fs_left);
    }
    if ((fs_left > 16))
        fs_left = 16; // 出しすぎないよう上限
}

// ---- 長いファイル名（LFN） ----
//
// 【重要】文字コードが対象によって違う:
//   - 短縮名(8.3) と ボリュームラベル … **シフトJIS**（OEM コードページ）
//   - **長いファイル名 … UTF-16LE**（UCS-2）
// このプロジェクトのフォント ROM は Unicode の符号位置で引き、テキストプレーンも
// UCS-16/UCS-32 なので、**LFN はそのまま渡せる**（変換表が要らない）。
// 短縮名のシフトJIS を表示するには CP932 の変換表（7000項目超）が要るので不利。
//
// LFN は属性 0x0F の項目に、1項目あたり **13個の UTF-16 符号単位**を
// オフセット 1(5個) / 14(6個) / 28(2個) に分けて置く。**後ろの項目から順に**並び、
// 先頭バイトの下位6bitが順番（1始まり）、0x40 が「最後の項目＝名前の末尾」の印。
#define LFN_MAX 128
static uint16_t lfn_buf[LFN_MAX];
static uint8_t lfn_len; // 組み立て済みの長さ（0 = 無し）

static void lfn_take(const uint8_t *e) {
    const unsigned seq = ((e[0] & 0x3Fu));
    if (((!seq) || (seq > (LFN_MAX / 13)))) {
        lfn_len = 0;
        return;
    }
    if ((e[0] & 0x40u)) {
        memset(lfn_buf, 0, sizeof lfn_buf);
        lfn_len = 0;
    }
    static const uint8_t off[13] = {1,  3,  5,  7,  9,  14, 16,
                                    18, 20, 22, 24, 28, 30};
    for (unsigned k = 0; (k < 13); (k++)) {
        const unsigned idx = ((((seq - 1) * 13) + k));
        if ((idx >= LFN_MAX))
            break;
        const uint16_t c = rd16((e + off[k]));
        lfn_buf[idx] = (((c == 0xFFFF) ? 0 : c));
        if ((lfn_buf[idx] && ((idx + 1) > lfn_len)))
            lfn_len = (uint8_t)(idx + 1);
    }
}

// UTF-16 の文字列をログへ出す。
// 【2026-09-26】既定は **UTF-8**（ユーザーがターミナルを UTF-8 表示に変更したため）。
// `-DSGNANO_LOG_UTF8=OFF` にするとエスケープ表記になり、ASCII しか受け付けない端末でも壊れない。
// どちらでも機械的に元へ戻せる。
#ifndef SGNANO_LOG_UTF8
#define SGNANO_LOG_UTF8 1
#endif

static void print_u16(const uint16_t *u, unsigned n) {
    for (unsigned i = 0; ((i < n) && u[i]); (i++)) {
        uint32_t c = u[i];
        // サロゲートペア（SIP 面など）は32bitに組み立てる
        if ((((((c >= 0xD800) && (c < 0xDC00)) && ((i + 1) < n)) &&
              (u[(i + 1)] >= 0xDC00)) &&
             (u[(i + 1)] < 0xE000))) {
            c = (((0x10000u + ((c - 0xD800u) << 10)) + (u[(++i)] - 0xDC00u)));
        }
#if SGNANO_LOG_UTF8
        if ((c < 0x80)) {
            putchar((char)c);
        } else if ((c < 0x800)) {
            putchar((char)(0xC0 | (c >> 6)));
            putchar((char)(0x80 | (c & 0x3F)));
        } else if ((c < 0x10000)) {
            putchar((char)(0xE0 | (c >> 12)));
            putchar((char)(0x80 | ((c >> 6) & 0x3F)));
            putchar((char)(0x80 | (c & 0x3F)));
        } else {
            putchar((char)(0xF0 | (c >> 18)));
            putchar((char)(0x80 | ((c >> 12) & 0x3F)));
            putchar((char)(0x80 | ((c >> 6) & 0x3F)));
            putchar((char)(0x80 | (c & 0x3F)));
        }
#else
        if (((c >= 0x20) && (c < 0x7F)))
            putchar((char)c);
        else if ((c < 0x10000))
            printf("%cu%04X", 92, (unsigned)c);
        else
            printf("%cU%08lX", 92, (unsigned long)c);
#endif
    }
}

// ルートディレクトリの1セクタぶんを出す。false なら打ち切り（末尾に達した）
static bool fs_list_sector(usbmsc_t *d, const uint8_t *b, unsigned bps) {
    char name[16];
    for (unsigned o = 0; ((o + 32) <= bps); (o += 32)) {
        const uint8_t *e = ((b + o));
        if ((e[0] == 0x00))
            return false; // ここから先は未使用
        if ((e[0] == 0xE5)) {
            lfn_len = 0;
            continue;
        } // 消された項目
        const uint8_t attr = e[11];
        if (((attr & 0x0F) == 0x0F)) {
            lfn_take(e);
            continue;
        } // 長い名前の断片
        fat_name(name, e);
        if ((attr & 0x08)) {
            printf("[fat]   <volume label> %s\n", name);
            lfn_len = 0;
            continue;
        }
        d->fs_files++;
        if ((attr & 0x10))
            printf("[fat]   <dir>  %-12s", name);
        else
            printf("[fat]   %8lu  %-12s", (unsigned long)rd32((e + 28)), name);
        if (lfn_len) {
            printf("  ");
            print_u16(lfn_buf, lfn_len);
        }
        printf("\n");
        lfn_len = 0;
    }
    return true;
}

// 1セクタ読めたときに呼ぶ（USB メモリからでもフロッピーからでも）
bool usbmsc_fat_sector_ready(const uint8_t *data, bool ok);

static bool fs_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    return usbmsc_fat_sector_ready(sector_buf, (cb->csw->status == 0));
}

bool usbmsc_fat_sector_ready(const uint8_t *data, bool ok) {
    usbmsc_t *d = (&drives[fs_drive]);
    fs_buf = (uint8_t *)data;
    if ((!ok)) {
        printf("[fat] %u: read LBA %lu failed\n", fs_drive,
               (unsigned long)fs_lba);
        fs_state = FS_IDLE;
        return false;
    }
    switch (fs_state) {
    case FS_MBR:
        if (looks_like_vbr(fs_buf)) { // MBR を持たない（スーパーフロッピー）
            printf("[fat] %u: no MBR -- sector 0 is the boot sector itself\n",
                   fs_drive);
            fs_part_lba = 0;
            fs_state = FS_VBR;
            fs_parse_vbr(d, fs_buf);
            fs_state = FS_ROOT;
            return fs_read(fs_lba);
        }
        if ((!((fs_buf[510] == 0x55) && (fs_buf[511] == 0xAA)))) {
            printf("[fat] %u: sector 0 is neither an MBR nor a boot sector\n",
                   fs_drive);
            fs_state = FS_IDLE;
            return false;
        }
        // 【重要】`d->parts` に頼らず、**いま読んだセクタから直接**取り出す。
        // `d->parts` は `#` キーで読んだときにしか埋まらないので、
        // それに依存すると「パーティションが無い」と誤判定する（実機で発生した）。
        fs_part_lba = 0;
        for (unsigned k = 0; (k < 4); (k++)) {
            const uint8_t *e = (&fs_buf[(446 + (k * 16))]);
            if ((!e[4]))
                continue; // 空きの枠
            fs_part_lba = rd32((e + 8));
            printf("[fat] %u: partition %u, type %02x\n", fs_drive, k, e[4]);
            break;
        }
        if ((!fs_part_lba)) {
            printf("[fat] %u: the MBR has no partition entry\n", fs_drive);
            fs_state = FS_IDLE;
            return false;
        }
        printf("[fat] %u: the boot sector is at LBA %lu\n", fs_drive,
               (unsigned long)fs_part_lba);
        fs_state = FS_VBR;
        return fs_read(fs_part_lba);

    case FS_VBR:
        if ((!looks_like_vbr(fs_buf))) {
            printf("[fat] %u: LBA %lu is not a boot sector\n", fs_drive,
                   (unsigned long)fs_lba);
            fs_state = FS_IDLE;
            return false;
        }
        fs_parse_vbr(d, fs_buf);
        fs_state = FS_ROOT;
        return fs_read(fs_lba);

    case FS_ROOT: {
        const bool more = fs_list_sector(d, fs_buf, 512);
        fs_lba++;
        if (fs_left)
            fs_left--;
        if ((more && fs_left))
            return fs_read(fs_lba);
        printf("[fat] %u: %lu entries in the root directory\n", fs_drive,
               (unsigned long)d->fs_files);
        fs_state = FS_IDLE;
        return true;
    }
    default:
        fs_state = FS_IDLE;
        return true;
    }
}

static bool fs_read(uint32_t lba) {
    fs_lba = lba;
    if (fs_reader)
        return fs_reader(lba); // 差し替えられた読み出し元（フロッピー等）
    usbmsc_t *d = (&drives[fs_drive]);
    if ((!tuh_msc_ready(d->daddr))) {
        printf("[fat] %u: busy\n", fs_drive);
        fs_state = FS_IDLE;
        return false;
    }
    if ((!msc512_read(d->daddr, d->lun, sector_buf, lba, 1, fs_done, 0))) {
        printf("[fat] %u: could not start the read\n", fs_drive);
        fs_state = FS_IDLE;
        return false;
    }
    return true;
}

// 別の読み出し元（フロッピー等）で FAT を解析する
void usbmsc_fat_open_with(bool (*reader)(uint32_t lba)) {
    if ((fs_state != FS_IDLE)) {
        printf("[fat] busy\n");
        return;
    }
    fs_reader = reader;
    fs_drive = 0; // 表示用の枠は0番を借りる
    drives[0].block_size = 512;
    printf("[fat] reading the file system from the floppy\n");
    fs_state = FS_MBR;
    fs_read(0);
}

// 押すたびに次のドライブへ回る（引数 0xFF）。番号を指定してもよい
void usbmsc_fat_open(unsigned drive) {
    if ((drive == 0xFFu)) {
        static unsigned next;
        unsigned found = USBMSC_MAX;
        for (unsigned k = 0; (k < USBMSC_MAX); (k++)) {
            const unsigned i = (((next + k) % USBMSC_MAX));
            if (drives[i].connected) {
                found = i;
                next = ((i + 1));
                break;
            }
        }
        if ((found >= USBMSC_MAX)) {
            printf("[fat] no drive\n");
            return;
        }
        drive = found;
    }
    if (((drive >= USBMSC_MAX) || (!drives[drive].connected))) {
        printf("[fat] no such drive\n");
        return;
    }
    if ((fs_state != FS_IDLE)) {
        printf("[fat] busy\n");
        return;
    }
    fs_reader = NULL; // USB メモリから読む
    fs_drive = drive;
    drives[drive].fs_ok = false;
    printf("[fat] %u: reading the file system\n", drive);
    fs_state = FS_MBR;
    fs_read(0);
}

USBMSC_COLD void usbmsc_print_info(void) {
    if ((!usbmsc_count())) {
        printf("[msc] no drive\n");
        return;
    }
    for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
        const usbmsc_t *d = (&drives[i]);
        if ((!d->connected))
            continue;
        printf("[msc] %u: addr=%u VID=%04X PID=%04X %s %s\n", i, d->daddr,
               d->vid, d->pid, d->vendor, d->product);
        printf("[msc]  %lu blocks x %lu B = %lu MB, reads ok=%lu fail=%lu%s\n",
               (unsigned long)d->block_count, (unsigned long)d->block_size,
               (unsigned long)(((uint64_t)d->block_count * d->block_size) /
                               (1024 * 1024)),
               (unsigned long)d->reads_ok, (unsigned long)d->reads_fail,
               (d->mbr_signature ? ", MBR signature ok" : ""));
    }
}

#else // CFG_TUH_MSC == 0

unsigned usbmsc_count(void) {
    return 0;
}
const usbmsc_t *usbmsc_get(unsigned i) {
    (void)i;
    return NULL;
}
void usbmsc_reset(void) {
}
void usbmsc_read_sector(uint32_t lba) {
    (void)lba;
    printf("[msc] not built in\n");
}
void usbmsc_print_info(void) {
    printf("[msc] not built in\n");
}

#endif
