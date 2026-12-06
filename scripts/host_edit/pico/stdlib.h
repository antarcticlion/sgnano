// ホスト試験の差し替え（fedit.c・text.c 用）
#pragma once
#include <stdint.h>
#include <stdbool.h>
extern uint32_t host_time_us;
static inline uint32_t time_us_32(void) { return host_time_us; }
typedef uint64_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void) { return host_time_us; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)(t / 1000u); }
static inline void tight_loop_contents(void) {}
