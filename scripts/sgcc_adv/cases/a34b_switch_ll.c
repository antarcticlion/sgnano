// @item: 34 switch_rules
// @ll
// 条件が long long の switch（上位 32 ビットだけ違う case）
#include "adv.h"
static int f(long long v) {
    switch (v) { case 0x100000001LL: return 1; case 1: return 2; case -1: return 3;
                 case 0x7fffffff00000001LL: return 4; default: return 0; }
}
int main(void) {
    CHECK(f(0x100000001LL), 1); CHECK(f(1), 2); CHECK(f(-1), 3);
    CHECK(f(0x7fffffff00000001LL), 4); CHECK(f(0x200000001LL), 0);
    return adv_end();
}
