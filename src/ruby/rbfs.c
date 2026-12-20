// Ruby のファイル操作の下回り（2026-10-11、SPEC_rubyfile.md）。フラッシュ。
// 下回り（usbfat・fs・isofs）は非同期なので、始めて、終わるまで app_yield() を回して待つ（映像・USB・キーはそのあいだも動く）。
// Ruby の実行の中（モード1、FB を表示していない）からだけ呼ぶので、アプリ時間の外でフラッシュのコードを走らせ、PSRAM を読み書きしてよい
#include "rbfs.h"
#include "input/usbkbd.h" // usb_lock
#include "rbpath.h"
#include <stdio.h>
#include <string.h>
#include "mem/appmem.h"
#include "filer/filer.h"
#include "input/usbfat.h"
#include "input/isofs.h"
#include "input/usbpart.h"
#include "fs/fsvol.h"
#include "fs/fs_int.h"
#include "storage/sysdisk.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "app/app.h"
#include "rtos/m33beatos.h"

#define WAIT_MS                                                                \
    30000u // 1 回の操作を待つ上限（大きいファイルの読み書きも含めて）
#define LIST_MAX 1024u          // 一覧の項目の上限
#define LIST_POOL (64u * 1024u) // 一覧の名前の置き場
#define NAME_MAX 260u

static fsvol_t *
    own_vol; // Ruby が開いた exFAT・NTFS のボリューム（枠 1。実行の終わりに閉じる）

const char *rbfs_strerror(rbfs_err_t e) {
    static const char *const s[] = {
        "ok",
        "No such file or directory",
        "File exists",
        "Permission denied",
        "Directory not empty",
        "Not a directory",
        "Is a directory",
        "Read-only file system",
        "No space left on device",
        "Input/output error",
        "Not supported on this drive",
        "Invalid path",
        "Out of memory",
        "No such drive",
    };
    return ((((unsigned)e < (sizeof s / sizeof s[0])) ? s[e] : "?"));
}

// 下回りが言った理由（NTFS の「電源を切ったまま」など）。rbfs_strerror は EIO に丸めてしまうので、
// 画面に出す用にそのまま控える（2026-11-09。書き出しの失敗の理由を窓に出す）
static char last_why[192];
static void note_why(const char *why) {
    if ((why && why[0]))
        snprintf(last_why, sizeof last_why, "%s", why);
    else
        last_why[0] = 0;
}
const char *rbfs_last_why(void) {
    return ((last_why[0] ? last_why : NULL));
}

// 下回りの理由の文字列から（usbfat・fs の done(false, why)）
static rbfs_err_t map_why(const char *why) {
    if ((!why))
        return RBFS_EIO;
    if (((((strstr(why, "not found") || strstr(why, "no such")) ||
           strstr(why, "No such")) ||
          strstr(why, "does not exist")) ||
         strstr(why, "not exist")))
        return RBFS_ENOENT;
    if ((strstr(why, "already exist") || strstr(why, "exist")))
        return RBFS_EEXIST;
    if (strstr(why, "not empty"))
        return RBFS_ENOTEMPTY;
    if ((strstr(why, "read-only") || strstr(why, "read only")))
        return RBFS_EACCES;
    if (((strstr(why, "full") || strstr(why, "no free")) ||
         strstr(why, "no space")))
        return RBFS_ENOSPC;
    if ((strstr(why, "not a folder") || strstr(why, "not a directory")))
        return RBFS_ENOTDIR;
    return RBFS_EIO;
}

static void io_reset(void *buf, uint32_t cap) {
    last_why[0] = 0;
    rbfs_io.done = ((rbfs_io.ok = ((rbfs_io.overflow = false))));
    rbfs_io.why = NULL;
    rbfs_io.buf = buf;
    rbfs_io.cap = cap;
    rbfs_io.got = 0;
    rbfs_io.size = 0;
}

// 終わるまで回す（false = 時間切れ）。時間切れのときは受け場を外す（置き場はこのあと返されるので、遅れて届いたものを書かせない）
// 【2026-10-23】TinyUSB とその上の層は usb_lock で守る（USB のタスク）。公開の関数は入口で取り、出口で返す（下の rbfs_* の包み）。
// 終わりを待つ間だけは返す（持ったまま待つと USB のタスクが進めない）。アプリのタスク（遠隔コマンド・ZMODEM）から呼ばれたときは
// 重ねて持っているので、返しても 1 段残り、app_yield の中のループが描画の終わりを待つ間に返す
static void rbfs_yield(void) {
    if (app_is_app_task()) {
        app_yield();
        return;
    } // アプリ: 持ったまま 1 周（ループの中の USB の処理で進む）
    const unsigned n =
        usb_unlock_all(); // ほかのタスク（Ruby）: 重なっている分もすべて返して眠り、取り直す
    app_yield_any();
    usb_relock(n);
}

static bool wait_io_ms(uint32_t limit_ms) {
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while ((!rbfs_io.done)) {
        rbfs_yield();
        if (((to_ms_since_boot(get_absolute_time()) - t0) > limit_ms)) {
            const uint32_t irq =
                save_and_disable_interrupts(); // 2 語を書くだけ（待たない）
            rbfs_io.buf = NULL;
            rbfs_io.cap = 0;
            restore_interrupts(irq);
            note_why("timed out");
            return false;
        }
    }
    return true;
}
static bool wait_io(void) {
    return wait_io_ms(WAIT_MS);
}

// 下回りが空くまで待つ
static bool wait_idle(bool (*busy)(void)) {
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while (busy()) {
        rbfs_yield();
        if (((to_ms_since_boot(get_absolute_time()) - t0) > WAIT_MS))
            return false;
    }
    return true;
}

// USB ホストは 1 本。ほかの下回り（A: の FAT・CD の ISO・区画の走査）が終わるまで待つ。
// ZMODEM と CD のディレクトリ読み出しが重なると、ZMODEM の応答が止まることがあった（2026-10-29）
// 【2026-11-07】3 つが同時に空いているのを確かめてから抜ける。順に待つと、usbfat が空いたのを見たあと残りを待つ間（rbfs_yield で
// ループを 1 周回す）にファイラーのタスクが一覧を始め、頼んだときには usbfat が塞がっていた（[fatwr] busy で FileTypes.cfg が 0 件）。
// ここを抜けてから下回りへ頼むまでの間には 1 周回す所が無い
static bool usb_any_busy(void) {
    return ((((usbfat_busy() || isofs_busy()) || usbpart_busy()) ||
             sysdisk_busy()));
}
static bool wait_usb_idle(void) {
    return wait_idle(usb_any_busy);
}

// ---- ドライブを選ぶ ----
typedef struct {
    filer_drive_t d;
    fsvol_t *v;
} be_t;

static rbfs_err_t pick(const char *abs, be_t *b) {
    const char letter = rb_path_drive(abs);
    if (((!letter) || (!filer_drive_lookup(letter, (&b->d)))))
        return RBFS_ENODEV;
    if ((!b->d.ready))
        return RBFS_ENODEV;
    b->v = NULL;
    switch (b->d.type) {
    case FDRV_FAT_MSC:
    case FDRV_FAT_FLOPPY:
        if ((!wait_usb_idle()))
            return RBFS_EIO;
        usbfat_quiet = true;
        if ((b->d.type == FDRV_FAT_FLOPPY))
            usbfat_use_floppy(true);
        else {
            usbfat_use_msc(b->d.msc);
            usbfat_use_part_lba(b->d.plba);
        }
        return RBFS_OK;
    case FDRV_ISO:
        if ((!wait_usb_idle()))
            return RBFS_EIO;
        isofs_use_vimg(
            (USBFAT_IS_VIMG(b->d.msc) ? (int)(b->d.msc - USBFAT_VIMG_BASE)
                                      : -1));
        return RBFS_OK;
    case FDRV_EXFAT:
    case FDRV_NTFS: {
        if ((!wait_usb_idle()))
            return RBFS_EIO;
        fsvol_t *v = fs_vol(0); // ファイラーが開いたもの
        if ((((!v) || (v->msc != b->d.msc)) || (v->part_lba != b->d.plba))) {
            v = fs_vol(1);
            if ((((!v) || (v->msc != b->d.msc)) ||
                 (v->part_lba != b->d.plba))) {
                if (v)
                    fs_close(v);
                v = fs_open(1, b->d.msc, b->d.plba,
                            ((b->d.type == FDRV_EXFAT) ? FSV_EXFAT : FSV_NTFS));
                if ((!v))
                    return RBFS_ENOMEM;
                own_vol = v;
            }
        }
        const uint32_t t0 = to_ms_since_boot(get_absolute_time());
        while (
            (!fs_ready(v))) { // 開き終えるまで（fs_poll は rbfs_poll が回す）
            if (fs_error(v))
                return RBFS_EIO;
            rbfs_yield();
            if (((to_ms_since_boot(get_absolute_time()) - t0) > WAIT_MS))
                return RBFS_EIO;
        }
        // ほかの操作が終わるまで。上限を置く（2026-12-11 に、操作が OP_WRITE の
        // まま終わらず、書庫のタスクが待ち続けて遠隔コマンドも答えなくなった）
        const uint32_t t1 = to_ms_since_boot(get_absolute_time());
        while (fs_busy(v)) {
            rbfs_yield();
            if (((to_ms_since_boot(get_absolute_time()) - t1) > WAIT_MS)) {
                printf("[rbfs] %c: the volume stays busy: op=%d err=%s\n",
                       letter, (int)v->op, (fs_error(v) ? fs_error(v) : "-"));
                note_why("the drive stays busy");
                return RBFS_EIO;
            }
        }
        b->v = v;
        return RBFS_OK;
    }
    default:
        return RBFS_ENODEV;
    }
}

static void rbfs_finish_impl(void) {
    wait_idle(
        usbfat_busy); // 時間切れで残った操作があれば、終わるまで（上限つき）
    wait_idle(isofs_busy);
    if (own_vol) {
        const uint32_t t0 = to_ms_since_boot(get_absolute_time());
        while ((fs_busy(own_vol) &&
                ((to_ms_since_boot(get_absolute_time()) - t0) < WAIT_MS)))
            rbfs_yield();
        if ((!fs_busy(own_vol)))
            fs_close(own_vol);
    }
    own_vol = NULL;
    usbfat_quiet = false;
}

static bool rbfs_writable_impl(const char *abs) {
    be_t b;
    if ((pick(abs, (&b)) != RBFS_OK))
        return false;
    if ((b.d.type == FDRV_ISO))
        return false;
    if (b.v)
        return fs_writable(b.v);
    return true;
}

// ---- 一覧 ----
static rbfs_err_t list_raw(const char *abs, usbfat_list_t *lst) {
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    const char *rel = rb_path_rel(abs);
    bool started = false;
    // 頼みが断られたら 1 回だけ待ってやり直す（2026-12-13。一時的に塞がって
    // いただけでも「無い」を返し、シェルの `source` の中で相対パスと PATH の
    // ファイルが 1 回だけ見つからなかった）
    for (unsigned k = 0u; ((k < 2u) && (!started)); (k++)) {
        if (k) {
            printf("[rbfs] list %s: refused, retrying\n", abs);
            rbfs_yield();
            e = pick(abs, (&b));
            if (e)
                return e;
        }
        lst->n = 0;
        lst->pool_used = 0;
        lst->truncated = false;
        io_reset(NULL, 0);
        if (b.v)
            started = fs_list(b.v, rel, lst, rbfs_io_done);
        else if ((b.d.type == FDRV_ISO))
            started = isofs_list(rel, lst, rbfs_io_done);
        else
            started = usbfat_list(rel, lst, rbfs_io_done);
    }
    if ((!started))
        return RBFS_ENOENT;
    if ((!wait_io()))
        return RBFS_EIO;
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}

static bool list_alloc(usbfat_list_t *lst) {
    static const struct {
        unsigned max;
        unsigned pool;
    } tiers[] = {
        {LIST_MAX, LIST_POOL},
        {256u, 16u * 1024u},
        {128u, 8u * 1024u},
    };
    for (unsigned i = 0; (i < (sizeof tiers / sizeof tiers[0])); (i++)) {
        memset(lst, 0, sizeof *lst);
        lst->ents = pmem_alloc((tiers[i].max * sizeof(usbfat_dirent_t)), 4,
                               VMEM_HEAP_HIGH, "ruby dir ents");
        lst->pool =
            pmem_alloc(tiers[i].pool, 4, VMEM_HEAP_HIGH, "ruby dir names");
        if ((lst->ents && lst->pool)) {
            lst->max = tiers[i].max;
            lst->pool_size = tiers[i].pool;
            return true;
        }
        if (lst->ents)
            pmem_free(lst->ents);
        if (lst->pool)
            pmem_free(lst->pool);
    }
    memset(lst, 0, sizeof *lst);
    return false;
}
static void list_free(usbfat_list_t *lst) {
    pmem_free(lst->ents);
    pmem_free(lst->pool);
}

static bool name_eq(const char *a, unsigned al,
                    const char *b) { // 英字の大文字小文字は区別しない
    if ((strlen(b) != al))
        return false;
    for (unsigned i = 0; (i < al); (i++)) {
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

static rbfs_err_t rbfs_list_impl(const char *abs, rbfs_entry_fn fn,
                                 void *user) {
    static usbfat_list_t lst; // タイムアウト時の遅延完了によるスタック破壊を防ぐ（rbfs は usb_lock で直列）
    if ((!list_alloc((&lst))))
        return RBFS_ENOMEM;
    rbfs_err_t e = list_raw(abs, (&lst));
    if ((!e))
        for (unsigned i = 0; (i < lst.n); (i++)) {
            const usbfat_dirent_t *d = (&lst.ents[i]);
            fn((lst.pool + d->name_off), d->name_len,
               ((d->attr & USBFAT_ATTR_DIR) != 0), d->size, user);
        }
    list_free((&lst));
    return e;
}

static rbfs_err_t rbfs_list_ex_impl(const char *abs, rbfs_entry_ex_fn fn,
                                    void *user, bool *truncated) {
    static usbfat_list_t lst; // 同上
    if (truncated)
        *truncated = false;
    if ((!list_alloc((&lst))))
        return RBFS_ENOMEM;
    rbfs_err_t e = list_raw(abs, (&lst));
    if ((!e))
        for (unsigned i = 0; (i < lst.n); (i++)) {
            const usbfat_dirent_t *d = (&lst.ents[i]);
            const rbfs_entry_t ent = {((lst.pool + d->name_off)),
                                      d->name_len,
                                      (((d->attr & USBFAT_ATTR_DIR) != 0)),
                                      d->size,
                                      d->mtime,
                                      d->ctime,
                                      d->atime,
                                      d->attr};
            fn((&ent), user);
        }
    if (truncated)
        *truncated = lst.truncated;
    list_free((&lst));
    return e;
}

static rbfs_err_t rbfs_stat_impl(const char *abs, bool *is_dir,
                                 uint32_t *size) {
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if ((!e)) {
        *is_dir = st.is_dir;
        *size = st.size;
    }
    return e;
}

// 属性と日時も（2026-10-16）。親の一覧から探す
static rbfs_err_t rbfs_stat_ex_impl(const char *abs, rbfs_st_t *st) {
    memset(st, 0, sizeof *st);
    if ((!rb_path_rel(abs)[0])) { // ルート
        be_t b;
        rbfs_err_t e = pick(abs, (&b));
        if (e)
            return e;
        st->is_dir = true;
        st->attr = ((USBFAT_ATTR_DIR |
                     ((b.d.type == FDRV_ISO) ? USBFAT_ATTR_RO : 0u)));
        return RBFS_OK;
    }
    char parent[NAME_MAX];
    rb_path_parent(abs, parent, sizeof parent);
    const char *base = rb_path_base(abs);
    static usbfat_list_t lst; // タイムアウト時の遅延完了によるスタック破壊を防ぐ
    if ((!list_alloc((&lst)))) {
        printf("[rbfs] stat %s: no memory for the list\n", abs);
        return RBFS_ENOMEM;
    }
    rbfs_err_t e = list_raw(parent, (&lst));
    if (((e != RBFS_OK) && (e != RBFS_ENOENT))) {
        // 一時的な失敗（時間切れ・置き場・機器）は理由を残して 1 回やり直す
        // （2026-12-13。黙って「無い」にしていて、原因を追えなかった）
        printf("[rbfs] stat %s: parent list failed (%d, %s), retrying\n", abs,
               (int)e, (rbfs_io.why ? rbfs_io.why : "-"));
        rbfs_yield();
        e = list_raw(parent, (&lst));
    }
    if ((e == RBFS_OK)) {
        e = RBFS_ENOENT;
        for (unsigned i = 0; (i < lst.n); (i++)) {
            const usbfat_dirent_t *d = (&lst.ents[i]);
            if ((!name_eq((lst.pool + d->name_off), d->name_len, base)))
                continue;
            st->is_dir = (((d->attr & USBFAT_ATTR_DIR) != 0));
            st->size = d->size;
            st->attr = d->attr;
            st->mtime = d->mtime;
            st->ctime = d->ctime;
            st->atime = d->atime;
            e = RBFS_OK;
            break;
        }
    } else if ((e == RBFS_EIO))
        e = RBFS_ENOENT; // 親が無い
    list_free((&lst));
    return e;
}

// ---- 読む・書く ----
static rbfs_err_t rbfs_read_impl(const char *abs, uint8_t *buf, uint32_t size,
                                 uint32_t *got) {
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    const char *rel = rb_path_rel(abs);
    const usbfat_stream_t st = {rbfs_io_start, rbfs_io_data, rbfs_io_end};
    io_reset(buf, size);
    bool started;
    if (b.v)
        started = fs_stream(b.v, rel, (&st));
    else if ((b.d.type == FDRV_ISO))
        started = isofs_stream(rel, (&st));
    else
        started = usbfat_stream(rel, (&st));
    if ((!started)) {
        note_why((b.v ? fs_error(b.v) : "cannot read"));
        return RBFS_ENOENT;
    }
    if ((!wait_io()))
        return RBFS_EIO;
    *got = rbfs_io.got;
    if ((!rbfs_io.ok))
        note_why(rbfs_io.why);
    return ((rbfs_io.ok ? RBFS_OK : RBFS_EIO));
}

static rbfs_err_t rbfs_write_impl(const char *abs, const uint8_t *buf,
                                  uint32_t len) {
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO)) {
        note_why("read-only");
        return RBFS_EROFS;
    }
    if ((b.v && (!fs_writable(b.v)))) {
        note_why(fs_error(b.v));
        return RBFS_EROFS;
    }
    const char *rel = rb_path_rel(abs);
    io_reset((void *)buf, len);
    bool started;
    if (b.v)
        started = fs_write(b.v, rel, len, rbfs_io_pull, rbfs_io_done);
    else
        started = usbfat_write_stream(rel, len, rbfs_io_pull, rbfs_io_done);
    if ((!started)) {
        note_why((b.v ? fs_error(b.v) : usbfat_refused));
        return RBFS_EIO;
    }
    if ((!wait_io()))
        return RBFS_EIO;
    if ((!rbfs_io.ok))
        note_why(rbfs_io.why);
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}

static fsvol_t *ws_vol;
static bool ws_on;
static uint32_t
    ws_size; // 流し書きの大きさ（終わりの待ち時間を決める。2026-11-09）
static volatile bool
    ws_cancel_req; // 流し書きを止めたい（ファイラー・音楽のタスクから。鍵を取らずに立てる）
static rbfs_err_t rbfs_write_stream_begin_impl(const char *abs, uint32_t size,
                                               uint32_t (*pull)(uint8_t *dst,
                                                                uint32_t max)) {
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO)) {
        note_why("read-only");
        return RBFS_EROFS;
    }
    if ((b.v && (!fs_writable(b.v)))) {
        note_why(fs_error(b.v));
        return RBFS_EROFS;
    }
    io_reset(NULL, 0);
    const char *rel = rb_path_rel(abs);
    const bool started =
        ((b.v ? fs_write(b.v, rel, size, pull, rbfs_io_done)
              : usbfat_write_stream(rel, size, pull, rbfs_io_done)));
    if ((!started)) {
        note_why((b.v ? fs_error(b.v) : usbfat_refused));
        ws_size = 0;
        return RBFS_EIO;
    }
    ws_vol = b.v;
    ws_on = true;
    ws_size = size;
    ws_cancel_req = false;
    return RBFS_OK;
}
static rbfs_err_t rbfs_write_stream_end_impl(void) {
    if ((!ws_on))
        return RBFS_EINVAL;
    ws_on = false;
    // 大きい WAV は USB の書き込みに数分かかる。30 秒で打ち切ると、呼び手が引き取りの置き場を
    // 解放したあとも USB のタスクが pull を呼び、解放済みのメモリを読んで HardFault する
    // （2026-11-09、OutRun の 3 曲目 196MB で発生）。実測は約 80KB/s（96kHz/24bit の計算込み）なので、
    // 50KB/s を見込んだ時間まで待つ（51MB で約 18 分、196MB で約 66 分。ESC で止められる）。
    uint32_t limit = ((WAIT_MS + (ws_size / 50u)));
    if ((limit < WAIT_MS))
        limit = WAIT_MS;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    bool canceled = false;
    while ((!rbfs_io.done)) {
        if (ws_cancel_req) {
            canceled = true;
            break;
        }
        rbfs_yield();
        if (((to_ms_since_boot(get_absolute_time()) - t0) > limit))
            break;
    }
    if ((!rbfs_io.done)) { // 止めてから返す（呼び手は置き場を返してよい）
        if (ws_vol)
            fs_cancel(ws_vol);
        else
            usbfat_write_cancel();
        (void)wait_io(); // 受け口が止まるまで待つ
        note_why((canceled ? "canceled" : "timed out while writing"));
        ws_size = 0;
        ws_cancel_req = false;
        return RBFS_EIO;
    }
    ws_size = 0;
    ws_cancel_req = false;
    if ((!rbfs_io.ok))
        note_why(rbfs_io.why);
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}
static void rbfs_write_stream_cancel_impl(void) {
    if ((!ws_on))
        return;
    if (ws_vol)
        fs_cancel(ws_vol);
    else
        usbfat_write_cancel();
    (void)wait_io();
    ws_on = false;
    ws_size = 0;
    ws_cancel_req = false;
}

static rbfs_err_t rbfs_delete_impl(const char *abs) {
    if ((!rb_path_rel(abs)[0]))
        return RBFS_EACCES; // ルートは消せない
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO))
        return RBFS_EROFS;
    if ((b.v && (!fs_writable(b.v))))
        return RBFS_EROFS;
    const char *rel = rb_path_rel(abs);
    io_reset(NULL, 0);
    const bool started = ((b.v ? fs_delete(b.v, rel, rbfs_io_done)
                               : usbfat_delete(rel, rbfs_io_done)));
    if (((!started) && usbfat_refused)) {
        usbfat_refused = NULL;
        return RBFS_EACCES;
    } // S: のシステムのフォルダ（2026-10-24）
    if ((!started))
        return RBFS_EIO;
    if ((!wait_io()))
        return RBFS_EIO;
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}

static rbfs_err_t rbfs_mkdir_impl(const char *abs) {
    if ((!rb_path_rel(abs)[0]))
        return RBFS_EEXIST;
    bool dir;
    uint32_t sz;
    if ((rbfs_stat(abs, (&dir), (&sz)) == RBFS_OK))
        return RBFS_EEXIST;
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO))
        return RBFS_EROFS;
    io_reset(NULL, 0);
    if (usbfat_dir_too_deep(rb_path_rel(abs))) {
        note_why("the folder is nested too deep");
        return RBFS_EINVAL;
    }
    if ((!(b.v ? fs_mkdir(b.v, rb_path_rel(abs), rbfs_io_done)
               : usbfat_mkdir(rb_path_rel(abs), rbfs_io_done))))
        return RBFS_EIO;
    if ((!wait_io()))
        return RBFS_EIO;
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}

// 属性を変える（2026-10-16）。attr の USBFAT_ATTR_CHANGE の印をそのとおりに
static rbfs_err_t rbfs_set_attr_impl(const char *abs, uint8_t attr) {
    return rbfs_set_meta(abs, attr, 0, 0, 0);
}

// 属性と日時を変える（attr = USBFAT_ATTR_KEEP・日時 0 はそのまま）。別のフォルダへ移すとき、元の属性と日時を残すため
static rbfs_err_t rbfs_set_meta_impl(const char *abs, uint8_t attr,
                                     uint32_t mtime, uint32_t ctime,
                                     uint32_t atime) {
    if ((!rb_path_rel(abs)[0]))
        return RBFS_EINVAL; // ルートには属性が無い
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO))
        return RBFS_EROFS;
    if ((b.v && (!fs_writable(b.v))))
        return RBFS_EROFS;
    io_reset(NULL, 0);
    if ((!(b.v ? fs_set_meta(b.v, rb_path_rel(abs), attr, mtime, ctime, atime,
                             rbfs_io_done)
               : usbfat_set_meta(rb_path_rel(abs), attr, mtime, ctime, atime,
                                 rbfs_io_done))))
        return RBFS_EIO;
    if ((!wait_io()))
        return RBFS_EIO;
    return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
}

// 名前を変える。同じフォルダの中なら下回りの名前の変更、別のフォルダへは写してから消す（ファイルだけ）
static rbfs_err_t rbfs_rename_impl(const char *abs_old, const char *abs_new) {
    rbfs_st_t st;
    rbfs_err_t e = rbfs_stat_ex(abs_old, (&st));
    if (e)
        return e;
    if ((st.attr & USBFAT_ATTR_RO))
        return RBFS_EACCES; // 読み出し専用（別のフォルダへ写してから消すときも、写す前に断る）
    const bool dir = st.is_dir;
    const uint32_t size = st.size;
    bool d2;
    uint32_t s2;
    bool dst_exists = false;
    if ((rbfs_stat(abs_new, (&d2), (&s2)) ==
         RBFS_OK)) { // CRuby は置き換えるが、下回りは断るので消す（ファイルどうしだけ）
        if ((dir || d2))
            return RBFS_EEXIST;
        dst_exists = (!name_eq(abs_old, (unsigned)strlen(abs_old), abs_new));
    }
    static char p1[NAME_MAX],
        p2[NAME_MAX]; // 静的に（遠隔コマンドの 4KB のスタックから呼ばれる。rbfs は 1 度に 1 つ。2026-10-23）
    rb_path_parent(abs_old, p1, sizeof p1);
    rb_path_parent(abs_new, p2, sizeof p2);
    if (name_eq(p1, (unsigned)strlen(p1), p2)) {
        if (dst_exists) {
            e = rbfs_delete(abs_new);
            if (e)
                return e;
        }
        be_t b;
        if ((e = pick(abs_old, (&b))))
            return e;
        if ((b.d.type == FDRV_ISO))
            return RBFS_EROFS;
        io_reset(NULL, 0);
        const bool started =
            ((b.v ? fs_rename(b.v, rb_path_rel(abs_old), rb_path_base(abs_new),
                              rbfs_io_done)
                  : usbfat_rename(rb_path_rel(abs_old), rb_path_base(abs_new),
                                  rbfs_io_done)));
        if (((!started) && usbfat_refused)) {
            usbfat_refused = NULL;
            return RBFS_EACCES;
        }
        if ((!started))
            return RBFS_EIO;
        if ((!wait_io()))
            return RBFS_EIO;
        return ((rbfs_io.ok ? RBFS_OK : map_why(rbfs_io.why)));
    }
    if (dir)
        return RBFS_ENOTSUP; // フォルダを別のフォルダへ移すのはまだ
    uint8_t *buf = pmem_alloc((size ? size : 1u), 4, VMEM_PLANE, "ruby move");
    if ((!buf))
        return RBFS_ENOMEM;
    uint32_t got = 0;
    e = rbfs_read(abs_old, buf, size, (&got));
    if (((!e) && dst_exists))
        e = rbfs_delete(abs_new); // 読み込み成功後にのみ既存の上書き先を削除（失敗時に宛先を失わない）
    if ((!e))
        e = rbfs_write(abs_new, buf, got);
    pmem_free(buf);
    if ((!e))
        e = rbfs_set_meta(abs_new, (st.attr & USBFAT_ATTR_CHANGE), st.mtime,
                          st.ctime,
                          st.atime); // 移したものは元の属性と日時のまま
    if ((!e))
        e = rbfs_delete(abs_old);
    return e;
}

// ---- 好きな位置から読む（2026-10-24）----
static uint8_t *ra_chunk_alloc(rbfs_ra_t *h) {
    // SRAM の最大空きに動的音源モジュール（ymfm.opl/opn・codec.mp3、約 22KB）ぶんの
    // 余裕（+24KB）が無いときは PSRAM へ逃がす（2026-12-14: DOOM 等の WAD 常時オープンが
    // SRAM を奪って ymfm.opl が FLASH fallback に落ちるのを防ぐ）。
    if ((h->psram || (vmem_free_largest() < (RBFS_RA_CHUNK + 24576u)))) {
        h->chunk_psram = true;
        return (uint8_t *)pmem_alloc(RBFS_RA_CHUNK, 4, VMEM_PLANE,
                                     "file read chunk psram");
    }
    h->chunk_psram = false;
    // 上の端から取る（2026-11-20）: 下から取ると VGM の合成の区画（貸せる区画）のすぐ上に置かれ、区画とその上の空きをつなげて取る
    // 大きな塊（cpubench の倍精度の配列 82KB）を割っていた。MP3 を読みながら鳴らす間ずっと持つ
    uint8_t *p = (uint8_t *)vmem_alloc(RBFS_RA_CHUNK, 4, VMEM_PLANE_HIGH,
                                       "file read chunk");
    if (((!p) && app_sram_reclaim()))
        p = (uint8_t *)vmem_alloc(
            RBFS_RA_CHUNK, 4, VMEM_PLANE_HIGH,
            "file read chunk"); // ファイラーの一覧の置き場を返してもらう（ZGET の 4MB 超、2026-10-31。Ruby・SGX の間は返すものが無い）
    return p;
}

static rbfs_err_t rbfs_ra_open_common(const char *abs, rbfs_ra_t *h,
                                      bool psram) {
    memset(h, 0, sizeof *h);
    h->psram = psram;
    be_t b;
    rbfs_err_t e = pick(abs, (&b));
    if (e)
        return e;
    if ((b.d.type == FDRV_ISO))
        return RBFS_ENOTSUP; // CD はまだ
    h->letter = rb_path_drive(abs);
    h->msc = b.d.msc;
    h->floppy = ((b.d.type == FDRV_FAT_FLOPPY));
    usbfat_extents_t r;
    io_reset(NULL, 0);
    // exFAT・NTFS（2026-10-24）: fs の層がエクステントを作る。読むのは同じ usbfat_raw_read（機器の LBA）
    const bool started =
        ((b.v ? fs_extents(b.v, rb_path_rel(abs), (&r), h->ext, RBFS_RA_EXTENTS,
                           rbfs_io_done)
              : usbfat_extents(rb_path_rel(abs), (&r), h->ext, RBFS_RA_EXTENTS,
                               rbfs_io_done)));
    if ((!started))
        return RBFS_EIO;
    if ((!wait_io()))
        return RBFS_EIO;
    if ((!rbfs_io.ok))
        return map_why(rbfs_io.why);
    h->chunk = ra_chunk_alloc(h);
    if ((!h->chunk))
        return RBFS_ENOMEM;
    h->size = r.size;
    h->n = r.n;
    h->chunk_lba = UINT32_MAX;
    h->open = true;
    return RBFS_OK;
}
static rbfs_err_t ra_fill(
    rbfs_ra_t *h, uint32_t lba,
    uint32_t
        secs) { // 受け場へ読む（機器は毎回選び直す: ほかの読み書きが替えている）
    if ((!wait_idle(usbfat_busy)))
        return RBFS_EIO;
    if (h->floppy)
        usbfat_use_floppy(true);
    else {
        usbfat_use_msc(h->msc);
        usbfat_use_part_lba(0);
    } // LBA は機器の頭から（区画の先頭も足した値）
    io_reset(NULL, 0);
    h->chunk_lba = UINT32_MAX;
    if ((!usbfat_raw_read(lba, secs, h->chunk, rbfs_io_done)))
        return RBFS_EIO;
    if (((!wait_io()) || (!rbfs_io.ok)))
        return RBFS_EIO;
    h->chunk_lba = lba;
    h->chunk_secs = secs;
    return RBFS_OK;
}
static rbfs_err_t rbfs_ra_read_impl(rbfs_ra_t *h, uint32_t off, uint8_t *dst,
                                    uint32_t len) {
    if ((((!h->open) || (off > h->size)) || (len > (h->size - off))))
        return RBFS_EINVAL;
    if ((!h->chunk)) { // 返していた（rbfs_ra_release）: 取り直す
        h->chunk = ra_chunk_alloc(h);
        if ((!h->chunk))
            return RBFS_ENOMEM;
        h->chunk_lba = UINT32_MAX;
    }
    while (len) {
        uint32_t s = ((off / 512u)),
                 i = 0; // ファイルの中のセクタ -> 並びの番号
        while (((i < h->n) && (s >= h->ext[i].secs))) {
            s -= h->ext[i].secs;
            i++;
        }
        if ((i >= h->n))
            return RBFS_EIO;
        const uint32_t lba = ((h->ext[i].lba + s)), in = ((off % 512u));
        if ((((h->chunk_lba == UINT32_MAX) || (lba < h->chunk_lba)) ||
             (lba >= (h->chunk_lba + h->chunk_secs)))) {
            uint32_t secs = ((h->ext[i].secs - s));
            if ((secs > (RBFS_RA_CHUNK / 512u)))
                secs = ((RBFS_RA_CHUNK / 512u));
            const rbfs_err_t e = ra_fill(h, lba, secs);
            if (e)
                return e;
        }
        const uint32_t at = ((((lba - h->chunk_lba) * 512u) + in)),
                       have = (((h->chunk_secs * 512u) - at));
        const uint32_t n = (((len < have) ? len : have));
        memcpy(dst, (h->chunk + at), n);
        dst += n;
        off += n;
        len -= n;
    }
    return RBFS_OK;
}
// その場で書き換える（2026-11-06、SGX のブロックストア）。off と len は 512 の倍数（セクタの単位）。
// ファイルの大きさ・置き場・日時は変えない。受け場へ写してから機器へ（src は PSRAM でもよい）
static rbfs_err_t rbfs_ra_write_impl(rbfs_ra_t *h, uint32_t off,
                                     const uint8_t *src, uint32_t len) {
    // 512 の倍数で書く。ただし終わりに届く最後の 1 回は端数でよい（その分はセクタの終わりまで 0 で埋める。2026-11-14、SGX の ra_write）
    if (((((!h->open) || (off > h->size)) || (len > (h->size - off))) ||
         (off % 512u)))
        return RBFS_EINVAL;
    const bool tail = (((len % 512u) && ((off + len) == h->size)));
    if (((len % 512u) && (!tail)))
        return RBFS_EINVAL;
    if ((h->letter == 'S'))
        return RBFS_EROFS;
    if ((!h->chunk)) {
        h->chunk = ra_chunk_alloc(h);
        if ((!h->chunk)) {
            printf("[rbfs] ra_write: no buffer\n");
            return RBFS_ENOMEM;
        }
    }
    h->chunk_lba = UINT32_MAX; // 受け場の中身は書く中身で上書きする
    // 失敗したら、どの段かをログへ（2026-11-06、POV-Ray の描画の受け手のタスクから書くと EIO だった）
    while (len) {
        uint32_t s = ((off / 512u)), i = 0;
        while (((i < h->n) && (s >= h->ext[i].secs))) {
            s -= h->ext[i].secs;
            i++;
        }
        if ((i >= h->n)) {
            printf("[rbfs] ra_write: offset %lu beyond the extents\n",
                   (unsigned long)off);
            return RBFS_EIO;
        }
        uint32_t secs = ((h->ext[i].secs - s));
        if ((secs > (RBFS_RA_CHUNK / 512u)))
            secs = ((RBFS_RA_CHUNK / 512u));
        const uint32_t want =
            (((len + 511u) / 512u)); // 端数の終わりも 1 セクタに数える
        if ((secs > want))
            secs = want;
        const uint32_t bytes = ((((secs * 512u) < len) ? (secs * 512u) : len));
        memcpy(h->chunk, src, bytes);
        for (uint32_t k = bytes; (k < (secs * 512u)); (k++))
            h->chunk[k] = 0;
        const uint32_t t0 = to_ms_since_boot(get_absolute_time());
        if ((!wait_idle(usbfat_busy))) {
            printf("[rbfs] ra_write: usbfat stayed busy\n");
            return RBFS_EIO;
        }
        if (h->floppy)
            usbfat_use_floppy(true);
        else {
            usbfat_use_msc(h->msc);
            usbfat_use_part_lba(0);
        }
        io_reset(NULL, 0);
        if ((!usbfat_raw_write((h->ext[i].lba + s), secs, h->chunk,
                               rbfs_io_done))) {
            printf(
                "[rbfs] ra_write: usbfat_raw_write refused (lba %lu, %lu secs, buffer %p)\n",
                (unsigned long)(h->ext[i].lba + s), (unsigned long)secs,
                (void *)h->chunk);
            return RBFS_EIO;
        }
        if ((!wait_io())) {
            printf("[rbfs] ra_write: no reply in %lu ms\n",
                   (unsigned long)(to_ms_since_boot(get_absolute_time()) - t0));
            return RBFS_EIO;
        }
        if ((!rbfs_io.ok)) {
            printf("[rbfs] ra_write: the write failed (lba %lu, %lu secs)\n",
                   (unsigned long)(h->ext[i].lba + s), (unsigned long)secs);
            return RBFS_EIO;
        }
        src += bytes;
        off += bytes;
        len -= bytes;
    }
    return RBFS_OK;
}
// 受け場（SRAM 16KB）を一時返す（2026-10-24）。開いたまま、次に読むとき取り直す。exFAT の書き込みの作業場（約 19KB）を取るため
static void ra_chunk_free(rbfs_ra_t *h) {
    if ((!h->chunk))
        return;
    if (h->chunk_psram)
        pmem_free(h->chunk);
    else
        vmem_free(h->chunk);
    h->chunk = NULL;
    h->chunk_psram = false;
}
static void rbfs_ra_release_impl(rbfs_ra_t *h) {
    if (h->chunk) {
        ra_chunk_free(h);
        h->chunk_lba = UINT32_MAX;
    }
}
static void rbfs_ra_close_impl(rbfs_ra_t *h) {
    ra_chunk_free(h);
    h->open = false;
}

// ---- 1 度に 1 つの操作（2026-11-07）----
// 下回りの状態（rbfs_io）は 1 つで、終わりを待つ間は usb_lock を返す（rbfs_yield）。その間にほかのタスクが rbfs に入ると io_reset で
// rbfs_io.done を下ろしてしまい、先のタスクが自分の終わりを見失って 30 秒後に EIO になった（[rbfs] ra_write: no reply in 71106 ms）。
// 操作の始めから終わりまで、usb_lock とは別の鍵（op_mx、入れ子でよい）を持つ。順番はいつも op_mx -> usb_lock（持っていれば一度返して取り直す）。
// アプリのタスクだけは眠らずに app_yield で回しながら試す（exFAT・NTFS の仕事はアプリ時間に進むので、アプリが鍵を待って眠ると止まる）
static mb_mutex_t op_mx;
void rbfs_lock_init(void) {
    mb_mutex_init((&op_mx), "rbfs");
}
static void op_lock(void) {
    unsigned n = usb_unlock_all();
    if (app_is_app_task()) {
        while ((mb_mutex_lock((&op_mx), 0) != MB_OK)) {
            usb_relock(n);
            app_yield();
            n = usb_unlock_all();
        }
    } else
        mb_mutex_lock_always((&op_mx));
    usb_relock(n);
}
static void op_unlock(void) {
    (void)mb_mutex_unlock((&op_mx));
}
static bool
    ws_op_held; // 流し書きの始めから終わり（または取りやめ）まで op_mx を持つ

// ---- 公開の口: usb_lock を持って中身を呼ぶ（2026-10-23）----
void rbfs_finish(void) {
    op_lock();
    usb_lock();
    rbfs_finish_impl();
    usb_unlock();
    op_unlock();
}
// 読み書きの途中だと fs_cache_release は何もしないので、終わるまで待つ（上限 1 秒）。ZMODEM で書いた
// 直後（ファイラーが一覧を読み直している）に Doom を始めると、キャッシュが PSRAM の真ん中に残って空きが
// 2 つに割れ、「not enough PSRAM」で終わった（2026-12-18）
#define CACHE_RELEASE_MS 1000u
void rbfs_cache_release_wait(void) {
    op_lock();
    usb_lock();
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    bool ok = fs_cache_release();
    while ((!ok)) {
        rbfs_yield();
        ok = fs_cache_release();
        if (((to_ms_since_boot(get_absolute_time()) - t0) > CACHE_RELEASE_MS))
            break;
    }
    const uint32_t ms = (to_ms_since_boot(get_absolute_time()) - t0);
    if ((!ok))
        printf("[rbfs] the fs cache stays in use (%lu ms)\n",
               (unsigned long)ms);
    else if ((ms > 0u))
        printf("[rbfs] fs cache released after %lu ms\n", (unsigned long)ms);
    usb_unlock();
    op_unlock();
}
bool rbfs_writable(const char *abs) {
    op_lock();
    usb_lock();
    const bool r = rbfs_writable_impl(abs);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_list(const char *abs, rbfs_entry_fn fn, void *user) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_list_impl(abs, fn, user);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_list_ex(const char *abs, rbfs_entry_ex_fn fn, void *user,
                        bool *truncated) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_list_ex_impl(abs, fn, user, truncated);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_stat(const char *abs, bool *is_dir, uint32_t *size) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_stat_impl(abs, is_dir, size);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_stat_ex(const char *abs, rbfs_st_t *st) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_stat_ex_impl(abs, st);
    usb_unlock();
    op_unlock();
    return r;
}
static void sys_write_done(bool ok) {
    rbfs_io_done(ok, (ok ? NULL : "write error"));
}
static rbfs_err_t rbfs_sys_write_at_impl(const char *abs, uint32_t off,
                                         uint8_t *src, uint32_t len) {
    if (((((abs[0] != 'S') || (abs[1] != ':')) || (abs[2] != '/')) ||
         (((off % 512u) || (len % 512u)) ||
          ((!len) || (((off % 4096u) + len) > 4096u)))))
        return RBFS_EINVAL;
    if ((!wait_idle(usbfat_busy)))
        return RBFS_EIO;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    for (;;) {
        uint32_t lba;
        // 待つ間にファイルが動くこともあるので、出すたびに引き直す
        if ((!sysdisk_file_lba((abs + 3), off, (&lba))))
            return RBFS_ENOENT;
        io_reset(NULL, 0);
        if (sysdisk_io(true, lba, (len / 512u), src, sys_write_done))
            break;
        rbfs_yield(); // ほかの読み書きが預けられている
        if (((to_ms_since_boot(get_absolute_time()) - t0) > WAIT_MS))
            return RBFS_EIO;
    }
    if ((!wait_io()))
        return RBFS_EIO;
    return ((rbfs_io.ok ? RBFS_OK : RBFS_EIO));
}
rbfs_err_t rbfs_sys_write_at(const char *abs, uint32_t off, uint8_t *src,
                             uint32_t len) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_sys_write_at_impl(abs, off, src, len);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_ra_open(const char *abs, rbfs_ra_t *h) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_ra_open_common(abs, h, false);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_ra_open_psram(const char *abs, rbfs_ra_t *h) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_ra_open_common(abs, h, true);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_ra_read(rbfs_ra_t *h, uint32_t off, uint8_t *dst,
                        uint32_t len) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_ra_read_impl(h, off, dst, len);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_ra_write(rbfs_ra_t *h, uint32_t off, const uint8_t *src,
                         uint32_t len) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_ra_write_impl(h, off, src, len);
    usb_unlock();
    op_unlock();
    return r;
}
void rbfs_ra_close(rbfs_ra_t *h) {
    op_lock();
    usb_lock();
    rbfs_ra_close_impl(h);
    usb_unlock();
    op_unlock();
}
void rbfs_ra_release(rbfs_ra_t *h) {
    op_lock();
    usb_lock();
    rbfs_ra_release_impl(h);
    usb_unlock();
    op_unlock();
}
rbfs_err_t rbfs_read(const char *abs, uint8_t *buf, uint32_t size,
                     uint32_t *got) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_read_impl(abs, buf, size, got);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_write_stream_begin(const char *abs, uint32_t size,
                                   uint32_t (*pull)(uint8_t *dst,
                                                    uint32_t max)) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_write_stream_begin_impl(abs, size, pull);
    usb_unlock();
    if (r)
        op_unlock();
    else
        ws_op_held = true;
    return r;
}
bool rbfs_write_stream_failed(void) {
    return (((ws_on && rbfs_io.done) && (!rbfs_io.ok)));
}
bool rbfs_write_stream_done(void) {
    return (((!ws_on) || rbfs_io.done));
}
rbfs_err_t rbfs_write_stream_end(void) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_write_stream_end_impl();
    usb_unlock();
    if (ws_op_held) {
        ws_op_held = false;
        op_unlock();
    }
    op_unlock();
    return r;
}
void rbfs_write_stream_cancel(void) {
    op_lock();
    usb_lock();
    rbfs_write_stream_cancel_impl();
    usb_unlock();
    if (ws_op_held) {
        ws_op_held = false;
        op_unlock();
    }
    op_unlock();
}
void rbfs_write_stream_request_cancel(void) {
    ws_cancel_req = true;
}
rbfs_err_t rbfs_write(const char *abs, const uint8_t *buf, uint32_t len) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_write_impl(abs, buf, len);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_delete(const char *abs) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_delete_impl(abs);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_mkdir(const char *abs) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_mkdir_impl(abs);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_set_attr(const char *abs, uint8_t attr) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_set_attr_impl(abs, attr);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_set_meta(const char *abs, uint8_t attr, uint32_t mtime,
                         uint32_t ctime, uint32_t atime) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_set_meta_impl(abs, attr, mtime, ctime, atime);
    usb_unlock();
    op_unlock();
    return r;
}
rbfs_err_t rbfs_rename(const char *abs_old, const char *abs_new) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_rename_impl(abs_old, abs_new);
    usb_unlock();
    op_unlock();
    return r;
}

static rbfs_err_t rbfs_drive_stat_impl(char letter, rbfs_drive_stat_t *out) {
    if (!out)
        return RBFS_EINVAL;
    memset(out, 0, sizeof *out);
    if (letter >= 'a' && letter <= 'z')
        letter = (char)(letter - 'a' + 'A');
    if (letter < 'A' || letter > 'Z')
        return RBFS_EINVAL;
    filer_drive_t d;
    if (!filer_drive_lookup(letter, &d))
        return RBFS_ENODEV;
    out->letter = letter;
    out->type = d.type;
    out->ready = d.ready;
    if (!d.ready)
        return RBFS_OK;
    if (d.type == FDRV_FAT_MSC && d.msc == USBFAT_SYS) {
        out->writable = true;
        out->total_bytes = (uint64_t)sysdisk_clusters() * 4096ULL;
        out->free_bytes = sysdisk_free_bytes();
        snprintf(out->fs_name, sizeof out->fs_name, "FAT12");
        snprintf(out->label, sizeof out->label, "SYSDISK");
        return RBFS_OK;
    }
    if (d.type == FDRV_ISO) {
        out->writable = false;
        snprintf(out->fs_name, sizeof out->fs_name, "ISO9660");
        return RBFS_OK;
    }
    char root[4] = {letter, ':', '/', '\0'};
    be_t b;
    rbfs_err_t e = pick(root, &b);
    if (e != RBFS_OK)
        return e;
    io_reset(NULL, 0);
    if (b.v) {
        out->writable = fs_writable(b.v);
        snprintf(out->fs_name, sizeof out->fs_name, "%s",
                 (d.type == FDRV_EXFAT) ? "exFAT" : "NTFS");
        const char *lb = fs_label(b.v);
        if (lb && lb[0])
            snprintf(out->label, sizeof out->label, "%.39s", lb);
        out->total_bytes = fs_total_bytes(b.v);
        if (!fs_free(b.v, rbfs_io_done))
            return RBFS_EIO;
        if (!wait_io_ms(30000u))
            return RBFS_EIO;
        if (!rbfs_io.ok)
            return map_why(rbfs_io.why);
        out->free_bytes = fs_free_result(b.v);
        return RBFS_OK;
    }
    out->writable = true;
    if (!usbfat_free(rbfs_io_done))
        return RBFS_EIO;
    if (!wait_io_ms(30000u))
        return RBFS_EIO;
    if (!rbfs_io.ok)
        return map_why(rbfs_io.why);
    out->total_bytes = usbfat_total_result();
    out->free_bytes = usbfat_free_result();
    const uint8_t fb = usbfat_fat_bits();
    if (fb == 12u || fb == 16u || fb == 32u)
        snprintf(out->fs_name, sizeof out->fs_name, "FAT%u", (unsigned)fb);
    else
        snprintf(out->fs_name, sizeof out->fs_name, "FAT");
    return RBFS_OK;
}

rbfs_err_t rbfs_drive_stat(char letter, rbfs_drive_stat_t *out) {
    op_lock();
    usb_lock();
    const rbfs_err_t r = rbfs_drive_stat_impl(letter, out);
    usb_unlock();
    op_unlock();
    return r;
}
