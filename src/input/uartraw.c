// コンソールの UART を生のバイトで使う（ZMODEM、2026-10-16）。説明は uartraw.h
#include "uartraw.h"
#include "uartcon.h"
#include "sgremote.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "pico/stdio.h"
#if LIB_PICO_STDIO_UART
#include "pico/stdio_uart.h"
#endif

#define COLD __attribute__((section(".text.flashcold.uartraw"), noinline))
#define UARTRAW_IRQ_PRIO                                                       \
    0x60 // USB（0x80）より上: USB の長い処理の間も FIFO を空ける。ライン（0）より下

volatile bool uartraw_on;
volatile uint32_t uartraw_rx_overflow;
static uint8_t *rx_buf, *tx_buf;
static uint32_t rx_mask, tx_mask;
static volatile uint32_t rx_head, rx_tail, tx_head, tx_tail;

// ふだんの受け取り（2026-10-23）
#define CON_RX                                                                 \
    512u // 2 のべき乗。921600 baud で約 5.5ms ぶん（UART のタスクはアプリより高い優先度ですぐ読む）
static uint8_t con_rx[CON_RX];
static volatile uint32_t con_head, con_tail;
static bool con_started;
mb_sem_t uartraw_con_sem;
extern volatile uint32_t uartcon_rx_drops;

// TX FIFO に詰める（割り込みからと、送り始めに。PL011 の送りの割り込みは FIFO の量が閾値を下回ったときに立つので、
// 空のところへ割り込みを許しても立たない。初めは自分で詰める）
static inline void tx_fill(uart_hw_t *hw) {
    while (((tx_tail != tx_head) && (!(hw->fr & UART_UARTFR_TXFF_BITS)))) {
        hw->dr = tx_buf[tx_tail];
        tx_tail = (((tx_tail + 1u) & tx_mask));
    }
    if ((tx_tail == tx_head))
        hw_clear_bits((&hw->imsc), UART_UARTIMSC_TXIM_BITS);
}

static void __not_in_flash_func(uartraw_irq)(void) {
    uart_hw_t *hw = uart_get_hw(uart_default);
    if ((!uartraw_on)) { // ふだん: コンソールの環へ移して UART のタスクを起こす
        bool any = false;
        while ((!(hw->fr & UART_UARTFR_RXFE_BITS))) {
            const uint8_t c = (uint8_t)hw->dr;
            const uint32_t nh = (((con_head + 1u) & (CON_RX - 1u)));
            if ((nh == con_tail)) {
                uartcon_rx_drops++;
                continue;
            }
            con_rx[con_head] = c;
            con_head = nh;
            any = true;
        }
        if (any)
            (void)mb_sem_give_isr((&uartraw_con_sem));
        return;
    }
    while ((!(hw->fr & UART_UARTFR_RXFE_BITS))) {
        const uint8_t c = (uint8_t)hw->dr;
        const uint32_t nh = (((rx_head + 1u) & rx_mask));
        if ((nh == rx_tail)) {
            uartraw_rx_overflow++;
            continue;
        }
        rx_buf[rx_head] = c;
        rx_head = nh;
    }
    tx_fill(hw);
}

static unsigned irq_num(void) {
    return ((uart_get_index(uart_default) ? UART1_IRQ : UART0_IRQ));
}

int __not_in_flash_func(uartraw_con_getc)(void) {
    if ((con_tail == con_head))
        return -1;
    const int c = con_rx[con_tail];
    con_tail = (((con_tail + 1u) & (CON_RX - 1u)));
    return c;
}

// 受け取りは FIFO の半分（16 バイト）か、受け取りの時間切れ（32 ビットぶん来ない）で割り込む
static void rx_irq_on(uart_hw_t *hw) {
    hw->ifls = (((2u << UART_UARTIFLS_RXIFLSEL_LSB) |
                 (0u << UART_UARTIFLS_TXIFLSEL_LSB)));
    hw->icr = 0x7FFu;
    hw->imsc = ((UART_UARTIMSC_RXIM_BITS | UART_UARTIMSC_RTIM_BITS));
}

COLD void uartraw_console_start(void) {
    if (con_started)
        return;
    mb_sem_init((&uartraw_con_sem), 0, 1);
    const unsigned irq = irq_num();
    uart_hw_t *hw = uart_get_hw(uart_default);
    con_head = ((con_tail = 0));
    // この割り込みはほかに誰も使っていない（stdio の UART が使うのは受け取りの知らせの関数を登録したときだけで、ここでは登録していない）
    irq_set_exclusive_handler(irq, uartraw_irq);
    irq_set_priority(irq, UARTRAW_IRQ_PRIO);
    rx_irq_on(hw);
    con_started = true;
    irq_set_enabled(irq, true);
}

COLD bool uartraw_begin(uint8_t *rx, uint32_t rx_size, uint8_t *tx,
                        uint32_t tx_size) {
    if (uartraw_on)
        return false;
    const unsigned irq = irq_num();
    // 【2026-10-23】ふだんの受け取りで割り込みはもう入っている（uartraw_console_start）。ここでは環を ZMODEM のものに入れ替えるだけ
    // printf の残りを出し切ってから止める（送りの FIFO が空になるまで。上限つき）
    uart_hw_t *hw = uart_get_hw(uart_default);
    for (unsigned i = 0; ((i < 20000u) && (hw->fr & UART_UARTFR_BUSY_BITS));
         (i++))
        tight_loop_contents();
#if LIB_PICO_STDIO_UART
    stdio_set_driver_enabled((&stdio_uart), false);
#endif
    rx_buf = rx;
    tx_buf = tx;
    rx_mask = ((rx_size - 1u));
    tx_mask = ((tx_size - 1u));
    rx_head = ((rx_tail = ((tx_head = ((tx_tail = 0))))));
    uartraw_rx_overflow = 0;
    irq_set_enabled(irq, false); // 入れ替えの間だけ止める（数語を書くだけ）
    while ((!(hw->fr & UART_UARTFR_RXFE_BITS)))
        (void)hw->dr; // 前のキーの残りを捨てる
    if ((!con_started)) {
        irq_set_exclusive_handler(irq, uartraw_irq);
        irq_set_priority(irq, UARTRAW_IRQ_PRIO);
        con_started = true;
    }
    rx_irq_on(hw); // 送りは環に積んでから TXIM を立てる（uartraw_put）
    uartraw_on = true;
    irq_set_enabled(irq, true);
    return true;
}

COLD void uartraw_end(void) {
    if ((!uartraw_on))
        return;
    const unsigned irq = irq_num();
    uart_hw_t *hw = uart_get_hw(uart_default);
    irq_set_enabled(irq, false);
    hw->imsc = 0;
    tx_head =
        ((tx_tail =
              0)); // 送り残しは捨てる（呼び手が先に uartraw_tx_idle を待つ）
    con_head =
        ((con_tail = 0)); // ふだんの受け取りへ戻す（割り込みは入れたまま）
    uartcon_reset();      // 行の組み立て・待ち行列を捨てる（2026-10-29）
    sgremote_reset();     // 遠隔コマンドの途中状態を戻す
    uartraw_on = false;
    rx_irq_on(hw);
    irq_set_enabled(irq, true);
#if LIB_PICO_STDIO_UART
    stdio_set_driver_enabled((&stdio_uart), true);
#endif
}

COLD int uartraw_getc(void) {
    if ((rx_tail == rx_head))
        return -1;
    const int c = rx_buf[rx_tail];
    rx_tail = (((rx_tail + 1u) & rx_mask));
    return c;
}

COLD uint32_t uartraw_rx_avail(void) {
    return (((rx_head - rx_tail) & rx_mask));
}

COLD unsigned uartraw_put(const uint8_t *p, unsigned n) {
    unsigned k = 0;
    while ((k < n)) {
        const uint32_t nh = (((tx_head + 1u) & tx_mask));
        if ((nh == tx_tail))
            break;
        tx_buf[tx_head] = p[(k++)];
        tx_head = nh;
    }
    uart_hw_t *hw = uart_get_hw(uart_default);
    const uint32_t s =
        save_and_disable_interrupts(); // 割り込みと取り合わないよう（FIFO に 32 バイトまで詰めるだけ。待たない）
    tx_fill(hw);
    if ((tx_tail != tx_head))
        hw_set_bits((&hw->imsc), UART_UARTIMSC_TXIM_BITS);
    restore_interrupts(s);
    return k;
}

COLD bool uartraw_tx_idle(void) {
    return (((tx_tail == tx_head) &&
             (!(uart_get_hw(uart_default)->fr & UART_UARTFR_BUSY_BITS))));
}
