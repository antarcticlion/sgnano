// USB メモリの FAT からファイルを読む。説明は usbfat.h。
//
// 流れ: セクタ0（MBR か、MBR の無いブートセクタ）-> ブートセクタ（ボリュームの形）-> ルートディレクトリを
// 読んでいちばん大きいファイルを選ぶ -> そのクラスタの鎖をたどって中身を読む。
// ルートディレクトリ（FAT32）とファイルは、同じ「鎖の読み出し」（chain_*）で読む。
// 鎖の読み出しは、FAT を引いて**連続しているクラスタを最大 CHUNK まで束ね**、1回の READ(10) で読む。
// FAT のセクタは2つぶん（1KB）を控えておく（FAT12 の項目はセクタの境目をまたぐことがあるので2つ）。
#define FS_CIVIL_UTC_STRONG                                                    \
    1 // fs_civil_utc はここで SRAM に（src/fs/fstime.h）
#if !defined(PICO_ON_DEVICE) ||                                                \
    !PICO_ON_DEVICE // ホストの試し（test_fat_write など）: 関所が無いので、そのまま写す
#define render_qmi_copy(d, s, n) memcpy((d), (s), (n))
#else
#include "video/render.h"
#endif
#include "input/usbfat.h"
#include "fs/fstime.h"
#include "input/usbata.h"
#include "input/usbmsc.h"
#include "input/msc512.h"
#include "input/usbufi.h"
#include "storage/sysdisk.h"
#include "mem/appmem.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"

// 一覧の日時の暦の計算（src/fs/fstime.h）。完了の受け口から呼ぶので SRAM に（弱いシンボルのフラッシュの写しを選ばせない）
__attribute__((noinline)) uint32_t
__not_in_flash_func(fs_civil_utc)(int y, unsigned mo, unsigned d, unsigned h,
                                  unsigned mi, unsigned s, int off_min) {
    return fs_civil_utc_calc(y, mo, d, h, mi, s, off_min);
}

#if CFG_TUH_MSC

// 1回の READ(10) の上限。アリーナの空きに合わせて 32KB -> 16KB -> 8KB -> 4KB の順に取れる大きさにする
// （32KB は READ(10) のブロック数と TinyUSB の転送長（16 ビット）の都合での上限。Ctrl-F はモード1 にして
// ローレゾ面を閉じてから呼ぶので、ふつうは 32KB が取れる）
// （プログラム全体を SRAM に写しているので、コードが増えるとアリーナが縮む。2026-10-04 時点で空きは約 15KB）
static uint32_t chunk;
// 【2026-10-05】フラッシュに置く関数の印。テスト用アプリ（FB を表示しないモード）とアプリ時間にだけ動くもの（書き込み・
// フォルダの作成・削除・名前の変更・別名・拡張子で選ぶ読み込み・操作の入口）。ファイラーが FB を表示したまま USB の完了
// コールバックで動かす部分（一覧・ストリーム・パスをたどる処理・鎖の読み出し）は SRAM に残す。リンカの .text.flashcold*
#define USBFAT_COLD __attribute__((section(".text.flashcold.usbfat"), noinline))
#define CHUNK chunk
#define FILE_LIMIT (4u * 1024u * 1024u) // 大きいファイルは先頭だけ読む
#define SEC 512u // セクタの大きさ（512 B/ブロックの機器だけ扱う）

// ---- ボリューム ----
static struct {
    uint8_t daddr, lun, fat; // fat = 12 / 16 / 32
    uint16_t
        spc; // 1クラスタのセクタ数（512 単位。BPB のセクタが 2048 バイトなら BPB の値の 4 倍、2026-10-17）
    uint32_t fat_lba, data_lba;   // FAT の先頭、データ領域（クラスタ2）の先頭
    uint32_t root_lba, root_secs; // FAT12/16 のルート（固定の領域）
    uint32_t root_clus;           // FAT32 のルートの先頭クラスタ
    uint32_t fatsz,
        clusters;    // FAT 1つのセクタ数、クラスタの数（書き込みで使う）
    uint32_t fsinfo; // FAT32 の FSInfo のセクタ（0 = 無い）
    uint8_t nfats;
} vol;

static uint8_t *buf; // CHUNK（app_alloc）
static bool
    buf_owned; // buf を app_alloc で取った（S: の読み出しではフラッシュを指すだけ）
static bool buf_psram; // buf を PSRAM から取った（S: の書き込み）
static uint8_t *fatc;  // FAT の控え（2セクタ）。buf の後ろ
static uint8_t *
    dirsec; // 書き込み: ディレクトリの項目があるセクタの写し（1セクタ）。fatc の後ろ
static uint8_t *infosec; // 書き込み: FAT32 の FSInfo（1セクタ）。dirsec の後ろ
static void *
    namework; // 書き込み・パスで読む: 名前の作業領域（usbfat_write.inc の nw_t。操作の間だけ）
static bool namework_psram; // namework を PSRAM から取った（S: の読み出し）
// 起動時に取っておく名前・一覧の作業領域（SRAM、2026-11-13）。ほかが SRAM を使い切っていてもストレージが動くように（#78、ユーザー指示:
// 「限界までストレージ以外がメモリを確保した状態でストレージが使えること」）。usbfat の操作は 1 度に 1 つなので 1 つでよい
static void *namework_resv;
static void *namework_take(size_t n, const char *name) {
    if ((namework_resv && (n <= USBFAT_NAMEWORK_RESV)))
        return namework_resv;
    return app_alloc(n, 4,
                     name); // 取っておけなかったとき（起動時に SRAM が無い）
}
static bool
    op_read_only; // いまの操作は読むだけ（S: なら受け場を取らずにフラッシュを指す）
static uint32_t fatc_lba = UINT32_MAX; // 控えている FAT の先頭セクタ
static bool busy;
bool usbfat_verbose; // 【切り分け用】true で、読み出しを出すたびに表示する
bool
    usbfat_quiet; // true で、うまくいった操作の経過を出さない（ファイラー。失敗は出す）
uint32_t
    usbfat_chunk_limit; // 1回の読み出しの上限（0 = 32KB）。メモリが要る呼び出し側が抑える
static uint32_t t0;

// ---- 鎖の読み出し ----
// 読んだ中身は on_data に渡す（false を返すと打ち切り）。終わったら on_end
// 読んだ中身は on_data に渡す。戻り値: 0 = 打ち切り、1 = 続ける、CH_PAUSE = 次の読み出しを出さずに止める
// （受け手が詰まったとき。usbfat_stream_resume() で再開する。2026-10-05、ファイラーのストリーム読み出し）
#define CH_PAUSE 2
typedef int (*data_fn)(const uint8_t *p, uint32_t n);
typedef void (*end_fn)(bool ok);
static struct {
    uint32_t cur; // いまのクラスタ（0 = FAT12/16 のルートの固定の領域）
    uint32_t fixed_lba, fixed_left; // 固定の領域の残り
    uint32_t remain;                // 読む残りのバイト数
    uint32_t run_start, run_len, probe, next;
    uint32_t secs;           // いま読んでいるセクタ数（どの読み方でも）
    uint32_t sub;            // 大きいクラスタの中の、読み終えたセクタ数
    void (*after_fat)(void); // FAT を読み終えたら続ける処理
    uint32_t reads, bytes;   // まとめ読みの回数と量（報告用）
    bool pause_req,
        paused;      // 受け手が止めた（次の chain_step で止まる）/ 止まっている
    bool cancel_req; // 受け手が取りやめた（次の chain_step で終わる）
    data_fn on_data;
    end_fn on_end;
} ch;

static bool write_mode; // true = ファイルを書く（usbfat_write.inc）
static void write_begin(void);
static bool parse_path(const char *path);

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

static void namework_free(void) {
    if ((!namework))
        return;
    if (namework_psram)
        app_free_psram(namework);
    else if ((namework != namework_resv))
        app_free(namework);
    namework = NULL;
    namework_psram = false;
}

static void finish(void) {
    if (buf_owned) {
        if (buf_psram)
            app_free_psram(buf);
        else
            app_free(buf);
    }
    buf = ((fatc = ((dirsec = ((infosec = NULL))))));
    buf_owned = false;
    buf_psram = false;
    namework_free();
    fatc_lba = UINT32_MAX;
    busy = false;
}

// ---- 読み書きの手段（2026-10-04）: USB メモリ（TinyUSB の MSC）か、フロッピー（usbufi.c の UFI）----
// 完了の受け口は MSC の形（tuh_msc_complete_cb_t、csw->status で成否）にそろえる。フロッピーのときは
// usbufi の完了（bool）を、この形に作り直して渡す
static bool use_floppy;
static uint8_t msc_sel =
    0xFF; // USB メモリの何台目か（usbmsc_get の番号。0xFF = つながっている最初のもの）
static tuh_msc_complete_cb_t ufi_pending_cb;
static void ufi_io_done(bool ok) {
    static msc_csw_t csw;
    csw.status = ((ok ? 0 : 1));
    tuh_msc_complete_data_t d = {.csw = (&csw)};
    tuh_msc_complete_cb_t cb = ufi_pending_cb;
    ufi_pending_cb = NULL;
    if (cb)
        cb(vol.daddr, (&d));
}
// USB ストレージへのコマンドの見張り（2026-10-09）。中の HDD の電源を切った USB-SATA 変換器はつながったままで、
// コマンドが永遠に終わらず、busy のまま残ってほかのドライブも読めなくなった。usbfat_poll() が時間切れを見て、
// 転送を取り下げ（usbata_bot_reset）、「失敗した」完了を作って元の流れへ返す（どの操作も失敗の道で終わり、呼び出し元に知らせる）
// 【2026-10-09】機器が塞がっていた（tuh_msc_ready が false・READ(10) / WRITE(10) が断られた）ら、失敗にせず預かって
// usbfat_poll() から出し直す。コピーで、同じ HDD を exFAT・NTFS（src/fs/）が読んでいる間に FAT へ書くことがあるため。
// 時間切れ（IO_TIMEOUT_MS）は預かっている間も数える
#define IO_TIMEOUT_MS                                                          \
    60000u // スピニング HDD（JMS578）は詰まって見えても回復することがある（2026-11-11 に 30 s から延長）
#define IO_TIMEOUT_SLOW_MS                                                     \
    60000u // MO など 1 セクタ 2048 バイトの機器（2026-10-17。書いたあとの消去・確かめや、読めないセクタのやり直しで 10 秒を越えた）
static uint32_t io_timeout_ms(void) {
    return (((tuh_msc_get_block_size(vol.daddr, vol.lun) > SEC)
                 ? IO_TIMEOUT_SLOW_MS
                 : IO_TIMEOUT_MS));
}
static struct {
    bool on, write;
    uint32_t lba, n;
    uint8_t *p;
} io_retry;
static volatile bool io_on;
static tuh_msc_complete_cb_t io_cb;
static uint32_t io_ms;
static uint8_t io_daddr;
// 書き込みの確定（SYNCHRONIZE CACHE。2026-11-08）
static bool sync_on;
static uint32_t sync_ms;
static uint8_t sync_daddr;
static usbfat_write_done_fn sync_done_fn;
static bool io_done(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    if ((!io_on))
        return true; // 時間切れで取り下げたあとに届いた
    io_on = false;
    const tuh_msc_complete_cb_t cb = io_cb;
    io_cb = NULL;
    return cb(daddr, d);
}
static bool dev_issue(bool write, uint32_t lba, uint32_t n, uint8_t *p) {
    if ((!tuh_msc_ready(vol.daddr)))
        return false;
    return ((write ? msc512_write(
                         vol.daddr, vol.lun, p, lba, (uint16_t)n, io_done,
                         0) // MO など大きいセクタも 512 単位で（2026-10-17）
                   : msc512_read(vol.daddr, vol.lun, p, lba, (uint16_t)n,
                                 io_done, 0)));
}
// システムのドライブ S:（2026-10-24、src/storage/sysdisk.c）。読み書きはアプリ時間に sysdisk_app_time が進め、終わりをこの形で返す。
// sysdisk.c を組まないホスト試験のために、何もしない弱いものを置く
__attribute__((weak)) bool sysdisk_io(bool write, uint32_t lba, uint32_t n,
                                      uint8_t *p, sysdisk_done_fn done) {
    (void)write;
    (void)lba;
    (void)n;
    (void)p;
    (void)done;
    return false;
}
__attribute__((weak)) bool
sysdisk_map(uint32_t lba, uint32_t n, const uint8_t **p, sysdisk_done_fn done) {
    (void)lba;
    (void)n;
    (void)p;
    (void)done;
    return false;
}
__attribute__((weak)) bool sysdisk_ready(void) {
    return false;
}
__attribute__((weak)) bool sysdisk_protected(const char *path) {
    (void)path;
    return false;
}
// 仮想 FDD イメージ（src/storage/vimg.c、2026-12-06）。ホスト試験では weak
// スタブで素通し
__attribute__((weak)) bool vimg_fat_ready(unsigned slot) {
    (void)slot;
    return false;
}
__attribute__((weak)) bool vimg_fat_io(unsigned slot, bool write, uint32_t lba,
                                       uint32_t n, uint8_t *p,
                                       sysdisk_done_fn done) {
    (void)slot;
    (void)write;
    (void)lba;
    (void)n;
    (void)p;
    (void)done;
    return false;
}
static tuh_msc_complete_cb_t sys_pending_cb;
static void sys_io_done(bool ok) {
    static msc_csw_t csw;
    csw.status = ((ok ? 0 : 1));
    tuh_msc_complete_data_t d = {.csw = (&csw)};
    tuh_msc_complete_cb_t cb = sys_pending_cb;
    sys_pending_cb = NULL;
    if (cb)
        cb(vol.daddr, (&d));
}
static uint32_t io_lba,
    io_n; // 切り分け用: いま出している（出そうとした）読み書き
static bool
    io_write_flag; // 出した転送が書き込みか（ダミーリードのあとの再発行用）
static uint8_t *io_buf;   // 出した転送の受け場（同上）
static bool io_probed;    // この転送でダミーリードを済ませた
#define IO_PROBE_MS 5000u // ダミーリードの見切り（不良セクタを長く待たない）
static bool io_probe_on;
static uint32_t io_probe_ms;
static uint8_t io_probe_buf[SEC];
static struct {
    bool write;
    uint32_t lba, n;
    uint8_t *p;
    tuh_msc_complete_cb_t cb;
} io_probe_req;
static bool dev_io(bool write, uint32_t lba, uint32_t n, uint8_t *p,
                   tuh_msc_complete_cb_t cb) {
    if (use_floppy) {
        ufi_pending_cb = cb;
        return usbufi_block_io(write, lba, n, p, ufi_io_done);
    }
    if ((msc_sel == USBFAT_SYS)) {
        sys_pending_cb = cb;
        return sysdisk_io(write, lba, n, p, sys_io_done);
    }
    if (USBFAT_IS_VIMG(msc_sel)) {
        sys_pending_cb = cb;
        return vimg_fat_io((unsigned)(msc_sel - USBFAT_VIMG_BASE), write, lba,
                           n, p, sys_io_done);
    }
    io_cb = cb;
    io_daddr = vol.daddr;
    io_ms = to_ms_since_boot(get_absolute_time());
    io_on = true;
    io_lba = lba;
    io_n = n;
    io_write_flag = write;
    io_buf = p;
    io_probed = false;
    io_retry.on = false;
    if ((!dev_issue(write, lba, n,
                    p))) { // 塞がっていた: 預かって usbfat_poll で出し直す
        io_retry.on = true;
        io_retry.write = write;
        io_retry.lba = lba;
        io_retry.n = n;
        io_retry.p = p;
    }
    return true;
}

bool
    usbfat_timed_out; // 時間切れで打ち切った（ファイラーが区画を調べ直す印。読んだら下ろす）
static void mount_forget(void);
static void w_poll(void);
// 時間切れの最後の道: 取り下げて、呼び手へ失敗を返す（2026-11-19）
static void usbfat_io_fail(tuh_msc_complete_cb_t cb) {
    io_on = false;
    io_retry.on = false;
    io_probe_on = false;
    mount_forget(); // 立て直したら形も読み直す
    usbfat_timed_out = true;
    msc512_abort(); // 取り下げた転送の「塞がり」を下ろす（やり直せるように）
    static msc_csw_t failed;
    failed.status = 1;
    tuh_msc_complete_data_t d = {.csw = (&failed)};
    if (cb)
        cb(io_daddr, (&d));
}
// 失敗した LBA を 1 セクタだけダミーリードする（2026-11-19）。読めればバスの一時的な状態とみなし、
// 同じ転送を 1 回だけ出し直す。読めなければセクタ不良として、呼び手へ失敗を返す。
static bool io_probe_done(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    if ((!io_probe_on))
        return true;
    io_probe_on = false;
    if ((d->csw->status != 0)) {
        usbfat_io_fail(io_probe_req.cb);
        return true;
    }
    printf("[fatrd] retrying LBA %lu x %lu after a dummy read\n",
           (unsigned long)io_probe_req.lba, (unsigned long)io_probe_req.n);
    io_cb = io_probe_req.cb;
    io_daddr = daddr;
    io_ms = to_ms_since_boot(get_absolute_time());
    io_lba = io_probe_req.lba;
    io_n = io_probe_req.n;
    io_buf = io_probe_req.p;
    io_write_flag = io_probe_req.write;
    io_on = true;
    io_retry.on = false;
    if ((!dev_issue(io_probe_req.write, io_probe_req.lba, io_probe_req.n,
                    io_probe_req.p))) {
        io_retry.on = true;
        io_retry.write = io_probe_req.write;
        io_retry.lba = io_probe_req.lba;
        io_retry.n = io_probe_req.n;
        io_retry.p = io_probe_req.p;
    }
    return true;
}
void usbfat_poll(void) {
    w_poll(); // 流し書きが出し元を待っていれば、やり直す
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((io_probe_on && ((uint32_t)(now - io_probe_ms) >= IO_PROBE_MS))) {
        printf(
            "[fatrd] the dummy read did not answer in %u ms -- the sector is bad\n",
            (unsigned)IO_PROBE_MS);
        usbfat_io_fail(io_probe_req.cb);
        return;
    }
    if (((io_on && io_retry.on) &&
         dev_issue(io_retry.write, io_retry.lba, io_retry.n, io_retry.p)))
        io_retry.on = false;
    if ((sync_on && ((now - sync_ms) >= IO_TIMEOUT_MS))) {
        printf("[fatwr] the write cache did not answer in %u s\n",
               (unsigned)(IO_TIMEOUT_MS / 1000u));
        sync_on = false;
        busy = false;
        usbata_bot_reset(sync_daddr);
        msc512_abort();
        const usbfat_write_done_fn f = sync_done_fn;
        sync_done_fn = NULL;
        if (f)
            f(false, "the write cache did not answer");
    }
    if (((!io_on) || ((now - io_ms) < io_timeout_ms())))
        return;
    io_on = false;
    const tuh_msc_complete_cb_t cb = io_cb;
    io_cb = NULL;
    uint8_t md = 0;
    uint32_t ml = 0, mr = 0;
    msc512_debug((&md), (&ml), (&mr));
    printf(
        "[fatrd] the drive did not answer in %u s -- cancelling (LBA %lu x %lu, issued %u, msc512 %u addr %u LBA %lu left %lu, ready %u)\n",
        (unsigned)(io_timeout_ms() / 1000u), (unsigned long)io_lba,
        (unsigned long)io_n, (io_retry.on ? 0u : 1u), (msc512_busy() ? 1u : 0u),
        (unsigned)md, (unsigned long)ml, (unsigned long)mr,
        (tuh_msc_ready(io_daddr) ? 1u : 0u));
    if ((!io_retry.on))
        usbata_bot_reset(
            io_daddr); // 出していない（ずっと塞がっていた）なら取り下げるものは無い
    io_retry.on = false;
    msc512_abort(); // 取り下げた転送の「塞がり」を下ろす（やり直せるように）
    if (((!io_probed) && (tuh_msc_get_block_size(io_daddr, vol.lun) == SEC))) {
        io_probed = true; // 最初の失敗: ダミーリード -> 1 回だけ再発行
        io_probe_on = true;
        io_probe_ms = now;
        io_probe_req.write = io_write_flag;
        io_probe_req.lba = io_lba;
        io_probe_req.n = io_n;
        io_probe_req.p = io_buf;
        io_probe_req.cb = cb;
        if ((!msc512_read(io_daddr, vol.lun, io_probe_buf, io_lba, 1u,
                          io_probe_done, 0))) {
            io_probe_on = false;
            usbfat_io_fail(cb);
        }
        return;
    }
    usbfat_io_fail(cb); // 2 回目の失敗、または 512B 以外の機器
}

enum { RD_BUF, RD_FAT, RD_DIR, RD_INFO };
static int read_role(const uint8_t *dst) {
    if ((fatc && (dst == fatc)))
        return RD_FAT;
    if ((dirsec && (dst == dirsec)))
        return RD_DIR;
    if ((infosec && (dst == infosec)))
        return RD_INFO;
    return RD_BUF;
}

// S: を読むだけのとき、フラッシュの像をそのまま受け手に渡す（写さない）。完了はアプリ時間なので、
// 指す先を決めてから元の受け口を呼ぶ（2026-10-28）
static const uint8_t *map_ptr;
static int map_role;
static tuh_msc_complete_cb_t map_next;
static bool map_cb(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    if (((d->csw->status == 0) && map_ptr)) {
        switch (map_role) {
        case RD_FAT:
            fatc = (uint8_t *)map_ptr;
            break;
        case RD_DIR:
            dirsec = (uint8_t *)map_ptr;
            break;
        case RD_INFO:
            infosec = (uint8_t *)map_ptr;
            break;
        default:
            buf = (uint8_t *)map_ptr;
            break;
        }
    }
    map_ptr = NULL;
    const tuh_msc_complete_cb_t next = map_next;
    map_next = NULL;
    return ((next ? next(daddr, d) : true));
}

static bool read_secs_role(uint32_t lba, uint32_t n, uint8_t *dst, int role,
                           tuh_msc_complete_cb_t cb) {
    // バッファより大きく読まない（大きいクラスタを丸ごと読んでアリーナを壊したことがある）
    const uint32_t room =
        (((role == RD_FAT)
              ? (2u * SEC)
              : (((role == RD_DIR) || (role == RD_INFO)) ? SEC : CHUNK)));
    if (((!n) || ((n * SEC) > room))) {
        printf("[fatrd] BUG: %lu sectors do not fit in %lu bytes\n",
               (unsigned long)n, (unsigned long)room);
        return false;
    }
    if (usbfat_verbose)
        printf("[fatrd]  READ(10) LBA %lu x %lu%s\n", (unsigned long)lba,
               (unsigned long)n, ((role == RD_FAT) ? " (FAT)" : ""));
    if ((((!use_floppy) && (msc_sel == USBFAT_SYS)) &&
         op_read_only)) { // システムのドライブ: 写さずにフラッシュを指す（フロッピーを S: と間違えない）
        map_ptr = NULL;
        map_role = role;
        map_next = cb;
        sys_pending_cb = map_cb;
        if (sysdisk_map(lba, n, (&map_ptr), sys_io_done))
            return true;
        sys_pending_cb = NULL;
        map_next = NULL;
        printf("[fatrd] could not map LBA %lu x %lu on the system drive\n",
               (unsigned long)lba, (unsigned long)n);
        return false;
    }
    if ((!dev_io(false, lba, n, dst, cb))) {
        printf("[fatrd] could not start a read at LBA %lu\n",
               (unsigned long)lba);
        return false;
    }
    return true;
}
static bool read_secs(uint32_t lba, uint32_t n, uint8_t *dst,
                      tuh_msc_complete_cb_t cb) {
    return read_secs_role(lba, n, dst, read_role(dst), cb);
}

// FAT の項目の場所（セクタと、その中のバイト位置）
static void fat_pos(uint32_t c, uint32_t *sec, uint32_t *off) {
    const uint32_t b =
        (((vol.fat == 32) ? (c * 4u)
                          : ((vol.fat == 16) ? (c * 2u) : (c + (c / 2u)))));
    *sec = ((vol.fat_lba + (b / SEC)));
    *off = ((b % SEC));
}

// 控えに載っていれば次のクラスタを返す（true）。載っていなければ false
static bool fat_next(uint32_t c, uint32_t *nx) {
    uint32_t sec, off;
    fat_pos(c, (&sec), (&off));
    if ((((fatc_lba == UINT32_MAX) || (sec < fatc_lba)) ||
         ((sec + (((off + 1u) >= SEC) ? 1u : 0u)) > (fatc_lba + 1u))))
        return false;
    const uint8_t *p = (((fatc + ((sec - fatc_lba) * SEC)) + off));
    if ((vol.fat == 32))
        *nx = ((rd32(p) & 0x0FFFFFFFu));
    else if ((vol.fat == 16))
        *nx = rd16(p);
    else
        *nx = (((c & 1u) ? (uint32_t)(rd16(p) >> 4)
                         : (uint32_t)(rd16(p) & 0x0FFFu)));
    return true;
}

static bool is_end(uint32_t c) {
    const uint32_t eoc = ((
        (vol.fat == 32) ? 0x0FFFFFF8u : ((vol.fat == 16) ? 0xFFF8u : 0xFF8u)));
    return (((c < 2u) || (c >= eoc))); // 0・1（空き・予約）も終わりとして扱う
}

static void chain_step(void);
static void chain_build(void);

static bool chain_fat_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((cb->csw->status != 0)) {
        printf("[fatrd] reading the FAT failed\n");
        ch.on_end(false);
        return false;
    }
    ch.after_fat();
    return true;
}

// FAT の控えにクラスタ c の項目を読み込んでから after を続ける
static void fat_load(uint32_t c, void (*after)(void)) {
    uint32_t sec, off;
    fat_pos(c, (&sec), (&off));
    fatc_lba = sec;
    ch.after_fat = after;
    if ((!read_secs_role(sec, 2, fatc, RD_FAT, chain_fat_done))) {
        fatc_lba = UINT32_MAX;
        ch.on_end(false);
    }
}

// 【2026-10-04】クラスタがまとめ読みの単位より大きいとき（例: FAT16 の 32KB クラスタと 8KB の単位）は、
// クラスタの中を単位ごとに分けて読む。最初の版はクラスタを丸ごと読み、8KB のバッファに 32KB を書いて
// アリーナのほかの領域を壊した（実機）
static bool big_clusters(void) {
    return ((((uint32_t)vol.spc * SEC) > CHUNK));
}

// 大きいクラスタを読み終えた: 次のクラスタへ
static void chain_next_big(void) {
    uint32_t nx;
    if ((!fat_next(ch.cur, (&nx)))) {
        fat_load(ch.cur, chain_next_big);
        return;
    }
    if (is_end(nx)) {
        ch.on_end(true);
        return;
    }
    ch.cur = nx;
    ch.sub = 0;
    chain_step();
}

static bool chain_data_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((cb->csw->status != 0)) {
        printf("[fatrd] reading data failed\n");
        ch.on_end(false);
        return false;
    }
    const uint32_t got = ((ch.secs * SEC));
    const uint32_t n = (((got < ch.remain) ? got : ch.remain));
    ch.reads++;
    ch.bytes += got;
    ch.remain -= n;
    const int more = ch.on_data(buf, n);
    if (((!more) || (!ch.remain))) {
        ch.on_end(true);
        return true;
    }
    if ((more == CH_PAUSE))
        ch.pause_req = true; // 次の位置まで進めてから、chain_step で止まる
    if ((!ch.cur)) {         // 固定の領域
        ch.fixed_lba += ch.secs;
        ch.fixed_left -= ch.secs;
        if ((!ch.fixed_left)) {
            ch.on_end(true);
            return true;
        }
    } else if (big_clusters()) { // 大きいクラスタの中を分けて読んでいる
        ch.sub += ch.secs;
        if ((ch.sub >= vol.spc)) {
            chain_next_big();
            return true;
        }
    } else {
        if (is_end(ch.next)) {
            ch.on_end(true);
            return true;
        }
        ch.cur = ch.next;
    }
    chain_step();
    return true;
}

// いまのクラスタから、連続しているものを CHUNK まで束ねる。FAT が控えに無ければ読んでから続ける
static void chain_build(void) {
    const uint32_t clus_bytes = ((vol.spc * SEC));
    for (;;) {
        uint32_t nx;
        if ((!fat_next(ch.probe, (&nx)))) {
            fat_load(ch.probe, chain_build);
            return;
        }
        if ((((nx == (ch.probe + 1u)) &&
              (((ch.run_len + 1u) * clus_bytes) <= CHUNK)) &&
             (ch.remain > (ch.run_len * clus_bytes)))) {
            ch.run_len++;
            ch.probe = nx;
            continue;
        }
        ch.next = nx;
        break;
    }
    ch.secs = ((ch.run_len * vol.spc));
    if ((!read_secs((vol.data_lba + ((ch.run_start - 2u) * vol.spc)), ch.secs,
                    buf, chain_data_done)))
        ch.on_end(false);
}

static void chain_step(void) {
    if (ch.cancel_req) {
        ch.cancel_req = false;
        ch.pause_req = false;
        ch.on_end(false);
        return;
    } // 受け手が取りやめた
    if (ch.pause_req) {
        ch.pause_req = false;
        ch.paused = true;
        return;
    }                // 受け手が詰まっている
    if ((!ch.cur)) { // FAT12/16 のルート（固定の領域）
        ch.secs =
            (((ch.fixed_left < (CHUNK / SEC)) ? ch.fixed_left : (CHUNK / SEC)));
        if ((!read_secs(ch.fixed_lba, ch.secs, buf, chain_data_done)))
            ch.on_end(false);
        return;
    }
    if (big_clusters()) { // クラスタの中を単位ごとに
        const uint32_t left = ((vol.spc - ch.sub));
        ch.secs = (((left < (CHUNK / SEC)) ? left : (CHUNK / SEC)));
        if ((!read_secs(((vol.data_lba + ((ch.cur - 2u) * vol.spc)) + ch.sub),
                        ch.secs, buf, chain_data_done)))
            ch.on_end(false);
        return;
    }
    ch.run_start = ((ch.probe = ch.cur));
    ch.run_len = 1;
    chain_build();
}

static void chain_start(uint32_t clus, uint32_t bytes, data_fn on_data,
                        end_fn on_end) {
    memset((&ch), 0, sizeof ch);
    ch.cur = clus;
    ch.remain = bytes;
    ch.on_data = on_data;
    ch.on_end = on_end;
    if ((!clus)) {
        ch.fixed_lba = vol.root_lba;
        ch.fixed_left = vol.root_secs;
    }
    chain_step();
}

// ---- ファイルを読む ----
static uint32_t crc, file_size, file_read;
static char file_name[64]; // パスで読むときは長い名前（UTF-8）が入る

USBFAT_COLD static uint32_t crc32_update(uint32_t c, const uint8_t *p,
                                         uint32_t n) {
    c = (~c);
    while ((n--)) {
        c ^= (*(p++));
        for (unsigned k = 0; (k < 8); (k++))
            c = (((c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)))));
    }
    return (~c);
}

USBFAT_COLD static int file_data(const uint8_t *p, uint32_t n) {
    crc = crc32_update(crc, p, n);
    file_read += n;
    return true;
}

USBFAT_COLD static void file_end(bool ok) {
    const uint32_t us = ((time_us_32() - t0));
    printf(
        "[fatrd] %s: %s %lu KB in %lu ms = %lu KB/s, %lu reads (%lu KB each on average), CRC32 %08lx\n",
        file_name, (ok ? "read" : "FAILED after"),
        (unsigned long)(file_read / 1024u), (unsigned long)(us / 1000u),
        (unsigned long)(us ? (((uint64_t)file_read * 1000u) / us) : 0u),
        (unsigned long)ch.reads,
        (unsigned long)(ch.reads ? ((ch.bytes / ch.reads) / 1024u) : 0u),
        (unsigned long)crc);
    finish();
}

// ---- 長い名前（LFN）を組み立てる（一覧と usbfat_write.inc で使う、2026-10-05）----
// 長い名前の断片（属性 0x0F）は、短い名前の項目の直前に、最後の断片から順に並ぶ。先頭バイトの下位5ビットが順番
// （1 始まり）、0x40 が最後の断片の印、13 バイト目が短い名前のチェックサム。番号が続き、チェックサムが合い、
// 短い名前の項目の直前で 1 まで揃ったものだけを使う（壊れた並び・持ち主の無い断片は無視）
#define LFN_MAX 20 // 長い名前の断片の数の上限（255 文字 / 13）
static const uint8_t lfn_pos[13] = {
    1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30}; // 13 文字の置き場所
static uint16_t *lfn_u; // 組み立てる場所（LFN_MAX * 13 文字。作業領域の中）
static uint8_t lfn_cnt, lfn_expect, lfn_ck;
static bool lfn_valid;
static uint8_t lfn_sum(const uint8_t *e) { // 短い名前の 11 バイトのチェックサム
    uint8_t s = 0;
    for (unsigned i = 0; (i < 11); (i++))
        s = (uint8_t)((((s & 1u) << 7) + (s >> 1)) + e[i]);
    return s;
}
static void lfn_reset(void) {
    lfn_valid = false;
}
static bool lfn_take(const uint8_t *e) { // 断片を1つ。並びに入れば true
    const uint8_t seq = ((e[0] & 0x1Fu));
    if ((e[0] & 0x40u)) { // 最後の断片（並びの先頭）
        lfn_valid = (((seq >= 1u) && (seq <= LFN_MAX)));
        lfn_cnt = seq;
        lfn_ck = e[13];
    } else if ((((!lfn_valid) || ((seq + 1u) != lfn_expect)) ||
                (e[13] != lfn_ck))) {
        lfn_valid = false;
    }
    if ((!lfn_valid))
        return false;
    lfn_expect = seq;
    for (unsigned k = 0; (k < 13); (k++))
        lfn_u[(((seq - 1u) * 13u) + k)] = rd16((e + lfn_pos[k]));
    return true;
}
static int
lfn_done(const uint8_t
             *e) { // 短い名前の項目 e の長い名前の長さ（揃っていなければ -1）
    if ((((!lfn_valid) || (lfn_expect != 1u)) || (lfn_sum(e) != lfn_ck)))
        return -1;
    const unsigned n = ((lfn_cnt * 13u));
    unsigned i = 0;
    while (((i < n) && (lfn_u[i] != 0x0000u)))
        i++;
    return (int)i;
}
// UTF-16 -> UTF-8（max バイトに入りきらなければ文字の境目で切る）
static void u16_to_utf8(const uint16_t *u, unsigned n, char *out,
                        unsigned max) {
    unsigned k = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        uint32_t c = u[i];
        if ((((((c >= 0xD800u) && (c < 0xDC00u)) && ((i + 1u) < n)) &&
              (u[(i + 1u)] >= 0xDC00u)) &&
             (u[(i + 1u)] < 0xE000u)))
            c = (((0x10000u + ((c - 0xD800u) << 10)) + (u[(++i)] - 0xDC00u)));
        else if (((c >= 0xD800u) && (c < 0xE000u)))
            c = '?'; // 組になっていないサロゲート
        const unsigned len =
            (((c < 0x80u) ? 1u
                          : ((c < 0x800u) ? 2u : ((c < 0x10000u) ? 3u : 4u))));
        if (((k + len) >= max))
            break;
        if ((len == 1u)) {
            out[(k++)] = (char)c;
            continue;
        }
        const uint8_t lead =
            (((len == 2u) ? 0xC0u : ((len == 3u) ? 0xE0u : 0xF0u)));
        out[(k++)] = (char)(lead | (c >> (6u * (len - 1u))));
        for (unsigned j = (len - 1u); (j > 0); (j--))
            out[(k++)] = (char)(0x80u | ((c >> (6u * (j - 1u))) & 0x3Fu));
    }
    out[k] = 0;
}
// 項目の名前: 長い名前があればそれ（UTF-8）、無ければ 8.3（ASCII 以外は '?'）
USBFAT_COLD static void ent_name(const uint8_t *e, int lfn_len, char *out,
                                 unsigned max) {
    if ((lfn_len >= 0)) {
        u16_to_utf8(lfn_u, (unsigned)lfn_len, out, max);
        return;
    }
    unsigned k = 0;
    for (unsigned i = 0; ((i < 11) && ((k + 1u) < max)); (i++)) {
        if (((i == 8) && (e[8] != ' ')))
            out[(k++)] = '.';
        if (((e[i] != ' ') && ((k + 1u) < max)))
            out[(k++)] =
                ((((e[i] >= 0x20) && (e[i] < 0x7F)) ? (char)e[i] : '?'));
    }
    out[k] = 0;
}

// ---- 拡張子で選んで丸ごと読み込む（2026-10-04、PNG の表示から使う）----
// 一覧で覚える名前は長い名前（2026-10-05）。名前と一覧は作業領域（list_work_t、約 3.9KB）に置き、操作の間だけ app_alloc
// から取る（.bss を減らす。usbfat_write.inc の名前の作業領域と同じ namework を使う）
#define MATCH_MAX 32
#define SUBDIR_MAX 16
#define SHOW_MAX 64 // 覚える名前の長さ（UTF-8 のバイト数、終わりの 0 を含む）
typedef struct {
    uint32_t clus, size;
    uint8_t dir;
    char name[SHOW_MAX];
} match_t; // dir: 0 = ルート、k = subs[k - 1]
typedef struct {
    uint32_t clus;
    char name[SHOW_MAX];
} subdir_t;
typedef struct {
    uint16_t lfn[LFN_MAX * 13];
    match_t matches[MATCH_MAX];
    subdir_t subs[SUBDIR_MAX];
} list_work_t;
#define lw ((list_work_t *)namework)
static unsigned match_n; // 見つかった数（MATCH_MAX まで覚える）
static bool
    load_mode; // true = 拡張子で選んで読み込む / false = いちばん大きいファイルを読む
static char want_ext[4];
static unsigned want_n;
static uint8_t *(*load_alloc)(uint32_t size);
static usbfat_load_done_fn load_done;
static uint8_t *load_dst;
static uint32_t load_off;

// ---- ルートディレクトリからいちばん大きいファイルを選ぶ ----
static uint32_t best_clus, best_size;
static uint32_t dir_files, dir_dirs; // ルートの項目の数（報告用）
// ルートにファイルが無いとき（16GB の USB メモリはフォルダだけだった）は、1段下のフォルダも探す
static unsigned sub_n, sub_i;
static uint8_t cur_sub,
    best_sub; // いま読んでいる・いちばん大きいファイルがあったフォルダ（0 = ルート、k = subs[k - 1]）
static uint32_t root_files;
static bool in_root;
static void dir_end(bool ok);
static void load_start(void);
static const char *sub_show(uint8_t k) {
    return ((k ? lw->subs[(k - 1u)].name : ""));
}

static uint32_t ent_first(const uint8_t *e) {
    return ((rd16((e + 26)) |
             ((vol.fat == 32) ? ((uint32_t)rd16((e + 20)) << 16) : 0u)));
}
USBFAT_COLD static void dir_one(const uint8_t *e,
                                int lfn_len) { // 短い名前の項目を1つ
    const uint8_t attr = e[11];
    if ((attr & 0x10)) { // ディレクトリ
        if ((e[0] == '.'))
            return; // . と ..
        dir_dirs++;
        if ((in_root && (sub_n < SUBDIR_MAX))) {
            subdir_t *sd = (&lw->subs[(sub_n++)]);
            sd->clus = ent_first(e);
            ent_name(e, lfn_len, sd->name, SHOW_MAX);
        }
        return;
    }
    dir_files++;
    const uint32_t size = rd32((e + 28));
    if (load_mode) { // 拡張子が合うもの（短い名前の拡張子。長い名前の最後のピリオドの後ろと同じ）
        if (((memcmp((e + 8), want_ext, 3) || (!size)) ||
             (match_n >= MATCH_MAX)))
            return;
        match_t *m = (&lw->matches[(match_n++)]);
        m->clus = ent_first(e);
        m->size = size;
        m->dir = cur_sub;
        ent_name(e, lfn_len, m->name, SHOW_MAX);
        return;
    }
    if ((size <= best_size))
        return;
    best_size = size;
    best_sub = cur_sub;
    best_clus = ent_first(e);
    ent_name(e, lfn_len, file_name, sizeof file_name);
}
USBFAT_COLD static int dir_data(const uint8_t *p, uint32_t n) {
    for (uint32_t o = 0; ((o + 32u) <= n); (o += 32u)) {
        const uint8_t *e = ((p + o));
        if ((e[0] == 0x00))
            return false; // ここから先は未使用
        if ((e[0] == 0xE5)) {
            lfn_reset();
            continue;
        } // 消された項目
        if (((e[11] & 0x0F) == 0x0F)) {
            lfn_take(e);
            continue;
        } // 長い名前の断片
        const int ll = lfn_done(e);
        lfn_reset();
        if ((!(e[11] & 0x08)))
            dir_one(e, ll); // 0x08 はボリュームラベル
    }
    return true;
}

USBFAT_COLD static int load_data(const uint8_t *p, uint32_t n) {
    render_qmi_copy(
        (load_dst + load_off), p,
        n); // PSRAM へ写すなら、FB の取得の間は眠って待つ（2026-10-31）
    load_off += n;
    return true;
}

USBFAT_COLD static void load_end(bool ok) {
    const uint32_t us = ((time_us_32() - t0));
    printf("[fatrd] %s: %s %lu KB in %lu ms\n", file_name,
           (ok ? "loaded" : "FAILED after"), (unsigned long)(load_off / 1024u),
           (unsigned long)(us / 1000u));
    usbfat_load_done_fn done = load_done;
    uint8_t *dst = load_dst;
    const uint32_t size = load_off;
    finish();
    done((ok && (size == file_size)), dst, size, file_name);
}

USBFAT_COLD static void load_start(void) {
    if ((!match_n)) {
        printf(
            "[fatrd] no .%s file (in the root and the directories one level down)\n",
            want_ext);
        finish();
        load_done(false, NULL, 0, "");
        return;
    }
    const match_t *m = (&lw->matches[(want_n % match_n)]);
    file_size = m->size;
    snprintf(file_name, sizeof file_name, "%s", m->name);
    printf("[fatrd] %u .%s file(s); loading #%u: %s%s%s (%lu bytes)\n", match_n,
           want_ext, (want_n % match_n), sub_show(m->dir), (m->dir ? "/" : ""),
           m->name, (unsigned long)m->size);
    load_dst = load_alloc((m->size ? m->size : 1u));
    if ((!load_dst)) {
        printf("[fatrd] no room for %lu bytes\n", (unsigned long)m->size);
        finish();
        load_done(false, NULL, 0, "");
        return;
    }
    load_off = 0;
    fatc_lba = UINT32_MAX;
    t0 = time_us_32();
    if (((!m->size) || is_end(m->clus))) {
        load_end(true);
        return;
    } // 空のファイル
    chain_start(m->clus, m->size, load_data, load_end);
}

USBFAT_COLD static void dir_end(bool ok) {
    if ((!ok)) {
        finish();
        return;
    }
    if (in_root)
        printf(
            "[fatrd] root directory: %lu files, %lu directories (%lu KB read)\n",
            (unsigned long)dir_files, (unsigned long)dir_dirs,
            (unsigned long)(ch.bytes / 1024u));
    if (in_root)
        root_files = dir_files;
    // ルートにファイルが無ければ（拡張子で選ぶときはいつも）、1段下のフォルダを全部見る
    if (((load_mode || (!root_files)) && (sub_i < sub_n))) {
        in_root = false;
        cur_sub = (uint8_t)(sub_i + 1u);
        const uint32_t c = lw->subs[(sub_i++)].clus;
        if (is_end(c)) {
            dir_end(true);
            return;
        }
        chain_start(c, UINT32_MAX, dir_data, dir_end);
        return;
    }
    if (load_mode) {
        load_start();
        return;
    }
    if (((!best_size) || is_end(best_clus))) {
        printf("[fatrd] no file to read in the root directory\n");
        finish();
        return;
    }
    file_size = best_size;
    const uint32_t want = (((file_size < FILE_LIMIT) ? file_size : FILE_LIMIT));
    if (best_sub)
        printf("[fatrd] found in the directory %s\n",
               sub_show(best_sub)); // 1段下のフォルダの中だった
    printf("[fatrd] reading %s (%lu bytes%s) from cluster %lu\n", file_name,
           (unsigned long)file_size,
           ((file_size > FILE_LIMIT) ? ", the first 4 MB only" : ""),
           (unsigned long)best_clus);
    crc = 0;
    file_read = 0;
    fatc_lba = UINT32_MAX;
    t0 = time_us_32();
    chain_start(best_clus, want, file_data, file_end);
}

// ---- ボリュームの形 ----
static uint32_t part_lba;
// 読む区画の先頭（2026-10-09、USB-HDD の区画の切り替え）。UINT32_MAX = 区画の表から最初のものを選ぶ（従来どおり）
static uint32_t part_override = UINT32_MAX;
// 【2026-11-08】いちど読んだボリュームの形を覚える。コピーは 1 ファイルごとに usbfat の口を開き直すので、
// そのたびに MBR（LBA 0）とブートセクタを読みに行くのは無駄で、HDD の負荷も増える。
// 同じ機器・同じ区画なら、MBR とブートセクタを読み直さない
static bool mount_ok;
static uint8_t mount_daddr, mount_lun;
static uint32_t mount_part;
static void mount_forget(void) {
    mount_ok = false;
}
void usbfat_forget_mount(void) {
    mount_forget();
}

// ボリュームを開く途中（セクタ 0・GPT・ブートセクタ）で失敗したときの出口（2026-10-11）。作業領域を返すだけでなく、
// 頼み手（一覧・書き込み・パスで読む・拡張子で読む）へ失敗を知らせる。以前は finish() だけで、ファイラーが「読み込み中」のまま
// 一覧の置き場を抱え、テスト用アプリのローレゾ面が取れなくなった（LS-120 をハブの先につないで読み出しが失敗したとき）
static void w_end_all(bool ok, const char *why);
static void mount_fail(void) {
    mount_forget();
    if (write_mode) {
        w_end_all(false, "could not read the volume");
        return;
    }
    const bool loading = load_mode;
    finish();
    if ((loading && load_done))
        load_done(false, NULL, 0, "");
}

static bool looks_like_vbr(const uint8_t *b) {
    const uint16_t bps =
        rd16((b + 11)); // 1 セクタ 512〜2048 バイト（MO は 2048、2026-10-17）
    return (((((((b[0] == 0xEB) && (b[2] == 0x90)) || (b[0] == 0xE9)) &&
               (((bps == 512u) || (bps == 1024u)) || (bps == 2048u))) &&
              b[13]) &&
             ((b[16] == 1) || (b[16] == 2))));
}

static void volume_ready(void) { // 形が決まったあとの、操作ごとの用意
    best_clus = ((best_size = 0));
    match_n = 0;
    dir_files = ((dir_dirs = 0));
    file_name[0] = 0;
    sub_n = ((sub_i = 0));
    in_root = true;
    cur_sub = ((best_sub = 0));
    lfn_reset();
    if (write_mode) {
        write_begin();
        return;
    }
    chain_start(vol.root_clus, UINT32_MAX, dir_data, dir_end);
}

static bool vbr_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if (((cb->csw->status == 0) && (!memcmp((buf + 3), "EXFAT   ", 8)))) {
        printf("[fatrd] LBA %lu is exFAT -- not supported (FAT12/16/32 only)\n",
               (unsigned long)part_lba);
        mount_fail();
        return false;
    }
    if (((cb->csw->status != 0) || (!looks_like_vbr(buf)))) {
        printf("[fatrd] no FAT boot sector at LBA %lu\n",
               (unsigned long)part_lba);
        mount_fail();
        return false;
    }
    const uint8_t *b = buf;
    // BPB の値は BPB のセクタ（bps）の単位。ここで 512 単位へ直す（f 倍）。読み書きは msc512 が機器のセクタへ直す（2026-10-17、MO）
    const uint32_t f = ((rd16((b + 11)) / SEC));
    const uint32_t rsvd = ((rd16((b + 14)) * f)), nfats = b[16],
                   root_ent = rd16((b + 17));
    const uint32_t fatsz =
        (((rd16((b + 22)) ? rd16((b + 22)) : rd32((b + 36))) * f));
    const uint32_t total =
        (((rd16((b + 19)) ? rd16((b + 19)) : rd32((b + 32))) * f));
    vol.spc = (uint16_t)(b[13] * f);
    vol.fat_lba = ((part_lba + rsvd));
    vol.root_lba = ((vol.fat_lba + (nfats * fatsz)));
    vol.root_secs = ((((((root_ent * 32u) + (f * SEC)) - 1u) / (f * SEC)) *
                      f)); // ルートの領域は BPB のセクタの単位で切り上げ
    vol.data_lba = ((vol.root_lba + vol.root_secs));
    const uint32_t clusters =
        (((total - ((rsvd + (nfats * fatsz)) + vol.root_secs)) / vol.spc));
    vol.fat = (((clusters < 4085u) ? 12 : ((clusters < 65525u) ? 16 : 32)));
    vol.fatsz = fatsz;
    vol.clusters = clusters;
    vol.nfats = (uint8_t)nfats;
    vol.fsinfo =
        (((((vol.fat == 32) && rd16((b + 48))) && (rd16((b + 48)) != 0xFFFFu))
              ? (part_lba + (rd16((b + 48)) * f))
              : 0u));
    vol.root_clus = (((vol.fat == 32) ? rd32((b + 44)) : 0));
    if ((!usbfat_quiet))
        printf(
            "[fatrd] FAT%u, %u-byte clusters, FAT at LBA %lu, data at LBA %lu\n",
            vol.fat, (vol.spc * 512u), (unsigned long)vol.fat_lba,
            (unsigned long)vol.data_lba);
    mount_ok = true;
    mount_daddr = vol.daddr;
    mount_lun = vol.lun;
    mount_part = part_lba;
    volume_ready();
    return true;
}

// ---- GPT（2026-10-04）: セクタ0 が保護用 MBR（種別 0xEE）なら、LBA 1 の GPT ヘッダからパーティション表を読み、
// 最初の使用中の項目（種別の GUID が 0 でない）の開始 LBA へ進む。16GB の USB メモリが GPT だった
static uint32_t gpt_esize; // パーティション表の1項目の大きさ
static bool gpt_entries_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((cb->csw->status != 0)) {
        printf("[fatrd] reading the GPT partition entries failed\n");
        mount_fail();
        return false;
    }
    const uint32_t esize = gpt_esize;
    for (uint32_t o = 0; ((o + esize) <= SEC); (o += esize)) {
        const uint8_t *e = ((buf + o));
        bool used = false;
        for (unsigned i = 0; (i < 16); (i++))
            if (e[i]) {
                used = true;
                break;
            }
        if ((!used))
            continue;
        part_lba = rd32((e + 32));
        if (rd32((e + 36))) {
            printf("[fatrd] the partition starts beyond 2 TB\n");
            mount_fail();
            return false;
        }
        printf("[fatrd] GPT partition at LBA %lu\n", (unsigned long)part_lba);
        if ((!read_secs(part_lba, 1, buf, vbr_done)))
            mount_fail();
        return true;
    }
    printf("[fatrd] no partition in the first GPT sector\n");
    mount_fail();
    return false;
}

static bool gpt_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if (((cb->csw->status != 0) || memcmp(buf, "EFI PART", 8))) {
        printf("[fatrd] no GPT header at LBA 1\n");
        mount_fail();
        return false;
    }
    const uint32_t ent_lba = rd32((buf + 72)), esize = rd32((buf + 84));
    if ((((rd32((buf + 76)) || (esize < 128u)) || (esize > SEC)) ||
         (esize & (esize - 1u)))) {
        printf(
            "[fatrd] unexpected GPT header (entries at %lu, %lu bytes each)\n",
            (unsigned long)ent_lba, (unsigned long)esize);
        mount_fail();
        return false;
    }
    gpt_esize = esize;
    if ((!read_secs(ent_lba, 1, buf, gpt_entries_done)))
        mount_fail();
    return true;
}

static bool mbr_done(uint8_t daddr, tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((cb->csw->status != 0)) {
        printf("[fatrd] reading sector 0 failed\n");
        mount_fail();
        return false;
    }
    part_lba = 0;
    if ((part_override !=
         UINT32_MAX)) { // 区画を指定された: 表は見ずにその先頭のブートセクタへ
        part_lba = part_override;
        if ((!part_lba))
            return vbr_done(
                daddr,
                cb); // 区画の表の無いボリューム（いま読んだセクタ0 がブートセクタ）
        if ((!read_secs(part_lba, 1, buf, vbr_done)))
            mount_fail();
        return true;
    }
    if ((!looks_like_vbr(buf))) { // MBR: 最初のパーティション
        for (unsigned k = 0; (k < 4); (k++)) {
            const uint8_t *e = (((buf + 446) + (k * 16)));
            if ((e[4] == 0xEE)) { // GPT の保護用 MBR
                if ((!read_secs(1, 1, buf, gpt_done)))
                    mount_fail();
                return true;
            }
            if (e[4]) {
                part_lba = rd32((e + 8));
                break;
            }
        }
        if ((!part_lba)) {
            printf("[fatrd] no partition\n");
            mount_fail();
            return false;
        }
        if ((!read_secs(part_lba, 1, buf, vbr_done)))
            mount_fail();
        return true;
    }
    return vbr_done(daddr, cb); // MBR の無いボリューム（セクタ0がブートセクタ）
}

static bool start(void);
#include "input/usbfat_write.inc"

USBFAT_COLD static bool start(void) {
    if (busy) {
        printf("[fatrd] already running\n");
        return false;
    }
    uint8_t daddr = 0, lun = 0;
    if (use_floppy) {
        if ((!usbufi_block_ready((&daddr)))) {
            printf("[fatrd] no floppy disk ready (512 B/sector, idle)\n");
            return false;
        }
    } else if ((msc_sel == USBFAT_SYS)) { // システムのドライブ S:（2026-10-24）
        if ((!sysdisk_ready())) {
            printf("[fatrd] the system drive S: is not ready\n");
            return false;
        }
    } else if (USBFAT_IS_VIMG(msc_sel)) { // 仮想 FDD イメージ（2026-12-06）
        if ((!vimg_fat_ready((unsigned)(msc_sel - USBFAT_VIMG_BASE)))) {
            printf("[fatrd] the virtual FDD is not ready\n");
            return false;
        }
    } else {
        const usbmsc_t *d = NULL;
        if ((msc_sel < USBMSC_MAX)) {
            d = usbmsc_get(msc_sel);
            if ((d && (!d->connected)))
                d = NULL;
        } else
            for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
                d = usbmsc_get(i);
                if ((d && d->connected))
                    break;
                d = NULL;
            }
        if ((!d)) {
            printf("[fatrd] no USB memory\n");
            return false;
        }
        if ((!usbmsc_secs512(d))) {
            printf("[fatrd] only 512, 1024 or 2048 B/block drives\n");
            return false;
        }
        daddr = d->daddr;
        lun = d->lun;
    }
    const bool sys = (((!use_floppy) && (msc_sel == USBFAT_SYS)));
    if ((sys &&
         op_read_only)) { // S: を読むだけ: 受け場を取らない（フラッシュを指す。2026-10-28）
        chunk =
            ((((usbfat_chunk_limit >= 1024u) && (usbfat_chunk_limit < 32768u))
                  ? usbfat_chunk_limit
                  : 32768u));
        buf = ((fatc = ((dirsec = ((infosec = NULL))))));
        buf_owned = false;
        buf_psram = false;
        if ((!usbfat_quiet))
            printf("[fatrd] reading S: without a buffer\n");
    } else {
        // S: の書き込みはアプリ時間だけなので、受け場は PSRAM を先に使う（2026-10-29）。
        // SRAM を先に取ると、ZMODEM の受け場（約 15KB）と重なったときに 32KB が SRAM を占め、
        // sysdisk の 4KB の書き溜め（フラッシュを消している間 QMI から読めないので SRAM 必須）が確保できない。
        // その結果、S: への ZMODEM 受信が「I/O error」で終わっていた（docs/notes/storage.md の 2026-10-29 の節）。
        const bool sys_write = ((sys && (!op_read_only)));
        chunk =
            ((((usbfat_chunk_limit >= 1024u) && (usbfat_chunk_limit < 32768u))
                  ? usbfat_chunk_limit
                  : 32768u));
        // 【2026-11-05】フル構成（ハブ2 + LAN + メモリ2 + HDD + マウス）では SRAM の最大空きが
        // 32KB を切ることがある。そのまま SRAM を試すと 34KB の確保失敗ログが出て、
        // 16KB に落ちるまで SRAM を圧迫する。最初から PSRAM に取る（5.7MB 空き）。
        if (((!sys_write) && (app_sram_largest() < (chunk + (4u * SEC))))) {
            buf = app_alloc_psram((chunk + (4u * SEC)), 32, "fat file read");
            buf_psram = ((buf != NULL));
            if (buf)
                buf_owned = true;
        }
        // 【2026-10-31】4KB で取れなければ 2KB・1KB まで下げる（SGX のモード 3 で FAT の受け場に 4KB 足らずしか残らず、読み出しが全部失敗した。stress.sgx）
        for (; ((!buf) && (chunk >= 1024u)); (chunk /= 2u)) {
            if (sys_write) {
                buf =
                    app_alloc_psram((chunk + (4u * SEC)), 32, "fat file read");
                buf_psram = ((buf != NULL));
                if ((!buf)) {
                    buf = app_alloc((chunk + (4u * SEC)), 32, "fat file read");
                    buf_psram = false;
                }
            } else {
                buf = app_alloc((chunk + (4u * SEC)), 32, "fat file read");
                buf_psram = false;
                if (((!buf) &&
                     sys)) { // S: の書き込みはアプリ時間だけ: PSRAM でもよい
                    buf = app_alloc_psram((chunk + (4u * SEC)), 32,
                                          "fat file read");
                    buf_psram = ((buf != NULL));
                }
            }
            if (buf) {
                buf_owned = true;
                break;
            }
        }
        if ((!buf)) {
            printf("[fatrd] no room for the buffer\n");
            return false;
        }
        dirsec = (((buf + CHUNK) + (2u * SEC)));
        infosec = ((dirsec + SEC));
        if ((!usbfat_quiet))
            printf("[fatrd] reading in %lu KB chunks\n",
                   (unsigned long)(chunk / 1024u));
    }
    fatc = ((buf ? (buf + CHUNK) : NULL));
    fatc_lba = UINT32_MAX;
    vol.daddr = daddr;
    vol.lun = lun;
    busy = true;
    if ((((((((!use_floppy) && (msc_sel != USBFAT_SYS)) &&
             (!USBFAT_IS_VIMG(msc_sel))) &&
            mount_ok) &&
           (mount_daddr == daddr)) &&
          (mount_lun == lun)) &&
         ((part_override == UINT32_MAX) || (part_override == mount_part)))) {
        volume_ready(); // 同じ区画: MBR・ブートセクタを読み直さない（2026-11-08）
        return true;
    }
    if ((!read_secs(0, 1, buf, mbr_done))) {
        finish();
        return false;
    }
    return true;
}

// 機器の LBA から n セクタをそのまま読む（2026-10-24、置き場の一覧 usbfat_extents と組で。ボリュームを開き直さない）。
// 機器は usbfat_use_* で選んでおく。dst は SRAM（受け場）
static usbfat_write_done_fn raw_done;
static bool raw_cb(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    (void)daddr;
    const bool ok = ((d->csw->status == 0));
    busy = false;
    const usbfat_write_done_fn f = raw_done;
    raw_done = NULL;
    if (f)
        f(ok, (ok ? NULL : "read error"));
    return true;
}
bool usbfat_raw_read(uint32_t lba, uint32_t n, uint8_t *dst,
                     usbfat_write_done_fn done) {
    if ((busy || (!n)))
        return false;
    uint8_t daddr = 0, lun = 0;
    if (use_floppy) {
        if ((!usbufi_block_ready((&daddr))))
            return false;
    } else if ((msc_sel == USBFAT_SYS)) {
        if ((!sysdisk_ready()))
            return false;
    } else if (USBFAT_IS_VIMG(msc_sel)) {
        if ((!vimg_fat_ready((unsigned)(msc_sel - USBFAT_VIMG_BASE))))
            return false;
    } else {
        const usbmsc_t *d = NULL;
        if ((msc_sel < USBMSC_MAX)) {
            d = usbmsc_get(msc_sel);
            if ((d && (!d->connected)))
                d = NULL;
        } else
            for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
                d = usbmsc_get(i);
                if ((d && d->connected))
                    break;
                d = NULL;
            }
        if (((!d) || (!usbmsc_secs512(d))))
            return false;
        daddr = d->daddr;
        lun = d->lun;
    }
    vol.daddr = daddr;
    vol.lun = lun;
    busy = true;
    raw_done = done;
    if ((!dev_io(false, lba, n, dst, raw_cb))) {
        busy = false;
        raw_done = NULL;
        return false;
    }
    return true;
}

// 機器の LBA へ n セクタをそのまま書く（2026-11-06、SGX のブロックストア。usbfat_raw_read と組）。
// ファイルの置き場の一覧（usbfat_extents / fs_extents）の中だけを書くこと。FAT・ディレクトリは触らない。src は SRAM（受け場）
static bool raw_wcb(uint8_t daddr, tuh_msc_complete_data_t const *d) {
    (void)daddr;
    const bool ok = ((d->csw->status == 0));
    busy = false;
    const usbfat_write_done_fn f = raw_done;
    raw_done = NULL;
    if (f)
        f(ok, (ok ? NULL : "write error"));
    return true;
}
bool usbfat_raw_write(uint32_t lba, uint32_t n, const uint8_t *src,
                      usbfat_write_done_fn done) {
    if ((busy || (!n)))
        return false;
    uint8_t daddr = 0, lun = 0;
    if (use_floppy) {
        if ((!usbufi_block_ready((&daddr))))
            return false;
    } else if ((msc_sel == USBFAT_SYS))
        return false; // S: はその場で書き換えない（消去の単位と合わない）
    else if (USBFAT_IS_VIMG(msc_sel)) {
        if ((!vimg_fat_ready((unsigned)(msc_sel - USBFAT_VIMG_BASE))))
            return false;
    } else {
        const usbmsc_t *d = NULL;
        if ((msc_sel < USBMSC_MAX)) {
            d = usbmsc_get(msc_sel);
            if ((d && (!d->connected)))
                d = NULL;
        }
        if (((!d) || (!usbmsc_secs512(d))))
            return false; // 書くのは選んだ機器だけ（「つながっている最初の機器」へは書かない）
        daddr = d->daddr;
        lun = d->lun;
    }
    vol.daddr = daddr;
    vol.lun = lun;
    busy = true;
    raw_done = done;
    if ((!dev_io(true, lba, n, (uint8_t *)src, raw_wcb))) {
        busy = false;
        raw_done = NULL;
        return false;
    }
    return true;
}

// 一覧の作業領域を取ってから始める（取れなければ false）
USBFAT_COLD static bool list_start(void) {
    if (busy) {
        printf("[fatrd] already running\n");
        return false;
    }
    namework_psram =
        (((!use_floppy) &&
          ((msc_sel == USBFAT_SYS) ||
           USBFAT_IS_VIMG(
               msc_sel)))); // S:・仮想 FDD はアプリ時間だけ: PSRAM でよい
    namework = ((namework_psram
                     ? app_alloc_psram_high(sizeof(list_work_t), 4, "fat list")
                     : namework_take(sizeof(list_work_t), "fat list")));
    if ((!namework)) {
        printf("[fatrd] no room for the list work area\n");
        return false;
    }
    lfn_u = lw->lfn;
    if (start())
        return true;
    namework_free();
    return false;
}

USBFAT_COLD void usbfat_read_largest(void) {
    if (busy)
        return;
    load_mode = false;
    write_mode = false;
    op_read_only = true;
    list_start();
} // 走っている操作の印を書き換える前に（2026-11-07）

USBFAT_COLD bool usbfat_load_nth(const char *ext, unsigned n,
                                 uint8_t *(*alloc)(uint32_t size),
                                 usbfat_load_done_fn done) {
    if (busy) {
        printf("[fatrd] already running\n");
        return false;
    }
    load_mode = true;
    write_mode = false;
    op_read_only = true;
    for (unsigned i = 0; (i < 3); (i++))
        want_ext[i] = ((ext[i] ? ext[i] : ' '));
    want_ext[3] = 0;
    want_n = n;
    load_alloc = alloc;
    load_done = done;
    return list_start();
}

// 書き込みを確定する（SYNCHRONIZE CACHE(10)）。コピーは 1 ファイル書き終えるたびにこれを出し、
// 終わってから次のファイルへ進む（2026-11-08。HDD の書き込み後の負荷を下げる保険）
static bool sync_target(uint8_t *daddr, uint8_t *lun) {
    if (((use_floppy || (msc_sel == USBFAT_SYS)) || USBFAT_IS_VIMG(msc_sel)))
        return false;
    const usbmsc_t *d = NULL;
    if ((msc_sel < USBMSC_MAX)) {
        d = usbmsc_get(msc_sel);
        if ((d && (!d->connected)))
            d = NULL;
    } else
        for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
            d = usbmsc_get(i);
            if ((d && d->connected))
                break;
            d = NULL;
        }
    if (((!d) || (!usbmsc_secs512(d))))
        return false;
    *daddr = d->daddr;
    *lun = d->lun;
    return true;
}
static bool __not_in_flash_func(sync_cb)(uint8_t daddr,
                                         tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    const bool ok = ((cb->csw->status == 0));
    sync_on = false;
    busy = false;
    const usbfat_write_done_fn f = sync_done_fn;
    sync_done_fn = NULL;
    if (f)
        f(ok, (ok ? NULL : "could not flush the write cache"));
    return true;
}
bool usbfat_sync(usbfat_write_done_fn done) {
    if (busy)
        return false;
    uint8_t daddr, lun;
    if ((!sync_target((&daddr), (&lun))))
        return false;
    vol.daddr = daddr;
    vol.lun = lun;
    sync_daddr = daddr;
    sync_on = true;
    busy = true;
    sync_ms = to_ms_since_boot(get_absolute_time());
    sync_done_fn = done;
    if ((!msc512_sync(daddr, lun, sync_cb, 0))) {
        sync_on = false;
        busy = false;
        sync_done_fn = NULL;
        return false;
    }
    return true;
}

bool usbfat_busy(void) {
    return busy;
}

USBFAT_COLD void usbfat_use_floppy(bool on) {
    if ((!busy)) {
        use_floppy = on;
        if ((!on))
            msc_sel = 0xFF;
        part_override = UINT32_MAX;
    }
}
USBFAT_COLD void usbfat_use_msc(unsigned idx) {
    if ((!busy)) {
        use_floppy = false;
        msc_sel =
            ((((idx < USBMSC_MAX) || (idx == USBFAT_SYS) || USBFAT_IS_VIMG(idx))
                  ? (uint8_t)idx
                  : 0xFF));
        part_override = UINT32_MAX;
    }
}
USBFAT_COLD void usbfat_use_part_lba(uint32_t lba) {
    if ((!busy))
        part_override = lba;
}
// いまの向き先（2026-11-04、同じ機器の中のコピーかを見分ける）。動かすのは利用者だけ
USBFAT_COLD void usbfat_get_target(bool *floppy, unsigned *idx,
                                   uint32_t *part_lba) {
    if (floppy)
        *floppy = use_floppy;
    if (idx)
        *idx = msc_sel;
    if (part_lba)
        *part_lba = part_override;
}

// 止めているストリーム読み出しを終わらせる（受け手が途中でやめたとき）。end(false) が呼ばれる。
// 止めていなければ何もしない（受け手は次の data で 0 を返せば終わる）
// 【2026-10-05】止める予約（pause_req）がまだ効いていない間（大きいクラスタで次の FAT を読んでいる間など）にも効くこと。
// 予約の段階で再開が来たら予約を取り消す。取りやめは次の chain_step で終わらせる（読み出しの途中で buf を返さない）
void usbfat_stream_cancel(void) {
    if (((!busy) || (!stream_mode)))
        return;
    if (ch.paused) {
        ch.paused = false;
        stream_end_cb(false);
        return;
    }
    ch.cancel_req = true;
}

// ストリーム読み出しを再開する（受け手が CH_PAUSE で止めたとき。USB の完了コールバックの外から呼ぶ）
void usbfat_stream_resume(void) {
    if ((!busy))
        return;
    if (ch.pause_req) {
        ch.pause_req = false;
        return;
    } // まだ止まっていない: 予約を取り消すだけ
    if ((!ch.paused))
        return;
    ch.paused = false;
    chain_step();
}

// USB メモリが外れた（ホストの作り直しを含む）: 読み出しを取りやめてバッファを返す。
// 外れると完了のコールバックが来ないので、「読み出し中」のまま残ってしまう
void usbfat_device_gone(uint8_t daddr) {
    mount_forget();
    if (sync_on) {
        sync_on = false;
        busy = false;
        const usbfat_write_done_fn f = sync_done_fn;
        sync_done_fn = NULL;
        if (f)
            f(false, "the drive went away");
    }
    if (((!busy) || (daddr != vol.daddr)))
        return;
    printf("[fatrd] the drive went away -- giving up the read\n");
    if (write_mode) {
        w_gone();
        return;
    } // 一覧と作業領域を返し、呼び出し元へ（パスで読む途中も）
    if (stream_mode) {
        stream_end_cb(false);
        return;
    } // ストリーム読み出しの途中
    finish();
    if ((load_mode && load_done))
        load_done(false, NULL, 0, "");
}

#else
void usbfat_read_largest(void) {
    printf("[fatrd] not built in\n");
}
bool usbfat_busy(void) {
    return false;
}
void usbfat_device_gone(uint8_t daddr) {
    (void)daddr;
}
bool usbfat_load_nth(const char *ext, unsigned n,
                     uint8_t *(*alloc)(uint32_t size),
                     usbfat_load_done_fn done) {
    (void)ext;
    (void)n;
    (void)alloc;
    (void)done;
    printf("[fatrd] not built in\n");
    return false;
}
bool usbfat_load_name(const char *name, uint8_t *(*alloc)(uint32_t size),
                      usbfat_load_done_fn done) {
    (void)name;
    (void)alloc;
    (void)done;
    printf("[fatrd] not built in\n");
    return false;
}
void usbfat_use_floppy(bool on) {
    (void)on;
}
void usbfat_use_msc(unsigned idx) {
    (void)idx;
}
void usbfat_use_part_lba(uint32_t lba) {
    (void)lba;
}
void usbfat_forget_mount(void) {
}
bool usbfat_sync(usbfat_write_done_fn done) {
    (void)done;
    return false;
}
void usbfat_get_target(bool *floppy, unsigned *idx, uint32_t *part_lba) {
    if (floppy)
        *floppy = false;
    if (idx)
        *idx = 0;
    if (part_lba)
        *part_lba = 0;
}
void usbfat_stream_resume(void) {
}
void usbfat_stream_cancel(void) {
}
bool usbfat_list(const char *path, usbfat_list_t *out,
                 usbfat_write_done_fn done) {
    (void)path;
    (void)out;
    (void)done;
    return false;
}
bool usbfat_stream(const char *path, const usbfat_stream_t *s) {
    (void)path;
    (void)s;
    return false;
}
bool usbfat_mkdir(const char *path, usbfat_write_done_fn done) {
    (void)path;
    (void)done;
    printf("[fatwr] not built in\n");
    return false;
}
bool usbfat_delete(const char *path, usbfat_write_done_fn done) {
    (void)path;
    (void)done;
    printf("[fatwr] not built in\n");
    return false;
}
bool usbfat_rename(const char *path, const char *newname,
                   usbfat_write_done_fn done) {
    (void)path;
    (void)newname;
    (void)done;
    printf("[fatwr] not built in\n");
    return false;
}
bool usbfat_write_file(const char *name, const uint8_t *data, uint32_t size,
                       usbfat_write_done_fn done) {
    (void)name;
    (void)data;
    (void)size;
    (void)done;
    printf("[fatwr] not built in\n");
    return false;
}
bool usbfat_write_stream(const char *path, uint32_t size,
                         uint32_t (*pull)(uint8_t *dst, uint32_t max),
                         usbfat_write_done_fn done) {
    (void)path;
    (void)size;
    (void)pull;
    (void)done;
    printf("[fatwr] not built in\n");
    return false;
}
void usbfat_write_cancel(void) {
}
bool usbfat_free(usbfat_write_done_fn done) {
    (void)done;
    return false;
}
uint64_t usbfat_free_result(void) {
    return 0;
}
uint64_t usbfat_total_result(void) {
    return 0;
}
uint8_t usbfat_fat_bits(void) {
    return 0;
}
#endif

// 起動時に名前・一覧の作業領域を取っておく（2026-11-13、#78）。上の端から（下の大きな空きを割らない）
_Static_assert((sizeof(list_work_t) <= USBFAT_NAMEWORK_RESV),
               "list_work_t does not fit the reserved name work area");
void usbfat_reserve(void) {
    if ((!namework_resv))
        namework_resv =
            app_alloc_high(USBFAT_NAMEWORK_RESV, 4, "fat names (reserved)");
}
