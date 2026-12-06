// mruby/c の tick（2026-10-11、SPEC_mruby.md）。Ruby を走らせている間だけ、タイマー1 のアラーム 0 で 1ms ごとに割り込み、
// mrbc_tick() を呼ぶ（タスクの時間の区切り・sleep の起床）。SRAM（割り込みで走る）。
// 優先度は描画（0xC0）より低い 0xE0: 映像の割り込みを遅らせない。タイマー1 はほかで使っていない
#include "rbrun.h"
#include "pico/stdlib.h"
#include "hardware/timer.h"
#include "hardware/irq.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"
#include "hardware/structs/nvic.h"

#include "rbcore.h"
#include "video/vtrace.h"
#if SGNANO_RUBY_MRUBY
// mruby 版（試作）: mrb_tick は libmruby.a（フラッシュ）にある。tick は Ruby を走らせている間だけで、その間 FB の取得は core0 を
// 待たせて重ねないので、この割り込みはフラッシュのコードを呼んでよい（SRAM の決まりの対象にしない = __not_in_flash_func を付けない）
#define RB_TICK_ATTR(f) f
#define RB_VM_TICK() rb_vm_tick()
#else
void mrbc_tick(void);
#define RB_TICK_ATTR(f) __not_in_flash_func(f)
#define RB_VM_TICK() mrbc_tick()
#endif

#define RB_TICK_US 1000u // = MRBC_TICK_UNIT（1ms）
#define RB_TICK_IRQ TIMER1_IRQ_0
#define RB_TICK_PRIO 0xE0

// コンパイル・GC の間（アプリのループへ譲れない）は割り込みでウォッチドッグを撫でる。
// 【2026-12-05、監査 M2-12】VM の枠ごとのビット（bit n = 枠 n のコンパイル、bit 8+n = GC）。
// 1 つの印を複数の VM が立て下ろししていて、ほかの VM が下ろすと撫でなくなっていた
volatile uint32_t rb_tick_feed_wd;
void rb_tick_feed_set(unsigned bit, bool on) {
    const uint32_t saved = save_and_disable_interrupts();
    if (on)
        rb_tick_feed_wd |= (1u << bit);
    else
        rb_tick_feed_wd &= (~(1u << bit));
    restore_interrupts(saved);
}
volatile uint32_t rb_tick_count;
volatile bool
    rb_want_run; // 読み込み終わった: 開始後に rb_work を呼んでほしい（filer_work は SRAM で、FB を
// 表示している間もアプリ時間の外で回るので、フラッシュの rb_work をいつも呼ぶわけにいかない）
static uint32_t tick_next;
static uint32_t tick_last; // 数え終えた実時間（µs）
static volatile bool tick_on;
static volatile unsigned
    tick_refs; // 複数 mruby VM の参照カウント（2026-11-24）

static void RB_TICK_ATTR(rb_tick_isr)(void) {
    timer1_hw->intr = 1u; // アラーム 0 の印を下ろす
    tick_next += RB_TICK_US;
    const uint32_t now = timer1_hw->timerawl;
    if (((int32_t)(tick_next - now) < 20))
        tick_next =
            ((now + RB_TICK_US)); // 遅れたら追いかけない（まとめて呼ばない）
    timer1_hw->alarm[0] = tick_next;
    // 【2026-10-17】前回からたった実時間の分だけ数える（上限 50ms）。この割り込みは優先度がいちばん低く、core0 が描画の手伝い（0xC0）・
    // FB の取得の待ち（0xD0）で埋まると入れない。1 回に 1 つしか数えないと、Ruby の時間の区切り（10ms）が実時間で約 230ms になり、
    // アプリのループへ譲る間隔が延びてウォッチドッグが働いた（画面モード 3 のテスト用アプリ）
    uint32_t n = (((now - tick_last) / RB_TICK_US));
    if ((n == 0)) {
        n = 1;
        tick_last = now;
        // アラームより早く入った（ふつうは無い）
    } else if ((n > 50u)) {
        n = 50u;
        tick_last = now;
        // 長く入れなかった: 残りは捨てる
    } else
        tick_last += ((n * RB_TICK_US));
    vtrace(VT_TICK_IN, n);
    while ((n--)) {
        rb_tick_count++;
        RB_VM_TICK();
    }
    vtrace(VT_TICK_OUT, 0);
    if (rb_tick_feed_wd)
        watchdog_update();
}

// FB の取得の間（RTOS の関所が閉じている間）は止める（2026-10-31、render.c の park_gate）。mruby の tick はフラッシュの mrb_tick を呼ぶので。
// 実時間で数えるので、止めた分は次に入ったときに数える
void __not_in_flash_func(rb_tick_gate)(bool closed) {
    if ((!tick_on))
        return;
    if (closed)
        nvic_hw->icer[(RB_TICK_IRQ / 32u)] = ((1u << (RB_TICK_IRQ % 32u)));
    else
        nvic_hw->iser[(RB_TICK_IRQ / 32u)] = ((1u << (RB_TICK_IRQ % 32u)));
}

void rb_tick_start(void) {
    const uint32_t saved = save_and_disable_interrupts();
    tick_refs++;
    if (tick_on) {
        restore_interrupts(saved);
        return;
    }
    tick_on = true;
    irq_set_exclusive_handler(RB_TICK_IRQ, rb_tick_isr);
    irq_set_priority(RB_TICK_IRQ, RB_TICK_PRIO);
    timer1_hw->intr = 1u;
    hw_set_bits((&timer1_hw->inte), 1u);
    tick_last = timer1_hw->timerawl;
    tick_next = ((tick_last + RB_TICK_US));
    timer1_hw->alarm[0] = tick_next;
    irq_set_enabled(RB_TICK_IRQ, true);
    restore_interrupts(saved);
}

void rb_tick_stop(void) {
    const uint32_t saved = save_and_disable_interrupts();
    if (tick_refs)
        tick_refs--;
    if ((tick_refs || (!tick_on))) {
        restore_interrupts(saved);
        return;
    }
    tick_on = false;
    irq_set_enabled(RB_TICK_IRQ, false);
    hw_clear_bits((&timer1_hw->inte), 1u);
    timer1_hw->armed = 1u; // 張ってあるアラームを外す（書くと外れる）
    timer1_hw->intr = 1u;
    irq_remove_handler(RB_TICK_IRQ, rb_tick_isr);
    rb_tick_feed_wd = 0u;
    restore_interrupts(saved);
}

#if SGNANO_RUBY_MRUBY
// mruby-task の割り込み禁止の区間（入れ子・複数タスク対応）: tick の割り込みだけを止める
// 【2026-12-05、監査 M2-11】深さは VM の枠（rb_vm_slot: 0 = ファイラーの Ruby、1.. = 子）ごとに数える。
// 区間の中で SIGKILL / SIGSTOP を受けた VM の分が戻らず、ほかの VM の tick まで止まったままになっていた。
// VM が終わったら rb_tick_irq_reset で、その枠の分を捨てる
#define RB_TICK_SLOTS 8u
int rb_vm_slot(void);
static volatile uint8_t irq_depth[RB_TICK_SLOTS];
static volatile unsigned irq_total;
static unsigned tick_slot(void) {
    const int s = rb_vm_slot();
    return ((((s >= 0) && ((unsigned)s < RB_TICK_SLOTS)) ? (unsigned)s : 0u));
}
void mrb_task_disable_irq(void) {
    const unsigned sl = tick_slot();
    const uint32_t saved = save_and_disable_interrupts();
    if (tick_on)
        irq_set_enabled(RB_TICK_IRQ, false);
    irq_depth[sl]++;
    irq_total++;
    restore_interrupts(saved);
}
void mrb_task_enable_irq(void) {
    const unsigned sl = tick_slot();
    const uint32_t saved = save_and_disable_interrupts();
    if (irq_depth[sl]) {
        irq_depth[sl]--;
        irq_total--;
    }
    if (((!irq_total) && tick_on))
        irq_set_enabled(RB_TICK_IRQ, true);
    restore_interrupts(saved);
}
void rb_tick_irq_reset(int slot) {
    if (((slot < 0) || ((unsigned)slot >= RB_TICK_SLOTS)))
        return;
    const uint32_t saved = save_and_disable_interrupts();
    irq_total -= irq_depth[slot];
    irq_depth[slot] = 0;
    rb_tick_feed_wd &= (~((1u << (unsigned)slot) | (1u << (8u + (unsigned)slot))));
    if (((!irq_total) && tick_on))
        irq_set_enabled(RB_TICK_IRQ, true);
    restore_interrupts(saved);
}
#endif
// mruby/c の割り込み禁止の区間（タスクの列を触る間）: tick の割り込みだけを止める
void mrbc_hal_disable_irq(void) {
    if (tick_on)
        irq_set_enabled(RB_TICK_IRQ, false);
}
void mrbc_hal_enable_irq(void) {
    if (tick_on)
        irq_set_enabled(RB_TICK_IRQ, true);
}
void mrbc_hal_init(void) {
} // tick は rb_tick_start（実行のたび）。mrbc_init は 1 回目にしか呼ばない
