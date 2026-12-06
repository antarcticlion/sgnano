// MicroPython の HAL（2026-10-30）。sgnano の端末・キー・時計・PSRAM へ向ける。
#include "py/mphal.h"
#include "sgnano_py.h"

mp_uint_t mp_hal_stdout_tx_strn(const char *str, size_t len) {
    sgnano_py_term_write(str, len);
    return len;
}

int mp_hal_stdin_rx_chr(void) {
    return sgnano_py_key_read_line(); // readline・input(): IME を通す（2026-11-15）
}

mp_uint_t mp_hal_ticks_ms(void) {
    return sgnano_py_ms();
}

mp_uint_t mp_hal_ticks_us(void) {
    return sgnano_py_us();
}

mp_uint_t mp_hal_ticks_cpu(void) {
    return sgnano_py_us();
}

void mp_hal_delay_us(mp_uint_t us) {
    sgnano_py_delay_us((uint32_t)us);
}

void mp_hal_delay_ms(mp_uint_t ms) {
    sgnano_py_delay_us(((uint32_t)ms * 1000u));
}

// pyexec が実行の前に CHAR_CTRL_C、後に -1 を渡す（char は符号なしなので、-1 は (char)-1 で届く。2026-10-31）
void mp_hal_set_interrupt_char(char c) {
    sgnano_py_set_interrupt_char(
        ((c == (char)-1) ? -1 : (int)(unsigned char)c));
}
