// exFAT・NTFS の共通の部分（2026-10-09）: ボリューム・読み出し・ブロックのキャッシュ・操作の進め方・ストリーム。fsvol.h を参照。
// フラッシュに置き、アプリ時間（fs_poll）にだけ動かす。USB の完了の受け口（fs_io_cb）だけ SRAM。
#include "fs/fs_int.h"
#include "input/usbmsc.h"
#include "input/msc512.h"
#include "mem/appmem.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#ifndef SGNANO_HOST_TEST
#include "input/usbata.h"
#include "video/video.h"
#include "hardware/watchdog.h"
#else
uint32_t video_app_us_left(void);
void usbata_bot_reset(uint8_t daddr);
#endif

#ifndef FS_CACHE_BLOCKS_MAX
#define FS_CACHE_BLOCKS_MAX 512u
#endif
#define CACHE_BLOCKS_MAX                                                       \
    FS_CACHE_BLOCKS_MAX // 既定 2MB（PSRAM）。sgcore では 128（512KB）に縮小。取れなければ半分ずつ 64（256KB）まで
static unsigned cache_n = CACHE_BLOCKS_MAX;
#ifdef SGNANO_HOST_TEST
static size_t fs_psram_largest(void) {
    return (((size_t)64u << 20));
}
#else
size_t pmem_free_largest(void);
static size_t fs_psram_largest(void) {
    return pmem_free_largest();
}
#endif // いま持っているキャッシュのブロックの数
#define CACHE_BLOCKS cache_n
#define IO_TIMEOUT_MS                                                          \
    60000u // スピニング HDD（JMS578）は詰まって見えても回復することがある（2026-11-11 に 30 s から延長）
// アプリ時間の残りがこれより少なければ次のフレームへ。1 段の最長（受け手へ 16KB を渡す・PSRAM のキャッシュへ 4KB 写す、と
// フラッシュのコード）より長くする。【2026-10-09】200µs だと 1 段が窓を越え、PNG を読む間に underrun 251・fifo_stall 87 が出た
#define POLL_MIN_US 500u

static fsvol_t *vols[FSVOL_MAX];
static fsvol_t *zombies
    [FSVOL_MAX]; // 閉じたが、読み出しが届くのを待っているもの（受け場へ USB がまだ書く）
static fsvol_t *
    vol_resv; // 起動時に SRAM 上端へ予約した 1 枠（テキスト面の下に分断を作らない。2026-11-24）
static bool vol_resv_used;
static uint8_t *cache;      // PSRAM: CACHE_BLOCKS x 4KB
static uint32_t *cache_tag; // PSRAM: (LBA / 8) を入れる。0xFFFFFFFF = 空
static uint8_t *cache_slot; // PSRAM: どのボリュームのものか

// ---- USB の完了（SRAM）----
// キャッシュの読み出しは印を付けるだけ（片付けはアプリ時間）。ストリームの読み出しは、受け場を「読めた」にし、次の読み出しが
// 用意されていて（アプリ時間に nx_* を作っておく）もう片方の受け場が空いていれば、ここで続けて頼む（読み出しの間を空けない）
static bool __not_in_flash_func(fs_io_cb)(uint8_t daddr,
                                          tuh_msc_complete_data_t const *cb) {
    fsvol_t *v = (fsvol_t *)cb->user_arg;
    const bool ok = ((cb->csw->status == 0));
    if ((v->io_kind != 1)) {
        v->io_ok = ok;
        v->io_done = true;
        return true;
    }
    if ((!ok)) {
        v->st_ioerr = true;
        v->io_on = false;
        return true;
    }
    v->sb_bytes[v->io_buf] = v->io_n;
    v->sb_state[v->io_buf] = 2;
    const unsigned nb = ((v->st_issued & 1u));
    if (((((v->nx_valid && (v->op == OP_STREAM)) && (!v->st_cancel)) &&
          (!v->closing)) &&
         (v->sb_state[nb] == 0))) {
        v->sb_state[nb] = 1;
        v->io_buf = (uint8_t)nb;
        v->io_n = v->nx_bytes;
        v->io_us = time_us_32();
        if (msc512_read(daddr, v->lun, v->sb[nb], v->nx_lba,
                        (uint16_t)v->nx_cnt, fs_io_cb, (uintptr_t)v)) {
            v->nx_valid = false;
            v->st_issued++;
            return true; // io_on は立てたまま
        }
        v->sb_state[nb] = 0; // 塞がっていた: アプリ時間に頼み直す
    }
    v->io_on = false;
    return true;
}

// ダミーリード（2026-11-19）。時間切れの最初の 1 回だけ、失敗した LBA を 1 セクタ読む。
// 読めればバスの一時的な状態とみなし、同じ転送を 1 回だけ出し直す。
#define FS_PROBE_US 5000000u
static uint8_t fs_probe_buf[FS_SEC];
static fsvol_t *fs_probe_owner;
static bool
__not_in_flash_func(fs_probe_cb)(uint8_t daddr,
                                 tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    fsvol_t *v = (fsvol_t *)cb->user_arg;
    if ((!v->io_probe_on))
        return true; // 見切りで失敗にしたあとの遅れた完了
    if ((fs_probe_owner == v))
        fs_probe_owner = NULL;
    v->io_probe_on = false;
    v->io_probe_done = true;
    v->io_probe_ok = ((cb->csw->status == 0));
    return true;
}

static bool
dev_busy(const fsvol_t *v) { // 同じ機器の、ほかのボリュームが読んでいる
    for (unsigned i = 0; (i < FSVOL_MAX); (i++))
        if ((((vols[i] && (vols[i] != v)) && vols[i]->io_on) &&
             (vols[i]->daddr == v->daddr)))
            return true;
    return false;
}

// 書き込み（io_kind 2。完了は fs_io_cb が印を付け、fs_poll が片付ける）
static bool io_write(fsvol_t *v, uint32_t lba, uint32_t n, const uint8_t *src) {
    if (((v->io_on || dev_busy(v)) || (!tuh_msc_ready(v->daddr))))
        return false;
    v->io_done = false;
    v->io_ok = false;
    v->io_lba = lba;
    v->io_n = n;
    v->io_dst = NULL;
    v->io_src = src;
    v->io_kind = 2;
    v->io_probed = false;
    v->io_probe_on = false;
    v->io_probe_done = false;
    v->io_retry_pending = false;
    v->io_us = time_us_32();
    v->io_on = true;
    if ((!msc512_write(v->daddr, v->lun, src, lba, (uint16_t)n, fs_io_cb,
                       (uintptr_t)v))) {
        v->io_on = false;
        return false;
    }
    return true;
}

static bool io_start(fsvol_t *v, uint32_t lba, uint32_t n, uint8_t *dst,
                     int kind) {
    if (((v->io_on || dev_busy(v)) || (!tuh_msc_ready(v->daddr))))
        return false;
    v->io_done = false;
    v->io_ok = false;
    v->io_lba = lba;
    v->io_n = n;
    v->io_dst = dst;
    v->io_src = NULL;
    v->io_kind = kind;
    v->io_probed = false;
    v->io_probe_on = false;
    v->io_probe_done = false;
    v->io_retry_pending = false;
    v->io_us = time_us_32();
    v->io_on = true;
    if ((!msc512_read(v->daddr, v->lun, dst, lba, (uint16_t)n, fs_io_cb,
                      (uintptr_t)v))) {
        v->io_on = false;
        return false;
    } // 塞がっていた: 次に
    return true;
}

// ---- ブロックのキャッシュ（PSRAM、4KB 単位、直接写像）----
static unsigned cache_index(const fsvol_t *v, uint32_t blk) {
    return ((((blk * 2654435761u) ^ (v->slot * 40503u)) % CACHE_BLOCKS));
}

static const uint8_t *cache_find(fsvol_t *v, uint32_t blk) {
    const unsigned i = cache_index(v, blk);
    return ((((cache_tag[i] == blk) && (cache_slot[i] == v->slot))
                 ? (cache + (i * FS_BLK_BYTES))
                 : NULL));
}

static void cache_put(fsvol_t *v, uint32_t blk, const uint8_t *src) {
    const unsigned i = cache_index(v, blk);
    memcpy((cache + (i * FS_BLK_BYTES)), src, FS_BLK_BYTES);
    cache_tag[i] = blk;
    cache_slot[i] = v->slot;
}

static void cache_drop(unsigned slot) {
    if ((!cache))
        return;
    for (unsigned i = 0; (i < CACHE_BLOCKS); (i++))
        if ((cache_slot[i] == slot))
            cache_tag[i] = 0xFFFFFFFFu;
}

// ブロック（8 セクタ）を読み出しに出す（機器の終わりを越えないよう縮める）
static void cache_request(fsvol_t *v, uint32_t blk) {
    const usbmsc_t *m = usbmsc_get(v->msc);
    uint32_t n = FS_BLK_SECS;
    const uint32_t lba = ((blk * FS_BLK_SECS));
    const uint32_t secs = usbmsc_secs512(m);
    if ((secs && ((lba + n) > secs)))
        n = (((secs > lba) ? (secs - lba) : 1u));
    if ((io_start(v, lba, n, v->bounce, 0) && (n < FS_BLK_SECS)))
        memset((v->bounce + (n * FS_SEC)), 0, ((FS_BLK_SECS - n) * FS_SEC));
}

bool fsc_write(fsvol_t *v, uint32_t lba, uint32_t n, const uint8_t *src) {
    if ((!io_write(v, lba, n, src)))
        return false;
    for (uint32_t k = 0; (k < n);
         (k++)) { // キャッシュにあるブロックも書き換える（書き通し）
        const uint32_t blk = (((lba + k) / FS_BLK_SECS));
        uint8_t *b = (uint8_t *)cache_find(v, blk);
        if (b)
            memcpy((b + (((lba + k) % FS_BLK_SECS) * FS_SEC)),
                   (src + (k * FS_SEC)), FS_SEC);
    }
    return true;
}

const uint8_t *fsc_sector(fsvol_t *v, uint32_t lba) {
    const uint32_t blk = ((lba / FS_BLK_SECS));
    const uint8_t *b = cache_find(v, blk);
    if (b)
        return ((b + ((lba % FS_BLK_SECS) * FS_SEC)));
    cache_request(v, blk);
    return NULL;
}

bool fsc_read(fsvol_t *v, uint32_t lba, unsigned n, uint8_t *dst) {
    for (unsigned k = 0; (k < n); (k++))
        if ((!cache_find(v, ((lba + k) / FS_BLK_SECS)))) {
            cache_request(v, ((lba + k) / FS_BLK_SECS));
            return false;
        }
    for (unsigned k = 0; (k < n); (k++))
        memcpy((dst + (k * FS_SEC)), fsc_sector(v, (lba + k)), FS_SEC);
    return true;
}

// ---- 名前 ----
unsigned fs_utf16_to_utf8(const uint8_t *u, unsigned chars, char *out,
                          unsigned max) {
    unsigned k = 0;
    for (unsigned i = 0; (i < chars); (i++)) {
        uint32_t c = fs_rd16((u + (i * 2u)));
        if ((((c >= 0xD800u) && (c < 0xDC00u)) &&
             ((i + 1u) < chars))) { // サロゲートの組
            const uint32_t lo = fs_rd16((u + ((i + 1u) * 2u)));
            if (((lo >= 0xDC00u) && (lo < 0xE000u))) {
                c = (((0x10000u + ((c - 0xD800u) << 10)) + (lo - 0xDC00u)));
                i++;
            }
        }
        if ((c < 0x80u)) {
            if (((k + 1u) >= max))
                break;
            out[(k++)] = (char)c;
        } else if ((c < 0x800u)) {
            if (((k + 2u) >= max))
                break;
            out[(k++)] = (char)(0xC0u | (c >> 6));
            out[(k++)] = (char)(0x80u | (c & 0x3Fu));
        } else if ((c < 0x10000u)) {
            if (((k + 3u) >= max))
                break;
            out[(k++)] = (char)(0xE0u | (c >> 12));
            out[(k++)] = (char)(0x80u | ((c >> 6) & 0x3Fu));
            out[(k++)] = (char)(0x80u | (c & 0x3Fu));
        } else {
            if (((k + 4u) >= max))
                break;
            out[(k++)] = (char)(0xF0u | (c >> 18));
            out[(k++)] = (char)(0x80u | ((c >> 12) & 0x3Fu));
            out[(k++)] = (char)(0x80u | ((c >> 6) & 0x3Fu));
            out[(k++)] = (char)(0x80u | (c & 0x3Fu));
        }
    }
    out[k] = 0;
    return k;
}

unsigned fs_utf8_to_utf16(const char *s, unsigned len, uint16_t *out,
                          unsigned max) {
    unsigned n = 0;
    for (unsigned i = 0; (i < len);) {
        const uint8_t c = (uint8_t)s[i];
        uint32_t cp;
        unsigned k;
        if ((c < 0x80u)) {
            cp = c;
            k = 1;
        } else if (((c & 0xE0u) == 0xC0u)) {
            cp = ((c & 0x1Fu));
            k = 2;
        } else if (((c & 0xF0u) == 0xE0u)) {
            cp = ((c & 0x0Fu));
            k = 3;
        } else if (((c & 0xF8u) == 0xF0u)) {
            cp = ((c & 0x07u));
            k = 4;
        } else
            return 0;
        if (((i + k) > len))
            return 0;
        for (unsigned j = 1; (j < k); (j++)) {
            if ((((uint8_t)s[(i + j)] & 0xC0u) != 0x80u))
                return 0;
            cp = (((cp << 6) | ((uint8_t)s[(i + j)] & 0x3Fu)));
        }
        i += k;
        if ((cp >= 0x10000u)) { // サロゲートの組
            if (((n + 2u) > max))
                return 0;
            cp -= 0x10000u;
            out[(n++)] = (uint16_t)(0xD800u + (cp >> 10));
            out[(n++)] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
        } else {
            if (((n + 1u) > max))
                return 0;
            out[(n++)] = (uint16_t)cp;
        }
    }
    return n;
}

bool fs_name_eq(const char *a, unsigned alen, const char *b, unsigned blen) {
    if ((alen != blen))
        return false;
    for (unsigned i = 0; (i < alen); (i++)) {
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

// ---- ボリューム ----
fsvol_t *fs_vol(unsigned slot) {
    return (((slot < FSVOL_MAX) ? vols[slot] : NULL));
}
bool fs_vol_open(const fsvol_t *v) {
    if ((!v))
        return false;
    for (unsigned i = 0; (i < FSVOL_MAX); (i++))
        if ((vols[i] == v))
            return true;
    return false;
}
bool fs_ready(const fsvol_t *v) {
    return ((v && v->mounted));
}
const char *fs_error(const fsvol_t *v) {
    return ((v ? v->err : "no volume"));
}
bool fs_vol_is(const fsvol_t *v, unsigned msc, uint32_t part_lba) {
    return (((v && (v->msc == msc)) && (v->part_lba == part_lba)));
}
bool fs_busy(const fsvol_t *v) {
    return ((v && ((v->op != OP_NONE) || v->io_on)));
}
bool fs_writing(const fsvol_t *v) {
    return ((v && (((v->op == OP_LOOKUP_WRITE) || (v->op == OP_WRITE)) ||
                   (v->op == OP_DELETE))));
}
const char *fs_label(const fsvol_t *v) {
    return ((v ? v->label : ""));
}

static void free_vol(fsvol_t *v) {
    if (v->xw)
        app_free(v->xw); // ここに来るのは読み書きが届いた・取り下げたあと
    if (v->upcase)
        app_free_psram(v->upcase);
    if (v->st_buf)
        app_free(v->st_buf);
    if (v->ext)
        app_free_psram(v->ext);
    if (v->mft_ext)
        app_free_psram(v->mft_ext);
    if (v->bounce)
        app_free_psram(v->bounce);
    if (v->rec)
        app_free_psram(v->rec);
    if (v->name)
        app_free_psram(v->name);
    if ((v == vol_resv))
        vol_resv_used = false;
    else
        app_free(v);
}

void fs_reserve(void) {
    if ((!vol_resv))
        vol_resv = app_alloc_high(sizeof(fsvol_t), 4, "fs volume (reserved)");
}

// ボリュームの置き場を上の端から。足りなければファイラーに一覧・下書きの置き場を返してもらって取り直す（2026-11-01: ZMODEM が受け場を
// 取ったあとで NTFS のボリュームを開くと入らなかった）
static void *vol_alloc(size_t n, const char *name) {
    void *p = app_alloc_high(n, 4, name);
    if (((!p) && app_sram_reclaim()))
        p = app_alloc_high(n, 4, name);
    return p;
}

fsvol_t *fs_open(unsigned slot, unsigned msc, uint32_t part_lba, int type) {
    if ((slot >= FSVOL_MAX))
        return NULL;
    if (vols[slot])
        fs_close(vols[slot]);
    const usbmsc_t *m = usbmsc_get(msc);
    if ((((!m) || (!m->connected)) || (!usbmsc_secs512(m))))
        return NULL; // セクタの大きい機器（MO）も 512 単位で（msc512）
    if ((!cache)) {  // キャッシュは最初に開いたときに取って、そのまま持つ
        for ((cache_n = CACHE_BLOCKS_MAX); (cache_n >= 64u); (cache_n /= 2u)) {
            if (((fs_psram_largest() >=
                  (((size_t)cache_n * FS_BLK_BYTES) + (64u * 1024u))) ||
                 (cache_n == 64u))) {
                cache = app_alloc_psram_any((cache_n * FS_BLK_BYTES), 32,
                                            "fs cache");
                if (cache)
                    break;
            }
        }
        if ((!cache))
            cache_n = 64u;
        cache_tag =
            app_alloc_psram_any((CACHE_BLOCKS * 4u), 4, "fs cache tags");
        cache_slot = app_alloc_psram_any(CACHE_BLOCKS, 4, "fs cache slots");
        if ((((!cache) || (!cache_tag)) || (!cache_slot))) {
            if (cache)
                app_free_psram(cache);
            if (cache_tag)
                app_free_psram(cache_tag);
            if (cache_slot)
                app_free_psram(cache_slot);
            cache = NULL;
            cache_tag = NULL;
            cache_slot = NULL;
            return NULL;
        }
        memset(cache_tag, 0xFF, (CACHE_BLOCKS * 4u));
    }
    // 1 つ目のボリュームは起動時に上端へ予約した枠を使う（2026-11-24）。テキスト面より下に刺さって
    // 82KB の連続空きを分断するのを防ぐ。2 つ目以降は従来どおり vol_alloc（VMEM_PLANE_HIGH）
    fsvol_t *v = NULL;
    if ((vol_resv && (!vol_resv_used))) {
        vol_resv_used = true;
        v = vol_resv;
    } else
        v = vol_alloc(sizeof *v, "fs volume");
    if ((!v))
        return NULL;
    memset(v, 0, sizeof *v);
    // 4KB の受け場は PSRAM（2026-11-24）。msc512_read が自動で SRAM 受け場経由で render_qmi_copy するため
    // SRAM に置く必要が無く、テキスト面の後に開いたとき SRAM アリーナの中央を分断する原因になっていた。
    v->bounce = app_alloc_psram_any(FS_BLK_BYTES, 4, "fs bounce");
    // MFT のレコード・名前の作業場は PSRAM（2026-11-07、1 つ 4.8KB 空く）。触るのはアプリ時間の fs_poll と、関所の中の言語のタスク（rbfs）だけで、
    // USB の完了の受け口（fs_io_cb）は fsvol_t の印しか書かない。書き込みで USB へ渡しても msc512 が SRAM の受け場で区切って写す
    v->rec = app_alloc_psram_any(FS_REC_BYTES, 4, "fs record");
    v->name = app_alloc_psram_any(FS_NAME_MAX, 4, "fs name");
    v->ext =
        app_alloc_psram_any((FS_EXT_MAX * sizeof(fs_ext_t)), 4, "fs extents");
    if (((((!v->bounce) || (!v->rec)) || (!v->name)) || (!v->ext))) {
        free_vol(v);
        return NULL;
    }
    v->used = true;
    v->slot = (uint8_t)slot;
    v->type = (uint8_t)type;
    v->msc = (uint8_t)msc;
    v->daddr = m->daddr;
    v->lun = m->lun;
    v->part_lba = part_lba;
    v->part_secs = ((usbmsc_secs512(m) - part_lba));
    v->ops = (((type == FSV_EXFAT) ? (&fs_exfat_ops) : (&fs_ntfs_ops)));
    v->op = OP_MOUNT;
    cache_drop(slot);
    vols[slot] = v;
    return v;
}

// exFAT・NTFS の 2MB のキャッシュを、使っていないときだけ返す（2026-11-09: SGX のゲームが 3200x800 の
// 画面（2.56MB）を作るときに、PSRAM の連続した空きが足りずに黒画面になった）。開いているボリュームは閉じる
bool fs_cache_release(void) {
    for (unsigned i = 0; (i < FSVOL_MAX); (i++)) {
        if ((!vols[i]))
            continue;
        if (fs_busy(vols[i]))
            return false; // 読み書きの途中: キャッシュを返さない
        fs_close(vols[i]);
    }
    for (unsigned i = 0; (i < FSVOL_MAX); (i++))
        if (zombies[i])
            return false; // 届くのを待っている読み出しがある
    if (cache) {
        app_free_psram(cache);
        cache = NULL;
    }
    if (cache_tag) {
        app_free_psram(cache_tag);
        cache_tag = NULL;
    }
    if (cache_slot) {
        app_free_psram(cache_slot);
        cache_slot = NULL;
    }
    return true;
}

void fs_close(fsvol_t *v) {
    if ((!v))
        return;
    for (unsigned i = 0; (i < FSVOL_MAX); (i++))
        if ((vols[i] == v))
            vols[i] = NULL;
    cache_drop(v->slot);
    if (v->io_on) { // 読み出しが届くまで返さない（受け場へ USB がまだ書く）
        v->closing = true;
        for (unsigned i = 0; (i < FSVOL_MAX); (i++))
            if ((!zombies[i])) {
                zombies[i] = v;
                return;
            }
        usbata_bot_reset(v->daddr); // 置き場が無い: 取り下げてから返す
    }
    if (v->free_on_io)
        app_free(v->free_on_io);
    free_vol(v);
}

// ---- 一覧・ストリーム ----
static void fail(fsvol_t *v, const char *why) {
    v->err = why;
    const int op = v->op;
    v->op = OP_NONE;
    if ((((op == OP_LOOKUP_LIST) || (op == OP_LIST)) && v->list_done))
        v->list_done(false, why);
    if (((op == OP_FREE) && v->free_done))
        v->free_done(false, why);
    if (((((op == OP_LOOKUP_STREAM) || (op == OP_EXTENTS)) && (!v->st)) &&
         v->x_done)) {
        const usbfat_write_done_fn d = v->x_done;
        v->x_done = NULL;
        d(false, why);
    }
    if (((((op == OP_LOOKUP_STREAM) || (op == OP_EXTENTS)) ||
          (op == OP_STREAM)) &&
         v->st)) {
        v->nx_valid = false; // 連鎖を止める
        if (v->st_buf) {     // 読み出しの途中なら、届いてから返す
            if ((v->io_on && (v->io_kind == 1)))
                v->free_on_io = v->st_buf;
            else
                app_free(v->st_buf);
            v->st_buf = NULL;
            v->sb[0] = ((v->sb[1] = NULL));
        }
        v->st->end(false);
    }
    if ((((op == OP_LOOKUP_WRITE) || (op == OP_WRITE)) || (op == OP_DELETE))) {
        if (v->ops->write_end)
            v->ops->write_end(
                v); // 書いている途中なら、届いてから返す（write_end が見る）
        if (v->w_done)
            v->w_done(false, why);
    }
    if ((op == OP_MOUNT))
        v->mounted = false;
}

static bool begin(fsvol_t *v, const char *path, int op) {
    if ((((!v) || (!v->mounted)) || (v->op != OP_NONE)))
        return false;
    while (((*path) == '/'))
        path++;
    if ((strlen(path) >= sizeof v->path))
        return false;
    strcpy(v->path, path);
    v->path_pos = 0;
    v->ops->root(v, (&v->node));
    memset((&v->cur), 0, sizeof v->cur);
    v->err = NULL;
    v->op = op;
    return true;
}

bool fs_list(fsvol_t *v, const char *path, usbfat_list_t *out,
             usbfat_write_done_fn done) {
    if ((!begin(v, path, OP_LOOKUP_LIST)))
        return false;
    out->n = 0;
    out->pool_used = 0;
    out->truncated = false;
    v->list_out = out;
    v->list_done = done;
    return true;
}

bool fs_stream(fsvol_t *v, const char *path, const usbfat_stream_t *s) {
    if ((!begin(v, path, OP_LOOKUP_STREAM)))
        return false;
    v->st = s;
    v->st_paused = ((v->st_resume = ((v->st_cancel = false))));
    v->is_resident = false;
    v->n_resident = 0;
    v->n_ext = 0;
    return true;
}
// 置き場の一覧（2026-10-24、Doom の WAD を好きな位置から読むため）。中身は読まず、エクステント（機器の LBA）を ext へ写して done
bool fs_extents(fsvol_t *v, const char *path, usbfat_extents_t *res,
                usbfat_extent_t *ext, unsigned max, usbfat_write_done_fn done) {
    if ((!begin(v, path, OP_LOOKUP_STREAM)))
        return false;
    v->st = NULL;
    v->x_res = res;
    v->x_out = ext;
    v->x_max = max;
    v->x_done = done;
    res->n = 0;
    res->size = 0;
    v->is_resident = false;
    v->n_resident = 0;
    v->n_ext = 0;
    return true;
}
bool fs_writable(const fsvol_t *v) {
    return ((((v && v->mounted) && v->ops->write_step) &&
             ((v->type == FSV_NTFS) ? (!v->nt_refuse)
                                    : (v->bm_clus && v->up_clus))));
}

static bool begin_write(fsvol_t *v, const char *path, bool del,
                        usbfat_write_done_fn done) {
    if ((!fs_writable(v)))
        return false;
    if ((!begin(v, path, OP_LOOKUP_WRITE)))
        return false;
    const unsigned n = (unsigned)strlen(v->path);
    if (((!n) || (v->path[(n - 1u)] == '/'))) {
        v->op = OP_NONE;
        return false;
    }
    v->wdel = del;
    v->w_done = done;
    v->st_cancel = false;
    v->w_kind = FS_WK_FILE;
    v->w_stamp = fs_now_utc();
    return true;
}

bool fs_set_meta(fsvol_t *v, const char *path, uint8_t attr, uint32_t mtime,
                 uint32_t ctime, uint32_t atime, usbfat_write_done_fn done) {
    if ((!begin_write(v, path, false, done)))
        return false;
    v->w_size = 0;
    v->w_pull = NULL;
    v->w_kind = FS_WK_ATTR;
    v->w_attr = attr;
    v->w_mtime = mtime;
    v->w_ctime = ctime;
    v->w_atime = atime;
    return true;
}
bool fs_set_attr(fsvol_t *v, const char *path, uint8_t attr,
                 usbfat_write_done_fn done) {
    return fs_set_meta(v, path, attr, 0, 0, 0, done);
}

bool fs_mkdir(fsvol_t *v, const char *path, usbfat_write_done_fn done) {
    if (usbfat_dir_too_deep(path))
        return false;
    if ((!begin_write(v, path, false, done)))
        return false;
    v->w_size = 0;
    v->w_pull = NULL;
    v->w_kind = FS_WK_MKDIR;
    return true;
}

bool fs_rename(fsvol_t *v, const char *path, const char *new_name,
               usbfat_write_done_fn done) {
    if (((!v) || (!new_name)))
        return false;
    const unsigned l = (unsigned)strlen(new_name);
    if ((((!l) || strchr(new_name, '/')) || strchr(new_name, '\\')))
        return false;
    if ((!begin_write(v, path, false, done)))
        return false;
    const unsigned n = (unsigned)strlen(v->path);
    if (((((n + 1u) + l) + 1u) > sizeof v->path)) {
        v->op = OP_NONE;
        return false;
    }
    memcpy(((v->path + n) + 1u), new_name,
           (l + 1u)); // 古いパスの後ろに置く（SRAM を増やさない）
    v->w_new = (((v->path + n) + 1u));
    v->w_new_len = l;
    v->w_size = 0;
    v->w_pull = NULL;
    v->w_kind = FS_WK_RENAME;
    return true;
}

bool fs_write(fsvol_t *v, const char *path, uint64_t size, fs_pull_fn pull,
              usbfat_write_done_fn done) {
    if ((size && (!pull)))
        return false;
    if ((!begin_write(v, path, false, done)))
        return false;
    v->w_size = size;
    v->w_pull = pull;
    return true;
}

bool fs_delete(fsvol_t *v, const char *path, usbfat_write_done_fn done) {
    if ((!begin_write(v, path, true, done)))
        return false;
    v->w_size = 0;
    v->w_pull = NULL;
    return true;
}

bool fs_free(fsvol_t *v, usbfat_write_done_fn done) {
    if ((((!v) || (!v->ops)) || (!v->ops->free_step)))
        return false;
    if ((!begin(v, "", OP_FREE)))
        return false;
    v->free_done = done;
    v->free_bytes = 0;
    return true;
}
uint64_t fs_free_result(const fsvol_t *v) {
    return ((v ? v->free_bytes : 0));
}
uint64_t fs_total_bytes(const fsvol_t *v) {
    if (!v)
        return 0;
    if (v->type == FSV_EXFAT && v->clus_count)
        return (((uint64_t)v->clus_count << v->clus_shift) * (uint64_t)FS_SEC);
    return (v->part_secs * (uint64_t)FS_SEC);
}

void fs_cancel(fsvol_t *v) {
    if ((v && (((v->op == OP_LOOKUP_WRITE) || (v->op == OP_WRITE)) ||
               (v->op == OP_DELETE))))
        v->st_cancel = true;
}

void fs_stream_resume(fsvol_t *v) {
    if (v)
        v->st_resume = true;
}
void fs_stream_cancel(fsvol_t *v) {
    if (v)
        v->st_cancel = true;
}

// パスの次の部分（'/' まで）
static bool next_component(fsvol_t *v, const char **name, unsigned *len) {
    const char *p = ((v->path + v->path_pos));
    if ((!(*p)))
        return false;
    const char *e = strchr(p, '/');
    *name = p;
    *len = ((e ? (unsigned)(e - p) : (unsigned)strlen(p)));
    return true;
}

static int match_cb(fsvol_t *v, const char *name, unsigned len,
                    const fs_node_t *n) {
    const char *want;
    unsigned wl;
    if (((!next_component(v, (&want), (&wl))) ||
         (!fs_name_eq(name, len, want, wl))))
        return 1;
    v->node = (*n);
    v->found = true;
    return 0;
}

static int list_cb(fsvol_t *v, const char *name, unsigned len,
                   const fs_node_t *n) {
    usbfat_list_t *o = v->list_out;
    if ((((len == 1) && (name[0] == '.')) ||
         (((len == 2) && (name[0] == '.')) && (name[1] == '.'))))
        return 1;
    if (((o->n >= o->max) || (((o->pool_used + len) + 1u) > o->pool_size))) {
        o->truncated = true;
        return 1;
    }
    usbfat_dirent_t *e = (&o->ents[(o->n++)]);
    memcpy((o->pool + o->pool_used), name, len);
    o->pool[(o->pool_used + len)] = 0;
    e->name_off = (uint16_t)o->pool_used;
    e->name_len = (uint8_t)((len > 255u) ? 255u : len);
    o->pool_used += ((len + 1u));
    e->size = (((n->size > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)n->size));
    e->attr = (uint8_t)((n->attr & (~USBFAT_ATTR_DIR)) |
                        (n->dir ? USBFAT_ATTR_DIR : 0u));
    e->mtime = n->mtime;
    e->ctime = n->ctime;
    e->atime = n->atime;
    return 1;
}

// ---- 操作ごとの 1 段（2026-10-29 に 1 つの switch から分けた。振る舞いは変えない）----
// どれも FS_PENDING（読み出し待ち）・FS_MORE（続けられる）・FS_DONE（終わった）・FS_ERR（失敗）を返す

static int step_mount(fsvol_t *v) {
    const int r = v->ops->mount_step(v);
    if ((r == FS_DONE)) {
        v->mounted = true;
        v->op = OP_NONE;
    } else if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "could not mount"));
    return r;
}

static int step_lookup(fsvol_t *v) {
    const char *name;
    unsigned len;
    if ((!next_component(v, (&name), (&len)))) { // 着いた
        if ((v->op == OP_LOOKUP_LIST)) {
            if ((!v->node.dir)) {
                fail(v, "not a directory");
                return FS_ERR;
            }
            v->op = OP_LIST;
        } else {
            if (v->node.dir) {
                fail(v, "is a directory");
                return FS_ERR;
            }
            v->op = OP_EXTENTS;
        }
        memset((&v->cur), 0, sizeof v->cur);
        return FS_MORE;
    }
    if ((!v->node.dir)) {
        fail(v, "not found");
        return FS_ERR;
    }
    v->found = false;
    const int r = v->ops->enum_step(v, (&v->node), (&v->cur), match_cb);
    if ((r == FS_STOP)) { // 見つけた: 次の部分へ（v->node は見つけたもの）
        v->path_pos += len;
        if ((v->path[v->path_pos] == '/'))
            v->path_pos++;
        memset((&v->cur), 0, sizeof v->cur);
        return FS_MORE;
    }
    if ((r == FS_DONE)) {
        fail(v, "not found");
        return FS_ERR;
    }
    if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "read error"));
    return r;
}

static int step_lookup_write(
    fsvol_t *v) { // 最後の段の手前まで（親のディレクトリ）をたどる
    const char *name = "";
    unsigned len = 0;
    if ((!next_component(v, (&name), (&len)))) {
        fail(v, "no name");
        return FS_ERR;
    }
    if ((!v->node.dir)) {
        fail(v, "not found");
        return FS_ERR;
    }
    if ((!strchr(name, '/'))) { // 残りは名前だけ: 親に着いた
        v->w_name = name;
        v->w_name_len = len;
        v->op = ((v->wdel ? OP_DELETE : OP_WRITE));
        memset((&v->cur), 0, sizeof v->cur);
        return FS_MORE;
    }
    v->found = false;
    const int r = v->ops->enum_step(v, (&v->node), (&v->cur), match_cb);
    if ((r == FS_STOP)) {
        v->path_pos += ((len + 1u));
        memset((&v->cur), 0, sizeof v->cur);
        return FS_MORE;
    }
    if ((r == FS_DONE)) {
        fail(v, "not found");
        return FS_ERR;
    }
    if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "read error"));
    return r;
}

static int step_write_delete(fsvol_t *v) {
    if ((v->st_cancel && (!v->io_on))) {
        fail(v, "cancelled");
        return FS_ERR;
    }
    const int r = (((v->op == OP_WRITE) ? v->ops->write_step(v)
                                        : v->ops->delete_step(v)));
    if ((r == FS_DONE)) {
        v->op = OP_NONE;
        if (v->ops->write_end)
            v->ops->write_end(v);
        if (v->w_done)
            v->w_done(true, NULL);
    } else if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "I/O error"));
    return r;
}

static int step_free(fsvol_t *v) {
    const int r = v->ops->free_step(v, (&v->cur));
    if ((r == FS_DONE)) {
        v->op = OP_NONE;
        v->free_bytes = (((v->cur.e << v->clus_shift)
                          << 9)); // クラスタ -> バイト（1 セクタ 512 B）
        if (v->free_done)
            v->free_done(true, NULL);
    } else if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "read error"));
    return r;
}

static int step_list(fsvol_t *v) {
    const int r = v->ops->enum_step(v, (&v->node), (&v->cur), list_cb);
    if ((r == FS_DONE)) {
        v->op = OP_NONE;
        if (v->list_done)
            v->list_done(true, NULL);
    } else if ((r == FS_ERR))
        fail(v, (v->err ? v->err : "read error"));
    return r;
}

static int step_extents(fsvol_t *v) {
    const int r = v->ops->extents_step(v, (&v->node), (&v->cur));
    if ((r == FS_ERR)) {
        fail(v, (v->err ? v->err : "read error"));
        return r;
    }
    if ((r != FS_DONE))
        return r;
    if ((!v->st)) { // 置き場の一覧だけ（fs_extents）
        if (v->is_resident) {
            fail(v, "the file is kept in its MFT record (too small)");
            return FS_ERR;
        }
        if ((v->node.size > 0xFFFFFFFFull)) {
            fail(v, "the file is too large (4GB)");
            return FS_ERR;
        }
        if ((v->n_ext > v->x_max)) {
            fail(v, "the file is too fragmented");
            return FS_ERR;
        }
        for (unsigned i = 0; (i < v->n_ext); (i++)) {
            if ((v->ext[i].lba == FS_SPARSE)) {
                fail(v, "the file has holes (sparse)");
                return FS_ERR;
            }
            v->x_out[i].lba = v->ext[i].lba;
            v->x_out[i].secs = v->ext[i].n;
        }
        v->x_res->n = v->n_ext;
        v->x_res->size = (uint32_t)v->node.size;
        v->op = OP_NONE;
        const usbfat_write_done_fn d = v->x_done;
        v->x_done = NULL;
        if (d)
            d(true, NULL);
        return FS_DONE;
    }
    const uint32_t st_bytes = (((2u * FS_STREAM_SECS) * FS_SEC));
    // フル構成で SRAM の最大空きが 32KB を切ることがある。足りなければ PSRAM に取る（2026-11-05）
    if ((app_sram_largest() < st_bytes))
        v->st_buf = app_alloc_psram(st_bytes, 4, "fs stream");
    else
        v->st_buf = app_alloc(st_bytes, 4, "fs stream");
    if (((!v->st_buf) && app_sram_reclaim()))
        v->st_buf = app_alloc(
            st_bytes, 4,
            "fs stream"); // ファイラーの一覧の置き場を返してもらって取り直す（2026-10-31: ZGET が始まらなかった）
    if ((!v->st_buf)) {
        fail(v, "no memory");
        return FS_ERR;
    }
    v->sb[0] = v->st_buf;
    v->sb[1] = ((v->st_buf + (FS_STREAM_SECS * FS_SEC)));
    v->sb_state[0] = ((v->sb_state[1] = 0));
    v->st_issued = ((v->st_deliv = 0));
    v->st_left = ((v->iss_left = v->node.size));
    v->iss_i = 0;
    v->iss_off = 0;
    v->nx_valid = false;
    v->st_ioerr = false;
    v->op = OP_STREAM;
    v->st->start(((v->node.size > 0xFFFFFFFFull) ? 0xFFFFFFFFu
                                                 : (uint32_t)v->node.size));
    return FS_MORE;
}

static int step_stream(fsvol_t *v) {
    if (v->st_cancel) {
        fail(v, "cancelled");
        v->err = NULL;
        return FS_DONE;
    }
    if (v->st_ioerr) {
        fail(v, "read error");
        return FS_ERR;
    }
    if (v->st_paused) {
        if ((!v->st_resume))
            goto prefetch;
        v->st_paused = false;
        v->st_resume = false;
    }
    { // 読めた受け場を、頼んだ順に受け手へ
        const unsigned d = ((v->st_deliv & 1u));
        if ((v->sb_state[d] == 2)) {
            const uint32_t n = v->sb_bytes[d];
            const int r = v->st->data(v->sb[d], n);
            v->sb_state[d] = 0;
            v->st_deliv++;
            if ((r == 0)) {
                fail(v, "stopped by the receiver");
                return FS_DONE;
            }
            v->st_left = (((v->st_left > n) ? (v->st_left - n) : 0u));
            if ((r == 2))
                v->st_paused = true;
            return FS_MORE;
        }
    }
    if (((!v->st_left) && (!v->io_on))) { // 終わった
        app_free(v->st_buf);
        v->st_buf = NULL;
        v->sb[0] = ((v->sb[1] = NULL));
        v->op = OP_NONE;
        v->st->end(true);
        return FS_DONE;
    }
prefetch:
    if (v->is_resident) { // 常駐のデータ: 受け場 0 に入れて渡す
        if ((v->iss_left && (v->sb_state[0] == 0))) {
            const uint32_t n =
                (((v->n_resident < v->iss_left) ? v->n_resident
                                                : (uint32_t)v->iss_left));
            memcpy(v->sb[0], v->resident, n);
            v->sb_bytes[0] = n;
            v->sb_state[0] = 2;
            v->st_issued = 1;
            v->iss_left = 0;
            v->st_left = n;
            return FS_MORE;
        }
        return FS_PENDING;
    }
    if (((!v->nx_valid) &&
         v->iss_left)) { // 次の読み出しを用意する（完了の受け口が続けて頼めるように）
        if ((v->iss_i >= v->n_ext)) {
            fail(v, "the file is shorter than its size");
            return FS_ERR;
        }
        const fs_ext_t *x = (&v->ext[v->iss_i]);
        uint32_t cnt = ((x->n - v->iss_off));
        if ((cnt > FS_STREAM_SECS))
            cnt = FS_STREAM_SECS;
        if ((((uint64_t)cnt * FS_SEC) > v->iss_left))
            cnt = (uint32_t)(((v->iss_left + FS_SEC) - 1u) / FS_SEC);
        const uint32_t bytes =
            (((((uint64_t)cnt * FS_SEC) > v->iss_left) ? (uint32_t)v->iss_left
                                                       : (cnt * FS_SEC)));
        if ((x->lba ==
             FS_SPARSE)) { // 疎: 空いている受け場を 0 で埋める（読み出しは要らない）
            const unsigned nb = ((v->st_issued & 1u));
            if (((v->sb_state[nb] != 0) || v->io_on))
                return FS_PENDING; // 順番を崩さないよう、読んでいる分のあとで
            memset(v->sb[nb], 0, bytes);
            v->sb_bytes[nb] = bytes;
            v->sb_state[nb] = 2;
            v->st_issued++;
        } else {
            v->nx_lba = ((x->lba + v->iss_off));
            v->nx_cnt = cnt;
            v->nx_bytes = bytes;
            v->nx_valid = true;
        }
        v->iss_left -= bytes;
        v->iss_off += cnt;
        if ((v->iss_off >= x->n)) {
            v->iss_i++;
            v->iss_off = 0;
        }
        return FS_MORE;
    }
    if ((v->nx_valid &&
         (!v->io_on))) { // 読んでいなければ、ここで頼む（続けては完了の受け口が頼む）
        const unsigned nb = ((v->st_issued & 1u));
        if ((v->sb_state[nb] != 0))
            return FS_PENDING;
        v->sb_state[nb] = 1;
        v->io_buf = (uint8_t)nb;
        if ((!io_start(v, v->nx_lba, v->nx_cnt, v->sb[nb], 1))) {
            v->sb_state[nb] = 0;
            return FS_PENDING;
        }
        v->io_n = v->nx_bytes; // 届いたら渡すバイト数
        v->nx_valid = false;
        v->st_issued++;
        return FS_MORE;
    }
    return FS_PENDING;
}

// 1 段進める。操作ごとの関数へ振り分けるだけ（2026-10-29）
static int step(fsvol_t *v) {
    switch (v->op) {
    case OP_MOUNT:
        return step_mount(v);
    case OP_LOOKUP_LIST:
    case OP_LOOKUP_STREAM:
        return step_lookup(v);
    case OP_LOOKUP_WRITE:
        return step_lookup_write(v);
    case OP_WRITE:
    case OP_DELETE:
        return step_write_delete(v);
    case OP_FREE:
        return step_free(v);
    case OP_LIST:
        return step_list(v);
    case OP_EXTENTS:
        return step_extents(v);
    case OP_STREAM:
        return step_stream(v);
    default:
        return FS_DONE;
    }
}

unsigned long fs_psram_bytes(void) {
    unsigned long n = ((cache ? (CACHE_BLOCKS * (FS_BLK_BYTES + 5u)) : 0u));
    for (unsigned i = 0; (i < FSVOL_MAX); (i++))
        if (vols[i])
            n += ((((FS_EXT_MAX * sizeof(fs_ext_t)) +
                    (vols[i]->mft_ext ? (1024u * sizeof(fs_ext_t)) : 0u)) +
                   (vols[i]->upcase ? 131072u : 0u)));
    return n;
}

void fs_poll(void) {
    for (unsigned i = 0; (i < FSVOL_MAX);
         (i++)) { // 閉じたものは、読み出しが届いたら返す
        fsvol_t *z = zombies[i];
        if ((!z))
            continue;
        const bool late = ((
            z->io_on && ((time_us_32() - z->io_us) > (IO_TIMEOUT_MS * 1000u))));
        if (late)
            usbata_bot_reset(z->daddr);
        if ((((!z->io_on) || z->io_done) || late)) {
            if (z->free_on_io)
                app_free(z->free_on_io);
            free_vol(z);
            zombies[i] = NULL;
        }
    }
    for (unsigned s = 0; (s < FSVOL_MAX); (s++)) {
        fsvol_t *v = vols[s];
        if ((!v))
            continue;
        // ダミーリードの途中・完了（2026-11-19）
        if (v->io_probe_on) {
            if (((time_us_32() - v->io_probe_us) > FS_PROBE_US)) {
                printf(
                    "[fs] the dummy read did not answer in %u ms -- the sector is bad\n",
                    (unsigned)(FS_PROBE_US / 1000u));
                v->io_probe_on = false;
                if ((fs_probe_owner == v))
                    fs_probe_owner = NULL;
                v->io_on = false;
                fail(v, "the drive did not answer");
            }
            continue;
        }
        if (v->io_probe_done) {
            v->io_probe_done = false;
            if ((!v->io_probe_ok)) {
                v->io_on = false;
                fail(v, "the drive did not answer");
                continue;
            }
            v->io_on = false;
            v->io_done = false;
            v->io_ok = false;
            bool st;
            if ((v->io_kind == 2))
                st = io_write(v, v->io_lba, v->io_n, v->io_src);
            else
                st = io_start(v, v->io_lba, v->io_n, v->io_dst, v->io_kind);
            if (st) {
                v->io_probed = true;
                v->io_retry_pending = false;
            } else {
                v->io_on = true;
                v->io_retry_pending = true;
            }
            continue;
        }
        if (v->io_retry_pending) {
            v->io_on = false;
            v->io_done = false;
            v->io_ok = false;
            bool st;
            if ((v->io_kind == 2))
                st = io_write(v, v->io_lba, v->io_n, v->io_src);
            else
                st = io_start(v, v->io_lba, v->io_n, v->io_dst, v->io_kind);
            if (st) {
                v->io_probed = true;
                v->io_retry_pending = false;
            } else {
                v->io_on = true;
            }
            continue;
        }
        if ((video_app_us_left() < POLL_MIN_US))
            return; // 届いた分の片付け（PSRAM への写し）も窓の中で
        if ((v->free_on_io && (!v->io_on))) {
            app_free(v->free_on_io);
            v->free_on_io = NULL;
        } // 打ち切ったストリームの受け場
        if (((v->io_on && v->io_done) &&
             (v->io_kind !=
              1))) { // キャッシュの読み出し・書き込みが届いた（ストリームの分は受け口が済ませる）
            v->io_on = false;
            if ((v->free_on_io && (v->io_kind == 2))) {
                app_free(v->free_on_io);
                v->free_on_io = NULL;
                // 打ち切った書き込みの作業領域
            } else if ((!v->io_ok))
                fail(v, ((v->io_kind == 2) ? "write error" : "read error"));
            else if ((v->io_kind == 0))
                cache_put(v, (v->io_lba / FS_BLK_SECS), v->bounce);
        } else if ((v->io_on &&
                    ((time_us_32() - v->io_us) > (IO_TIMEOUT_MS * 1000u)))) {
            uint8_t md = 0;
            uint32_t ml = 0, mr = 0;
            msc512_debug((&md), (&ml), (&mr));
            printf(
                "[fs] the drive did not answer: addr %u LBA %lu x %lu (msc512 %u addr %u LBA %lu left %lu)\n",
                (unsigned)v->daddr, (unsigned long)v->io_lba,
                (unsigned long)v->io_n, (msc512_busy() ? 1u : 0u), (unsigned)md,
                (unsigned long)ml, (unsigned long)mr);
            usbata_bot_reset(v->daddr); // 返らない: 取り下げて失敗にする
            // 塞がりの印を下ろすのは、詰まっているのがこの機器の転送のときだけ（2026-11-13 精査: ほかの機器の転送が
            // 走っている最中に下ろすと、その完了の前に次の転送が入り、2 台のコピーの止まり（積み残し 77）と同じ形になる）
            if (((!msc512_busy()) || (md == v->daddr)))
                msc512_abort();
            v->io_done = false;
            // 最初の 1 回だけ、失敗した LBA をダミーリードして同じ転送を出し直す（2026-11-19）
            if (((((!v->io_probed) && (v->io_kind != 1)) &&
                  (!fs_probe_owner)) &&
                 (tuh_msc_get_block_size(v->daddr, v->lun) == FS_SEC))) {
                v->io_probed = true;
                v->io_probe_on = true;
                v->io_probe_done = false;
                v->io_probe_us = time_us_32();
                fs_probe_owner = v;
                if ((!msc512_read(v->daddr, v->lun, fs_probe_buf, v->io_lba, 1u,
                                  fs_probe_cb, (uintptr_t)v))) {
                    v->io_probe_on = false;
                    fs_probe_owner = NULL;
                    v->io_on = false;
                    fail(v, "the drive did not answer");
                }
                continue;
            }
            v->io_on = false;
            fail(v, "the drive did not answer");
        }
        for (unsigned guard = 0; ((guard < 64u) && (v->op != OP_NONE));
             (guard++)) {
            if ((video_app_us_left() < POLL_MIN_US))
                return; // 次のフレームへ
            const int r = step(v);
#ifndef SGNANO_HOST_TEST
            // NTFS の書き込みは 1 段が長く、LAN のタスクと重なるとアプリのループが 2 秒戻らないことがある
            // （2026-11-18、C: -> D: の 8.4MB でウォッチドッグ）。段ごとに撫でる
            watchdog_update();
#endif
            if ((((r == FS_PENDING) || (r == FS_DONE)) || (r == FS_ERR)))
                break;
        }
    }
}
