// @item: 6 char_constants
// 文字定数の型は int（6.4.4.4 の 10）。'\377' の値は char の符号に従う。
#include "adv.h"
int main(void) {
    CHECK(sizeof 'a', sizeof(int));
    CHECK('\0', 0);
    CHECK('\x7f', 127);
    CHECK('\101', 65);
    CHECK('\?', 63);
    CHECK('\a', 7); CHECK('\b', 8); CHECK('\f', 12); CHECK('\v', 11);
    CHECK('\r', 13); CHECK('\t', 9); CHECK('\n', 10);
    CHECK('\\', 92); CHECK('\'', 39); CHECK('"', 34); CHECK('\"', 34);
#if SCHAR
    CHECK('\377', -1);
    CHECK('\x80', -128);
#else
    CHECK('\377', 255);
    CHECK('\x80', 128);
#endif
    CHECK('\1' + '\2', 3);
    CHECK('0' + 9, '9');
    CHECK((unsigned char)'\377', 255);
    return adv_end();
}
