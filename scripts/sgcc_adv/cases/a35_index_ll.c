// @item: 35 index_rules
// @ll
// 添字・ポインタの加減算が long long / long のとき（2026-12-19。違う要素を指していた）
#include "adv.h"
typedef struct { signed char a; unsigned short b; long c; unsigned char d; } S;
static S g[3];
static long v[8] = {70, 26, 5, 77, 61, 70, 71, 2};
static int vla_diff(int n) {
    int a[5][n];
    int (*p)[n] = (a + 4), (*q)[n] = (a + 1);
    return (int)((p - q) * 10 + (q - p));
}
int main(void) {
    long long one = 1, neg = -2;
    unsigned long long big = 2;
    long lg = 3;
    long *p;
    int i;
    for (i = 0; i < 3; i++) { g[i].a = i; g[i].b = (i + 10); g[i].c = (i + 20); g[i].d = (i + 30); }
    CHECK(g[one].d, 31);
    CHECK(g[one + 1].c, 22);
    g[0] = g[((long long)15u) & 1];
    CHECK(g[0].a, 1); CHECK(g[0].d, 31);
    v[one]--; CHECK(v[1], 25);
    v[big] += 4; CHECK(v[2], 9);
    CHECK(big[v], 9);
    p = (v + 5);
    CHECK(p[neg], 77); CHECK(*(p + neg), 77); CHECK(*(p - one), 61); CHECK(*(p - lg), 9);
    p += neg; CHECK(*p, 77);
    p -= one; CHECK(*p, 9);
    CHECK(vla_diff(3), 27);
    return adv_end();
}
