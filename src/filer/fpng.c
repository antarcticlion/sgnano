// ファイラーの PNG ビュアー（2026-10-05）。SRAM に置く（USB の完了コールバックと、開始後の解読で動く）。
//
// 流れ: USB から読む（usbfat_stream。完了コールバックが SRAM のリングへ写す。リングが詰まったら読み出しを止める）
//   -> 開始後に filer_work から png_decode_stream で解読（入力が尽きたら app_yield で1フレームぶん回して待つ）
//   -> 行を縦横比を保って 640x480 に収まるように縮め（広げ）、FB の1行（左右の余白は黒）にして出力の待ち行列へ
//   -> アプリ時間に fpng_app_time が待ち行列の行を FB へ書く。
// 【2026-10-23】メモリの置き場（ユーザー指示）: SRAM は読み込みの一時置き場（入力のリング）だけ。解読の作業場（窓 32KB を含む約 64KB）と
// 出力の待ち行列（15KB）は PSRAM（キャッシュを通る窓）に取る。FB を表示したままアプリ時間の外で PSRAM を読み書きするので、解読の間は
// Ruby と同じく取得の間アプリのコアを待たせる（render_park_on）。使う前にキャッシュの古い行を捨て、返す前に書き戻して捨てる
// FB の行は上から順に書く（画像より上の余白・下の余白は黒）。表示したまま書くので、上から順に入れ替わって見える。
// 縮め方は pngview.c と同じ（縮めるときは範囲の平均、広げるときは最も近い画素）。
#include "filer/fview.h"
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "image/png.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "video/vga.h"
#include "app/app.h"
#include "video/video.h"
#include "input/usbkbd.h"
#include "video/render.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define OUT_W VGA_H_ACTIVE
#define OUT_H VGA_V_ACTIVE
// メモリ: SRAM はリング 32KB（+ usbfat の読み出しの受け場 16KB）。PSRAM に解読 約 64KB（窓 32KB を含む）+ 出力の行 15KB
#define RING_MAX                                                               \
    (32u *                                                                     \
     1024u) // 入力の環: 空きに合わせて RING_MAX〜RING_MIN（2026-10-31。exFAT・NTFS の読み出しの受け場 32KB と並べて取れるように）
#define RING_MIN (20u * 1024u)
#define RING_LEAVE                                                             \
    (34u *                                                                     \
     1024u) // 環を取ったあと、読み出しの受け場（fs の 32KB・FAT の 34KB）のために残す
#define RING_BYTES P.ring_bytes
#define RING_ROOM                                                              \
    (16u *                                                                     \
     1024u) // 1回の読み出しの最大（usbfat_chunk_limit）。これだけ空いていなければ止める
#define OUTQ_ROWS 12u
#define FLUSH_ROWS                                                             \
    16u // 1フレームのアプリ時間に FB へ書く行の上限（1行 1280B、約 21µs）
#define FLUSH_MIN_US                                                           \
    150u // アプリ時間の残りがこれより少なければ書かない（次のフレームへ）
#define YIELD_US                                                               \
    30000u // 解読がこれより長く続いたら1フレーム回す（キー・表示・USB を止めない）。
        // 【2026-10-09】100ms に広げても、出力の待ち行列（12 行）が埋まって FB への書き込みを待つだけで速くならなかった
#define PUMP_US                                                                \
    2000u // 解読の途中でも、これごとに USB の処理だけ進める（次の読み出しを早く出す）

enum { S_IDLE, S_OPEN, S_DECODE, S_FLUSH };
static struct {
    volatile int state;
    // 入力のリング（head / tail は通算のバイト数）
    uint8_t *ring;
    uint32_t ring_bytes; // 取れた環の大きさ（RING_MIN〜RING_MAX、4KB 単位）
    volatile uint32_t head, tail;
    volatile bool started, ended, ended_ok, paused;
    volatile uint32_t size;
    volatile bool abort;
    // 縮め方
    uint32_t w, h, ow, oh, ox, oy;
    uint32_t *acc, acc_rows, acc_y;
    bool acc_on;
    uint16_t *xs, *xn;
    uint8_t *hrow;
    uint8_t *work;
    uint32_t work_bytes;
    // 出力の待ち行列（FB の1行 = 640 画素）
    uint16_t *outq;
    volatile uint32_t oq_w, oq_r; // 通算の行数
    uint32_t next_y;              // 次に FB へ書く行
    bool decoded; // 解読が終わった（成否に関わらず。あとは残りを書くだけ）
    const char *err;
    uint32_t t0, last_yield, last_pump, rows_in;
    uint32_t wait_in_us, wait_out_us, yields, yield_us, pump_us,
        row_us; // 内訳（入力を待った・出力の待ち行列を待った時間、1フレーム回した回数）
    uint16_t *
        fb; // 描く FB のページ（開いたときの書き込みページ。途中で F7 を押しても変えない）
    png_info_t info;
} P;

bool fpng_active(void) {
    return ((P.state != S_IDLE));
}

// ---- USB からの入力（完了コールバックの中から呼ばれる）----
static void s_start(uint32_t size) {
    P.size = size;
    P.started = true;
}
static int s_data(const uint8_t *p, uint32_t n) {
    if (P.abort)
        return 0;
    uint32_t free = ((RING_BYTES - (P.head - P.tail)));
    if ((n > free))
        n = free; // 起きないはず（RING_ROOM 空いていなければ止めている）
    const uint32_t at = ((P.head % RING_BYTES)),
                   first = ((((RING_BYTES - at) < n) ? (RING_BYTES - at) : n));
    memcpy((P.ring + at), p, first);
    memcpy(P.ring, (p + first), (n - first));
    P.head += n;
    if (((RING_BYTES - (P.head - P.tail)) < RING_ROOM)) {
        P.paused = true;
        return 2;
    } // 次の読み出しが入らない
    return 1;
}
static void s_end(bool ok) {
    P.ended_ok = ok;
    P.ended = true;
}
static const usbfat_stream_t stream_cb = {s_start, s_data, s_end};

// 1フレームぶん回す（入力を待つ・出力を書いてもらう・キーを読む）
static void yield(void) {
    const uint32_t t = time_us_32();
    P.last_yield = t;
    app_yield();
    P.yields++;
    P.last_yield = time_us_32();
    P.yield_us += ((P.last_yield - t));
}

// png_decode_stream の読む関数: リングから写す。空なら1フレームずつ回して待つ
static uint32_t rd(void *u, uint8_t *dst, uint32_t max) {
    (void)u;
    for (;;) {
        const uint32_t avail = ((P.head - P.tail));
        if (avail) {
            const uint32_t n = (((avail < max) ? avail : max));
            const uint32_t at = ((P.tail % RING_BYTES)),
                           first = ((((RING_BYTES - at) < n) ? (RING_BYTES - at)
                                                             : n));
            memcpy(dst, (P.ring + at), first);
            memcpy((dst + first), P.ring, (n - first));
            P.tail += n;
            if ((P.paused && ((RING_BYTES - (P.head - P.tail)) >= RING_ROOM))) {
                P.paused = false;
                fsrc_resume();
            }
            return n;
        }
        if ((P.ended || P.abort))
            return 0;
        const uint32_t t = time_us_32();
        yield();
        P.wait_in_us += ((time_us_32() - t));
    }
}

// ---- 縮めて出力の待ち行列へ ----
static uint16_t *outq_slot(uint32_t k) {
    return ((P.outq + ((k % OUTQ_ROWS) * OUT_W)));
}

// 出力の1行（横を合わせた RGB888 の hrow）を待ち行列へ。いっぱいなら1フレームずつ回して書いてもらう
static void put_row(const uint8_t *rgb) {
    if (((P.oq_w - P.oq_r) >= OUTQ_ROWS)) {
        const uint32_t t = time_us_32();
        while (((P.oq_w - P.oq_r) >= OUTQ_ROWS)) {
            if (P.abort)
                return;
            yield();
        }
        P.wait_out_us += ((time_us_32() - t));
    }
    uint16_t *d = outq_slot(P.oq_w);
    memset(d, 0, (P.ox * 2u));
    for (uint32_t x = 0; (x < P.ow); (x++))
        d[(P.ox + x)] = RGB((rgb[(x * 3)] >> 3), (rgb[((x * 3) + 1)] >> 3),
                            (rgb[((x * 3) + 2)] >> 3));
    memset(((d + P.ox) + P.ow), 0, (((OUT_W - P.ox) - P.ow) * 2u));
    P.oq_w++;
}

static void hscale(const uint8_t *src, uint8_t *dst) {
    for (uint32_t x = 0; (x < P.ow); (x++)) {
        const uint8_t *p = ((src + (P.xs[x] * 3u)));
        const uint32_t n = P.xn[x];
        if ((n == 1u)) {
            dst[(x * 3)] = p[0];
            dst[((x * 3) + 1)] = p[1];
            dst[((x * 3) + 2)] = p[2];
            continue;
        }
        uint32_t r = 0, g = 0, b = 0;
        for (uint32_t i = 0; (i < n); (i++), (p += 3)) {
            r += p[0];
            g += p[1];
            b += p[2];
        }
        dst[(x * 3)] = (uint8_t)(r / n);
        dst[((x * 3) + 1)] = (uint8_t)(g / n);
        dst[((x * 3) + 2)] = (uint8_t)(b / n);
    }
}

static void acc_flush(void) {
    if ((!P.acc_on))
        return;
    for (uint32_t x = 0; (x < P.ow); (x++)) {
        const uint32_t n = ((P.xn[x] * P.acc_rows));
        for (unsigned c = 0; (c < 3); (c++))
            P.hrow[((x * 3) + c)] = (uint8_t)(P.acc[((x * 3) + c)] / n);
    }
    P.acc_on = false;
    put_row(P.hrow);
}

static void on_row(uint32_t y, const uint8_t *rgb, void *user) {
    (void)user;
    if (P.abort)
        return;
    const uint32_t tr = time_us_32();
    P.rows_in++;
    if ((P.oh <= P.h)) { // 縦を縮める: 同じ出力行に入る元の行の和を溜める
        const uint32_t oy = (((y * P.oh) / P.h));
        if ((P.acc_on && (oy != P.acc_y)))
            acc_flush();
        if ((!P.acc_on)) {
            memset(P.acc, 0, ((P.ow * 3u) * sizeof P.acc[0]));
            P.acc_rows = 0;
            P.acc_y = oy;
            P.acc_on = true;
        }
        // 【2026-10-09】足す画素の数（1344 -> 640 なら 2 か 3）ごとに分けて、内側のループを無くす
        uint32_t *a = P.acc;
        for (uint32_t x = 0; (x < P.ow); (x++), (a += 3)) {
            const uint8_t *p = ((rgb + (P.xs[x] * 3u)));
            switch (P.xn[x]) {
            case 1:
                a[0] += p[0];
                a[1] += p[1];
                a[2] += p[2];
                break;
            case 2:
                a[0] += ((p[0] + p[3]));
                a[1] += ((p[1] + p[4]));
                a[2] += ((p[2] + p[5]));
                break;
            case 3:
                a[0] += (((p[0] + p[3]) + p[6]));
                a[1] += (((p[1] + p[4]) + p[7]));
                a[2] += (((p[2] + p[5]) + p[8]));
                break;
            default: {
                uint32_t r = 0, g = 0, b = 0;
                for (uint32_t i = P.xn[x]; i; (i--), (p += 3)) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
                a[0] += r;
                a[1] += g;
                a[2] += b;
            }
            }
        }
        P.acc_rows++;
    } else { // 縦を広げる: 同じ行を何度も出す
        hscale(rgb, P.hrow);
        const uint32_t y0 = (((y * P.oh) / P.h)),
                       y1 = ((((y + 1u) * P.oh) / P.h));
        for (uint32_t oy = y0; ((oy < y1) && (oy < P.oh)); (oy++))
            put_row(P.hrow);
    }
    const uint32_t now = time_us_32();
    P.row_us += ((now - tr)); // 縮小と色変換（put_row の待ちも入る）
    if (((now - P.last_yield) > YIELD_US))
        yield(); // 長く続いたら1フレーム回す
    else if (((now - P.last_pump) > PUMP_US)) {
        P.last_pump = now;
        usbkbd_task();
        P.pump_us += ((time_us_32() - now));
    } // USB の完了を受け、次の読み出しを出す
}

// ---- PSRAM の置き場（キャッシュを通る窓で使う、2026-10-23）----
static uint32_t round_line(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void *ps_take(uint32_t bytes, const char *name) {
    const uintptr_t p = (uintptr_t)app_alloc_psram(round_line(bytes),
                                                   XIP_CACHE_LINE_SIZE, name);
    if ((!p))
        return NULL;
    uint8_t *c = (uint8_t *)((p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(
        ((uintptr_t)c - XIP_BASE),
        round_line(bytes)); // ほかの用途がキャッシュに残した古い行を捨てる
    return c;
}
static void ps_give(void *c, uint32_t bytes) {
    if ((!c))
        return;
    xip_cache_clean_range(
        ((uintptr_t)c - XIP_BASE),
        round_line(
            bytes)); // 残った書き込みを今のうちに PSRAM へ（あとでほかの用途を上書きしない）
    xip_cache_invalidate_range(((uintptr_t)c - XIP_BASE), round_line(bytes));
    app_free_psram((((uint8_t *)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}
#define OUTQ_BYTES (OUTQ_ROWS * OUT_W * 2u)
// 解読の間 FB を隠す（1）か、表示したままアプリのコアを待たせる（0）か（2026-10-23 の比べ: 1344x896 の 1.6MB で、待たせると 8.5 秒）
#ifndef FPNG_HIDE_FB
#define FPNG_HIDE_FB                                                           \
    0 // 2026-10-23 ユーザー判断: 絵が上から順に出るほうがよい（遅くなってよい）
#endif
static bool fb_was;

// ---- 後片付け ----
static void free_work(void) {
    ps_give(P.work, P.work_bytes);
    P.work = NULL;
}
static void free_all(void) {
    free_work();
    ps_give(P.outq, OUTQ_BYTES);
    P.outq = NULL;
    if (P.ring) {
        app_free(P.ring);
        P.ring = NULL;
    }
    render_park_on = true; // ファイラーはいつも立てている（2026-11-20、#70）
}

// ---- 開く（アプリ時間に、ファイラーから。ドライブは呼び出し側が選んでおく）----
bool fpng_open(const char *path, const char **why) {
    if (((P.state != S_IDLE) || fsrc_busy())) {
        *why = "busy";
        return false;
    }
    if (((!app_fb_is_allocated()) && (!app_fb_alloc(0u, 0u)))) {
        *why = "no PSRAM for framebuffer";
        return false;
    }
    memset((&P), 0, sizeof P);
    const uint32_t big = vmem_free_largest();
    uint32_t rb =
        (((big > (RING_LEAVE + RING_MIN)) ? ((big - RING_LEAVE) & (~4095u))
                                          : RING_MIN));
    if ((rb > RING_MAX))
        rb = RING_MAX;
    if ((rb < RING_MIN))
        rb = RING_MIN;
    P.ring_bytes = rb;
    P.ring = app_alloc(RING_BYTES, 4, "png ring");
    P.outq = ps_take(OUTQ_BYTES, "png rows");
    if (((!P.ring) || (!P.outq))) {
        free_all();
        *why = "no memory for the image buffers";
        return false;
    }
    P.t0 = time_us_32();
    P.fb = (uint16_t *)app_fb;
    const bool ok = fsrc_stream(path, (&stream_cb), RING_ROOM);
    if ((!ok)) {
        free_all();
        *why = "could not open the file";
        return false;
    }
    P.state = S_OPEN;
    // アプリ時間に呼ばれるので printf しない（長い名前で約 1.6ms かかり、窓を越えて underrun が出た。2026-10-10）。溜めて開始後に出す
    char m[192];
    snprintf_clip(
        m, sizeof m,
        "[png] open %.120s (ring %lu KB, arena free %lu KB, largest %lu KB)",
        path, (unsigned long)(P.ring_bytes / 1024u),
        (unsigned long)(vmem_free_total() / 1024u),
        (unsigned long)(vmem_free_largest() / 1024u));
    fio_log(m);
    return true;
}

void fpng_abort(void) {
    if ((P.state == S_IDLE))
        return;
    P.abort = true;
    P.paused = false;
    fsrc_cancel(); // 止めていた（止める予約の）読み出しを終わらせる
}

// 縮めた大きさと作業用メモリを決める（ヘッダを読んでから）
static const char *setup(void) {
    uint8_t hdr[33];
    for (unsigned i = 0; (i < 33); (i++))
        hdr[i] = P.ring[((P.tail + i) % RING_BYTES)];
    const char *e = png_info(hdr, 33, (&P.info));
    if (e)
        return e;
    P.w = P.info.width;
    P.h = P.info.height;
    if ((((uint64_t)P.w * OUT_H) >= ((uint64_t)P.h * OUT_W))) {
        P.ow = OUT_W;
        P.oh = (uint32_t)((((uint64_t)P.h * OUT_W) + (P.w / 2u)) / P.w);
    } else {
        P.oh = OUT_H;
        P.ow = (uint32_t)((((uint64_t)P.w * OUT_H) + (P.h / 2u)) / P.h);
    }
    if ((P.ow < 1))
        P.ow = 1;
    if ((P.oh < 1))
        P.oh = 1;
    if ((P.ow > OUT_W))
        P.ow = OUT_W;
    if ((P.oh > OUT_H))
        P.oh = OUT_H;
    P.ox = (((OUT_W - P.ow) / 2u));
    P.oy = (((OUT_H - P.oh) / 2u));
    const uint32_t pw = (((png_work_bytes((&P.info)) + 3u) & (~3u)));
    P.work_bytes =
        (((((pw + ((P.ow * 3u) * 4u)) + (P.ow * 4u)) + (P.ow * 3u)) + 64u));
    P.work = ps_take(P.work_bytes, "png work");
    if ((!P.work)) {
        static char m[64];
        snprintf(m, sizeof m,
                 "no memory to decode (%lu KB needed, %lu KB free)",
                 (unsigned long)(P.work_bytes / 1024u),
                 (unsigned long)(vmem_free_largest() / 1024u));
        return m;
    }
    P.acc = (uint32_t *)(void *)(P.work + pw);
    P.xs = (uint16_t *)(P.acc + (P.ow * 3u));
    P.xn = ((P.xs + P.ow));
    P.hrow = (uint8_t *)(P.xn + P.ow);
    for (uint32_t x = 0; (x < P.ow); (x++)) {
        const uint32_t x0 = (((x * P.w) / P.ow));
        uint32_t x1 = ((((x + 1u) * P.w) / P.ow));
        if ((x1 <= x0))
            x1 = ((x0 + 1u));
        P.xs[x] = (uint16_t)x0;
        P.xn[x] = (uint16_t)(x1 - x0);
    }
    return NULL;
}

// 開始後に filer_work から: ヘッダが届いたら解読する（解読の間は中で app_yield を回す）
void fpng_work(void) {
    if ((P.state != S_OPEN))
        return;
    if (P.abort) {
        if ((!fsrc_busy())) {
            free_all();
            P.state = S_IDLE;
        }
        return;
    }
    if ((((P.head - P.tail) < 33u) && (!P.ended)))
        return; // ヘッダ待ち
    P.err =
        ((((P.head - P.tail) < 33u) ? "not a PNG file (too short)" : setup()));
    if ((!P.err)) {
        printf("[png] %lux%lu, color %u depth %u, %lu bytes -> %lux%lu\n",
               (unsigned long)P.w, (unsigned long)P.h, P.info.color,
               P.info.depth, (unsigned long)P.size, (unsigned long)P.ow,
               (unsigned long)P.oh);
        P.state = S_DECODE;
        fb_was = vga_fb_visible();
        if (FPNG_HIDE_FB)
            vga_set_fb_visible(
                false); // 取得が無くなるので、待たせずに PSRAM の作業場を使える
        else
            render_park_on =
                true; // PSRAM の作業場を読み書きする間（取得の間アプリのコアを待たせる）
        P.last_yield = time_us_32();
        P.err = png_decode_stream(rd, NULL, (&P.info), P.work, P.work_bytes,
                                  on_row, NULL);
        if ((!P.err))
            acc_flush();
        if (P.abort)
            P.err = "stopped";
    }
    // 読み出しが残っていれば終わらせる（解読を途中でやめたとき・画像の後ろに余りがあるとき）
    if ((!P.ended)) {
        P.abort = true;
        P.paused = false;
        fsrc_cancel();
    }
    // 読み出しの終わりを待つ（機器が外れれば usbfat_device_gone が終わらせる）。上限を付ける
    for (uint32_t t = time_us_32(); ((!P.ended) && fsrc_busy());) {
        yield();
        if (((time_us_32() - t) > 3000000u)) {
            printf("[png] the read did not finish in 3 s\n");
            break;
        }
    }
    free_work();
    if (P.ring) {
        app_free(P.ring);
        P.ring = NULL;
    }
    // 待ち行列（PSRAM）はアプリ時間に読むだけになる。キャッシュに残った行を書き戻しておけば待たせなくてよい
    if (P.outq)
        xip_cache_clean_range(((uintptr_t)P.outq - XIP_BASE), OUTQ_BYTES);
    render_park_on =
        true; // 絵を出したままキーを待つ間も立てたまま（下ろすと fifo_stall。2026-11-20、#70）
    if ((FPNG_HIDE_FB && fb_was))
        vga_set_fb_visible(true);
    P.decoded = true;
    if (P.err)
        printf("[png] %s\n", P.err);
    else
        printf(
            "[png] %lux%lu -> %lux%lu in %lu ms (waited for input %lu ms, for the FB %lu ms; %lu frames given away = %lu ms; USB pumps %lu ms; rows %lu ms)\n",
            (unsigned long)P.w, (unsigned long)P.h, (unsigned long)P.ow,
            (unsigned long)P.oh, (unsigned long)((time_us_32() - P.t0) / 1000u),
            (unsigned long)(P.wait_in_us / 1000u),
            (unsigned long)(P.wait_out_us / 1000u), (unsigned long)P.yields,
            (unsigned long)(P.yield_us / 1000u),
            (unsigned long)(P.pump_us / 1000u),
            (unsigned long)(P.row_us / 1000u));
    P.state = S_FLUSH; // 残りの行（と下の余白）を書き終えたら閉じる
}

// アプリ時間に: 待ち行列の行を FB へ（PSRAM へ書くのはここだけ）。画像より上・下の余白は黒
void fpng_app_time(void) {
    if (((P.state != S_DECODE) && (P.state != S_FLUSH)))
        return;
    uint16_t *fb = P.fb;
    if ((!fb))
        return;
    for (unsigned n = 0; ((n < FLUSH_ROWS) && (P.next_y < OUT_H)); (n++)) {
        if ((video_app_us_left() < FLUSH_MIN_US))
            break; // 窓の外・残りわずか: 次のフレームへ（表示と取り合わない）
        uint16_t *dst = ((fb + (P.next_y * OUT_W)));
        const bool in_image =
            ((((P.next_y >= P.oy) && (P.next_y < (P.oy + P.oh))) && P.ow));
        if (in_image) {
            if ((P.oq_r == P.oq_w)) { // まだ出来ていない
                if ((!P.decoded))
                    break;
                memset(dst, 0,
                       (OUT_W * 2u)); // 解読をやめた・失敗した: 残りは黒
            } else {
                memcpy(dst, outq_slot(P.oq_r), (OUT_W * 2u));
                P.oq_r++;
            }
        } else {
            if (((P.next_y >= (P.oy + P.oh)) && (!P.decoded)))
                break; // 下の余白は解読が終わってから
            memset(dst, 0, (OUT_W * 2u));
        }
        P.next_y++;
    }
    if (((P.state == S_FLUSH) && (P.next_y >= OUT_H))) {
        ps_give(P.outq, OUTQ_BYTES);
        P.outq = NULL;
        P.state = S_IDLE;
    }
}

// 進み具合を1行で（ファイラーの知らせの行）
void fpng_status(char *buf, unsigned n) {
    if ((P.state == S_IDLE)) {
        buf[0] = 0;
        return;
    }
    if ((P.state == S_OPEN)) {
        snprintf(buf, n, "image: opening...");
        return;
    }
    const unsigned pct =
        ((P.size ? (unsigned)(((uint64_t)P.tail * 100u) / P.size) : 0u));
    if ((P.state == S_DECODE))
        snprintf(buf, n, "image: %lux%lu  %u%% read  %lu rows",
                 (unsigned long)P.w, (unsigned long)P.h, pct,
                 (unsigned long)P.rows_in);
    else
        snprintf(buf, n, "image: %s", (P.err ? P.err : "done"));
}
