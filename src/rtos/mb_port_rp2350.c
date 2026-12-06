// M33BEATOS の RP2350 の移植の層（2026-10-17）。core1 で動かす。時計とアラームは TIMER1（1MHz）、アラームは 1 番（0 番は Ruby の tick）。
// - 時刻: TIMER1 の 64 ビットの数（µs）。core0 の time_us_64（TIMER0）とは別の数なので、core0 と時刻を比べるときは TIMER0 を使う
// - アラーム: alarm[1] は下位 32 ビットとの比較。遠い期限は 2^30 µs で頭打ちにし、早く起きたらカーネルが張り直す
// - 例外の表: 両コアは既定で同じ表を使う。core1 には表の写しを持たせ（VTOR）、PendSV・SVC・UsageFault をそこにだけ入れる
//   （core0 の Ruby も PSP で走るので、同じ表だと core0 の誤りまで M33BEATOS が受けてしまう）。irq_set_exclusive_handler を
//   core1 から呼べば、この写しに書かれる（SDK は呼んだコアの VTOR の表へ書く）
#include "app/crash.h"
#include "mb_port.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/scb.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/regs/intctrl.h"
#include "pico/platform.h"
#include <stdio.h>
#include <string.h>

#ifndef MB_ALARM_IRQ_PRIO
#define MB_ALARM_IRQ_PRIO 0x40 // カーネルの排他（BASEPRI 0x20）で止まる
#endif
#define MB_ALARM_NUM 1u
#define MB_ALARM_IRQ (TIMER1_IRQ_0 + MB_ALARM_NUM)
#define MB_VEC_WORDS (16u + NUM_IRQS)

extern void mb_pendsv(void), mb_svc(void), mb_usagefault(void);
static uint32_t core1_vectors[MB_VEC_WORDS] __attribute__((aligned(512)));

uint64_t __not_in_flash_func(mb_port_now_us)(void) {
    uint32_t hi = timer1_hw->timerawh, lo;
    for (;;) { // 上位が変わらない間に読んだ下位だけを使う
        lo = timer1_hw->timerawl;
        const uint32_t hi2 = timer1_hw->timerawh;
        if ((hi2 == hi))
            break;
        hi = hi2;
    }
    return ((((uint64_t)hi << 32) | lo));
}

void __not_in_flash_func(mb_port_alarm_set)(uint64_t at) {
    const uint64_t now = mb_port_now_us();
    uint64_t d = (((at > now) ? (at - now) : 0));
    if ((d > (1u << 30)))
        d = ((1u << 30));
    if ((d < 2u)) { // もう来ている・すぐ: 比較を待たずに割り込みを起こす
        timer1_hw->armed = ((1u << MB_ALARM_NUM));
        irq_set_pending(MB_ALARM_IRQ);
        return;
    }
    timer1_hw->alarm[MB_ALARM_NUM] = (uint32_t)(now + d);
    // 書いている間に期限を過ぎていたら（d が小さいとき）、比較が一周するまで来ないので自分で起こす
    if ((((int32_t)(timer1_hw->timerawl - (uint32_t)(now + d)) >= 0) &&
         (timer1_hw->armed & (1u << MB_ALARM_NUM)))) {
        timer1_hw->armed = ((1u << MB_ALARM_NUM));
        irq_set_pending(MB_ALARM_IRQ);
    }
}

void __not_in_flash_func(mb_port_alarm_cancel)(void) {
    timer1_hw->armed = ((1u << MB_ALARM_NUM)); // 1 を書くと外れる
    timer1_hw->intr = ((1u << MB_ALARM_NUM));
}

static void __not_in_flash_func(alarm_irq)(void) {
    timer1_hw->intr = ((1u << MB_ALARM_NUM));
    mb_kernel_alarm();
}

void __attribute__((noreturn)) mb_port_panic(const char *why) {
    __asm volatile("cpsid i");
    crash_note(CRASH_RTOS_PANIC, why, 0,
               (uint32_t)(uintptr_t)__builtin_return_address(
                   0)); // 再起動をまたいで残す（app/crash.c）
    printf("[rtos] PANIC: %s\n", why);
    for (;;)
        __asm volatile("wfi");
}

// 誤りのあとタスクを続けさせる先（2026-11-07）。弱いシンボル: SGX が置き換える（そのタスクのプログラムを終わらせる口を返す）。0 = 続けさせない
__attribute__((weak)) uintptr_t mb_fault_resume_pc(mb_task_t *t,
                                                   uint32_t cfsr) {
    (void)t;
    (void)cfsr;
    return 0;
}

// UsageFault（mb_usagefault）から、止まる前に呼ぶ。タスク（PSP）で起きて、続けさせる先があるなら、そのタスクのスタックの
// 下限から 2KB 上に例外の枠を作り直し、その番地（新しい PSP）を返す。あふれた辺りはもう使わないので上書きしてよい
// （続きの関数は少しのスタックで longjmp し、タスクの頭の setjmp の位置へ戻る）。0 = 戻せない（今までどおり止まる）
uint32_t mb_port_fault_recover(uint32_t exc_return, uint32_t msp,
                               uint32_t psp) {
    (void)msp;
    (void)psp;
    mb_task_t *t = mb_cur;
    if (((((!(exc_return & 4u)) || (!t)) || (!t->stack)) || (!t->splim)))
        return 0;
    const uint32_t cfsr = scb_hw->cfsr;
    const uintptr_t pc = mb_fault_resume_pc(t, cfsr);
    // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では SGX の mb_fault_resume_pc がリンク時に差し替わる
    if ((!pc))
        return 0;
    const uintptr_t top = (((uintptr_t)t->stack + t->stack_size));
    uintptr_t sp = ((((uintptr_t)t->splim + 2048u) & (~(uintptr_t)7u)));
    if (((sp + 64u) > top))
        return 0;
    uint32_t *f = (uint32_t *)sp;
    for (unsigned i = 0; (i < 8u); (i++))
        f[i] = 0;
    f[0] = (uint32_t)cfsr;           // r0: 続きの関数の引数（誤りの印）
    f[5] = 0xFFFFFFFFu;              // lr: 戻らない
    f[6] = (((uint32_t)pc & (~1u))); // pc
    f[7] = 0x01000000u;              // xPSR: Thumb
    scb_hw->cfsr = cfsr;             // 1 を書いて下ろす
    *(volatile uint32_t *)0xE000EF34u &=
        (~1u); // FPCCR.LSPACT: 遅らせた浮動小数点の保存を取りやめる（枠は捨てた）
    printf(
        "[rtos] FAULT cfsr=%08lx in task %s: the task continues at %08lx to end its program\n",
        (unsigned long)cfsr, (t->name ? t->name : "?"), (unsigned long)pc);
    return (uint32_t)sp;
}

// 本物の誤り（UsageFault の NOCP 以外、印のあるタスクの NOCP、STKOF など）。弱いシンボル: 試しのファームが置き換える
__attribute__((weak, noreturn)) void mb_port_fault(uint32_t exc_return,
                                                   uint32_t msp, uint32_t psp) {
    __asm volatile("cpsid i");
    { // 再起動をまたいで残す（app/crash.c）。積まれた枠の PC・LR
        const uint32_t *fr =
            (const uint32_t *)(uintptr_t)((exc_return & 4u) ? psp : msp);
        crash_note(CRASH_RTOS_FAULT, "UsageFault / STKOF", fr[6], fr[5]);
    }
    printf(
        "[rtos] FAULT cfsr=%08lx exc_return=%08lx msp=%08lx psp=%08lx task=%s\n",
        (unsigned long)scb_hw->cfsr, (unsigned long)exc_return,
        (unsigned long)msp, (unsigned long)psp, (mb_cur ? mb_cur->name : "-"));
    for (;;)
        __asm volatile("wfi");
}

// core1 で mb_start() より前に呼ぶ: 例外の表の写しを作って VTOR を替え、アラームの割り込みをつなぐ
void mb_port_rp2350_init(void) {
    memcpy(core1_vectors, (const void *)scb_hw->vtor, sizeof core1_vectors);
    core1_vectors[6] = (uint32_t)(uintptr_t)mb_usagefault;
    core1_vectors[11] = (uint32_t)(uintptr_t)mb_svc;
    core1_vectors[14] = (uint32_t)(uintptr_t)mb_pendsv;
    __dsb();
    scb_hw->vtor = (uint32_t)(uintptr_t)core1_vectors;
    __dsb();
    __isb();
    mb_port_alarm_cancel();
    hw_set_bits((&timer1_hw->inte), (1u << MB_ALARM_NUM));
    irq_set_exclusive_handler(MB_ALARM_IRQ, alarm_irq);
    irq_set_priority(MB_ALARM_IRQ, MB_ALARM_IRQ_PRIO);
    irq_set_enabled(MB_ALARM_IRQ, true);
}

// スタックがフラッシュ・PSRAM（0x10000000〜0x1FFFFFFF）: 関所のいつもの印（mb_kernel.c、2026-10-31）
bool __not_in_flash_func(mb_port_stack_qmi)(const void *stack) {
    return ((((uintptr_t)stack >> 28) == 1u));
}
