// @item: 1 trigraph_all
// トライグラフ 9 種（C99 5.2.1.1）。翻訳フェーズ 1 なので文字列・文字定数の中でも置き換わり、
// ??/ + 改行は行の継ぎ（フェーズ 2）になる。???= は ?# 、??x は置き換わらない。
#include "adv.h"
??=define TG 7
int main(void)
??<
    int a??(3??) = ??< 1, 2, 3 ??>;
    const char *s = "??(??)??<??>??!??'??-??=";
    const char *t = "???=??x";
    int v = 5 ??! 2;
    int w = ??-0;
    int y = 6 ??' 3;
    int ln??/
g = 9;
    CHECK(TG, 7);
    CHECK(a??(2??), 3);
    CHECK(s[0], '['); CHECK(s[1], ']'); CHECK(s[2], '{'); CHECK(s[3], '}');
    CHECK(s[4], '|'); CHECK(s[5], '^'); CHECK(s[6], '~'); CHECK(s[7], '#');
    CHECK(s[8], 0);
    CHECK(t[0], '?'); CHECK(t[1], '#'); CHECK(t[2], '?'); CHECK(t[3], '?');
    CHECK(t[4], 'x');
    CHECK('??/'', 39);
    CHECK('??'', '^');
    CHECK(v, 7);
    CHECK(w, -1);
    CHECK(y, 5);
    CHECK(lng, 9);
    CHECK((1 ??!??! 0), 1);
    return adv_end();
??>
