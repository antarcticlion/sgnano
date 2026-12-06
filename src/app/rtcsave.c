// 時刻を S: に残す（2026-11-16、rtcsave.h）。コードはフラッシュ・アプリ時間（監督のループの sysdisk_app_time の隣）。
// 書くのは sysdisk_io（usbfat を通さない S: の部品の口）で、1 クラスタ 4KB をまとめて預ける。S: の部品の write_block が
// 「同じなら書かない、1 -> 0 だけなら消さずに書く」ので、空きに書き足すだけなら消さない
#include "app/rtcsave.h"
#include "app/rtc.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "storage/sysdisk.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define F_IDX "SystemSettings/TIMEIDX.DAT"
#define F_T1 "SystemSettings/TIME1.DAT"
#define F_T2 "SystemSettings/TIME2.DAT"
#define BLK 4096u
#define REC 32u
#define NREC (BLK / REC)
#define M_TIME 0x31544753u // "SGT1"
#define M_IDX 0x31494753u  // "SGI1"

// 32 バイトの記録: 印・通し番号・値（時刻は UTC の µs、インデックスは 1 / 2）・何で書いたか・CRC32（頭の 28 バイト）
typedef struct {
    uint32_t magic, seq;
    uint64_t val;
    uint32_t up_ms;
    uint8_t src, pad[3];
    uint32_t pad2, crc;
} rec_t;
_Static_assert((sizeof(rec_t) == REC), "rec_t");

static uint32_t crc32(const uint8_t *p, unsigned n) {
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned i = 0; (i < n); (i++)) {
        c ^= p[i];
        for (int k = 0; (k < 8); (k++))
            c = (((c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)))));
    }
    return (~c);
}
static bool rec_ok(const rec_t *r, uint32_t magic) {
    return (((r->magic == magic) &&
             (r->crc == crc32((const uint8_t *)r, (REC - 4u)))));
}
static bool rec_free(const uint8_t *p) {
    for (unsigned i = 0; (i < REC); (i++))
        if ((p[i] != 0xFF))
            return false;
    return true;
}

// 4KB の中のいちばん後ろの正しい記録（無ければ -1）と、書き足す所（埋まっていれば NREC）
static int scan(const uint8_t *b, uint32_t magic, rec_t *last,
                unsigned *free_at) {
    int at = -1;
    unsigned used_end = 0;
    for (unsigned i = 0; (i < NREC); (i++)) {
        const uint8_t *p = ((b + (i * REC)));
        if (rec_free(p))
            continue;
        used_end =
            ((i + 1u)); // 壊れた記録の後ろにも書かない（そこは書いた跡がある）
        rec_t r;
        memcpy((&r), p, REC);
        if (rec_ok((&r), magic)) {
            at = (int)i;
            if (last)
                *last = r;
        }
    }
    if (free_at)
        *free_at = used_end;
    return at;
}

static bool restored, want_now, want_create, files_ok;
static uint8_t
    want_src; // want_now の訳（1 = NTP、2 = 手で、0 = 作った直後など）
static uint32_t lba_idx, lba_t[2], next_ms, seq;
static enum { W_IDLE, W_TIME, W_IDX } wstate;
static uint8_t *wbuf; // 預けた 4KB（PSRAM。sysdisk が書き溜めへ写すまで持つ）
static volatile bool wdone, wok;
static uint64_t wtime;
static unsigned wslot; // 書いている時刻ファイル（0 / 1）

bool rtcsave_restored(void) {
    return (((restored && (rtc_syncs() == 0)) && (!rtc_manual())));
}
void rtcsave_request(unsigned src) {
    want_now = true;
    want_src = (uint8_t)src;
}
bool rtcsave_want_create(void) {
    return want_create;
}

static bool find_all(void) {
    uint32_t sz;
    files_ok = ((((((sysdisk_find(F_IDX, (&lba_idx), (&sz)) && (sz == BLK)) &&
                    sysdisk_find(F_T1, (&lba_t[0]), (&sz))) &&
                   (sz == BLK)) &&
                  sysdisk_find(F_T2, (&lba_t[1]), (&sz))) &&
                 (sz == BLK)));
    return files_ok;
}

void rtcsave_boot(void) {
    if ((!sysdisk_ready()))
        return;
    if ((!find_all())) {
        want_create = true;
        printf("[rtcsave] no time files on S: yet (made by the filer)\n");
        return;
    }
    uint8_t *b = pmem_alloc(BLK, 4, VMEM_PLANE, "rtcsave boot");
    if ((!b))
        return;
    rec_t ri, rt;
    sysdisk_read_block(lba_idx, b);
    unsigned slot = 0;
    if (((scan(b, M_IDX, (&ri), NULL) >= 0) &&
         ((ri.val == 1u) || (ri.val == 2u)))) {
        slot = (((unsigned)ri.val - 1u));
        seq = ri.seq;
    }
    bool got = false;
    for (unsigned k = 0; ((k < 2u) && (!got));
         (k++)) { // 指している方。だめならもう片方
        const unsigned s = (((slot + k) % 2u));
        sysdisk_read_block(lba_t[s], b);
        if ((scan(b, M_TIME, (&rt), NULL) >= 0)) {
            got = true;
            if ((rt.seq > seq))
                seq = rt.seq;
        }
    }
    pmem_free(b);
    if ((!got)) {
        printf("[rtcsave] no time record yet\n");
        return;
    }
    rtc_restore_utc(rt.val);
    restored = true;
    rtc_tm_t t;
    rtc_split(rt.val, (&t));
    printf(
        "[rtcsave] clock restored from S: %04d-%02d-%02d %02d:%02d:%02d (JST, written by %s, record %lu)\n",
        t.year, t.mon, t.day, t.hour, t.min, t.sec,
        ((rt.src == 1) ? "NTP"
                       : ((rt.src == 2) ? "hand" : "the 15-minute save")),
        (unsigned long)rt.seq);
}

// 作る（fio の裏の仕事。rbfs で 0xFF の 4KB を 3 つ。そのあと場所を探し直す）
void rtcsave_create_work(void) {
    if ((!want_create))
        return;
    want_create = false;
    uint8_t *b = pmem_alloc(BLK, 4, VMEM_HEAP_HIGH, "rtcsave create");
    if ((!b))
        return;
    memset(b, 0xFF, BLK);
    static const char *const names[3] = {"S:/" F_IDX, "S:/" F_T1, "S:/" F_T2};
    for (unsigned i = 0; (i < 3u); (i++)) {
        bool dir = false;
        uint32_t size = 0;
        if (((rbfs_stat(names[i], (&dir), (&size)) == RBFS_OK) &&
             (size == BLK)))
            continue;
        const rbfs_err_t e = rbfs_write(names[i], b, BLK);
        printf("[rtcsave] made %s (%s)\n", names[i],
               (e ? rbfs_strerror(e) : "ok"));
    }
    pmem_free(b);
    rbfs_finish();
    want_now = true;
    want_src = 0; // 作ったらすぐ 1 回書く
}

static void io_done(bool ok) {
    wok = ok;
    wdone = true;
}

// 4KB を読んで記録を書き足し（埋まっていれば消して頭から）、預ける
static bool append(uint32_t lba, uint32_t magic, uint64_t val, uint8_t src) {
    sysdisk_read_block(lba, wbuf);
    unsigned free_at = 0;
    (void)scan(wbuf, magic, NULL, (&free_at));
    if ((free_at >= NREC)) {
        memset(wbuf, 0xFF, BLK);
        free_at = 0;
    } // 埋まった: 消して頭から（ここだけ区画を消す）
    rec_t r;
    memset((&r), 0, sizeof r);
    r.magic = magic;
    r.seq = ((seq + 1u));
    r.val = val;
    r.up_ms = to_ms_since_boot(get_absolute_time());
    r.src = src;
    r.crc = crc32((const uint8_t *)(&r), (REC - 4u));
    memcpy((wbuf + (free_at * REC)), (&r), REC);
    wdone = false;
    if ((!sysdisk_io(true, lba, (BLK / 512u), wbuf, io_done))) {
        wdone = true;
        wok = true;
        return false;
    } // 塞がっている: 出し直す
    seq++;
    return true;
}

static uint8_t wsrc;
void rtcsave_app_time(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((wstate == W_IDLE)) {
        if (((!rtc_valid()) || (!sysdisk_ready())))
            return;
        if ((!next_ms))
            next_ms = ((now + RTCSAVE_EVERY_MS));
        const bool due = (((int32_t)(now - next_ms) >= 0));
        if (((!want_now) && (!due)))
            return;
        if (((!files_ok) && (!find_all()))) {
            if ((!want_create))
                want_create = true;
            return;
        } // 作るのはファイラー（fio）
        if (sysdisk_busy())
            return; // ほかの S: の書き込みが先
        if (((!wbuf) &&
             (!(wbuf = pmem_alloc(BLK, 4, VMEM_HEAP_HIGH, "rtcsave")))))
            return;
        // インデックスを読む -> 指していない方の時刻ファイルへ書き足す
        uint8_t *b = wbuf;
        rec_t ri;
        sysdisk_read_block(lba_idx, b);
        const unsigned cur = ((
            ((scan(b, M_IDX, (&ri), NULL) >= 0) && (ri.val == 2u)) ? 1u : 0u));
        wslot = ((cur ^ 1u));
        wsrc = ((want_now ? want_src : 0u));
        wtime = rtc_utc_us();
        if ((!append(lba_t[wslot], M_TIME, wtime, wsrc)))
            return; // 塞がっている: 次の周で
        want_now = false;
        next_ms = ((now + RTCSAVE_EVERY_MS));
        wstate = W_TIME;
        return;
    }
    if (((!wdone) || sysdisk_busy()))
        return; // 書き溜めがフラッシュへ出るまで待つ（インデックスを先に書かない）
    if ((!wok)) {
        printf("[rtcsave] could not write the time\n");
        wstate = W_IDLE;
        return;
    }
    if ((wstate ==
         W_TIME)) { // 時刻を書き終えた: インデックスにそちらを書き足す
        if ((!append(lba_idx, M_IDX, (wslot + 1u), wsrc)))
            return;
        wstate = W_IDX;
        return;
    }
    wstate = W_IDLE; // インデックスまで書き終えた
    rtc_tm_t t;
    rtc_split(wtime, (&t));
    printf(
        "[rtcsave] saved %04d-%02d-%02d %02d:%02d:%02d to TIME%u.DAT (record %lu)\n",
        t.year, t.mon, t.day, t.hour, t.min, t.sec, (wslot + 1u),
        (unsigned long)seq);
}
