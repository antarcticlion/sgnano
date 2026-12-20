// フラッシュを消す・書く（2026-12-19）。両コアでフラッシュのコードが走ってい
// るので、もう一方のコアを SRAM の割り込みの中で待たせてから QMI を使う。
// 待たせる合図は RTOS のコア間の呼び出しと同じ割り込み（SIO_IRQ_BELL）の、別
// の番号
#include "sgcore.h"
#include <m33beatos.h>
#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "storage/sysdisk.h"

static int bell = -1;
static volatile bool park_req, parked;
static volatile bool ready_core[2];
static uint32_t flash_bytes;

static uint32_t __no_inline_not_in_flash_func(read_jedec_size)(void) {
    const uint32_t m0_timing = qmi_hw->m[0].timing, xctrl = xip_ctrl_hw->ctrl;
    const uint32_t irq = save_and_disable_interrupts();
    uint8_t tx[4] = {0x9Fu, 0, 0, 0}, rx[4] = {0, 0, 0, 0};
    flash_do_cmd(tx, rx, 4);
    qmi_hw->m[0].timing = m0_timing;
    xip_ctrl_hw->ctrl = xctrl;
    restore_interrupts(irq);
    // JEDEC 容量コード: 0x13 (512KB) .. 0x19 (32MB)
    if (((rx[3] >= 0x13u) && (rx[3] <= 0x19u)))
        return (1u << rx[3]);
    return (2u * 1024u * 1024u); // 読めないときは 2MB 扱い
}

uint32_t flash_detect_size(void) {
    flash_bytes = read_jedec_size();
    return flash_bytes;
}

uint32_t flash_total_bytes(void) {
    return flash_bytes;
}

static void __not_in_flash_func(bell_isr)(void) {
    const uint32_t bit = ((1u << bell));
    if ((sio_hw->doorbell_in_set & bit)) {
        sio_hw->doorbell_in_clr = bit;
        if (park_req) {
            // この間はもう一方が QMI を占有する。割り込みも全部止めて待つ
            const uint32_t irq = save_and_disable_interrupts();
            parked = true;
            __sev();
            while (park_req)
                __wfe();
            parked = false;
            __dmb();
            __sev();
            restore_interrupts(irq);
        }
    }
    mb_port_ipi_isr();
}

void flash_park_init(void) {
    const uint32_t irq = save_and_disable_interrupts();
    if ((bell < 0))
        bell = (int)multicore_doorbell_claim_unused(0x3u, true);
    restore_interrupts(irq);
    irq_set_exclusive_handler(SIO_IRQ_BELL, bell_isr);
    irq_set_priority(SIO_IRQ_BELL, 0x40);
    irq_set_enabled(SIO_IRQ_BELL, true);
    ready_core[get_core_num()] = true;
}

static void __no_inline_not_in_flash_func(flash_op)(bool erase, uint32_t off,
                                                    const uint8_t *src) {
    // 呼び手（flash_run）が、いまのコアにタスクを留めてある
    // PSRAM の窓の設定（M1）。SDK は書きの側を戻さないので全部覚える
    const qmi_mem_hw_t m1 = qmi_hw->m[1];
    const uint32_t m0_timing = qmi_hw->m[0].timing, xctrl = xip_ctrl_hw->ctrl;
    const bool other = ready_core[(get_core_num() ^ 1u)];
    if (other) {
        park_req = true;
        __dmb();
        sio_hw->doorbell_out_set = ((1u << bell));
        while ((!parked)) // 割り込みは開けたまま待つ（相手がこちらを待つことがある）
            __wfe();
    }
    const uint32_t irq = save_and_disable_interrupts();
    if (erase)
        flash_range_erase((SYSDISK_OFFSET + off), SYSDISK_BLOCK);
    else
        flash_range_program((SYSDISK_OFFSET + off), src, SYSDISK_BLOCK);
    qmi_hw->m[0].timing = m0_timing;
    qmi_hw->m[1].timing = m1.timing;
    qmi_hw->m[1].rfmt = m1.rfmt;
    qmi_hw->m[1].rcmd = m1.rcmd;
    qmi_hw->m[1].wfmt = m1.wfmt;
    qmi_hw->m[1].wcmd = m1.wcmd;
    xip_ctrl_hw->ctrl = xctrl;
    __dmb();
    park_req = false;
    __sev();
    while ((other && parked)) // 次の操作と混ざらないよう、抜けたのを見届ける
        __wfe();
    restore_interrupts(irq);
}

// 合図を送ってから相手が止まるまでの間に、呼んだタスクが相手のコアへ移ると、
// 自分の止めたコアで待つことになる。だから終わるまで、いまのコアに留める
static void flash_run(bool erase, uint32_t off, const uint8_t *src) {
    mb_task_t *t = mb_self();
    uint32_t was = 0;
    if (t) {
        was = mb_task_get_affinity(t);
        (void)mb_task_set_affinity(t, (1u << mb_core_id()));
    }
    flash_op(erase, off, src);
    if (t)
        (void)mb_task_set_affinity(t, was);
}
void sysdisk_flash_erase_block(uint32_t off) {
    flash_run(true, off, NULL);
}
void sysdisk_flash_program_block(uint32_t off, const uint8_t *src) {
    flash_run(false, off, src);
}
