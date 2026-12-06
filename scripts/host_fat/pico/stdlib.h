// ホスト試験用
#pragma once
#include <stdint.h>
static inline uint32_t time_us_32(void) { return 0; }
// usbfat のコマンドの見張り（2026-10-09）。ホストでは時間が進まない（時間切れは起きない）
typedef uint64_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void) { return 0; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { (void)t; return 0; }
#ifndef __not_in_flash_func
#define __not_in_flash_func(f) f        // 実機では SRAM に置く印（src/input/usbfat.c の fs_civil_utc、2026-10-16）
#endif
