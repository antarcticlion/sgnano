// @item: 8 string_escapes
// 隣の文字列リテラルの連結はエスケープを解いたあと（5.1.1.2 フェーズ 6）。
#include "adv.h"
int main(void) {
    const char *a = "\x41" "B";
    const char *b = "\0" "1";
    const char *c = "\08";
    const char *d = "\1234";
    char e[] = "a\0b";
    CHECK(a[0], 'A'); CHECK(a[1], 'B'); CHECK(a[2], 0);
    CHECK(b[0], 0); CHECK(b[1], '1');
    CHECK(c[0], 0); CHECK(c[1], '8');
    CHECK(d[0], 0123); CHECK(d[1], '4');
    CHECK(sizeof e, 4);
    CHECK(sizeof "a\0b", 4);
    CHECK(e[2], 'b');
    CHECK(sizeof "", 1);
    CHECK(sizeof "abc" "de", 6);
    CHECK("abc"[3], 0);
    CHECK(*("xy" + 1), 'y');
    CHECK((unsigned char)"\377"[0], 255);
    CHECK("\x7"[0], 7);
    CHECK("\?\?="[2], '=');
    return adv_end();
}
