// ファイラーのビュアーのためのファイルの読み込み（2026-10-05）。SRAM に置く（USB の完了コールバックで動く）。
//
// USB -> SRAM のリング（usbfat_stream の受け手）-> アプリ時間に PSRAM へ写す（fload_app_time）。
// **PSRAM へ書くのはアプリ時間だけ**（FB を表示しているため）。写す前の塊（SRAM）を呼び出し側に見せるので、
// テキストの表示行の索引などはそこで作れる（PSRAM を読み直さずに済む）。
// 読み込みながら表示してよい（読み込んだ所までは fload_loaded() で分かる）。
#include "filer/fview.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "video/video.h"
#include "video/render.h"

#include <stdio.h>
#include <string.h>

#define RING_BYTES (32u * 1024u)
#define RING_ROOM (16u * 1024u) // 1回の読み出しの最大（usbfat_chunk_limit）
#define COPY_MAX                                                               \
    (16u *                                                                     \
     1024u) // 1フレームのアプリ時間に PSRAM へ写す量の上限（61MB/s で約 270µs）
#define COPY_MIN_US 300u // アプリ時間の残りがこれより少なければ写さない
#define COPY_PIECE                                                             \
    2048u // 1回に写す量（呼び出し側の塊の処理（テキストの索引づくり）を含めて、残りを見ながら刻む）

static struct {
    uint8_t *ring;
    bool
        ring_psram; // SRAM が取れず PSRAM に置いた（2026-11-13、#78）: 受け口からは render_qmi_copy で書く
    volatile uint32_t head, tail; // 通算のバイト数
    volatile bool started, ended, ended_ok, paused, abort;
    volatile uint32_t size;
    uint8_t *data; // PSRAM（app_alloc_psram）
    uint8_t *
        mem; // fload_open_mem で預かった中身（PSRAM、app_alloc_psram）。ring の代わりにここから写し、写し終えたら返す（2026-11-15）
    uint32_t cap, loaded; // 置き場の大きさ、写し終えたバイト数
    bool active;          // 読み込み中（ring を持っている）
} L;

// 環は SRAM を先に、取れなければ PSRAM（2026-11-13、#78: ほかが SRAM を使い切ってもビュアー・エディタが開けるように。遅くはなる）
static bool ring_take(void) {
    L.ring = app_alloc(RING_BYTES, 4, "file ring");
    L.ring_psram = false;
    if ((!L.ring)) {
        L.ring = app_alloc_psram(RING_BYTES, 4, "file ring (PSRAM)");
        L.ring_psram = ((L.ring != NULL));
    }
    return ((L.ring != NULL));
}
static void ring_drop(void) {
    if ((!L.ring))
        return;
    if (L.ring_psram)
        app_free_psram(L.ring);
    else
        app_free(L.ring);
    L.ring = NULL;
    L.ring_psram = false;
}

static void mem_drop(void) {
    if (L.mem) {
        app_free_psram(L.mem);
        L.mem = NULL;
    }
}

static void s_start(uint32_t size) {
    L.size = size;
    L.started = true;
}
static int s_data(const uint8_t *p, uint32_t n) {
    if (L.abort)
        return 0;
    const uint32_t free = ((RING_BYTES - (L.head - L.tail)));
    if ((n > free))
        n = free;
    const uint32_t at = ((L.head % RING_BYTES)),
                   first = ((((RING_BYTES - at) < n) ? (RING_BYTES - at) : n));
    if (L.ring_psram) { // USB の完了の受け口から PSRAM へ: 表示の取得の関所が開くのを待って写す
        render_qmi_copy((L.ring + at), p, first);
        if ((n > first))
            render_qmi_copy(L.ring, (p + first), (n - first));
    } else {
        memcpy((L.ring + at), p, first);
        memcpy(L.ring, (p + first), (n - first));
    }
    L.head += n;
    if ((L.head >= L.cap))
        return 0; // 置き場がいっぱい（大きいファイルは先頭だけ）
    if (((RING_BYTES - (L.head - L.tail)) < RING_ROOM)) {
        L.paused = true;
        return 2;
    }
    return 1;
}
static void s_end(bool ok) {
    L.ended_ok = ok;
    L.ended = true;
}
static const usbfat_stream_t stream_cb = {s_start, s_data, s_end};

bool fload_open(const char *path, uint32_t max_bytes, const char **why) {
    if (((L.active || L.data) || fsrc_busy())) {
        *why = "busy";
        return false;
    }
    memset((&L), 0, sizeof L);
    if ((!ring_take())) {
        *why = "no memory for the read buffer";
        return false;
    }
    L.cap = max_bytes;
    L.data = app_alloc_psram((max_bytes ? max_bytes : 1u), 32, "file data");
    if ((!L.data)) {
        ring_drop();
        *why = "no PSRAM for the file";
        return false;
    }
    const bool ok = fsrc_stream(path, (&stream_cb), RING_ROOM);
    if ((!ok)) {
        ring_drop();
        app_free_psram(L.data);
        L.data = NULL;
        *why = "could not open the file";
        return false;
    }
    L.active = true;
    return true;
}

// メモリの中身を、ファイルを読んだのと同じように渡す（2026-10-24、フォント ROM のライセンスの表示）。アプリ時間に呼ぶ。
// 【2026-11-15】src（app_alloc_psram で取ったもの）は預かる: 成功しても失敗しても、こちらが返す。
// 以前は 32KB の環へ一度に写していて、それより長い文（ライセンスの全文）が切れていた。いまは環を使わず、
// fload_app_time が src から 1 フレームずつ写す（ファイルと同じ刻み）
bool fload_open_mem(uint8_t *src, uint32_t n, const char **why) {
    if ((L.active || L.data)) {
        app_free_psram(src);
        *why = "busy";
        return false;
    }
    memset((&L), 0, sizeof L);
    L.cap = n;
    L.data = app_alloc_psram((n ? n : 1u), 32, "file data");
    if ((!L.data)) {
        app_free_psram(src);
        *why = "no PSRAM for the file";
        return false;
    }
    L.mem = src;
    L.size = n;
    L.started = true;
    L.head = n;
    L.ended = true;
    L.ended_ok = true;
    L.active = true;
    return true;
}

// アプリ時間に: リングの中身を PSRAM へ写す。写す前の塊を chunk(p, n, off) に見せる（SRAM の p）。
// 写し終えたら（読み込みが終わり、リングが空になったら）true を返す（そのあとは何もしない）
bool fload_app_time(void (*chunk)(const uint8_t *p, uint32_t n, uint32_t off,
                                  void *user),
                    void *user) {
    if ((!L.active))
        return false;
    uint32_t budget = COPY_MAX;
    while (((budget && (L.head != L.tail)) &&
            (video_app_us_left() >= COPY_MIN_US))) {
        const uint32_t avail = ((L.head - L.tail)),
                       at = ((L.mem ? L.tail : (L.tail % RING_BYTES)));
        const uint8_t *from = (((L.mem ? L.mem : L.ring) + at));
        uint32_t n = (((avail < budget) ? avail : budget));
        if ((n > COPY_PIECE))
            n = COPY_PIECE;
        if (((!L.mem) && (n > (RING_BYTES - at))))
            n = ((RING_BYTES - at));
        if (((L.loaded + n) > L.cap))
            n = ((L.cap - L.loaded));
        if ((!n)) {
            L.tail = L.head;
            break;
        }
        if (chunk)
            chunk(from, n, L.loaded, user);
        memcpy((L.data + L.loaded), from, n); // PSRAM へ（アプリ時間）
        L.loaded += n;
        L.tail += n;
        budget -= n;
        if ((L.paused && ((RING_BYTES - (L.head - L.tail)) >= RING_ROOM))) {
            L.paused = false;
            fsrc_resume();
        }
    }
    if (((L.ended && (L.head == L.tail)) &&
         (L.mem || (!fsrc_busy())))) { // 読み終えた
        ring_drop();
        mem_drop();
        L.active = false;
        return true;
    }
    return false;
}

void fload_abort(void) {
    if ((!L.active))
        return;
    if (L.mem) {
        L.tail = L.head;
        return;
    } // メモリの中身: 読み出しは動いていない
    L.abort = true;
    L.paused = false;
    fsrc_cancel();
}

// 置き場を返す（読み込み中なら止めてから。止まるまでは返さない: 呼び続けること）。返せたら true
bool fload_close(void) {
    if (L.active) {
        fload_abort();
        if (((!L.mem) && ((!L.ended) || fsrc_busy())))
            return false;
        ring_drop();
        mem_drop();
        L.active = false;
    }
    if (L.data) {
        app_free_psram(L.data);
        L.data = NULL;
    }
    return true;
}

bool fload_active(void) {
    return L.active;
}
bool fload_failed(void) {
    return (((L.ended && (!L.ended_ok)) && (L.loaded < L.cap)));
}
uint32_t fload_size(void) {
    return (((L.size < L.cap) ? L.size : L.cap));
}
uint32_t fload_file_size(void) {
    return L.size;
}
uint32_t fload_loaded(void) {
    return L.loaded;
}
const uint8_t *fload_data(void) {
    return L.data;
}
