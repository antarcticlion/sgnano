// UART の遠隔コマンドの受け口（input/sgremote.c）。
// 1 行を組み立てて sgremote_work() に渡すだけの層。実行はアプリ時間で、
// 重いコマンドは実行の間だけ FB を隠す。詳細は docs/notes/system.md の「遠隔コマンド」。
#ifndef SGNANO_INPUT_SGREMOTE_H
#define SGNANO_INPUT_SGREMOTE_H

#include <stdbool.h>

#define SGREMOTE_MAGIC 0x1E

extern volatile bool sgremote_want;

bool sgremote_poll(void);
bool sgremote_key_blocked(void);
bool sgremote_begin_work(const char **cmd, bool *overflow);
void sgremote_end_work(void);
void sgremote_app_time(void);
void sgremote_work(void);
void sgremote_reset(
    void); // ZMODEM の終わりに、遠隔コマンドの途中状態を捨てる（2026-10-29）

#endif
