// M33BEATOS の移植の層（2026-10-17）。カーネル（mb_kernel.c）は機械に依らず、ここに並べた関数だけを使う。
// 実機は mb_port_rp2350.c + mb_port_m33.S、QEMU（Cortex-M33、mps2-an505）は scripts/qemu_rtos/、ホストの模擬器は scripts/host_rtos/。
#ifndef SGNANO_RTOS_MB_PORT_H
#define SGNANO_RTOS_MB_PORT_H

#include "m33beatos.h"

// 割り込みを止める・戻す（入れ子にできる。戻す値は止める前の状態）。止めている間に頼んだ切り替えは、戻したときに起きる
uint32_t mb_port_irq_save(void);
void mb_port_irq_restore(uint32_t saved);
// 切り替えを頼む（PendSV を立てる）。割り込みの中なら、割り込みを抜けたときに起きる
void mb_port_pend_switch(void);
bool mb_port_in_isr(void);
bool mb_port_irqs_masked(
    void); // 割り込みが止まっている（PRIMASK。2026-10-23。眠れない）
// 時計（µs、64 ビット）とアラーム（at_us 以降に mb_kernel_alarm を呼ぶ。張り直すと前のは消える）
uint64_t mb_port_now_us(void);
void mb_port_alarm_set(uint64_t at_us);
void mb_port_alarm_cancel(void);
// タスクの最初のスタック（関数・引数・戻り先 = mb_task_exit）を作る。スタックは模様（MB_STACK_FILL）で塗る
void mb_port_task_init(mb_task_t *t);
// 最初のタスクへ切り替える。戻らない
void mb_port_start(mb_task_t *first);
// アイドルのタスクの中で: 割り込みが来るまで眠る
void mb_port_set_stack_limit(
    uint32_t limit); // いまのスタックの下限（Cortex-M33 は PSPLIM）
void mb_port_idle(void);
// シグナル（2026-10-31）: t を次に走らせるとき、先に mb_sig_deliver() を t の中で呼ばせ、戻ったら元の続きから走らせる（切り替えの中、割り込みを止めて呼ぶ）
void mb_port_sig_inject(mb_task_t *t);
// スタックが QMI の先（フラッシュ・PSRAM）にあるか（2026-10-31。あれば関所のいつもの印）。既定は false（弱いシンボル）
bool mb_port_stack_qmi(const void *stack);
// 止める（壊れた状態）
void mb_port_panic(const char *why) __attribute__((noreturn));

#define MB_STACK_FILL 0xA5A5A5A5u

#endif
