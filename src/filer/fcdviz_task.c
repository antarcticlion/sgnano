// 音楽 CD のスペクトログラムを、アプリのループとは別の周期タスクで進める（2026-10-30）。
// アプリのループ（core1 の優先度 8）は USB の読み出しで数フレーム止まることがあり、
// その間 fcdviz_push が呼ばれないとスクロールが詰まる。ここは優先度 3 で 1 フレームに 1 回起こす。
// 描画の手伝い（優先度 0）とプロファイル（1）より下、音源（4）・USB（7）・アプリ（8）より上。
//
// タスクとスタックは CD を見ている間だけ作る（2026-10-30）。常駐させると SRAM が 4KB 減り、
// exFAT・NTFS のファイルを開くときの 32KB の受け場が取れなくなった（HDD のテストで判明）。
#include "filer/fcdviz.h"
#include "input/usbufi.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include <stdbool.h>
#include <stdint.h>

#define VIZ_PERIOD_US 16687u // 31.461kHz x 525 ライン = 59.925Hz
#define VIZ_STACK_BYTES (4u * 1024u)
#define VIZ_TAP_MAX 4096u

static mb_mutex_t viz_lock;
static mb_task_t viz_tcb;
static uint32_t *viz_stack;  // CD の間だけ SRAM に取る
static int16_t *viz_tap_buf; // 最大 4096 フレーム (16KB) の tap 受け場（PSRAM）
static volatile bool viz_on;
static fcdviz_tap_fn viz_tap; // NULL = CD の usbufi_play_tap（2026-11-10）
static bool viz_ready;
static volatile uint32_t viz_pushes, viz_max_gap_us;
static uint64_t viz_last_us;

bool fcdviz_task_ready(void) {
    return viz_ready;
}
void fcdviz_set_tap(fcdviz_tap_fn fn) {
    viz_tap = fn;
} // fcdviz_start の前に（CD は NULL のまま）
void fcdviz_yield(void) {
    mb_yield();
} // 2 チャンネルの間で USB（優先度 7）に順番を譲る
void fcdviz_task_stats(unsigned *pushes, unsigned *max_gap_us) {
    if (pushes)
        *pushes = viz_pushes;
    if (max_gap_us)
        *max_gap_us = viz_max_gap_us;
}

static void viz_task(void *arg) {
    (void)arg;
    uint64_t next = ((mb_now_us() + VIZ_PERIOD_US));
    for (;;) {
        (void)mb_sleep_until(next);
        next += VIZ_PERIOD_US;
        const uint64_t now = mb_now_us();
        if (((int64_t)(next - now) < (-(int64_t)VIZ_PERIOD_US)))
            next = ((now + VIZ_PERIOD_US)); // 大きく遅れたら burst しない
        mb_mutex_lock_always((&viz_lock));
        if (viz_on) {
            if (viz_last_us) {
                const uint32_t gap = (uint32_t)(now - viz_last_us);
                if ((gap > viz_max_gap_us))
                    viz_max_gap_us = gap;
            }
            viz_last_us = now;
            if (viz_tap_buf) {
                unsigned want = ((256u * fcdviz_get_range()));
                if ((want > VIZ_TAP_MAX))
                    want = VIZ_TAP_MAX;
                const unsigned n =
                    ((viz_tap ? viz_tap(viz_tap_buf, want)
                              : usbufi_play_tap(viz_tap_buf, want)));
                if (n) {
                    fcdviz_push(viz_tap_buf, n);
                    viz_pushes++;
                }
            } else {
                int16_t pcm[256 * 2];
                const unsigned n =
                    ((viz_tap ? viz_tap(pcm, 256) : usbufi_play_tap(pcm, 256)));
                if (n) {
                    fcdviz_push(pcm, n);
                    viz_pushes++;
                }
            }
        }
        (void)mb_mutex_unlock((&viz_lock));
    }
}

void fcdviz_task_init(void) {
    mb_mutex_init((&viz_lock), "cdviz"); // タスクは CD を始めるときに作る
}

bool fcdviz_start(void) {
    mb_mutex_lock_always((&viz_lock));
    if ((!fcdviz_begin())) {
        (void)mb_mutex_unlock((&viz_lock));
        return false;
    }
    viz_stack = app_alloc(VIZ_STACK_BYTES, 8, "cdviz stack");
    if ((!viz_stack)) {
        fcdviz_end();
        (void)mb_mutex_unlock((&viz_lock));
        return false;
    }
    viz_tap_buf = pmem_alloc(((VIZ_TAP_MAX * 2u) * sizeof(int16_t)), 4,
                             VMEM_PLANE, "cdviz tap");
    const int rc =
        mb_task_create((&viz_tcb), "cdviz", viz_task, NULL, viz_stack,
                       VIZ_STACK_BYTES, 6); // 優先度 6（2026-11-20 まで 3）
    if ((rc != MB_OK)) {
        if (viz_tap_buf) {
            pmem_free(viz_tap_buf);
            viz_tap_buf = NULL;
        }
        app_free(viz_stack);
        viz_stack = NULL;
        fcdviz_end();
        (void)mb_mutex_unlock((&viz_lock));
        return false;
    }
    viz_pushes = ((viz_max_gap_us = 0));
    viz_last_us = 0;
    viz_ready = true;
    viz_on = true;
    (void)mb_mutex_unlock((&viz_lock));
    return true;
}

void fcdviz_stop(void) {
    if ((!viz_ready)) {
        viz_on = false;
        fcdviz_end();
        return;
    }
    mb_mutex_lock_always((&viz_lock)); // 途中の fcdviz_push が終わるまで待つ
    viz_on = false;
    (void)mb_task_delete(
        (&viz_tcb)); // ロックを持ったまま消す（待っているタスクを外す）
    (void)mb_mutex_unlock((&viz_lock));
    viz_ready = false;
    viz_tap = NULL; // 次は CD の既定に戻す
    fcdviz_set_max_range(
        4u); // 次は CD の既定（1/4 まで、2026-11-28 ユーザー指示。以前は 1/8）
    if (viz_tap_buf) {
        pmem_free(viz_tap_buf);
        viz_tap_buf = NULL;
    }
    if (viz_stack) {
        app_free(viz_stack);
        viz_stack = NULL;
    }
    fcdviz_end();
}
