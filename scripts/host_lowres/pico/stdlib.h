// ホスト試験用の最小の差し替え（scripts/test_lowres_c.py から使う）
#ifndef HOST_PICO_STDLIB_H
#define HOST_PICO_STDLIB_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define __not_in_flash_func(f)  f
#define __dmb()                 do { } while (0)
#endif
