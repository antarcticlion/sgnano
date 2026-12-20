// @item: 3 line_splice_comments
// 注釈は空白 1 個になる（5.1.1.2 フェーズ 3）。行の継ぎはフェーズ 2。
#include "adv.h"
#define X/**/1
#define CAT(a, b) a/**/b
#define Q(x) #x
static int ab = 40;
int main(void) {
    int a = 1, b = 2;
    int r = a/**/+b;      /* a + b */
    int k = 3; // 継ぎのある行コメント \
    k = 100;
    const char *s = "/* not a comment */";
    const char *t = Q(a/**/b);
    int n = '//';
    int lo\
n = 5;
    CHECK(X, 1);
    CHECK(r, 3);
    CHECK(k, 3);
    CHECK(s[0], '/'); CHECK(s[1], '*');
    CHECK(t[1], ' ');           /* "a b" */
    CHECK(t[2], 'b');
    CHECK(n, ('/' << 8) | '/');
    CHECK(lon, 5);
    CHECK(ab, 40);
    {
        CAT(int, z) = 6;       /* int z: 注釈は貼り合わせない（intz にならない） */
        CHECK(z, 6);
    }
    return adv_end();
}
