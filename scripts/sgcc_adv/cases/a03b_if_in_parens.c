// @item: 3 pp_if_in_parens
// かっこの閉じる前に #if がある行（前処理が続きの行を読み飛ばしていた、2026-12-18）
#include "adv.h"
#define ON 1
static int f(int c) {
    if (c == 1
#if ON
        || c == 2
#endif
#if !ON
        || c == 3
#endif
    ) return 1;
    return 0;
}
static int add(int a, int b) { return a + b; }
int main(void) {
    CHECK(f(1), 1);
    CHECK(f(2), 1);
    CHECK(f(3), 0);
    {
        int v = add(1,
#ifdef ON
                    2
#else
                    9
#endif
                    );
        CHECK(v, 3);
    }
    return adv_end();
}
