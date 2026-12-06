// pico-sdk のロックの差し替え（2026-10-23）。説明は pico_rtos_adapter.h。SDK の時間に厳しい関数から呼ばれるので SRAM
#include "rtos/pico_rtos_adapter.h"
#include "rtos/m33beatos.h"
#include "pico.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico/time.h"

static inline bool in_isr(void) {
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return (((ipsr & 0x1FFu) != 0u));
}

// core1 のタスクの中か（RTOS が走っていて、割り込みの中でない）
static inline bool irqs_masked(void) {
    uint32_t p;
    __asm volatile("mrs %0, primask" : "=r"(p));
    return (((p & 1u) != 0u));
}
// core1 のタスクの中で、眠ってよいか（RTOS が走っていて、割り込みの中でなく、割り込みも止まっていない）。止まったまま printf などを
// 呼ぶ所がある（もとからのコード）ので、そのときは今までどおり __wfe で待つ
static inline bool in_core1_task(void) {
    return (((((get_core_num() == 1u) && (!in_isr())) && (!irqs_masked())) &&
             (mb_self() != NULL)));
}

int32_t __not_in_flash_func(sg_lock_owner_id)(void) {
    if ((get_core_num() == 0u))
        return 0;
    if (in_isr())
        return 1;
    const mb_task_t *t = mb_self();
    return ((
        t ? (int32_t)((uintptr_t)t & 0x7FFFFFFFu)
          : 1)); // SRAM の番地（0x2000_0000 台）なので正の数。0・1 と重ならない
}

void __not_in_flash_func(sg_lock_wait)(void) {
    if (in_core1_task())
        (void)mb_sleep_us(20); // 持っている低いタスクに順番を回す
    else
        __wfe();
}

bool __not_in_flash_func(sg_lock_wait_until)(uint64_t until_us) {
    if ((!in_core1_task()))
        return best_effort_wfe_or_timeout(from_us_since_boot(until_us));
    if ((time_us_64() >= until_us))
        return true;
    (void)mb_sleep_us(20);
    return ((time_us_64() >= until_us));
}
