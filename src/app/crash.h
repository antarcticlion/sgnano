// 止まったときの記録（2026-10-24）。説明は crash.c
#ifndef SGNANO_APP_CRASH_H
#define SGNANO_APP_CRASH_H

#include <stdint.h>

enum { CRASH_PANIC = 1, CRASH_HARDFAULT, CRASH_RTOS_FAULT, CRASH_RTOS_PANIC };
typedef struct {
    uint32_t magic, kind, core;
    uint32_t pc, lr, cfsr, hfsr, mmfar, bfar;
    char task[12]; // core1 のとき走っていたタスク
    char msg[120];
} crash_rec_t;
extern crash_rec_t crash_last; // 前の起動の記録（kind = 0 なら無し）

void crash_note(uint32_t kind, const char *msg, uint32_t pc,
                uint32_t lr); // 書くだけ（止まるのは呼び手）
void crash_boot_print(void);  // 起動のとき: 前の起動の記録を出す

#endif
