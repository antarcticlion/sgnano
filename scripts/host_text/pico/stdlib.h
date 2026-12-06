// ホスト試験の差し替え（text.c 用。時刻は台が決める: ブリンクの半周期）
#pragma once
#include <stdint.h>
extern uint32_t host_time_us;
static inline uint32_t time_us_32(void) { return host_time_us; }
