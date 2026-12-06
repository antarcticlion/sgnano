// MIDI の低レベル（2026-11-11）。説明は midi.h。
// C ボード: UART1 GP42(TX)/GP43(RX)、31250 8N1。RX は IRQ で 256 バイトの環へ。
// F ボード: 何も触らない（midi_available() = false）。GP42/43 はユーザーの GPIO。
#include "midi/midi.h"
#include "midi/midi_usb_host.h"
#include "board/board.h"

#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "hardware/sync.h"
#include "pico/critical_section.h"
#include "pico/stdlib.h"
#include "rtos/m33beatos.h"

#include <stdio.h>

#define MIDI_UART uart1
#define MIDI_TX_PIN 42u
#define MIDI_RX_PIN 43u
#define MIDI_BAUD 31250u
#define MIDI_RING 256u
#define MIDI_TX_RING 512u // DIN の送りの環（31250 baud で約 164ms）
#define MIDI_TX_WAIT_MS                                                        \
    500u // 環が一杯のとき、タスクから呼ばれたら眠って待つ上限

// 受けの環の書き手は 2 つ: DIN の割り込み（core0）と USB MIDI（core1 の USB のタスク）。別のコアなので
// 割り込みを止めるだけでは排他にならない（2026-11-13 精査）。ハードのスピンロック（critical_section）で守る。
// 送りの環も、書き手（core1 の複数のタスク）と送りの割り込み（core0）の間を同じ鍵で守る
static critical_section_t midi_cs;
static volatile uint8_t rx_ring[MIDI_RING];
static volatile unsigned rx_head, rx_tail;
static volatile uint8_t tx_ring[MIDI_TX_RING];
static volatile unsigned tx_head, tx_tail;
static volatile bool inited;
static bool inited_cs(void);
static volatile unsigned route_in = ((MIDI_ROUTE_DIN | MIDI_ROUTE_USB));
static volatile unsigned route_out = ((MIDI_ROUTE_DIN | MIDI_ROUTE_USB));

static void rx_put_locked(uint8_t b) {
    const unsigned next = (((rx_head + 1u) & (MIDI_RING - 1u)));
    if ((next !=
         rx_tail)) { // 環が一杯なら捨てる（MIDI は古いバイトを優先しない）
        rx_ring[rx_head] = b;
        rx_head = next;
    }
}

// 送りの環から UART の FIFO へ移す（鍵の中で）。空になったら送りの割り込みを止める
static void tx_pump_locked(void) {
    while (((tx_tail != tx_head) && uart_is_writable(MIDI_UART))) {
        uart_get_hw(MIDI_UART)->dr = tx_ring[tx_tail];
        tx_tail = (((tx_tail + 1u) & (MIDI_TX_RING - 1u)));
    }
    if ((tx_tail == tx_head))
        hw_clear_bits((&uart_get_hw(MIDI_UART)->imsc), UART_UARTIMSC_TXIM_BITS);
    else
        hw_set_bits((&uart_get_hw(MIDI_UART)->imsc), UART_UARTIMSC_TXIM_BITS);
}

static void midi_irq(void) {
    critical_section_enter_blocking((&midi_cs));
    while (uart_is_readable(MIDI_UART)) {
        const uint8_t b = (uint8_t)uart_getc(MIDI_UART);
        if ((route_in & MIDI_ROUTE_DIN))
            rx_put_locked(b); // 受けない経路は読むだけ（FIFO を詰まらせない）
    }
    tx_pump_locked();
    critical_section_exit((&midi_cs));
}

void midi_usb_rx_byte(uint8_t b) {
    if (((!(route_in & MIDI_ROUTE_USB)) || (!inited_cs())))
        return;
    critical_section_enter_blocking((&midi_cs));
    rx_put_locked(b);
    critical_section_exit((&midi_cs));
}

static bool inited_cs(void) {
    return critical_section_is_initialized((&midi_cs));
}

void midi_init(void) {
    if ((!critical_section_is_initialized((&midi_cs))))
        critical_section_init((&midi_cs));
    if ((!board_has_midi())) { // F ボードには MIDI が無い（GP42/43 はユーザーへ）
        printf("[midi] none (F board)\n");
        return;
    }
    uart_init(MIDI_UART, MIDI_BAUD);
    // RP2350 の GP42/43 は UART_AUX（11）。GPIO_FUNC_UART（2）では UART1 に繋がらない。
    gpio_set_function(MIDI_TX_PIN, UART_FUNCSEL_NUM(MIDI_UART, MIDI_TX_PIN));
    gpio_set_function(MIDI_RX_PIN, UART_FUNCSEL_NUM(MIDI_UART, MIDI_RX_PIN));
    uart_set_format(MIDI_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(MIDI_UART, true);
    irq_set_exclusive_handler(UART1_IRQ, midi_irq);
    irq_set_enabled(UART1_IRQ, true);
    uart_set_irq_enables(
        MIDI_UART, true,
        false); // RX。TX の割り込みは送りの環にあるときだけ（tx_pump_locked）
    inited = true;
    printf("[midi] DIN UART1 GP%u/GP%u %u 8N1\n", MIDI_TX_PIN, MIDI_RX_PIN,
           MIDI_BAUD);
}

bool midi_available(void) {
    return inited;
}
bool midi_usb_available(void) {
    return midi_usb_host_mounted();
}

unsigned midi_available_bytes(void) {
    return (unsigned)((rx_head - rx_tail) & (MIDI_RING - 1u));
}

unsigned midi_read(uint8_t *buf, unsigned max) {
    if ((((!buf) || (!max)) || (!inited_cs())))
        return 0;
    unsigned n = 0;
    critical_section_enter_blocking(
        (&midi_cs)); // 読み手が 2 つのタスクのこともある
    while (((n < max) && (rx_tail != rx_head))) {
        buf[(n++)] = rx_ring[rx_tail];
        rx_tail = (((rx_tail + 1u) & (MIDI_RING - 1u)));
    }
    critical_section_exit((&midi_cs));
    return n;
}

// DIN へ: 環へ入れて割り込みで送る（2026-11-13 精査: 以前は uart_putc で 1 バイト 320µs ずつ待ち、
// シーケンサー（優先度 4）が和音のたびに core1 の下のタスクを止めていた）。環が一杯なら、core1 のタスクからは
// 眠って待つ（上限 MIDI_TX_WAIT_MS）。戻り値は環へ入れたバイト数
static unsigned din_write(const uint8_t *buf, unsigned len) {
    unsigned n = 0, waited = 0;
    const bool can_sleep =
        ((((get_core_num() == 1u) && (__get_current_exception() == 0u)) &&
          (mb_self() != NULL)));
    while ((n < len)) {
        critical_section_enter_blocking((&midi_cs));
        while ((n < len)) {
            const unsigned next = (((tx_head + 1u) & (MIDI_TX_RING - 1u)));
            if ((next == tx_tail))
                break;
            tx_ring[tx_head] = buf[(n++)];
            tx_head = next;
        }
        tx_pump_locked();
        critical_section_exit((&midi_cs));
        if ((((n >= len) || (!can_sleep)) || (waited >= MIDI_TX_WAIT_MS)))
            break;
        (void)mb_sleep_us(1000);
        waited++;
    }
    return n;
}

unsigned midi_usb_write(const uint8_t *buf, unsigned len) {
    return midi_usb_host_write(buf, len);
}

unsigned midi_write(const uint8_t *buf, unsigned len) {
    if (((!buf) || (!len)))
        return 0;
    unsigned n = 0;
    if (((route_out & MIDI_ROUTE_DIN) && inited)) {
        n = din_write(buf, len);
    }
    if ((route_out & MIDI_ROUTE_USB)) {
        const unsigned u = midi_usb_write(buf, len);
        if ((u > n))
            n = u;
    }
    return n;
}

void midi_set_route(unsigned in_mask, unsigned out_mask) {
    route_in = ((in_mask & (MIDI_ROUTE_DIN | MIDI_ROUTE_USB)));
    route_out = ((out_mask & (MIDI_ROUTE_DIN | MIDI_ROUTE_USB)));
}
unsigned midi_input_route(void) {
    return route_in;
}
unsigned midi_output_route(void) {
    return route_out;
}
