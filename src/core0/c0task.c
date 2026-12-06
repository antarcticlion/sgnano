// Core 0 サブタスク基盤の実装（2026-11-24）。概要は c0task.h。
#include "core0/c0task.h"
#include "video/render.h"
#include "app/crash.h"
#include "m33beatos.h"
#include "mb_port.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"
#include "hardware/regs/intctrl.h"
#include "pico/multicore.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

// アセンブリ（c0task_m33.S）とオフセットの一致をコンパイル時に保証
_Static_assert((offsetof(c0task_t, sp) == 0u), "sp offset");
_Static_assert((offsetof(c0task_t, splim) == 4u), "splim offset");
_Static_assert((offsetof(c0task_t, dcp) == 8u), "dcp offset");
_Static_assert((offsetof(c0task_t, dcp_saved) == 32u), "dcp_saved offset");
_Static_assert((offsetof(c0task_t, fault_cfsr) == 36u), "fault_cfsr offset");
_Static_assert((offsetof(c0task_t, state) == 40u), "state offset");
_Static_assert((offsetof(c0task_t, faulted) == 43u), "faulted offset");
_Static_assert((C0T_DEAD == 4u), "C0T_DEAD");

// render.c / vga.c 側の軽量状態照会（すべて SRAM 配置）
extern bool render_has_work(void);
extern bool render_fe_busy(void);
extern bool vga_has_core0_req(void);

// アセンブリハンドラ
extern void c0_svc(void), c0_pendsv(void), c0_usagefault(void);

// ---- Core 0 ベクタ表（core1_vectors と完全分離）----
#define C0_VEC_WORDS (16u + NUM_IRQS)
static uint32_t core0_vectors[C0_VEC_WORDS] __attribute__((aligned(512)));

// ---- 共有状態（SRAM）----
// ハードウェア spin_lock スロットを消費しないよう、ARMv8-M のアトミック（LDAEXB/STREXB）で排他する
static c0task_t slots[C0TASK_MAX];
static volatile uint8_t c0_spin;
static volatile bool c0_inited;
static int c0_db = -1;  // core1 -> core0 通知用 doorbell
static int sem_db = -1; // core0 -> core1 セマフォ起床通知用 doorbell

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static inline uint32_t __not_in_flash_func(c0_spin_lock)(volatile uint8_t *lk) {
    const uint32_t irq = save_and_disable_interrupts();
    while ((__atomic_exchange_n(lk, 1u, __ATOMIC_ACQUIRE) != 0u))
        tight_loop_contents();
    return irq;
}
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static inline void __not_in_flash_func(c0_spin_unlock)(volatile uint8_t *lk,
                                                       uint32_t irq) {
    __atomic_store_n(lk, 0u, __ATOMIC_RELEASE);
    restore_interrupts(irq);
}

// アセンブリからも参照する変数
c0task_t *volatile c0_cur;
c0task_t *volatile c0_dcp_owner;
uint32_t *volatile c0_loop_msp;
volatile uint32_t c0_in_subtask;
volatile uint32_t c0_need_preempt;

static volatile uint32_t
    c0_qmi_pause; // >0: sysdisk のフラッシュ書込中（Core 0 は SRAM のみ）
static uint32_t c0_rr_next; // ラウンドロビンの次の開始スロット
static volatile uint32_t c0_slice_lines;
static volatile uint32_t
    c0_active_runnable; // 同時に READY な数（タイムスライス判定用）

volatile uint32_t c0task_total_run_us;

// ---- Core 0 -> Core 1 セマフォ起床リング（SPSC ロックフリー + Core 0 側割り込み保護）----
#define SEM_RING_N 16u
static mb_sem_t *volatile sem_ring[SEM_RING_N];
static volatile uint32_t sem_head, sem_tail;
static volatile uint8_t sem_spin;

// Core 0 の 64bit 時刻（TIMER0、SRAM 配置。割り込みや描画ループからフラッシュを呼ばない）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static inline uint64_t __not_in_flash_func(c0_now_us)(void) {
    uint32_t hi = timer_hw->timerawh, lo;
    for (;;) {
        lo = timer_hw->timerawl;
        const uint32_t hi2 = timer_hw->timerawh;
        if ((hi2 == hi))
            break;
        hi = hi2;
    }
    return ((((uint64_t)hi << 32) | lo));
}

// ---- Core 1 -> Core 0 doorbell 通知 ----
/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_kick)(void) {
    __dmb();
    if ((c0_db >= 0))
        sio_hw->doorbell_out_set = ((1u << c0_db));
    __sev();
}

// ---- Core 0 の doorbell ISR（優先度 0xC0）----
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(c0_bell_isr)(void) {
    const uint32_t in = sio_hw->doorbell_in_set;
    if (((c0_db >= 0) && (in & (1u << c0_db)))) {
        sio_hw->doorbell_in_clr = ((1u << c0_db));
        c0_need_preempt = 1u;
        if (c0_in_subtask)
            scb_hw->icsr = M33_ICSR_PENDSVSET_BITS;
    }
}

// ---- Core 0 の MSP 側 UsageFault（本来起きないはず。crash_note を残して停止）----
static char c0_msp_msg[] =
    "Core0 MSP UsageFault"; // RAM（フラッシュ文字列を読まない）
void __attribute__((noreturn))
__not_in_flash_func(c0_msp_fault)(uint32_t exc_return, uint32_t msp,
                                  uint32_t psp) {
    __asm volatile("cpsid i");
    const uint32_t *fr =
        (const uint32_t *)(uintptr_t)((exc_return & 4u) ? psp : msp);
    crash_note(CRASH_RTOS_FAULT, c0_msp_msg, fr[6], fr[5]);
    for (;;)
        __asm volatile("wfi");
}

// ---- 初期化 ----
void c0task_init(void) {
    if (c0_inited)
        return;
    if ((c0_db < 0))
        c0_db = multicore_doorbell_claim_unused(3u, false);
    if ((sem_db < 0))
        sem_db = multicore_doorbell_claim_unused(3u, false);
    memset(slots, 0, sizeof slots);
    c0_spin = 0u;
    sem_spin = 0u;
    __dmb();
    c0_inited = true;
}

void c0task_core0_init(void) {
    if ((!c0_inited))
        c0task_init();
    // Core 0 用の独立ベクタ表を作成（core1_vectors と独立）
    memcpy(core0_vectors, (const void *)scb_hw->vtor, sizeof core0_vectors);
    core0_vectors[6] = (uint32_t)(uintptr_t)c0_usagefault;
    core0_vectors[11] = (uint32_t)(uintptr_t)c0_svc;
    core0_vectors[14] = (uint32_t)(uintptr_t)c0_pendsv;
    __dsb();
    scb_hw->vtor = (uint32_t)(uintptr_t)core0_vectors;
    __dsb();
    __isb();

    // 優先度: UsageFault=0x00, SVCall=0xE0, PendSV=0xF0
    // SHPR1 (shpr[0]): [23:16] = UsageFault
    // SHPR2 (shpr[1]): [31:24] = SVCall
    // SHPR3 (shpr[2]): [23:16] = PendSV
    scb_hw->shpr[0] = ((
        scb_hw->shpr[0] &
        (~(0xFFu
           << 16)))); // UsageFault の優先度 0（いちばん高い）。0 を OR しない（2026-11-28、cppcheck）
    scb_hw->shpr[1] = (((scb_hw->shpr[1] & (~(0xFFu << 24))) | (0xE0u << 24)));
    scb_hw->shpr[2] = (((scb_hw->shpr[2] & (~(0xFFu << 16))) | (0xF0u << 16)));
    scb_hw->shcsr |= M33_SHCSR_USGFAULTENA_BITS;
    // RP2350 DCP（CP4）を Core 0 で許可し、REFD で engaged フラグを 0 に初期化
    // （engaged=1 が残っていると pico_double が毎回 generic_save_state へ落ちて倍精度が約 2.2 倍遅くなる）
    scb_hw->cpacr |= ((3u << 8));
    __dsb();
    __isb();
    {
        uint32_t d0, d1;
        __asm volatile("mrrc p4, #0, %0, %1, c10" : "=r"(d0), "=r"(d1));
        (void)d0;
        (void)d1;
    }

    if ((c0_db >= 0)) {
        irq_set_exclusive_handler(SIO_IRQ_BELL, c0_bell_isr);
        irq_set_priority(SIO_IRQ_BELL, 0xC0);
        irq_set_enabled(SIO_IRQ_BELL, true);
    }
}

// ---- Core 0 -> Core 1 セマフォ通知 ----
void c0task_core1_bell_init(void) {
    if ((!c0_inited))
        c0task_init();
}

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_core1_bell_isr)(uint32_t bell_in) {
    if (((sem_db < 0) || (!(bell_in & (1u << sem_db)))))
        return;
    sio_hw->doorbell_in_clr = ((1u << sem_db));
    for (unsigned guard = 0; (guard < SEM_RING_N); (guard++)) {
        mb_sem_t *s = NULL;
        const uint32_t save = c0_spin_lock((&sem_spin));
        if ((sem_tail != sem_head)) {
            s = sem_ring[(sem_tail & (SEM_RING_N - 1u))];
            sem_tail++;
        }
        c0_spin_unlock((&sem_spin), save);
        if ((!s))
            break;
        mb_sem_give_isr(s);
    }
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_sem_give)(void *sem) {
    if ((((!sem) || (sem_db < 0)) || (!c0_inited)))
        return;
    const uint32_t save = c0_spin_lock((&sem_spin));
    if (((uint32_t)(sem_head - sem_tail) < SEM_RING_N)) {
        sem_ring[(sem_head & (SEM_RING_N - 1u))] = (mb_sem_t *)sem;
        sem_head++;
    }
    c0_spin_unlock((&sem_spin), save);
    __dmb();
    sio_hw->doorbell_out_set = ((1u << sem_db));
}

// ---- S: フラッシュ消去・書込時の Core 0 一時退避（SRAM 配置）----
/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_pause_qmi)(void) {
    if ((!c0_inited))
        return;
    const uint32_t save = c0_spin_lock((&c0_spin));
    c0_qmi_pause++;
    c0_spin_unlock((&c0_spin), save);
    c0task_kick();
    const uint32_t t0 = timer_hw->timerawl;
    while ((c0_in_subtask && ((uint32_t)(timer_hw->timerawl - t0) < 2000u)))
        tight_loop_contents();
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_resume_qmi)(void) {
    if ((!c0_inited))
        return;
    const uint32_t save = c0_spin_lock((&c0_spin));
    if (c0_qmi_pause)
        c0_qmi_pause--;
    c0_spin_unlock((&c0_spin), save);
    c0task_kick();
}

// ---- サブタスク入口・自己制御（Core 0 上で実行）----
static void __not_in_flash_func(c0_task_trampoline)(c0task_t *t) {
    t->fn(t->arg);
    c0task_exit_self();
    for (;;) {
    }
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void *__not_in_flash_func(c0task_current_user)(void) {
    c0task_t *t = c0_cur;
    return ((t ? t->user : NULL));
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_yield)(void) {
    if ((!c0_in_subtask))
        return;
    __asm volatile("svc #1" ::: "memory");
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_sleep_us)(uint32_t us) {
    c0task_t *t = c0_cur;
    if (((!c0_in_subtask) || (!t)))
        return;
    t->wake_us = ((c0_now_us() + (uint64_t)(us ? us : 1u)));
    __dmb();
    t->state = C0T_SLEEP;
    __dmb();
    __asm volatile("svc #1" ::: "memory");
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_exit_self)(void) {
    c0task_t *t = c0_cur;
    if (((!c0_in_subtask) || (!t)))
        return;
    t->state = C0T_DEAD;
    __dmb();
    __asm volatile("svc #1" ::: "memory");
}

// ---- Core 0 の描画ループ・ISR からのスケジューリング（すべて SRAM 配置）----
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_preempt_isr)(void) {
    c0_need_preempt = 1u;
    if (c0_in_subtask)
        scb_hw->icsr = M33_ICSR_PENDSVSET_BITS;
}

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(c0task_line_tick_isr)(void) {
    if ((!c0_in_subtask))
        return;
    c0task_t *t = c0_cur;
    bool need =
        ((((render_has_work() || render_fe_busy()) || vga_has_core0_req()) ||
          (c0_qmi_pause != 0u)));
    if ((((!need) && t) && (t->suspended || t->kill_req)))
        need = true;
    if ((!need)) {
        const uint32_t sl = ((c0_slice_lines + 1u));
        c0_slice_lines = sl;
        if (((sl >= 32u) && (c0_active_runnable > 1u)))
            need = true; // ~1ms ラウンドロビン
    }
    if (need) {
        c0_need_preempt = 1u;
        scb_hw->icsr = M33_ICSR_PENDSVSET_BITS;
    }
}

// サブタスクへ入る（SVC #0 で c0_svc が MSP 退避・PSP 復元を行う）
static __attribute__((noinline)) void
__not_in_flash_func(c0_enter_task)(c0task_t *t) {
    c0_cur = t;
    c0_need_preempt = 0u;
    __dmb();
    c0_in_subtask = 1u;
    __dmb();
    // ここで最終確認: 以降に来た ISR は c0_need_preempt=1 + PendSV を立てるのでレースしない
    if (((((c0_qmi_pause != 0u) || render_fe_busy()) || vga_has_core0_req()) ||
         render_has_work())) {
        c0_in_subtask = 0u;
        __dmb();
        return;
    }
    __asm volatile("svc #0" ::: "memory");
}

/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
bool __not_in_flash_func(c0task_run_idle)(void) {
    if ((((c0_qmi_pause != 0u) || render_fe_busy()) || vga_has_core0_req()))
        return false;

    const uint64_t now = c0_now_us();
    unsigned runnable = 0u;
    c0task_t *pick = NULL;

    for (unsigned k = 0; (k < C0TASK_MAX); (k++)) {
        const unsigned idx = (((c0_rr_next + k) & (C0TASK_MAX - 1u)));
        c0task_t *t = (&slots[idx]);
        const uint8_t st = t->state;
        if (((st == C0T_FREE) || (st == C0T_DEAD)))
            continue;
        if (t->kill_req) {
            if ((c0_dcp_owner == t))
                c0_dcp_owner = NULL;
            t->state = C0T_DEAD;
            __dmb();
            continue;
        }
        if ((st == C0T_SLEEP)) {
            if (((int64_t)(now - t->wake_us) >= 0)) {
                t->state = C0T_READY;
                __dmb();
            } else {
                continue;
            }
        }
        if (t->suspended)
            continue;
        runnable++;
        if ((!pick)) {
            pick = t;
            c0_rr_next = (((idx + 1u) & (C0TASK_MAX - 1u)));
        }
    }

    c0_active_runnable = runnable;
    if ((!pick))
        return false;

    pick->switches++;
    c0_slice_lines = 0u;
    const uint32_t t0 = timer_hw->timerawl;
    c0_enter_task(pick);
    const uint32_t dt = ((timer_hw->timerawl - t0));
    pick->run_us += dt;
    c0task_total_run_us += dt;

    // 状態確定と c0_cur=NULL をロック下で原子的に行う（c0task_destroy とのレースを完全に防止）
    const uint32_t save = c0_spin_lock((&c0_spin));
    if (((pick->kill_req && (pick->state != C0T_DEAD)) &&
         (pick->state != C0T_FREE))) {
        pick->state = C0T_DEAD;
    }
    if (((pick->state == C0T_DEAD) && (c0_dcp_owner == pick)))
        c0_dcp_owner = NULL;
    c0_cur = NULL;
    c0_spin_unlock((&c0_spin), save);
    return true;
}

// ---- Core 1 側からの管理 API ----
c0task_t *c0task_create(void (*fn)(void *), void *arg, void *user, void *stack,
                        uint32_t stack_bytes, const char *name) {
    if (((((!fn) || (!stack)) || (stack_bytes < 512u)) || (!c0_inited)))
        return NULL;
    // スタックを 0xA5A5A5A5 で塗る（未使用量計測用）
    uint32_t *p = (uint32_t *)stack;
    const uint32_t words = ((stack_bytes / 4u));
    for (uint32_t i = 0; (i < words); (i++))
        p[i] = MB_STACK_FILL;

    // 8 バイト整列のスタック末尾に初期例外フレーム + callee-saved 枠を積む
    uintptr_t top = ((((uintptr_t)stack + stack_bytes) & (~(uintptr_t)7u)));
    uint32_t *sp = (uint32_t *)top;
    // ハードウェア復帰フレーム（8 語）
    *--sp = 0x01000000u;                                         // xPSR (Thumb)
    *--sp = (((uint32_t)(uintptr_t)c0_task_trampoline & (~1u))); // PC
    *--sp = 0xFFFFFFFFu;        // LR（戻らない）
    *--sp = 0u;                 // R12
    *--sp = 0u;                 // R3
    *--sp = 0u;                 // R2
    *--sp = 0u;                 // R1
    uint32_t *r0_slot = (--sp); // R0 = c0task_t *t（後で埋める）
    // ソフトウェア復帰フレーム（9 語: r4-r11, EXC_RETURN）
    *--sp = 0xFFFFFFFDu; // EXC_RETURN (Thread, PSP, No FP)
    for (unsigned i = 0; (i < 8u); (i++))
        *--sp = 0u; // r4..r11

    c0task_t *t = NULL;
    const uint32_t save = c0_spin_lock((&c0_spin));
    for (unsigned i = 0; (i < C0TASK_MAX); (i++)) {
        if ((slots[i].state == C0T_FREE)) {
            t = (&slots[i]);
            memset(t, 0, sizeof *t);
            *r0_slot = (uint32_t)(uintptr_t)t;
            t->sp = sp;
            t->splim = ((((uintptr_t)stack + 7u) & (~(uintptr_t)7u)));
            t->fn = fn;
            t->arg = arg;
            t->user = user;
            t->stack = (uint8_t *)stack;
            t->stack_size = stack_bytes;
            snprintf(t->name, sizeof t->name, "%s", (name ? name : "c0"));
            __dmb();
            t->state = C0T_READY;
            break;
        }
    }
    c0_spin_unlock((&c0_spin), save);
    if (t)
        c0task_kick();
    return t;
}

void c0task_suspend(c0task_t *t) {
    if ((!t))
        return;
    t->suspended = 1u;
    c0task_kick();
}

void c0task_resume(c0task_t *t) {
    if ((!t))
        return;
    t->suspended = 0u;
    c0task_kick();
}

void c0task_kill(c0task_t *t) {
    if ((!t))
        return;
    t->suspended = 0u;
    t->kill_req = 1u;
    c0task_kick();
}

bool c0task_is_dead(const c0task_t *t) {
    return (((!t) || (((t->state == C0T_DEAD) || (t->state == C0T_FREE)) &&
                      (c0_cur != t))));
}

bool c0task_is_faulted(const c0task_t *t, uint32_t *cfsr_out) {
    if (((!t) || (!t->faulted)))
        return false;
    if (cfsr_out)
        *cfsr_out = t->fault_cfsr;
    return true;
}

void c0task_destroy(c0task_t *t) {
    if (((!t) || (!c0_inited)))
        return;
    // Core 0 が完全に退避し終わる（c0_cur != t かつ state == DEAD/FREE）まで待ってから FREE に戻す
    const uint32_t t0 = timer_hw->timerawl;
    for (;;) {
        const uint32_t save = c0_spin_lock((&c0_spin));
        if (((c0_cur != t) &&
             ((t->state == C0T_DEAD) || (t->state == C0T_FREE)))) {
            if ((c0_dcp_owner == t))
                c0_dcp_owner = NULL;
            t->user = NULL;
            t->kill_req = 0u;
            t->state = C0T_FREE;
            c0_spin_unlock((&c0_spin), save);
            return;
        }
        t->kill_req = 1u;
        c0_spin_unlock((&c0_spin), save);
        c0task_kick();
        // cppcheck-suppress unsignedLessThanZero ; 時計の差（符号なしの引き算）と 5ms の比べ。cppcheck の読み違い（2026-11-28）
        if (((uint32_t)(timer_hw->timerawl - t0) >= 5000u))
            return;
        tight_loop_contents();
    }
}

unsigned c0task_snapshot(c0task_snap_t *out, unsigned max) {
    if ((!c0_inited))
        return 0u;
    unsigned total = 0u, filled = 0u;
    const uint32_t save = c0_spin_lock((&c0_spin));
    for (unsigned i = 0; (i < C0TASK_MAX); (i++)) {
        const c0task_t *t = (&slots[i]);
        if ((t->state == C0T_FREE))
            continue;
        if ((out && (filled < max))) {
            c0task_snap_t *d = (&out[(filled++)]);
            memset(d, 0, sizeof *d);
            memcpy(d->name, t->name, sizeof d->name);
            d->state = t->state;
            d->current = ((((c0_cur == t) && c0_in_subtask) ? 1u : 0u));
            d->suspended = t->suspended;
            d->qmi = (((((uintptr_t)t->stack >> 28) == 1u) ? 1u : 0u));
            d->stack_size = t->stack_size;
            d->stack = (const uint32_t *)(const void *)t->stack;
            d->run_us = t->run_us;
            d->switches = t->switches;
        }
        total++;
    }
    c0_spin_unlock((&c0_spin), save);
    return total;
}
