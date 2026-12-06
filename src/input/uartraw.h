// コンソールの UART を生のバイトで使う（ZMODEM、2026-10-16）。使う間は printf（stdio の UART）を止め、
// 受け取りは割り込みで環へ（921600 baud では 32 バイトの FIFO が 0.35ms で埋まるので、アプリのループで読むと落ちる）、送りも環から割り込みで出す。
// 環は呼び手が用意する（2 のべき乗の大きさ。ZMODEM の間だけファイラーのアリーナから）。割り込みの関数と状態だけ SRAM、ほかはフラッシュ
#ifndef SGNANO_INPUT_UARTRAW_H
#define SGNANO_INPUT_UARTRAW_H

#include <stdbool.h>
#include <stdint.h>

extern volatile bool
    uartraw_on; // 使っている間 true（main.c は UART のキーを読まない）
extern volatile uint32_t
    uartraw_rx_overflow; // 環があふれて捨てたバイト（0 が正常）

// ふだんの受け取り（2026-10-23、uartcon.c）: 割り込みをいつも入れておき、ZMODEM でない間はコンソールの環（512 バイト）へ移して
// uartraw_con_sem を鳴らす（UART のタスクが起きる）。uartraw_begin / end は環を ZMODEM のものと入れ替えるだけ
#include "rtos/m33beatos.h"
extern mb_sem_t uartraw_con_sem;
void uartraw_console_start(
    void); // core1 で 1 度（割り込みは呼んだコアにつながる）
int uartraw_con_getc(
    void); // コンソールの環から 1 バイト（無ければ -1。UART のタスクだけが呼ぶ。SRAM）

// 始める（rx_size・tx_size は 2 のべき乗）。printf を止めて割り込みを入れる。もう使っているなら false
bool uartraw_begin(uint8_t *rx, uint32_t rx_size, uint8_t *tx,
                   uint32_t tx_size);
void uartraw_end(
    void); // 割り込みを外して printf を戻す（送り残しは捨てる。先に uartraw_tx_idle を待つ）
int uartraw_getc(void); // 1 バイト（無ければ -1）
uint32_t uartraw_rx_avail(void);
unsigned uartraw_put(const uint8_t *p,
                     unsigned n); // 環に入った数（いっぱいなら n より少ない）
bool uartraw_tx_idle(void);       // 環も FIFO も空で、線に出し終えた

#endif
