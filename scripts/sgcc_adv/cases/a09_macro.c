// @item: 9 stringify_paste
// C99 6.10.3.5 の例 3（字句の並びとしての答え）と例 4・7、自己参照、空の引数。
#include "adv.h"
#include <string.h>
/* z の配列は #define z z[0] より前に宣言する（後だと z[0][2] になる） */
static int z[2] = {9, 8};
#define x 3
#define f(a) f(x * (a))
#undef x
#define x 2
#define g f
#define z z[0]
#define h g(~
#define m(a) a(w)
#define w 0,1
#define t(a) a
#define p() int
#define q(x) x
#define r(x,y) x ## y
#define str(x) # x
#define xstr(s) str(s)
#define debug(...) xstr(__VA_ARGS__)
#define showlist(...) #__VA_ARGS__
#define report(test, ...) ((test)?1:2)
#define hash_hash # ## #
#define mkstr(a) # a
#define in_between(a) mkstr(a)
#define join(c, d) in_between(c hash_hash d)
#define EMPTY
#define LPAREN (
#define F(a) [a]
static int SELF = 4;
#define SELF SELF + 1
#define glue(a, b) a ## b
#define xglue(a, b) glue(a, b)
#define HIGHLOW "hello"
#define LOW LOW ", world"
#define OBJ_LIKE (1-1)
#define FUNC_LIKE(a) ( a )
static int SELFv = 4;
static int nows_eq(const char *a, const char *b) {
    for (;;) {
        while (*a == ' ') a++;
        while (*b == ' ') b++;
        if (*a != *b) return 0;
        if (*a == 0) return 1;
        a++;
        b++;
    }
}
#define str2(s) # s
int main(void) {
    /* 例 3: f(y+1) + f(f(z)) % t(t(g)(0) + t)(1); の結果を文字列化して比べる */
    const char *e3 = xstr(f(y+1) + f(f(z)) % t(t(g)(0) + t)(1));
    const char *e4 = xstr(xglue(HIGH, LOW));
    const char *e7a = showlist(The first, second, and third items.);
    const char *e7b = debug(Flag);
    const char *j = join(xx, yy);
    const char *s1 = str2(  a  +   b  );
    const char *s2 = str2("a\n" '\\');
    const char *s3 = str2(@ \n);
    const char *s4 = str(EMPTY);
    int arr[3] = { 1, 2, 3 };
    p() i = q(5) + r(1, 2);
    /* 字句の間の空白の有無は展開の作りで変わりうるので、空白を除いて比べる */
    CHECK(nows_eq(e3, "f(2 * (y+1)) + f(2 * (f(2 * (z[0])))) % f(2 * (0)) + t(1)"), 1);
    CHECK(nows_eq(e4, "\"hello\" \", world\""), 1);
    CHECK(strcmp(e7a, "The first, second, and third items."), 0);
    CHECK(strcmp(e7b, "Flag"), 0);
    CHECK(strcmp(j, "xx ## yy"), 0);
    CHECK(strcmp(s1, "a + b"), 0);
    CHECK(strcmp(s2, "\"a\\n\" '\\\\'"), 0);
    /* 文字列化の結果 "@ \n" は字句として文字列リテラルなので、\n は改行になる */
    CHECK(strcmp(s3, "@ \n"), 0);
    CHECK(strcmp(s4, "EMPTY"), 0);
    CHECK(i, 17);
    CHECK(report(1, a, b), 1);
    CHECK(arr F(1), 2);    /* arr [1] */
    CHECK(SELF, 5);        /* SELF + 1 の SELF は 2 度目は展開しない → SELFv... ではなく変数 SELF */
    CHECK(z, 9);           /* z[0] */
    CHECK(OBJ_LIKE, 0);
    CHECK(FUNC_LIKE(3), 3);
    CHECK(glue(SELF, v), 4);
    CHECK(xglue(1, 0), 10);
    return adv_end();
}
