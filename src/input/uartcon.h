// コンソールの UART の受け取りのタスク（2026-10-23、M33BEATOS の優先度 6）。説明は uartcon.c
#ifndef SGNANO_INPUT_UARTCON_H
#define SGNANO_INPUT_UARTCON_H

#include <stdbool.h>
#include <stdint.h>

#define UARTCON_LINE_MAX                                                       \
    320u // 遠隔コマンドの 1 行（頭の 0x1E と改行は含まない）

void uartcon_task_init(
    void); // core1 で mb_start の前に（タスクを作る。割り込みはタスクが走り始めたときに core1 へ入れる）

// キー（遠隔コマンドの行でない文字）。無ければ -1。wait は待つ上限（µs、0 で待たない）
int uartcon_getkey(uint32_t wait_us);
// 組み上がった遠隔コマンドの行を 1 つ取る（頭の 0x1E・改行・後ろの空白は除いたもの）。無ければ false。
// *overflow = 行が UARTCON_LINE_MAX を越えた（中身は空）
bool uartcon_take_line(char *out, unsigned n, bool *overflow);
// ZMODEM の終わりに、組み立て中の行・待ち行列・キーの環を捨てる（2026-10-29）
void uartcon_reset(void);

// 切り分け用（SWD で読む）: 環があふれて捨てた数（受け取り・キー・行）
extern volatile uint32_t uartcon_rx_drops, uartcon_key_drops,
    uartcon_line_drops;

#endif
