// @item: 4 ucn_ident_string
// @no-ia16: ia16-elf-gcc 6.3 は識別子の中の UCN・UTF-8 を受けない（GCC 10 から）
// 国際文字名（C99 6.4.3）。識別子の é と UTF-8 の é は同じ識別子（実装定義だが gcc・sgcc とも UTF-8）。
#include "adv.h"
static int café = 3;
int main(void) {
    const unsigned char *s = (const unsigned char *)"Aé\U0001F600Z";
    const unsigned char *k = (const unsigned char *)"あ";
    CHECK(café, 3);
    CHECK(caf\U000000E9 + 1, 4);
    CHECK(s[0], 'A');
    CHECK(s[1], 0xC3); CHECK(s[2], 0xA9);
    CHECK(s[3], 0xF0); CHECK(s[4], 0x9F); CHECK(s[5], 0x98); CHECK(s[6], 0x80);
    CHECK(s[7], 'Z'); CHECK(s[8], 0);
    CHECK(sizeof "é", 3);
    CHECK(k[0], 0xE3); CHECK(k[1], 0x81); CHECK(k[2], 0x82);
    return adv_end();
}
