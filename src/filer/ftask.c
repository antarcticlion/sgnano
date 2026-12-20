// ファイラーを app（監督）タスクから分けたタスク（2026-11-03）。
//
// 監督タスクがフレームの app-time に「1 フレームぶん動け」と合図し、ファイラータスクが
// filer_key / filer_app_time を実行して返す。ファイラーを閉じる（シェル・言語へ移る）ときは
// タスクを終わらせる。状態は PS（PSRAM、監督タスクが持つ）に残る。
//
// スタックは PSRAM の固定 16KB（言語の起動も走るため。2026-11-04）。一度だけ取って、タスクを作り直しても同じ所を使う
// （フラグメント対策）。ファイラーは app-time にしか動かないので、スタックの読み書きも
// アプリ時間の中だけ。作れなければ false を返し、監督タスクは従来どおり自分のスタックで
// ファイラーを動かす（呼び手のフォールバック）。
#include "filer/filer.h"
#include "filer/fstartup.h"
#include "filer/ime.h"
#include "app/app.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "psram/psram.h"
#include "input/usbkbd.h" // USB のタスクと app-time を譲り合う
#include "rtos/m33beatos.h"
#include "video/vga.h"
#include "video/video.h"
#include "hardware/watchdog.h"
#include <stdio.h>
#include <string.h>

#define FILER_TASK_STACK                                                       \
    16384u // 言語の起動（py_open_file / rb_open）もこのスタックで走るため 4KB から増やす
#define FILER_TASK_PRIO                                                        \
    10u // app-time の間、USB（14）より先に走ってロックを持つ（2026-11-20 まで 5）
#define FILER_FB_BYTES ((uint32_t)VGA_H_ACTIVE * VGA_V_ACTIVE * 2u)
#define FILER_FB_CHUNK 32768u

static mb_task_t filer_tcb;
static uint8_t *
    filer_stack_nc; // PSRAM の非キャッシュ窓（返さない。FILER_TASK_STACK = 16KB。【訂正 2026-11-06】以前は「4KB だけ」と書いていた）
static void *filer_stack; // 同じ所のキャッシュ窓（タスクのスタック）
static mb_sem_t filer_run, filer_done;
static volatile bool filer_on, filer_stop_req;
static volatile bool
    filer_busy; // いま 1 フレームぶん動いている（待ちの合間にも安全点を見るため）
static volatile uint32_t filer_frames; // 終えたフレームの数（同上）
static volatile bool
    filer_stopped; // 止める合図を処理した（filer_done の束と混ざらないように）
static bool filer_have_key, filer_did_start;
static int filer_key_code, filer_key_rich;

// ---- タスク開始時の FB 消去 ----
// ファイラーは前の画面（言語・画像・シェル）の FB をそのまま出していた。タスクを始めたら
// 表示ページと書き込みページを黒で消す。消している間は FB を隠し、テキスト面だけを見せる
// （600KB を一度に書かず、app-time の残りに合わせて 32KB ずつ）。
static uint8_t *fb_clear_page[2];
static unsigned fb_clear_pages, fb_clear_i;
static uint32_t fb_clear_off;
static bool fb_clear_on, fb_clear_show;

// ファイラーのタスクを始めたとき、前の画面の FB（表示と書き込みのページ）を黒で消す段取りを始める。消す間は FB を隠す
static void fb_clear_begin(void) {
    fb_clear_pages = ((fb_clear_i = ((fb_clear_off = 0))));
    fb_clear_on = false;
    fb_clear_show = vga_fb_visible();
    const unsigned d = app_fb_disp(), w = app_fb_write();
    uint8_t *p = (uint8_t *)app_fb_page(d);
    if (p)
        fb_clear_page[(fb_clear_pages++)] = p;
    if ((w != d)) {
        p = (uint8_t *)app_fb_page(w);
        if (p)
            fb_clear_page[(fb_clear_pages++)] = p;
    }
    if ((!fb_clear_pages))
        return;
    fb_clear_on = true;
    if (fb_clear_show)
        vga_set_fb_visible(false);
}

// アプリ時間の残りに合わせて 32KB ずつ消す（PSRAM へ書くのはアプリ時間だけ）。消し終えたら FB を元の表示に戻す
static void fb_clear_step(void) {
    if ((!fb_clear_on))
        return;
    while ((fb_clear_i < fb_clear_pages)) {
        uint8_t *p = fb_clear_page[fb_clear_i];
        while ((fb_clear_off < FILER_FB_BYTES)) {
            if ((video_app_us_left() < 500u))
                return;
            uint32_t n = ((FILER_FB_BYTES - fb_clear_off));
            if ((n > FILER_FB_CHUNK))
                n = FILER_FB_CHUNK;
            memset((p + fb_clear_off), 0, n);
            fb_clear_off += n;
        }
        fb_clear_i++;
        fb_clear_off = 0;
    }
    fb_clear_on = false;
    if (fb_clear_show)
        vga_set_fb_visible(true);
}

static void fb_clear_cancel(void) {
    fb_clear_on = false;
    fb_clear_pages = 0;
}

// ---- タスク ----
static void filer_task_main(void *arg) {
    (void)arg;
    vmem_compact_task_init(); // 一覧など SRAM を触るので、コンパクション中は安全点で止まる
    for (;;) {
        vmem_compact_point(); // 前のフレームの終わり（コンパクションの安全点）
        (void)mb_sem_take((&filer_run), MB_FOREVER);
        vmem_compact_point(); // セマフォの待ちから戻ったとき
        if (filer_stop_req) {
            filer_stopped = true;
            mb_sem_give((&filer_done));
            for (;;)
                (void)mb_sem_take((&filer_run),
                                  MB_FOREVER); // 監督タスクが消すまで眠る
        }
        // app-time の間だけ動く。USB のタスクが PSRAM と FB に重ならないようロックを持つ
        filer_busy = true;
        {
            const uint32_t w0 = time_us_32();
            usb_lock();
            const uint32_t w = ((time_us_32() - w0));
            if ((w >= 2000u))
                kbd_trace_mark(
                    6, (uint8_t)(((w / 1000u) > 255u) ? 255u : (w / 1000u)),
                    0); // 切り分け（2026-11-16）
        }
        if (((!filer_stop_req) && fstartup_try())) {
            filer_have_key =
                false; // 起動したフレームのキーは捨てる（新しい画面へ持ち越さない）
        } else if (((!filer_stop_req) && filer_boot_shell_try())) {
            filer_have_key = false; // 起動後の画面がシェル（2026-12-18）
        } else if (filer_have_key) {
            filer_have_key = false;
            kbd_trace_mark(3, (uint8_t)filer_key_code, 0);
            (void)filer_key(filer_key_code, filer_key_rich);
        }
        filer_did_start = false;
        if (((!filer_stop_req) && (!filer_language_active()))) {
            filer_app_time();
            fb_clear_step();
#if !SGNANO_DIAG_USB_ONLY
            video_start_frame(); // アプリ時間の終わり。USB を離す前に開始する
            filer_did_start = true;
#endif
        }
        usb_unlock();
        filer_busy = false;
        filer_frames++;
        mb_sem_give((&filer_done));
    }
}

// ファイラーのタスクを作る（スタックは最初に 1 度だけ PSRAM から取って使い回す）。作れなければ false（監督が自分で回す）
bool filer_task_start(void) {
    if (filer_on)
        return true;
    if ((!filer_stack)) {
        filer_stack_nc = (uint8_t *)app_alloc_psram_high(FILER_TASK_STACK, 8,
                                                         "filer task stack");
        if ((!filer_stack_nc)) {
            printf("[filer] no PSRAM for the task stack (fallback)\n");
            return false;
        }
        filer_stack =
            (void *)(((uintptr_t)filer_stack_nc - PSRAM_NOCACHE_BASE) +
                     PSRAM_CACHED_BASE);
    }
    mb_sem_init((&filer_run), 0, 1);
    mb_sem_init((&filer_done), 0, 1);
    filer_stop_req = false;
    filer_stopped = false;
    filer_have_key = false;
    if ((mb_task_create((&filer_tcb), "filer", filer_task_main, NULL,
                        filer_stack, FILER_TASK_STACK,
                        FILER_TASK_PRIO) != MB_OK)) {
        printf("[filer] could not create the task\n");
        return false;
    }
    filer_on = true;
    fb_clear_begin();
    filer_enter();
    printf("[filer] task started (PSRAM stack %u B)\n",
           (unsigned)FILER_TASK_STACK);
    return true;
}

// 言語へ移るときに、ファイラーのタスクを終わらせる（監督のタスクから呼ぶ。ファイラー自身からは呼ばない）
void filer_task_stop(void) {
    if ((!filer_on))
        return;
    filer_stop_req = true;
    filer_stopped = false;
    fb_clear_cancel();
    mb_sem_give((&filer_run));
    while ((!filer_stopped)) { // 途中のフレームの束は読み飛ばす
        (void)mb_sem_take((&filer_done), 10000);
        vmem_compact_point();
    }
    if ((filer_tcb.state != MB_T_DEAD))
        (void)mb_task_delete((&filer_tcb));
    filer_on = false;
    printf("[filer] task stopped\n");
}

bool filer_task_active(void) {
    return filer_on;
}
bool filer_task_is_self(void) {
    return ((filer_on && (mb_self() == (&filer_tcb))));
}

// 次のフレームでファイラーに渡すキー（監督のタスクが置き、ファイラーのタスクが使う）
void filer_task_post_key(int key, int rich) {
    filer_key_code = key;
    filer_key_rich = rich;
    filer_have_key = true;
}

// 監督のタスクから毎フレーム: ファイラーを 1 フレームぶん動かして、終わるまで待つ。usb_lock は待つ間だけファイラーに渡す。
// 戻り値 = ファイラーがそのフレームの開始（video_start_frame）を出したか
bool filer_task_app_time(void) {
    if ((!filer_on))
        return false;
    // コンパクションの安全点は、待ちの合間にも見る（信号は使わない）。filer_done の束ではなく、
    // フレームの数と「動いている」の印で合わせる（古い束を数えない）。
    unsigned waits = 0;
    while (filer_busy) { // 途中のフレームを終わらせる
        (void)mb_sem_take((&filer_done), 10000);
        vmem_compact_point(); // 待つ間の安全点（信号は使わない）
#if SGNANO_WATCHDOG_MS
        if ((((++waits) < 500u) || (ime_working() && (waits < 3000u))))
            watchdog_update(); // 言語の起動などで 1 フレームが長引く間（上限 5 秒）
#endif
    }
    while ((mb_sem_take((&filer_done), 0) == MB_OK)) {
    } // 前のフレームの古い束を捨てる
    const uint32_t gen = filer_frames;
    mb_sem_give((&filer_run)); // ファイラー（5）を先に起こす
    const unsigned usb_n =
        usb_unlock_all(); // 重ねて持っていても全部離す（ファイラーが取ってから動く）
    waits = 0;
    while ((filer_frames == gen)) {
        (void)mb_sem_take((&filer_done), 10000);
        vmem_compact_point(); // 待つ間の安全点
#if SGNANO_WATCHDOG_MS
        if ((((++waits) < 500u) || (ime_working() && (waits < 3000u))))
            watchdog_update(); // 同上（5 秒経っても戻らなければ監視を戻す）
#endif
    }
    usb_relock(usb_n);
    return filer_did_start;
}
