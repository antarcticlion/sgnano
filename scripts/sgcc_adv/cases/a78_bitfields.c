// @item: 78 bitfields
// ビットフィールドの幅・符号・境界・複合代入・代入の値。となりのメンバーを壊さないこと。
#include "adv.h"
struct F { unsigned a : 3; signed int b : 4; unsigned c : 9; unsigned char z; unsigned d : 16;
           unsigned : 0; unsigned e : 1; signed int f : 1; };
struct G { int x; unsigned p : 5; signed int q : 6; };
struct G ga[2];
struct F gf = {5, -3, 300, 77, 65535u, 1, -1};
struct L { unsigned long l : 20; unsigned long m : 12; _Bool t : 1; };
static int calls;
static struct G *next(void) { calls++; return &ga[1]; }
int main(void) {
    struct F f;
    struct L l;
    int i;
    CHECK(gf.a, 5); CHECK(gf.b, -3); CHECK(gf.c, 300); CHECK(gf.z, 77);
    CHECK(gf.d, 65535u); CHECK(gf.e, 1); CHECK(gf.f, -1);
    f.z = 99; f.a = 9; f.b = 9; f.c = 513; f.d = 1; f.e = 3; f.f = 0;
    CHECK(f.a, 1); CHECK(f.b, -7); CHECK(f.c, 1); CHECK(f.z, 99); CHECK(f.d, 1);
    CHECK(f.e, 1); CHECK(f.f, 0);
    CHECK((f.a = 15), 7); CHECK((f.b = 8), -8); CHECK(f.a, 7);
    f.a++; CHECK(f.a, 0); f.a--; CHECK(f.a, 7); CHECK(f.a++, 7); CHECK(++f.a, 1);
    f.b += 20; CHECK(f.b, -4); f.c = 511; f.c <<= 1; CHECK(f.c, 510); CHECK(f.z, 99);
    ga[1].x = 1234;
    ga[0].p = 31; ga[0].q = -32;
    CHECK(ga[1].x, 1234); CHECK(ga[0].p, 31); CHECK(ga[0].q, -32);
    for (i = 0; i < 40; i++) ga[0].p++;
    CHECK(ga[0].p, 7); CHECK(ga[0].q, -32); CHECK(ga[1].x, 1234);
    next()->p = 3; next()->p += 4; next()->q--;
    CHECK(calls, 3); CHECK(ga[1].p, 7); CHECK(ga[1].q, -1);
    l.l = 0xABCDEUL; l.m = 0x123; l.t = 4;
    CHECK(l.l, 0xABCDEL); CHECK(l.m, 0x123); CHECK(l.t, 1);
    l.l += 0x60000UL; CHECK(l.l, 0x0BCDEL); CHECK(l.m, 0x123);
    CHECK((f.a < -1), 0);     /* 幅が int より狭ければ int に上がる */
    if (f.e) CHECK(1, 1); else CHECK(0, 1);
    return adv_end();
}
