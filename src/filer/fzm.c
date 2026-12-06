// ファイラーの ZMODEM（2026-10-16）。説明は fzm.h。フラッシュ。
// - 送受信の決まりは zmodem.c。ここは口を用意する: UART は uartraw.c（割り込みで環へ、printf は止める）、ファイルは rbfs（FAT・exFAT・NTFS、
//   中で app_yield して待つ）、送る中身は 4MB までなら PSRAM に丸ごと持ち、それを越えるものは送りながら機器から読む（2026-10-29）
// - 走らせるのは開始後の長い仕事（filer_work -> fzm_work）。Ruby と同じく、終わるまで戻らず、待つ間は app_yield（映像・USB・キー・ウォッチドッグ）。
//   受け取りの環が埋まらないよう、データが続いていても 12ms ごとに譲る
// - 間は FB を隠す（フラッシュのコードと PSRAM の書き込みをアプリ時間の外で使うため。Ruby の M と同じ作法）
// - 受け取る側は受け場を 4096 バイトと知らせる: 送り手（sz）は 4096 バイトごとに止まって返事を待つので、ハードのフロー制御が無くても環（8KB）があふれない
#include "fzm.h"
#include "zmodem.h"
#include "input/uartraw.h"
#include "fs/fsvol.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

void app_yield(void);

#define RX_RING 8192u
#define TX_RING 4096u
#define RX_BUF 4096u // 送り手に知らせる受け場
#define FILE_MAX (4u * 1024u * 1024u)
#define YIELD_US 12000u

enum { FZ_WANT = 1, FZ_RUN, FZ_DONE };

typedef struct {
    uint8_t st;
    bool send, ok, fb_was;
    volatile bool cancel;
    char cwd[264], abs[264], name[132];
    uint32_t size, mtime; // 送るファイル・受け取っているファイル
    uint32_t done, total;
    uint32_t t0_ms, last_yield;
    int files;
    uint8_t *file;
    uint32_t cap; // 中身（PSRAM。4MB まで）
    rbfs_ra_t ra;
    bool ra_open; // 4MB を越える送信は、機器から好きな位置で読む（2026-10-29）
    uint8_t *rx, *tx;
    uint32_t tx_cap; // 送信環の大きさ（SRAM が細いときは小さくする）
    void *work;
    char msg[96];
} fz_t;
static fz_t
    *F; // 動いている間だけ（ファイラーのアリーナ。SRAM の .bss を増やさない）

static uint32_t ms_now(void) {
    return to_ms_since_boot(get_absolute_time());
}
static void yield_now(void) {
    app_yield();
    F->last_yield = time_us_32();
}
static void maybe_yield(void) {
    if (((time_us_32() - F->last_yield) >= YIELD_US))
        yield_now();
}

// ---- zmodem.c への口 ----
static int io_getc(void *u, unsigned ms) {
    (void)u;
    const uint32_t t0 = ms_now();
    for (;;) {
        const int c = uartraw_getc();
        if ((c >= 0)) {
            maybe_yield();
            return c;
        }
        if (F->cancel)
            return ZM_CANCEL;
        if (((ms_now() - t0) >= ms))
            return ZM_TIMEOUT;
        yield_now();
    }
}
static void io_put(void *u, const uint8_t *p, unsigned n) {
    (void)u;
    const uint32_t t0 = ms_now();
    while (n) {
        const unsigned k = uartraw_put(p, n);
        p += k;
        n -= k;
        if (n) {
            if ((F->cancel || ((ms_now() - t0) > 5000u)))
                return;
            yield_now();
        } // 環がいっぱい: 割り込みが出す間に譲る
    }
    maybe_yield();
}
static void io_flush(void *u) {
    (void)u;
    const uint32_t t0 = ms_now();
    while (((!uartraw_tx_idle()) && ((ms_now() - t0) < 5000u)))
        yield_now();
}
static bool io_ready(void *u) {
    (void)u;
    return ((uartraw_rx_avail() != 0));
}

static void join(char *out, unsigned n, const char *dir, const char *name) {
    const size_t l = strlen(dir);
    snprintf(out, n, "%s%s%s", dir, ((l && (dir[(l - 1)] == '/')) ? "" : "/"),
             name);
}

static void free_file(void) {
    if (F->file) {
        app_free_psram(F->file);
        F->file = NULL;
        F->cap = 0;
    }
}

static int rx_open(void *u, const char *name, uint32_t size, uint32_t mtime,
                   const char **why) {
    (void)u;
    const char *b = name; // 送り手のフォルダは捨てて、名前だけ
    for (const char *p = name; (*p); (p++))
        if ((((*p) == '/') || ((*p) == '\\')))
            b = ((p + 1));
    if ((((!(*b)) || (!strcmp(b, "."))) || (!strcmp(b, "..")))) {
        *why = "bad file name";
        return 1;
    }
    if ((size > FILE_MAX)) {
        *why = "too large (4 MB at most)";
        return 1;
    }
    free_file();
    F->file = app_alloc_psram((size ? size : 1u), 4, "zmodem file");
    if ((!F->file)) {
        // 連続した空きが足りない: exFAT・NTFS のキャッシュ（2MB、真ん中に残っていることがある）を返して取り直す
        // （2026-12-06。次にボリュームを開くとき上の端から取り直す）
        fs_cache_release();
        F->file = app_alloc_psram((size ? size : 1u), 4, "zmodem file");
    }
    if ((!F->file)) {
        *why = "no memory";
        return -1;
    }
    F->cap = ((size ? size : 1u));
    snprintf(F->name, sizeof F->name, "%s", b);
    F->size = size;
    F->mtime = mtime;
    F->done = 0;
    F->total = size;
    F->t0_ms = ms_now();
    return 0;
}
static bool rx_data(void *u, uint32_t pos, const uint8_t *p, unsigned n) {
    (void)u;
    if (((!F->file) || ((pos + n) > F->cap)))
        return false;
    memcpy((F->file + pos), p,
           n); // PSRAM（FB を隠しているので、アプリ時間の外でも書いてよい）
    return true;
}
static bool rx_close(void *u, uint32_t len, const char **why) {
    (void)u;
    join(F->abs, sizeof F->abs, F->cwd, F->name);
    const rbfs_err_t e = rbfs_write(F->abs, F->file, len);
    if (e) {
        *why = rbfs_strerror(e);
        return false;
    }
    if (F->mtime)
        (void)rbfs_set_meta(
            F->abs, 0xFF, F->mtime, 0,
            0); // 送り手の書いた日時を残す（属性・作った日時はそのまま）
    free_file();
    F->files++;
    return true;
}
static int tx_read(void *u, uint32_t pos, uint8_t *p, unsigned n) {
    (void)u;
    if ((pos > F->size))
        return -1;
    if ((n > (F->size - pos)))
        n = ((F->size - pos));
    if (F->ra_open)
        return (((rbfs_ra_read((&F->ra), pos, p, n) == RBFS_OK)
                     ? (int)n
                     : -1)); // 4MB を越えるもの
    memcpy(p, (F->file + pos), n);
    return (int)n;
}
static void progress(void *u, uint32_t done, uint32_t total) {
    (void)u;
    F->done = done;
    F->total = total;
}

// ---- 始め・終わり ----
static bool start(const char **why) {
    if (F) {
        *why = "busy";
        return false;
    }
    // 置き場（合わせて約 14.6KB）は上の端から（2026-11-01）。下から取ると作業場だけが空きの後ろにはみ出して挟まり、一覧の置き場を返しても
    // NTFS の書き込みの作業場（43KB）が入らず、NTFS への受け取りが Input/output error になった
    F = app_alloc_high(sizeof *F, 4, "zmodem");
    if ((!F)) {
        *why = "no memory";
        return false;
    }
    memset(F, 0, sizeof *F);
    F->rx = app_alloc_high(RX_RING, 4, "zmodem rx");
    // 送るのは ACK など小さいもの（受信では 1KB も要らない）。SRAM が分断されていても転送を始められるよう、
    // 4KB が取れなければ 2KB・1KB へ落とす（2026-11-10。S:/bin への ZPUT が 4KB を取れず失敗した）
    static const uint32_t tx_sizes[] = {TX_RING, ((TX_RING / 2u)),
                                        ((TX_RING / 4u))};
    for (unsigned i = 0;
         ((i < (sizeof tx_sizes / sizeof tx_sizes[0])) && (!F->tx)); (i++)) {
        F->tx = app_alloc_high(tx_sizes[i], 4, "zmodem tx");
        if (F->tx)
            F->tx_cap = tx_sizes[i];
    }
    F->work = app_alloc_high(zm_work_size(), 4, "zmodem work");
    if ((((!F->rx) || (!F->tx)) || (!F->work))) {
        if (F->rx)
            app_free(F->rx);
        if (F->tx)
            app_free(F->tx);
        if (F->work)
            app_free(F->work);
        app_free(F);
        F = NULL;
        *why = "no memory";
        return false;
    }
    F->fb_was = vga_fb_visible();
    vga_set_fb_visible(false);
    F->t0_ms = ms_now();
    F->st = FZ_WANT;
    fzm_want = true;
    return true;
}

bool fzm_start_receive(const char *cwd, const char **why) {
    if ((!start(why)))
        return false;
    snprintf(F->cwd, sizeof F->cwd, "%s", cwd);
    return true;
}

bool fzm_start_send(const char *abs, const char *name, uint32_t size,
                    uint32_t mtime, const char **why) {
    if ((!start(why)))
        return false;
    F->send = true;
    snprintf(F->abs, sizeof F->abs, "%s", abs);
    snprintf(F->name, sizeof F->name, "%s", name);
    F->size = size;
    F->mtime = mtime;
    F->total = size;
    return true;
}

bool fzm_active(void) {
    return ((F != NULL));
}
void fzm_cancel(void) {
    if (F)
        F->cancel = true;
}

void fzm_status(char *buf, unsigned n) {
    if ((!F)) {
        if (n)
            buf[0] = 0;
        return;
    }
    if ((F->st == FZ_DONE)) {
        snprintf(buf, n, "ZMODEM: %s", F->msg);
        return;
    }
    if (((((!F->send) && (!F->total)) && (!F->done)) && (!F->name[0]))) {
        snprintf(
            buf, n,
            "ZMODEM: waiting for the PC (scripts/zm.sh put FILE ...)  ESC: stop");
        return;
    }
    if ((F->send && (!F->done))) {
        snprintf(
            buf, n,
            "ZMODEM: waiting for the PC (scripts/zm.sh get)  %s  ESC: stop",
            F->name);
        return;
    }
    const uint32_t ms = ((ms_now() - F->t0_ms));
    const unsigned kbs =
        ((ms ? (unsigned)((((uint64_t)F->done * 1000u) / 1024u) / ms) : 0u));
    snprintf(buf, n, "ZMODEM: %s %.32s  %lu / %lu KB  %u KB/s  ESC: stop",
             (F->send ? "sending" : "receiving"), F->name,
             (unsigned long)(F->done / 1024u),
             (unsigned long)(F->total / 1024u), kbs);
}

bool fzm_result(bool *ok, bool *received, char *text, unsigned n) {
    if (((!F) || (F->st != FZ_DONE)))
        return false;
    *ok = F->ok;
    *received = (((!F->send) && (F->files > 0)));
    snprintf(text, n, "ZMODEM: %s", F->msg);
    if (F->fb_was)
        vga_set_fb_visible(true);
    free_file();
    app_free(F->rx);
    app_free(F->tx);
    app_free(F->work);
    app_free(F);
    F = NULL;
    return true;
}

volatile bool fzm_want;
void fzm_work(void) {
    fzm_want = false;
    if (((!F) || (F->st != FZ_WANT)))
        return;
    F->st = FZ_RUN;
    F->last_yield = time_us_32();
    if (F->send) { // 送るファイルを先に用意する（printf を止める前に。読めなければ始めない）
        if ((F->size >
             FILE_MAX)) { // 4MB を越える: 丸ごと持たず、送りながら機器から読む（2026-10-29）
            const rbfs_err_t e = rbfs_ra_open(F->abs, (&F->ra));
            if (e) {
                snprintf(F->msg, sizeof F->msg, "could not open %.40s (%s)",
                         F->name, rbfs_strerror(e));
                F->st = FZ_DONE;
                return;
            }
            F->ra_open = true;
        } else {
            F->file =
                app_alloc_psram((F->size ? F->size : 1u), 4, "zmodem file");
            if ((!F->file)) {
                snprintf(F->msg, sizeof F->msg, "no memory for %.40s", F->name);
                F->st = FZ_DONE;
                return;
            }
            F->cap = ((F->size ? F->size : 1u));
            uint32_t got = 0;
            const rbfs_err_t e =
                ((F->size ? rbfs_read(F->abs, F->file, F->size, (&got))
                          : RBFS_OK));
            if ((e || (got != F->size))) {
                snprintf(F->msg, sizeof F->msg, "could not read %.40s (%s)",
                         F->name, (e ? rbfs_strerror(e) : "short"));
                F->st = FZ_DONE;
                return;
            }
        }
    }
    printf(
        "[zmodem] %s %s: the console turns into the transfer line (printf is off until it ends)\n",
        (F->send ? "send" : "receive"), (F->send ? F->abs : F->cwd));
    if ((!uartraw_begin(F->rx, RX_RING, F->tx, F->tx_cap))) {
        if (F->ra_open) {
            rbfs_ra_close((&F->ra));
            F->ra_open = false;
        }
        snprintf(F->msg, sizeof F->msg, "the console UART is in use");
        F->st = FZ_DONE;
        return;
    }
    const zm_io_t io = {.u = NULL,
                        .getc = io_getc,
                        .put = io_put,
                        .flush = io_flush,
                        .rx_ready = io_ready,
                        .rx_open = rx_open,
                        .rx_data = rx_data,
                        .rx_close = rx_close,
                        .tx_read = tx_read,
                        .progress = progress,
                        .rx_buf = RX_BUF};
    const uint32_t t0 = ms_now();
    int rc;
    if (F->send) {
        F->t0_ms = t0;
        rc = zm_send((&io), F->work, F->name, F->size, F->mtime, F->msg,
                     sizeof F->msg);
        F->ok = ((rc == 0));
        if (F->ra_open) {
            rbfs_ra_close((&F->ra));
            F->ra_open = false;
        }
    } else {
        rc = zm_receive((&io), F->work, F->msg, sizeof F->msg);
        F->ok = ((rc > 0));
    }
    io_flush(NULL);
    // 相手の端末が後始末を送ってくることがある（"OO"・CAN）: 少し待って捨ててから戻す
    for (uint32_t t = ms_now(); ((ms_now() - t) < 300u);) {
        while ((uartraw_getc() >= 0)) {
        }
        yield_now();
    }
    const uint32_t ovf = uartraw_rx_overflow;
    uartraw_end();
    const uint32_t ms = ((ms_now() - t0));
    printf("[zmodem] %s in %lu ms (%s, ring overflow %lu)\n", F->msg,
           (unsigned long)ms, (F->ok ? "ok" : "failed"), (unsigned long)ovf);
    F->st = FZ_DONE;
}
