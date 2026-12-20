// @item: 34 switch_rules
// 条件が long・char の switch、入れ子、途中への飛び込み、200 個の case。
#include "adv.h"
static int f(long v) {
    switch (v) { case 0x10001L: return 1; case 1: return 2; case -1: return 3;
                 case 0x7fff0001L: return 4; default: return 0; }
}
static int g(signed char v) { switch (v) { case -56: return 1; case 0: return 2; } return 3; }
static int duff(int n) {
    int s = 0;
    switch (n % 4) { do { case 0: s += 1000; case 3: s += 100; case 2: s += 10;
                          case 1: s += 1; } while ((n -= 4) > 0); }
    return s;
}
#define C4(n) case (n): r = (n) + 1; break; case (n) + 1: r = (n) + 2; break; \
              case (n) + 2: r = (n) + 3; break; case (n) + 3: r = (n) + 4; break;
#define C16(n) C4(n) C4((n) + 4) C4((n) + 8) C4((n) + 12)
#define C64(n) C16(n) C16((n) + 16) C16((n) + 32) C16((n) + 48)
static int many(int v) { int r = -1; switch (v) { C64(0) C64(64) C64(128) } return r; }
static unsigned shv(unsigned v, int n) { return (v << n) | (v >> (16 - n)); }
int main(void) {
    int n, s = 0;
    unsigned char uc = 200; signed char sc = -1;
    long a = -2, b = 65535L;
    CHECK(f(0x10001L), 1); CHECK(f(1), 2); CHECK(f(-1), 3); CHECK(f(0x7fff0001L), 4);
    CHECK(f(0x20001L), 0); CHECK(g((signed char)200), 1); CHECK(g(0), 2); CHECK(g(5), 3);
    CHECK(duff(5), 1 + 1111); CHECK(duff(7), 111 + 1111);
    for (n = 0; n < 192; n++) if (many(n) != n + 1) s++;
    CHECK(s, 0); CHECK(many(192), -1);
    for (n = 0; n < 4; n++) {
        switch (n) { case 0: continue; case 2: switch (s) { case 0: s = 5; break; } break;
                     default: s += 10; }
        s++;
    }
    CHECK(s, 23);
    CHECK(shv(0x1234u, 4) & 0xffffu, 0x2341u);
    CHECK((sc < uc), 1); CHECK((uc / sc), -200); CHECK((uc > sc), 1);
    CHECK((a < b), 1); CHECK((a >= b), 0); CHECK((b <= a), 0);
    return adv_end();
}
