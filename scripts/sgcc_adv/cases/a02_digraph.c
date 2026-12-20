// @item: 2 digraph_all
// ダイグラフ（C99 6.4.6）。字句としては [ ] { } # ## と同じだが、文字列化では綴りが残る
// （6.4.6 の 3: "<:" を文字列化すると "<:"）。
#include "adv.h"
%:define CAT(a, b) a %:%: b
%:define STR(x) %:x
%:define XSTR(x) STR(x)
static const char *ds = STR(<: :> <% %> %: %:%:);
int main(void)
<%
    int CAT(fo, o)<:2:> = <% 4, 5 %>;
    int *p = foo;
    CHECK(foo<:1:>, 5);
    CHECK(1<:p:>, 5);
    CHECK(sizeof foo, 2 * sizeof(int));
    CHECK(ds[0], '<'); CHECK(ds[1], ':'); CHECK(ds[2], ' ');
    CHECK(ds[3], ':'); CHECK(ds[4], '>');
    CHECK(ds[6], '<'); CHECK(ds[7], '%');
    CHECK(ds[12], '%'); CHECK(ds[13], ':'); CHECK(ds[15], '%');
    CHECK(ds[18], ':'); CHECK(ds[19], 0);
    CHECK(XSTR(<:)[1], ':');
    return adv_end();
%>
