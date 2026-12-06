// 止まったときの記録（2026-10-24）。panic・HardFault・M33BEATOS の誤りのとき、中身を再起動をまたいで残る RAM に書いておき、
// 次の起動で出す（crash_boot_print）。それまでは止まった場所の印（crumb.h）しか残らず、Doom の E1M1 で起きた再起動が
// 「USB のタスクが hcd_edpt_xfer の中」としか分からなかった（UART のログを記録していないと panic の文は消える）。
// 書いたあとはその場で止まり、ウォッチドッグが再起動する（今までと同じ）。最後の記録は crash_last に残す（SWD で読める）
#include "app/crash.h"
#include "m33beatos.h"
#include "hardware/structs/scb.h"
#include "hardware/sync.h"
#include "pico.h"
#include "pico/platform.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define CRASH_MAGIC 0x43525348u // "CRSH"
static crash_rec_t __uninitialized_ram(crash_keep);
crash_rec_t crash_last; // 起動のときに写す（0 = 前の起動は記録なしで終わった）

static void __not_in_flash_func(put_str)(char *d, unsigned cap, const char *s) {
    unsigned i = 0;
    while (((s && s[i]) && ((i + 1u) < cap))) {
        d[i] = s[i];
        i++;
    }
    d[i] = 0;
}
static void __not_in_flash_func(begin)(uint32_t kind) {
    crash_keep.magic = 0;
    crash_keep.kind = kind;
    crash_keep.core = get_core_num();
    put_str(crash_keep.task, sizeof crash_keep.task,
            (((crash_keep.core == 1u) && mb_cur) ? mb_cur->name : "-"));
    crash_keep.cfsr = scb_hw->cfsr;
    crash_keep.hfsr = scb_hw->hfsr;
    crash_keep.mmfar = scb_hw->mmfar;
    crash_keep.bfar = scb_hw->bfar;
}

// SDK の panic から（CMake の PICO_PANIC_FUNCTION）。TinyUSB の HCD の "ep %02X was already available" など
void __attribute__((noreturn)) sgnano_panic(const char *fmt, ...) {
    const uint32_t irq = save_and_disable_interrupts();
    (void)irq;
    begin(CRASH_PANIC);
    crash_keep.pc = 0;
    crash_keep.lr = (uint32_t)(uintptr_t)__builtin_return_address(0);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(crash_keep.msg, sizeof crash_keep.msg, (fmt ? fmt : ""), ap);
    va_end(ap);
    crash_keep.magic = CRASH_MAGIC;
    printf("\n*** PANIC (core %lu, task %s): %s\n",
           (unsigned long)crash_keep.core, crash_keep.task, crash_keep.msg);
    for (;;)
        __wfi();
}

// M33BEATOS の誤り（mb_port_rp2350.c から）
void crash_note(uint32_t kind, const char *msg, uint32_t pc, uint32_t lr) {
    begin(kind);
    crash_keep.pc = pc;
    crash_keep.lr = lr;
    put_str(crash_keep.msg, sizeof crash_keep.msg, msg);
    crash_keep.magic = CRASH_MAGIC;
}

// HardFault（両コア。SDK の弱いシンボル isr_hardfault を置き換える。core1 の表の写しも core0 の表から作るので同じ）。
// 積まれた枠（r0-r3, r12, lr, pc, xpsr）から PC と LR を取る。どちらのスタックかは EXC_RETURN の bit2
static char hf_thread[] = "HardFault (thread stack)",
            hf_main[] =
                "HardFault (main stack)"; // RAM（フラッシュの文字列を読まない）
void __not_in_flash_func(crash_hardfault_c)(const uint32_t *frame,
                                            uint32_t exc_return) {
    begin(CRASH_HARDFAULT);
    crash_keep.pc = frame[6];
    crash_keep.lr = frame[5];
    put_str(crash_keep.msg, sizeof crash_keep.msg,
            ((exc_return & 4u) ? hf_thread : hf_main));
    crash_keep.magic = CRASH_MAGIC;
    for (;;)
        __wfi();
}
void __attribute__((naked)) __not_in_flash_func(isr_hardfault)(void) {
    __asm volatile("tst lr, #4\n"
                   "ite eq\n"
                   "mrseq r0, msp\n"
                   "mrsne r0, psp\n"
                   "mov r1, lr\n"
                   "b crash_hardfault_c\n");
}

static const char *kind_name(uint32_t k) {
    switch (k) {
    case CRASH_PANIC:
        return "panic";
    case CRASH_HARDFAULT:
        return "HardFault";
    case CRASH_RTOS_FAULT:
        return "M33BEATOS fault";
    case CRASH_RTOS_PANIC:
        return "M33BEATOS panic";
    default:
        return "?";
    }
}
// 起動のとき（boot() から）: 前の起動の記録があれば出し、crash_last に写して消す
void crash_boot_print(void) {
    if ((crash_keep.magic != CRASH_MAGIC)) {
        memset((&crash_last), 0, sizeof crash_last);
        return;
    }
    crash_last = crash_keep;
    crash_last.msg[(sizeof crash_last.msg - 1u)] = 0;
    crash_last.task[(sizeof crash_last.task - 1u)] = 0;
    crash_keep.magic = 0;
    printf("[boot] ** the previous boot stopped: %s on core %lu, task %s: %s\n",
           kind_name(crash_last.kind), (unsigned long)crash_last.core,
           crash_last.task, crash_last.msg);
    printf(
        "[boot] ** pc=%08lx lr=%08lx cfsr=%08lx hfsr=%08lx mmfar=%08lx bfar=%08lx\n",
        (unsigned long)crash_last.pc, (unsigned long)crash_last.lr,
        (unsigned long)crash_last.cfsr, (unsigned long)crash_last.hfsr,
        (unsigned long)crash_last.mmfar, (unsigned long)crash_last.bfar);
}
