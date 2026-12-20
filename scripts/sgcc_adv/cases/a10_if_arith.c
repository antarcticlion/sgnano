// @item: 10 if_arithmetic
// #if の算術は intmax_t / uintmax_t（C99 6.10.1 の 3）。条件の入れ子 64 段（下限は 63）。
#include "adv.h"
static int r = 0;
int main(void) {
#if -1 > 0u
    r |= 1;
#endif
#if 0xFFFFFFFFFFFFFFFF == -1
    r |= 2;
#endif
#if 1 || (1 / 0)
    r |= 4;
#endif
#if 'A' == 65 && '\n' == 10 && '\377' != 0
    r |= 8;
#endif
#if (2 || 3) == 1 && (0 && 7) == 0
    r |= 16;
#endif
#if ~0 == -1 && (0u - 1) >> 63 == 1
    r |= 32;
#endif
#if 0x7FFFFFFFFFFFFFFF > 0 && 4294967296 > 4294967295
    r |= 64;
#endif
#if !defined r && !defined(adv_end) && defined CHECK
    r |= 1024;
#endif
#if defined(CHECK) && defined ADV_H
    r |= 128;
#endif
#if UNDEFINED_THING + 0 == 0 && (1 ? 2 : (1 / 0)) == 2
    r |= 256;
#endif
#if (-1) / 2 == 0 && (-7) % 3 == -1 && 7 / -2 == -3
    r |= 512;
#endif
#if 0
#error must not fire
#elif 1
    r |= 2048;
#else
#error must not fire either
#endif
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 1
#if 0
    r = 0;
#else
    r |= 4096;
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
#endif
    CHECK(r & 0x0FFF, 0x0FFF);
    CHECK(r & 0x1000, 0x1000);
    return adv_end();
}
