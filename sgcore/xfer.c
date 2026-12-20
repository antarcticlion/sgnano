// シリアル越しのファイル転送（2026-12-20）。ZMODEM の決まりは本体と同じ
// src/filer/zmodem.c で、ここは UART とファイルの口を用意する。
// 本体（fzm.c）は中身を丸ごと PSRAM に貯めるが、sgcore は SRAM だけのことも
// あるので、16KB の環を通して届いたそばから書く。前からある同じ名前のファイル
// は、全部届いて書き終わるまで元のまま（usbfat の書く順番の決まり）
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include "filer/zmodem.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"

#define RING 16384u  // 2 のべき乗
// 送り手に知らせる受け場（受け取りの環 8KB の半分）。lrzsz の sz はこれを見ず、
// -w 4096 を付けたときだけ待つ
#define WINDOW 4096u
#define STALL_US 20000000u // 書き込みがこれだけ進まなければあきらめる

typedef struct {
    char dir[256], path[300], why[80];
    uint32_t size, mtime, files, bytes;
    volatile uint32_t head, tail; // 環の通し番号。head = 届いた、tail = 書いた
    bool writing, ra_open, started;
    uint8_t txb[256]; // 1 字ずつ来る送りをまとめる
    unsigned txn;
    rbfs_ra_t ra;
    uint8_t ring[RING];
} xfer_t;
static xfer_t *X;

// ---- UART の口 ----
static void tx_flush(void) {
    if (X->txn)
        con_raw_put(X->txb, X->txn);
    X->txn = 0;
}
static int io_getc(void *u, unsigned ms) {
    (void)u;
    if (((X->txn) && (!con_raw_avail())))
        tx_flush(); // 返事を待つ前に
    const uint64_t until = ((mb_now_us() + ((uint64_t)ms * 1000u)));
    for (;;) {
        const int c = con_raw_getc();
        if ((c >= 0)) {
            // 相手がまだ ZMODEM を始めていなければ、手で打った Ctrl-C でやめる
            if (((c == 0x03) && (!X->started)))
                return ZM_CANCEL;
            return c;
        }
        // 抜けた字がある: 小包を壊れたものとして、送り直してもらう
        if (((c == -2) || (mb_now_us() >= until)))
            return ZM_TIMEOUT;
        (void)mb_sleep_us(200);
    }
}
static void io_put(void *u, const uint8_t *p, unsigned n) {
    (void)u;
    while ((n--)) {
        X->txb[(X->txn++)] = (*(p++));
        if ((X->txn == sizeof X->txb))
            tx_flush();
    }
}
static void io_flush(void *u) {
    (void)u;
    tx_flush();
    con_raw_flush();
}
static bool io_ready(void *u) {
    (void)u;
    return con_raw_avail();
}

// ---- 受け取り ----
// 書く側（disk のタスク）が引き取る。0 = まだ無い
static uint32_t rx_pull(uint8_t *dst, uint32_t max) {
    uint32_t n = ((X->head - X->tail));
    __asm volatile("dmb");
    const uint32_t at = ((X->tail % RING));
    if ((n > max))
        n = max;
    if ((n > (RING - at)))
        n = ((RING - at));
    memcpy(dst, (X->ring + at), n);
    __asm volatile("dmb");
    X->tail += n;
    return n;
}
static void keep_why(const char *s) {
    snprintf(X->why, sizeof X->why, "%s", s);
}
static void rx_abort(void) {
    if ((!X->writing))
        return;
    X->writing = false;
    rbfs_write_stream_cancel();
}
static int rx_open(void *u, const char *name, uint32_t size, uint32_t mtime,
                   const char **why) {
    (void)u;
    X->started = true;
    const char *b = name; // 送り手のフォルダは捨てて、名前だけ
    for (const char *p = name; (*p); (p++))
        if ((((*p) == '/') || ((*p) == '\\')))
            b = ((p + 1));
    const size_t l = strlen(X->dir);
    const int k = snprintf(X->path, sizeof X->path, "%s%s%s", X->dir,
                           ((l && (X->dir[(l - 1u)] == '/')) ? "" : "/"), b);
    if (((((!(*b)) || (!strcmp(b, "."))) || (!strcmp(b, ".."))) ||
         ((k < 0) || ((unsigned)k > 255u)))) {
        *why = "bad file name";
        return 1;
    }
    X->size = size;
    X->mtime = mtime;
    X->head = ((X->tail = 0));
    if ((!size)) // 空のファイルは閉じるときに作る
        return 0;
    rbfs_drive_stat_t d;
    if (((rbfs_drive_stat(X->path[0], (&d)) == RBFS_OK) &&
         (size > d.free_bytes))) {
        *why = "not enough free space";
        return -1;
    }
    const rbfs_err_t e = rbfs_write_stream_begin(X->path, size, rx_pull);
    if (e) {
        keep_why(rbfs_strerror(e));
        *why = X->why;
        return -1;
    }
    X->writing = true;
    return 0;
}
static bool rx_data(void *u, uint32_t pos, const uint8_t *p, unsigned n) {
    (void)u;
    if (((!X->writing) || ((pos != X->head) || ((pos + n) > X->size))))
        return false;
    uint32_t seen = X->tail;
    uint64_t t0 = mb_now_us();
    while (n) {
        if (rbfs_write_stream_failed()) {
            const rbfs_err_t e = rbfs_write_stream_end();
            X->writing = false;
            const char *w = rbfs_last_why();
            keep_why((w ? w : rbfs_strerror(e)));
            return false;
        }
        uint32_t k = ((RING - (X->head - X->tail)));
        if ((!k)) { // 書くのを待つ（S: は 4KB に約 50ms）
            app_wait_files();
            if ((X->tail != seen)) {
                seen = X->tail;
                t0 = mb_now_us();
            } else if (((mb_now_us() - t0) > STALL_US)) {
                keep_why("the drive stopped taking data");
                return false;
            }
            continue;
        }
        const uint32_t at = ((X->head % RING));
        if ((k > n))
            k = n;
        if ((k > (RING - at)))
            k = ((RING - at));
        memcpy((X->ring + at), p, k);
        __asm volatile("dmb");
        X->head += k;
        p += k;
        n -= k;
    }
    return true;
}
static bool rx_close(void *u, uint32_t len, const char **why) {
    (void)u;
    rbfs_err_t e;
    if ((len != X->size)) {
        rx_abort();
        *why = "shorter than its size";
        return false;
    }
    if (X->writing) {
        X->writing = false;
        e = rbfs_write_stream_end();
    } else
        e = rbfs_write(X->path, (const uint8_t *)"", 0);
    if (e) {
        const char *w = rbfs_last_why();
        keep_why((w ? w : rbfs_strerror(e)));
        *why = X->why;
        return false;
    }
    if (X->mtime) // 送り手の書いた日時を残す
        (void)rbfs_set_meta(X->path, 0xFF, X->mtime, 0, 0);
    X->files++;
    X->bytes += len;
    return true;
}

// ---- 送り ----
static int tx_read(void *u, uint32_t pos, uint8_t *p, unsigned n) {
    (void)u;
    X->started = true;
    if ((pos > X->size))
        return -1;
    if ((n > (X->size - pos)))
        n = ((X->size - pos));
    if ((!n))
        return 0;
    return (((rbfs_ra_read((&X->ra), pos, p, n) == RBFS_OK) ? (int)n : -1));
}

static const zm_io_t zio = {.getc = io_getc,
                            .put = io_put,
                            .flush = io_flush,
                            .rx_ready = io_ready,
                            .rx_open = rx_open,
                            .rx_data = rx_data,
                            .rx_close = rx_close,
                            .tx_read = tx_read,
                            .rx_buf = WINDOW};

static bool run(bool send, const char *path, char *msg, unsigned n) {
    void *work = app_alloc(zm_work_size(), 8, "zmodem work");
    xfer_t *x = app_alloc(sizeof *x, 8, "zmodem");
    bool ok = false;
    if (((!work) || (!x))) {
        snprintf(msg, n, "no memory");
        goto out;
    }
    memset(x, 0, sizeof *x);
    rbfs_st_t st = {0};
    if (send) {
        rbfs_err_t e = rbfs_stat_ex(path, (&st));
        if (((!e) && st.is_dir))
            e = RBFS_EISDIR;
        if (((!e) && st.size)) {
            e = rbfs_ra_open(path, (&x->ra));
            x->ra_open = (!e);
        }
        if (e) {
            snprintf(msg, n, "%s: %s", path, rbfs_strerror(e));
            goto out;
        }
        x->size = st.size;
    } else
        snprintf(x->dir, sizeof x->dir, "%s", path);
    con_raw_begin(); // ここから UART はこのタスクのもの。1 度に 1 つ
    X = x;
    const uint64_t t0 = mb_now_us();
    if (send)
        ok = ((zm_send((&zio), work, rb_path_base(path), st.size, st.mtime,
                       msg, n) == 0));
    else {
        ok = ((zm_receive((&zio), work, msg, n) > 0));
        rx_abort();
    }
    tx_flush();
    con_raw_flush();
    // 相手が後始末の字（"OO"・CAN）を送ってくることがある。静まるまで捨てる
    for (uint64_t q = ((mb_now_us() + 200000u)); (mb_now_us() < q);) {
        if ((con_raw_getc() >= 0))
            q = ((mb_now_us() + 200000u));
        else
            (void)mb_sleep_us(1000);
    }
    const uint32_t ms = (uint32_t)((mb_now_us() - t0) / 1000u);
    const size_t l = strlen(msg);
    if (((!ok) && (x->why[0] && (!strstr(msg, x->why)))))
        snprintf((msg + l), (n - l), " (%s)", x->why);
    printf("[zmodem] %s in %u ms (%s)\n", msg, (unsigned)ms,
           (ok ? "ok" : "failed"));
    X = NULL;
    con_raw_end();
    if (x->ra_open)
        rbfs_ra_close((&x->ra));
out:
    if (x)
        app_free(x);
    if (work)
        app_free(work);
    return ok;
}
bool xfer_receive(const char *dir, char *msg, unsigned n) {
    rbfs_st_t st;
    rbfs_err_t e = rbfs_stat_ex(dir, (&st));
    if (((!e) && (!st.is_dir)))
        e = RBFS_ENOTDIR;
    if (e) {
        snprintf(msg, n, "%s: %s", dir, rbfs_strerror(e));
        return false;
    }
    return run(false, dir, msg, n);
}
bool xfer_send(const char *path, char *msg, unsigned n) {
    return run(true, path, msg, n);
}
