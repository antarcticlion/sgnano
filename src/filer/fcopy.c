// ファイラーのコピー（2026-10-09）: 選んだファイルを、別のドライブ（同じドライブでもよい）の指定したパスへ写す。
//
// 読み出し元（fsrc: FAT・exFAT・NTFS・ISO9660）から PSRAM の環へ流し込み、書き込み先（FAT は usbfat_write_stream、
// exFAT は fs_write）がそこから引き取る。読み手と書き手は同時に動く（環がいっぱいになったら読み手を止め、空いたら再開する）。
// 【貯めてから書く】読み手と書き手が同じもの（usbfat どうし = FAT・フロッピーの間、同じ exFAT のボリューム）は同時に動けないので、
// ファイル全体を PSRAM に貯めてから書く（大きさは PSRAM の空きまで）。PSRAM の最大の空きに入らない大きさで、かつ
// 同じ機器の中なら、先に置き場の一覧を取り、書き手の隙間で元のセクタを直読みして流す（side、2026-11-04）。
// 【FB を隠す】書いている間は FB を隠す: usbfat の書き込みのコードはフラッシュで USB の処理の中から走り、環への書き込みは
// アプリ時間の外（USB の完了の中）でも起きる（CLAUDE.md の「PSRAM への書き込み」「コードの置き場所」）。
// 【同じ名前】書き込み先に同じ名前のファイルがあれば中身を置き換える（usbfat・fs とも）。
// 【属性と日時（2026-10-16）】書き終えたら、写しに元の書いた日時・作った日時と、読み出し専用・隠し・システムの印を付ける（アーカイブは立てる。
// Windows のコピーと同じ）。CD のファイルはどれも読み出し専用の印つきなので、CD からの写しにはその印を付けない。読み出し専用は書いたあとに付けるので、
// 書くのを妨げない。付けられなくても、中身は写せたので成功とする（知らせの文に書く）
// 呼ぶのはアプリ時間（fcopy_start / fcopy_app_time）と USB の処理の中（受け口）。フラッシュに置く（FB を隠しているので取り合わない）。
#include "filer/fcopy.h"
#include "filer/fview.h"
#include "fs/fs_int.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "video/vga.h"
#include "video/render.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define RING_BYTES (1024u * 1024u) // 同時に動くときの環
#define MARGIN                                                                 \
    (64u *                                                                     \
     1024u) // 空きがこれより少なくなったら読み手を止める（1 回に渡される分 16〜32KB より大きく）
#define CHUNK (16u * 1024u) // FAT から読む 1 回の大きさ
#define SIDE_EXT_MAX                                                           \
    4096u // 同じ機器の中で写すときの置き場の一覧（PSRAM。大きいファイル用）
#define SIDE_CHUNK                                                             \
    (16u *                                                                     \
     1024u) // 同じ機器の中で写すときの受け場（SRAM、FAT のとき。usbfat の 32KB と両立させる）
#define SIDE_CHUNK_FS                                                          \
    (8u *                                                                      \
     1024u) // 同じ機器の中で写すときの受け場（SRAM、exFAT・NTFS のとき。NTFS の作業場 43KB と両立させる）

enum {
    C_IDLE,
    C_OPEN,
    C_START,
    C_RUN,
    C_STAGED,
    C_MAP,
    C_COMMIT,
    C_ABORT,
    C_META,
    C_SYNC,
    C_FINISH
};

typedef struct {
    int st;
    bool staged, side, cancel,
        fb_was; // side = 同じ機器の中を置き場の一覧 + 直読みで流す（PSRAM に貯めない。2026-11-04）
    bool chunked;     // same-device の大きいファイル: 1MB ずつ読み書きを交互に
    bool temp_active; // 書き込み先は一時ファイル。完了で rename、失敗で削除
    char tpath
        [320]; // 一時ファイルのパス（同じフォルダの ~sgXXXXX.tmp。コピーごとに番号を変える。2026-11-06）
    char bpath
        [320]; // 確定の間、元の最終ファイルを退避する名前（同じフォルダの ~sgXXXXX.bak）
    char tbase[16], bbase[16]; // 上の 2 つの名前の部分（rename に渡す）
    bool had_old; // 確定の始めに、元の最終ファイルを退避できた（= 元があった）
    bool commit_started, commit_done, commit_ok;
    uint8_t
        commit_step; // C_COMMIT の段: 0 = 元を退避 / 1 = 一時ファイルを本来の名前へ / 2 = 退避を消す / 3 = 失敗したので退避を戻す
    const char *volatile commit_why;
    bool abort_started, abort_done, abort_ok;
    const char *volatile abort_why;
    bool side_fat;  // side の元が usbfat（FAT）
    bool reclaimed; // side の前にファイラーの一覧の置き場を返した
    bool side_src_fdd;
    uint8_t side_src_idx;
    uint32_t side_src_plba; // side の元の向き先（元を選び直すため）
    uint8_t *chunk;
    uint32_t
        chunk_bytes; // side の受け場（SRAM。取れなければ PSRAM: 2026-11-13、#78）
    bool chunk_psram;
    usbfat_extents_t er;
    usbfat_extent_t *ext;
    unsigned ext_max; // side の置き場の一覧（PSRAM）
    volatile bool map_done, map_ok;
    const char *volatile map_why;
    volatile uint32_t c_pos, c_avail, rd_bytes; // side の受け場の読み出し
    volatile bool reading, rerr;
    uint32_t spos, sleft; // side の読む位置
    fcopy_dst_t dst;
    fsvol_t *
        svol; // 読み出し元の exFAT・NTFS（side の置き場の一覧を取る。借りるだけ）
    fsvol_t *dvol;
    bool dvol_ours; // 書き込み先の exFAT（枠 1 を開いたら閉じる）
    char src[300], dpath[300], name[64];
    uint8_t *ring;
    uint32_t ring_size;
    volatile uint32_t head,
        tail; // 流し込んだ数・引き取った数（合わせて size まで）
    uint32_t size;
    volatile bool src_started, src_done, src_ok, src_paused;
    volatile bool dst_started, dst_done, dst_ok;
    volatile bool meta_started, meta_done, meta_ok;
    const char *volatile meta_why;
    bool sync_started, sync_waiting;
    uint32_t sync_wait_until;
    volatile bool sync_done, sync_ok;
    uint32_t chunk_saved;
    bool chunk_set; // FAT の読み出しを 4KB に区切る（2026-11-08）
    const char *volatile why;
    uint32_t t0;
    uint32_t
        crc; // 書き手へ渡した中身の CRC32（ファイルの順。ログに出して、写し直したものと比べられるように）
    uint32_t crc_tab[256]; // CRC32 の表（.bss に置かない）
    bool ok;
    char result[96];
} fcopy_t;
// 状態は始めるときにアリーナから取り、結果を渡したら返す（.bss を増やさない: テスト用アプリのアリーナの空きが少ないため）
static fcopy_t *cp;
#define C (*cp)
volatile uint32_t
    fcopy_sync_gap_ms; // 切り分け用: 書き込みの確定から次のファイルまでの間（2026-11-08）

// ---- 環（読み手: data、書き手: pull）。どちらも core0 のスレッド（tuh_task の中かアプリ時間）なので、取り合わない ----
static void ring_put(const uint8_t *p, uint32_t n) {
    uint32_t at = ((C.head % C.ring_size));
    while (n) {
        uint32_t k = ((((C.ring_size - at) < n) ? (C.ring_size - at) : n));
        memcpy((C.ring + at), p, k);
        p += k;
        n -= k;
        at = 0;
        C.head += k;
    }
}
// CRC32（表を引く。表はコピーを始めるときに作業領域に作る。2026-10-09）
static void crc_init(void) {
    for (uint32_t i = 0; (i < 256u); (i++)) {
        uint32_t c = i;
        for (int k = 0; (k < 8); (k++))
            c = (((c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)))));
        C.crc_tab[i] = c;
    }
}
static uint32_t crc_update(uint32_t c, const uint8_t *p, uint32_t n) {
    c = (~c);
    while ((n--))
        c = ((C.crc_tab[((c ^ (*(p++))) & 0xFFu)] ^ (c >> 8)));
    return (~c);
}

// ---- 同じ機器の中を流す（2026-11-04）----
// 読み手と書き手が同じ usbfat / fs なので同時には動けない。先に置き場の一覧（extent）を取り、
// 書き手がデータを要るたびに、空いた隙間で元のセクタを直に読む（fsplit.c と同じ形）。
// これで、PSRAM の最大の空きより大きいファイルも、同じ機器の中で写せる。
static void side_read_done(bool ok, const char *why) {
    (void)why;
    if ((!ok)) {
        C.rerr = true;
        C.reading = false;
        return;
    }
    C.c_pos = 0;
    C.c_avail = C.rd_bytes;
    C.spos += C.rd_bytes;
    C.sleft -= C.rd_bytes;
    C.reading = false;
}
static void side_map_done(bool ok, const char *why) {
    C.map_ok = ok;
    C.map_why = why;
    C.map_done = true;
}
static void side_select_src(void) {
    if (C.side_src_fdd)
        usbfat_use_floppy(true);
    else {
        usbfat_use_floppy(false);
        usbfat_use_msc(C.side_src_idx);
        usbfat_use_part_lba(C.side_src_plba);
    }
}
static uint32_t pull_side(uint8_t *dst, uint32_t max) {
    if (C.rerr)
        return 0;
    if (C.c_avail) {
        const uint8_t *const d0 = dst;
        const uint32_t n = (((C.c_avail < max) ? C.c_avail : max));
        if (C.chunk_psram)
            render_qmi_copy(dst, (C.chunk + C.c_pos),
                            n); // 完了の受け口から PSRAM を読む: 関所を待つ
        else
            memcpy(dst, (C.chunk + C.c_pos), n);
        C.c_pos += n;
        C.c_avail -= n;
        C.tail += n;
        C.crc = crc_update(C.crc, d0, n);
        return n;
    }
    if ((C.reading || (!C.sleft)))
        return 0;
    uint32_t s = ((C.spos / 512u)),
             i = 0; // ファイルの中のセクタ -> 置き場の一覧
    while (((i < C.er.n) && (s >= C.ext[i].secs))) {
        s -= C.ext[i].secs;
        i++;
    }
    if ((i >= C.er.n)) {
        C.rerr = true;
        return 0;
    }
    uint32_t secs = ((C.ext[i].secs - s));
    if ((secs > (C.chunk_bytes / 512u)))
        secs = ((C.chunk_bytes / 512u));
    if (((secs * 512u) > C.sleft))
        secs = (((C.sleft + 511u) / 512u));
    C.rd_bytes = ((((secs * 512u) < C.sleft) ? (secs * 512u) : C.sleft));
    C.reading = true;
    bool started;
    if (C.side_fat)
        started = usbfat_stream_side_read_from(
            C.side_src_fdd, C.side_src_idx, C.side_src_plba, (C.ext[i].lba + s),
            secs, C.chunk, side_read_done);
    else { // exFAT・NTFS: 書き手はアプリ時間。機器のセクタを usbfat でそのまま
        started = (!usbfat_busy());
        if (started) {
            usbfat_use_floppy(false);
            usbfat_use_msc(
                C.side_src_idx); // 置き場は機器の LBA（区画の先頭は足さない）
            usbfat_use_part_lba(0);
            started = usbfat_raw_read((C.ext[i].lba + s), secs, C.chunk,
                                      side_read_done);
        }
    }
    if ((!started))
        C.reading = false; // あとで（次の引き取りで）
    return 0;
}
static uint32_t pull(uint8_t *dst, uint32_t max) {
    if (C.side)
        return pull_side(dst, max);
    const uint8_t *const d0 = dst;
    uint32_t avail = ((C.head - C.tail));
    if ((avail > max))
        avail = max;
    uint32_t at = ((C.tail % C.ring_size)), left = avail;
    while (left) {
        uint32_t k =
            ((((C.ring_size - at) < left) ? (C.ring_size - at) : left));
        memcpy(dst, (C.ring + at), k);
        dst += k;
        left -= k;
        at = 0;
    }
    C.tail += avail;
    C.crc = crc_update(C.crc, d0, avail);
    return avail;
}

// ---- 読み手の受け口（USB の処理の中か、アプリ時間）----
static void s_start(uint32_t size) {
    C.size = size;
    C.src_started = true;
}
static int s_data(const uint8_t *p, uint32_t n) {
    if (C.cancel)
        return 0;
    if ((((C.head + n) > C.size) || (((C.head - C.tail) + n) > C.ring_size)))
        return 0; // 大きさが合わない（起きないはず）
    ring_put(p, n);
    if (((!C.staged) && ((C.ring_size - (C.head - C.tail)) < MARGIN))) {
        C.src_paused = true;
        return 2;
    } // 環がいっぱい: 止める
    return 1;
}
static void s_end(bool ok) {
    C.src_ok = ((ok && (C.head == C.size)));
    C.src_done = true;
}
static const usbfat_stream_t SRC = {s_start, s_data, s_end};

static void d_done(bool ok, const char *why) {
    C.dst_ok = ok;
    C.why = why;
    C.dst_done = true;
}
static void m_done(bool ok, const char *why) {
    C.meta_ok = ok;
    C.meta_why = why;
    C.meta_done = true;
}
static void s_done(bool ok, const char *why) {
    (void)why;
    C.sync_ok = ok;
    C.sync_done = true;
}

bool fcopy_active(void) {
    return ((cp && (C.st != C_IDLE)));
}

static void free_side_buffers(void) {
    if (C.ext) {
        app_free_psram(C.ext);
        C.ext = NULL;
    }
    if (C.chunk) {
        if (C.chunk_psram)
            app_free_psram(C.chunk);
        else
            vmem_free(C.chunk);
        C.chunk = NULL;
        C.chunk_psram = false;
    }
}

static void commit_done(bool ok, const char *why) {
    C.commit_done = true;
    C.commit_ok = ok;
    C.commit_why = why;
}
static void abort_done(bool ok, const char *why) {
    C.abort_done = true;
    C.abort_ok = ok;
    C.abort_why = why;
}

static void cleanup(void) {
    if (C.ring) {
        app_free_psram(C.ring);
        C.ring = NULL;
    }
    free_side_buffers();
    if (((C.dvol_ours && C.dvol) && (!fs_busy(C.dvol))))
        fs_close(C.dvol);
    C.dvol = NULL;
    C.dvol_ours = false;
    if (C.fb_was)
        vga_set_fb_visible(true);
    C.st = C_FINISH;
}

static void finish(bool ok, const char *why) {
    C.ok = ok;
    const uint32_t ms = ((to_ms_since_boot(get_absolute_time()) - C.t0));
    if (((ok && C.meta_done) &&
         (!C.meta_ok))) // 中身は写せたが、属性と日時を付けられなかった
        snprintf(C.result, sizeof C.result,
                 "copied %.24s, not the attributes: %.24s", C.name,
                 (C.meta_why ? C.meta_why : "?"));
    else if (ok)
        snprintf(
            C.result, sizeof C.result,
            "copied %.36s (%lu KB, %lu KB/s, CRC32 %08lx)", C.name,
            (unsigned long)(C.size / 1024u),
            (unsigned long)(ms ? ((((uint64_t)C.size * 1000u) / 1024u) / ms)
                               : 0u),
            (unsigned long)C.crc);
    else
        snprintf(C.result, sizeof C.result, "could not copy %.30s: %.40s",
                 C.name, (why ? why : "?"));
    if (ok)
        printf(
            "[fcopy] %s\n",
            C.result); // 遠隔の COPY でも CRC を残す（2026-11-18、#5 の確かめ）
    // 【2026-11-05】書き込み先は一時ファイル。全部書けたら本来の名前にして確定し（C_COMMIT）、
    // 失敗・中断なら一時ファイルを消す（消せなくても一時ファイルとして残り、FS は壊れない）。
    if (((!ok) && C.temp_active)) {
        C.st = C_ABORT;
        C.abort_started = false;
        C.abort_done = false;
        C.abort_ok = false;
        C.abort_why = NULL;
        return;
    }
    if ((ok && C.temp_active)) {
        C.st = C_COMMIT;
        C.commit_started = false;
        C.commit_done = false;
        C.commit_ok = false;
        C.commit_why = NULL;
        C.commit_step = 0;
        return;
    }
    cleanup();
}

bool fcopy_start(const char *src, uint32_t size, const fcopy_dst_t *dst,
                 const char *dpath, const char **why) {
    *why = NULL;
    if (cp) {
        *why = "a copy is running";
        return false;
    }
    if ((size == 0xFFFFFFFFu)) {
        *why = "files of 4 GB or more are not supported";
        return false;
    }
    cp = app_alloc_high(
        sizeof *cp, 4,
        "copy"); // 写す間ずっと持つ小さいものは上の端から（2026-11-01、fjob.c の J と同じ）
    if ((!cp)) {
        *why = "no memory";
        return false;
    }
    memset((&C), 0, sizeof C);
    snprintf(C.src, sizeof C.src, "%s", src);
    snprintf(C.dpath, sizeof C.dpath, "%s", dpath);
    const char *nm = strrchr(src, '/');
    snprintf(C.name, sizeof C.name, "%s", (nm ? (nm + 1) : src));
    // 書き込み先は同じフォルダの一時ファイル。全部書けたら本来の名前へ、失敗なら削除する（2026-11-05）。
    // 【2026-11-06】名前はコピーごとに変える（~sgXXXXX.tmp、8.3 に収まる）。決め打ちの ~sgnano.tmp は、利用者の同じ名前のファイルを上書きした
    {
        static uint32_t seq;
        const uint32_t id =
            (((time_us_32() ^ ((++seq) * 2654435761u)) & 0xFFFFFu));
        snprintf(C.tbase, sizeof C.tbase, "~sg%05lx.tmp", (unsigned long)id);
        snprintf(C.bbase, sizeof C.bbase, "~sg%05lx.bak", (unsigned long)id);
        const char *slash = strrchr(C.dpath, '/');
        const size_t n = ((slash ? ((size_t)(slash - C.dpath) + 1u) : 0u));
        if ((n && (n < (sizeof C.tpath - sizeof C.tbase)))) {
            memcpy(C.tpath, C.dpath, n);
            snprintf((C.tpath + n), (sizeof C.tpath - n), "%s", C.tbase);
            memcpy(C.bpath, C.dpath, n);
            snprintf((C.bpath + n), (sizeof C.bpath - n), "%s", C.bbase);
        } else {
            snprintf(C.tpath, sizeof C.tpath, "%s", C.tbase);
            snprintf(C.bpath, sizeof C.bpath, "%s", C.bbase);
        }
    }
    C.dst = (*dst);
    C.size = size;
    crc_init();
    // 書き込み先と、貯めてから書くか
    fsvol_t *v0 = fs_vol(0);
    const bool src_fs = ((dst->src_kind == FCOPY_SRC_FS)),
               src_fat = ((dst->src_kind == FCOPY_SRC_FAT));
    C.svol = ((src_fs ? v0 : NULL));
    // 同じ機器の中か（FAT は選んでいる向き先、exFAT・NTFS はボリュームの msc で見る）。
    // 【2026-11-08】FAT と exFAT/NTFS の組み合わせも見る。同じ USB-HDD の別の区画（FAT と NTFS など）を
    // 読みながら書くと、30 秒答えなくなってコピーが止まることがある（以前は fs どうし・FAT どうしだけを見ていた）
    bool same_msc = false;
    if (src_fat) {
        bool fdd = false;
        unsigned idx = 0;
        uint32_t plba = UINT32_MAX;
        usbfat_get_target((&fdd), (&idx), (&plba));
        C.side_src_fdd = fdd;
        C.side_src_idx = (uint8_t)idx;
        C.side_src_plba = plba;
        if (((!fdd) && (dst->kind == FCOPY_DST_FS)))
            same_msc = ((idx == dst->idx));
    }
    if (((src_fs && v0) && (dst->kind != FCOPY_DST_FDD))) {
        if ((v0->msc == dst->idx))
            same_msc = true;
        C.side_src_fdd = false;
        C.side_src_idx = v0->msc;
        C.side_src_plba = 0;
    }
    { // 切り分け用（2026-11-08。同じ機器の別の区画を見分けているか）
        static bool shown;
        if ((!shown)) {
            shown = true;
            printf(
                "[fcopy] source %s msc=%u, destination msc=%u, same=%u\n",
                (src_fs ? "fs" : (src_fat ? "fat" : "iso")),
                ((src_fs && v0) ? v0->msc : (src_fat ? C.side_src_idx : 0xFFu)),
                dst->idx, (same_msc ? 1u : 0u));
        }
    }
    if ((dst->kind == FCOPY_DST_FS)) {
        fsvol_t *v1 = fs_vol(1);
        if (((v0 && (v0->msc == dst->idx)) && (v0->part_lba == dst->plba))) {
            C.dvol = v0;
            C.staged = src_fs; // 同じボリュームから読む
        } else if (((v1 && (v1->msc == dst->idx)) &&
                    (v1->part_lba == dst->plba))) {
            C.dvol =
                v1; // 開いてあるもの（まとめて写す段取りが開いた、2026-10-18）。閉じない
            C.staged = ((
                (src_fs && v0) &&
                (v0->msc ==
                 dst->idx))); // 同じ機器の別のボリュームから読む: 貯めてから書く（下の注記）
        } else {
            C.dvol = fs_open(1, dst->idx, dst->plba, dst->fstype);
            if ((!C.dvol)) {
                *why = "could not open the destination (no memory?)";
                return false;
            }
            C.dvol_ours = true;
            // 【2026-10-18】同じ機器（USB の HDD の別の区画）の exFAT・NTFS どうしは、読みながら書くと読み出しが失敗した
            // （B: exFAT -> C: NTFS で 100KB の 2 つ目の読み出しが read error）。貯めてから書く
            C.staged = (((src_fs && v0) && (v0->msc == dst->idx)));
        }
    } else
        C.staged =
            src_fat; // FAT・フロッピーどうしは usbfat が 1 つしか動かない
    if (same_msc)
        C.staged = true; // 同じ機器の別の区画: 読みながら書かない（2026-11-08）

    // 【2026-11-04】貯めてから書く組でも、ファイルが PSRAM の最大の空きに入らないときだけ、
    // 置き場の一覧 + 直読みで流す（同じ機器の中に限る。別の機器の FAT どうしは usbfat が 1 つなので従来どおり貯める）
    // 【2026-11-05】同じ機器の別の区画（exFAT/NTFS どうし）の side は、実機の 8MB コピーで
    // 読み書きが詰まり、ウォッチドッグ再起動になったので使わない。PSRAM に収まる大きさは staged、
    // 入らない大きさは下で 1MB の環を使い、読み書きを交互に進める（C.chunked）。
    // 【2026-11-18】同じ区画（同じ fsvol_t）の exFAT・NTFS は side を使う。読み出し元と書き込み先が同じ
    // ボリュームなので、1MB の環で読み書きを交互に進める段取り（C.chunked）は、書き始める時点で
    // 読み出しの fsvol_t が OP_STREAM のまま残り、fs_write が始められない（#5 の read error）。
    // side なら置き場の一覧を取ったあとボリュームは空くので、同じ fsvol_t で書き始められる。
    const size_t room = pmem_free_largest();
    C.side = (((src_fat && ((dst->kind == FCOPY_DST_FAT) ||
                            (dst->kind == FCOPY_DST_FDD))) &&
               (((uint64_t)size + 4096u) > room)));
    const bool same_part = (((((src_fs && v0) && (dst->kind == FCOPY_DST_FS)) &&
                              (v0->msc == dst->idx)) &&
                             (v0->part_lba == dst->plba)));
    if ((same_part && (((uint64_t)size + 4096u) > room)))
        C.side = true;
    // 【2026-11-05】同じ機器で PSRAM に収まらない大きさは、1MB の環を使い、
    // 読み手と書き手を「環が空になったら次を読む」で交互に進める（同じ機器の同時読み書きを避ける）。
    if (((same_msc && (!C.side)) && (((uint64_t)size + 4096u) > room))) {
        C.staged = false;
        C.chunked = true;
    }
    if (C.side) {
        C.side_fat = src_fat;
        C.staged = false;
        C.ext_max = SIDE_EXT_MAX;
        C.ext = app_alloc_psram_high((C.ext_max * sizeof *C.ext), 4,
                                     "copy extents");
        if ((!C.ext)) {
            if (C.dvol_ours) {
                fs_close(C.dvol);
                C.dvol = NULL;
            }
            *why = "no memory (PSRAM)";
            app_free(cp);
            cp = NULL;
            return false;
        }
        // 受け場（SRAM）は置き場の一覧を取ったあとに取る。usbfat の読み出し・書き込みも 32KB の SRAM を使うため、
        // 先に取ると「no room for the buffer」で一覧が読めない（2026-11-04 の実機で判明）
    } else {
        C.ring_size = ((C.staged ? (size ? size : 1u) : RING_BYTES));
        if (((!C.staged) && (C.ring_size > (size + MARGIN))))
            C.ring_size =
                ((size + MARGIN)); // 小さいファイルに大きな環は要らない
        if (((C.ring_size + 4096u) > room)) {
            if (C.dvol_ours) {
                fs_close(C.dvol);
                C.dvol = NULL;
            }
            *why = ((
                C.staged
                    ? "too large to copy between these drives (it goes through PSRAM)"
                    : "no memory (PSRAM)"));
            app_free(cp);
            cp = NULL;
            return false;
        }
        C.ring = app_alloc_psram_high(C.ring_size, 4, "copy ring");
        if ((!C.ring)) {
            if (C.dvol_ours) {
                fs_close(C.dvol);
                C.dvol = NULL;
            }
            *why = "no memory (PSRAM)";
            app_free(cp);
            cp = NULL;
            return false;
        }
    }
    C.fb_was = vga_fb_visible();
    vga_set_fb_visible(false);
    C.t0 = to_ms_since_boot(get_absolute_time());
    C.st = C_OPEN;
    return true;
}

void fcopy_cancel(void) {
    if (((cp && (C.st != C_IDLE)) && (C.st != C_FINISH)))
        C.cancel = true;
}

// FAT の書き込み先（usbfat の向き先）を選ぶ。確定・取り消し・属性の段の前にも選び直す（2026-11-06: 段のあいだに
// ほかの FAT の操作が向き先を替えていても、書いたドライブの名前を変える・消すように）
static void select_dst_fat(void) {
    if ((C.dst.kind == FCOPY_DST_FS))
        return;
    if ((C.dst.kind == FCOPY_DST_FDD))
        usbfat_use_floppy(true);
    else {
        usbfat_use_floppy(false);
        usbfat_use_msc(C.dst.idx);
        usbfat_use_part_lba(C.dst.plba);
    }
}

// 【2026-11-08】FAT の読み出しを 4KB に区切る（JMS578 の負荷を下げる保険。主因は msc512 の直列化）。
// usbfat の start() は呼んだ瞬間に大きさを見るので、呼び出しの前後で切り替えればよい
static void fat_small_begin(void) {
    if (((C.dst.kind != FCOPY_DST_FS) && (!C.chunk_set))) {
        C.chunk_saved = usbfat_chunk_limit;
        usbfat_chunk_limit = 4096u;
        C.chunk_set = true;
    }
}
static void fat_small_end(void) {
    if (C.chunk_set) {
        usbfat_chunk_limit = C.chunk_saved;
        C.chunk_set = false;
    }
}

// start_dst が断ったときの記録（2026-11-18、#5 の切り分け）。同じボリュームを読み出しに使ったまま
// 書き始めようとした、などがログで分かるようにする
static void log_start_dst_failure(void) {
    const fsvol_t *v = C.dvol;
    printf("[fcopy] could not start writing: op=%d busy=%u err=%s\n",
           (v ? v->op : -1), ((v && fs_busy(v)) ? 1u : 0u),
           ((v && fs_error(v)) ? fs_error(v) : "-"));
}

// 書き込み先で書き始める（FAT は usbfat の向き先をそちらへ）
static bool start_dst(void) {
    C.temp_active =
        true; // ここから一時ファイルに書く（完了で本来の名前へ、失敗で削除）
    if ((C.dst.kind == FCOPY_DST_FS))
        return fs_write(C.dvol, C.tpath, C.size, pull, d_done);
    select_dst_fat();
    fat_small_begin();
    const bool ok = usbfat_write_stream(C.tpath, C.size, pull, d_done);
    fat_small_end();
    return ok;
}

// 確定の段で使う: 同じフォルダの中で名前を変える・消す（FS と FAT の口を 1 つに）
static bool dst_rename(const char *path, const char *base) {
    if ((C.dst.kind == FCOPY_DST_FS))
        return fs_rename(C.dvol, path, base, commit_done);
    select_dst_fat();
    fat_small_begin();
    const bool ok = usbfat_rename(path, base, commit_done);
    fat_small_end();
    return ok;
}
static bool dst_delete(const char *path, usbfat_write_done_fn cb) {
    if ((C.dst.kind == FCOPY_DST_FS))
        return fs_delete(C.dvol, path, cb);
    select_dst_fat();
    fat_small_begin();
    const bool ok = usbfat_delete(path, cb);
    fat_small_end();
    return ok;
}

static void cancel_dst(void) {
    if ((C.dst.kind == FCOPY_DST_FS))
        fs_cancel(C.dvol);
    else
        usbfat_write_cancel();
}

void fcopy_app_time(void) {
    if ((!cp))
        return;
    switch (C.st) {
    case C_OPEN: // 書き込み先の exFAT を開き終えるのを待ち、読み始める
        if (C.cancel) {
            finish(false, "cancelled");
            return;
        }
        if ((C.dvol && (!fs_ready(C.dvol)))) {
            if (fs_error(C.dvol)) {
                finish(false, fs_error(C.dvol));
                return;
            }
            return;
        }
        if ((C.dvol && (!fs_writable(C.dvol)))) {
            finish(false, "the destination is read only");
            return;
        }
        if (C.side) { // 置き場の一覧を先に取る（大きいファイル。2026-11-04）
            if ((!C.reclaimed)) {
                C.reclaimed = true;
                (void)app_sram_reclaim();
            } // ファイラーの一覧（36KB）を返して、usbfat の受け場を空ける
            C.map_done = false;
            C.map_ok = false;
            C.map_why = NULL;
            if (C.side_fat) {
                if (usbfat_busy())
                    return;
                side_select_src();
                usbfat_quiet = true;
                const bool started = usbfat_extents(C.src, (&C.er), C.ext,
                                                    C.ext_max, side_map_done);
                usbfat_quiet = false;
                if ((!started)) {
                    if (usbfat_busy())
                        return;
                    finish(
                        false,
                        "could not read the file (no room for the FAT buffer)");
                    return;
                }
            } else {
                if ((((!C.svol) || fs_busy(C.svol)) || usbfat_busy()))
                    return;
                if ((!fs_extents(C.svol, C.src, (&C.er), C.ext, C.ext_max,
                                 side_map_done))) {
                    if ((fs_busy(C.svol) || usbfat_busy()))
                        return;
                    finish(false, "could not read the file");
                    return;
                }
            }
            C.st = C_MAP;
            return;
        }
        if (fsrc_busy())
            return;
        if ((!fsrc_stream(C.src, (&SRC), CHUNK))) {
            finish(false, "could not read the file");
            return;
        }
        C.st = ((C.staged ? C_STAGED : C_START));
        return;
    case C_START: // 大きさが分かったら書き始める（同時に）
        if ((C.src_done && (!C.src_started))) {
            finish(false, "could not read the file");
            return;
        }
        if ((!C.src_started))
            return;
        if (C.cancel) {
            fsrc_cancel();
            C.st = C_RUN;
            return;
        }
        // same-device の大きいファイルは、最初のチャンクが貯まる（読み手が環で止まる）まで書き始めない
        if (((C.chunked && (!C.src_done)) && (!C.src_paused)))
            return;
        if ((!start_dst())) {
            log_start_dst_failure();
            fsrc_cancel();
            C.why = "could not start writing (bad name or busy)";
            C.dst_done = true;
            C.st = C_RUN;
            return;
        }
        C.dst_started = true;
        C.st = C_RUN;
        return;
    case C_MAP: // 置き場の一覧ができたら書き始める
        if (C.cancel) {
            if ((!C.map_done))
                return;
            finish(false, "cancelled");
            return;
        } // 一覧を読んでいる間は ext を返さない
        if ((!C.map_done))
            return;
        C.map_done = false;
        if ((!C.map_ok)) {
            finish(false, (C.map_why ? C.map_why : "could not read the file"));
            return;
        }
        C.size =
            C.er.size; // 一覧の大きさを使う（途中で変わっていたらこちらに合わせる）
        C.sleft = C.size;
        if (((C.dst.kind != FCOPY_DST_FS) && usbfat_busy()))
            return;
        if ((C.dvol && fs_busy(C.dvol)))
            return;
        if ((!C.chunk)) { // 置き場の一覧を取ってから受け場（SRAM）を取る
            C.chunk_bytes =
                (((C.dst.kind == FCOPY_DST_FS) ? SIDE_CHUNK_FS : SIDE_CHUNK));
            C.chunk = vmem_alloc(C.chunk_bytes, 4, VMEM_PLANE, "copy chunk");
            if (((!C.chunk) && app_sram_reclaim()))
                C.chunk =
                    vmem_alloc(C.chunk_bytes, 4, VMEM_PLANE, "copy chunk");
            // SRAM が無ければ PSRAM（2026-11-13、#78）。機器との読み書きは下の層（msc512 / usbufi）が SRAM の受け場で区切る
            if ((!C.chunk)) {
                C.chunk =
                    app_alloc_psram(C.chunk_bytes, 4, "copy chunk (PSRAM)");
                C.chunk_psram = ((C.chunk != NULL));
            }
            if ((!C.chunk)) {
                finish(false, "no memory");
                return;
            }
        }
        if ((!start_dst())) {
            log_start_dst_failure();
            finish(false, "could not start writing (bad name or busy)");
            return;
        }
        C.dst_started = true;
        C.st = C_RUN;
        return;
    case C_STAGED: // 全部読んでから書く
        if ((C.cancel && (!C.src_done))) {
            fsrc_cancel();
        }
        if (C.src_paused) {
            C.src_paused = false;
            fsrc_resume();
        } // 起きないはず（貯めるときは止めない）
        if ((!C.src_done))
            return;
        if (((!C.src_ok) || C.cancel)) {
            finish(false, (C.cancel ? "cancelled" : "read error"));
            return;
        }
        if (((C.dst.kind != FCOPY_DST_FS) && usbfat_busy()))
            return;
        if ((C.dvol && fs_busy(C.dvol)))
            return;
        if ((!start_dst())) {
            log_start_dst_failure();
            finish(false, "could not start writing (bad name or busy)");
            return;
        }
        C.dst_started = true;
        C.st = C_RUN;
        return;
    case C_RUN:
        if (C.cancel) { // 打ち切り: 両方を止めて、終わるのを待つ
            if ((!C.src_done))
                fsrc_cancel();
            if ((C.dst_started && (!C.dst_done)))
                cancel_dst();
        }
        if ((((C.side && C.rerr) && C.dst_started) && (!C.dst_done)))
            cancel_dst(); // 直読みに失敗した: 書くのもやめる
        if ((((C.src_done && (!C.src_ok)) && C.dst_started) && (!C.dst_done)))
            cancel_dst(); // 読めなかった: 書くのもやめる
        if (((C.dst_done && (!C.dst_ok)) && (!C.src_done)))
            fsrc_cancel(); // 書けなかった: 読むのもやめる
        if (((C.side && C.reading) &&
             (C.cancel || (C.dst_done && (!C.dst_ok)))))
            return; // 直読みの受け場を返すまで待つ
        // 書き始める前に止めた（START の途中）: 書き手は居ないので、読み手が終わったらここで終える（2026-11-05）
        if (((C.cancel && (!C.dst_started)) &&
             ((!C.src_started) || C.src_done))) {
            finish(false, "cancelled");
            return;
        }
        const bool can_resume = ((
            C.chunked ? (C.head == C.tail)
                      : ((C.ring_size - (C.head - C.tail)) >= (2u * MARGIN))));
        if (((C.src_paused && (!C.src_done)) && can_resume)) {
            C.src_paused = false;
            fsrc_resume();
        }
        if (((!C.src_done) && (!C.side)))
            return;
        if ((!C.dst_done))
            return;
        if (C.cancel)
            finish(false, "cancelled");
        else if ((!C.dst_started))
            finish(
                false,
                (C.why ? C.why : "could not start writing (bad name or busy)"));
        else if ((C.side ? C.rerr : (!C.src_ok)))
            finish(false, "read error");
        else if ((!C.dst_ok))
            finish(false, C.why);
        else if (C.temp_active) {
            C.st = C_COMMIT;
            C.commit_started = false;
            C.commit_done = false;
            C.commit_ok = false;
            C.commit_why = NULL;
            C.commit_step = 0;
        } else {
            C.st = C_META;
            C.meta_started = false;
            C.meta_done = false;
            C.meta_ok = false;
            C.meta_why = NULL;
        }
        return;
    case C_COMMIT: {
        // 一時ファイルを確定する（2026-11-06 に作り直し）: 元の最終ファイルを退避名へ -> 一時ファイルを本来の名前へ -> 退避を消す。
        // 本来の名前へ変えられなかったら退避を戻す。どこで失敗しても元のファイルは残る（以前は先に元を消していたので、
        // 名前の変更だけが失敗すると元が消えていた）
        if (((C.dst.kind == FCOPY_DST_FS) ? (C.dvol && fs_busy(C.dvol))
                                          : usbfat_busy()))
            return;
        const char *slash = strrchr(C.dpath, '/');
        const char *colon = strchr(C.dpath, ':');
        const char *fbase =
            ((slash ? (slash + 1) : (colon ? (colon + 1) : C.dpath)));
        if ((!C.commit_started)) { // 段 0: 元を退避（無ければ失敗で返るので、元は無かったとみなす）
            C.commit_started = true;
            C.commit_done = false;
            C.commit_ok = false;
            C.commit_why = NULL;
            C.commit_step = 0;
            C.had_old = false;
            if ((!dst_rename(C.dpath, C.bbase))) {
                C.commit_done = true;
                C.commit_ok = false;
                C.commit_why = "busy";
            }
            return;
        }
        if ((!C.commit_done))
            return;
        if ((C.commit_step == 0)) { // 段 1: 一時ファイルを本来の名前へ
            C.had_old = C.commit_ok;
            C.commit_step = 1;
            C.commit_done = false;
            C.commit_ok = false;
            C.commit_why = NULL;
            if ((!dst_rename(C.tpath, fbase))) {
                C.commit_done = true;
                C.commit_ok = false;
                C.commit_why = "busy";
            }
            return;
        }
        if ((C.commit_step == 1)) {
            if (C.commit_ok) {
                C.temp_active = false;
                if (C.had_old) { // 段 2: 退避を消す
                    C.commit_step = 2;
                    C.commit_done = false;
                    C.commit_ok = false;
                    C.commit_why = NULL;
                    if ((!dst_delete(C.bpath, commit_done))) {
                        C.commit_done = true;
                        C.commit_ok = false;
                        C.commit_why = "busy";
                    }
                    return;
                }
                C.st = C_META;
                C.meta_started = false;
                C.meta_done = false;
                C.meta_ok = false;
                C.meta_why = NULL;
                return;
            }
            // 本来の名前へ変えられなかった: 退避があれば戻す（段 3）。中身は全部一時ファイルにある
            C.ok = false;
            snprintf_clip(C.result, sizeof C.result,
                          "could not commit %.24s: %.24s (the full copy is %s)",
                          C.name, (C.commit_why ? C.commit_why : "?"), C.tbase);
            if (C.had_old) {
                C.commit_step = 3;
                C.commit_done = false;
                C.commit_ok = false;
                C.commit_why = NULL;
                if ((!dst_rename(C.bpath, fbase))) {
                    C.commit_done = true;
                    C.commit_ok = false;
                    C.commit_why = "busy";
                }
                return;
            }
            cleanup();
            return;
        }
        if ((C.commit_step ==
             2)) { // 退避を消せなくても、本来の名前のファイルは新しい中身で揃っている
            if ((!C.commit_ok))
                printf("[fcopy] could not delete the backup %s: %s\n", C.bpath,
                       (C.commit_why ? C.commit_why : "?"));
            C.st = C_META;
            C.meta_started = false;
            C.meta_done = false;
            C.meta_ok = false;
            C.meta_why = NULL;
            return;
        }
        // 段 3: 退避を戻した（戻せなければ、元は退避名のまま残っている）
        if ((!C.commit_ok)) {
            const size_t n = strlen(C.result);
            if (((n + 30u) < sizeof C.result))
                snprintf((C.result + n), (sizeof C.result - n), "; old: %s",
                         C.bbase);
        }
        cleanup();
        return;
    }
    case C_ABORT: { // 失敗・中断: 一時ファイルを消す
        if (((C.dst.kind == FCOPY_DST_FS) ? (C.dvol && fs_busy(C.dvol))
                                          : usbfat_busy()))
            return;
        if ((!C.abort_started)) {
            C.abort_started = true;
            C.abort_done = false;
            C.abort_ok = false;
            C.abort_why = NULL;
            const bool started = dst_delete(C.tpath, abort_done);
            if ((!started)) {
                C.abort_done = true;
                C.abort_ok = false;
                C.abort_why = "busy";
            }
            return;
        }
        if ((!C.abort_done))
            return;
        if ((!C.abort_ok)) { // 消せなくても一時ファイルとして残る（FS は壊れない。元のファイルはそのまま）
            const size_t n = strlen(C.result);
            if (((n + 30u) < sizeof C.result))
                snprintf((C.result + n), (sizeof C.result - n),
                         " (partial: %s)", C.tbase);
        }
        C.temp_active = false;
        cleanup();
        return;
    }
    case C_META: {
        if ((!C.meta_started)) {
            if (((C.dst.kind == FCOPY_DST_FS) ? fs_busy(C.dvol)
                                              : usbfat_busy()))
                return;
            const uint8_t ro =
                (((C.dst.src_kind == FCOPY_SRC_ISO)
                      ? 0u
                      : USBFAT_ATTR_RO)); // CD の読み出し専用は付けない
            const uint8_t a =
                (uint8_t)((C.dst.attr &
                           ((ro | USBFAT_ATTR_HIDDEN) | USBFAT_ATTR_SYSTEM)) |
                          USBFAT_ATTR_ARCHIVE);
            select_dst_fat(); // 段のあいだに向き先が替わっていても、書いたドライブへ（2026-11-06）
            bool started;
            if ((C.dst.kind == FCOPY_DST_FS))
                started = fs_set_meta(C.dvol, C.dpath, a, C.dst.mtime,
                                      C.dst.ctime, 0, m_done);
            else {
                fat_small_begin();
                started = usbfat_set_meta(C.dpath, a, C.dst.mtime, C.dst.ctime,
                                          0, m_done);
                fat_small_end();
            }
            if ((!started)) {
                C.meta_ok = false;
                C.meta_why = "busy";
                C.meta_done = true;
            }
            C.meta_started = true;
        }
        if ((!C.meta_done))
            return;
        if (((C.dst.kind == FCOPY_DST_FAT) &&
             (C.dst.idx !=
              USBFAT_SYS))) { // 書き込みを確定してから次のファイルへ（2026-11-08）
            C.st = C_SYNC;
            C.sync_started = false;
            C.sync_waiting = false;
            C.sync_done = false;
            C.sync_ok = false;
            return;
        }
        finish(true, NULL);
        return;
    }
    case C_SYNC: {
        if ((!C.sync_started)) {
            if (usbfat_busy())
                return; // ほかの FAT の操作が終わるのを待つ
            C.sync_started = true;
            select_dst_fat();
            if ((!usbfat_sync(s_done))) {
                C.sync_done = true;
                C.sync_ok = false;
            }
        }
        if ((!C.sync_done))
            return;
        if ((!C.sync_ok))
            printf("[fcopy] could not flush the destination: %s\n", C.name);
        if ((!C.sync_waiting)) {
            C.sync_waiting = true;
            C.sync_wait_until =
                ((to_ms_since_boot(get_absolute_time()) + fcopy_sync_gap_ms));
        }
        if (((int32_t)(to_ms_since_boot(get_absolute_time()) -
                       C.sync_wait_until) < 0))
            return;
        finish(true, NULL);
        return;
    }
    default:
        return;
    }
}

// 終わったら結果を1度だけ返す（ok と知らせの文）。終わっていなければ false
bool fcopy_result(bool *ok, char *text, unsigned n) {
    if (((!cp) || (C.st != C_FINISH)))
        return false;
    *ok = C.ok;
    snprintf(text, n, "%s", C.result);
    app_free(cp);
    cp = NULL;
    return true;
}

// 進み（2026-10-18、まとめて写す段取りのプログレスバー）: 済んだバイト数と大きさ
void fcopy_progress(uint32_t *done, uint32_t *size) {
    if ((!cp)) {
        *done = (((*size) = 0));
        return;
    }
    *done = ((
        C.side
            ? C.tail
            : ((C.st == C_STAGED)
                   ? (C.head / 2u)
                   : (C.staged
                          ? ((C.size / 2u) + (C.tail / 2u))
                          : C.tail)))); // 貯めてから書くときは、読むのと書くので半分ずつ
    *size = C.size;
}

void fcopy_status(char *buf, unsigned n) {
    if ((!cp)) {
        buf[0] = 0;
        return;
    }
    const uint32_t ms = ((to_ms_since_boot(get_absolute_time()) - C.t0));
    const uint32_t done = (((C.st == C_STAGED) ? C.head : C.tail));
    snprintf(
        buf, n, "%s %.36s: %lu / %lu KB, %lu KB/s  (ESC: stop)",
        ((C.st == C_STAGED) ? "reading" : "copying"), C.name,
        (unsigned long)(done / 1024u), (unsigned long)(C.size / 1024u),
        (unsigned long)(ms ? ((((uint64_t)done * 1000u) / 1024u) / ms) : 0u));
}
