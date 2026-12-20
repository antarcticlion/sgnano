// @item: 5 wide_char_string
// ワイド文字（6.4.4.4）とワイド文字列（6.4.5）。狭いとワイドの連結はワイド（C99 6.4.5 の 4）。
#include "adv.h"
#include <stddef.h>
static const wchar_t gw[] = L"ab" "c";
int main(void) {
    wchar_t w1 = L'A';
    const wchar_t *p = L"x" L"é" "z";
    wchar_t arr[] = L"hi";
    CHECK(w1, 65);
    CHECK(sizeof(L'A'), sizeof(wchar_t));
    CHECK(sizeof gw, 4 * sizeof(wchar_t));
    CHECK(gw[0], 'a'); CHECK(gw[2], 'c'); CHECK(gw[3], 0);
    CHECK(p[0], 'x'); CHECK(p[1], 0xE9); CHECK(p[2], 'z'); CHECK(p[3], 0);
    CHECK(sizeof arr, 3 * sizeof(wchar_t));
    CHECK(arr[1], 'i');
    CHECK(L'\x41', 0x41);
    CHECK(L'\0', 0);
    CHECK(L"abc"[2], 'c');
    return adv_end();
}
