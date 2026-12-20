// @item: 7 integer_constants
// 整数定数の型（C99 6.4.4.1 の表）。10 進は int→long→long long、8 進・16 進は間に unsigned が入る。
// int が 16 ビットと 32 ビットで答えが違うので I16 で分ける。
#include "adv.h"
int main(void) {
    CHECK(sizeof(32767), sizeof(int));
    CHECK(sizeof(32768), I16 ? sizeof(long) : sizeof(int));
    CHECK(sizeof(0x8000), sizeof(int));
    CHECK((-1 < 0x8000), I16 ? 0 : 1);       /* I16: 0x8000 は unsigned int */
    CHECK((-1 < 32768), 1);                  /* I16: 32768 は long */
    CHECK(sizeof(65535u), I16 ? sizeof(unsigned) : sizeof(unsigned));
    CHECK(sizeof(65536u), I16 ? sizeof(unsigned long) : sizeof(unsigned));
    CHECK(sizeof(0xFFFF), sizeof(int));
    CHECK(sizeof(65535), I16 ? sizeof(long) : sizeof(int));
    CHECK(sizeof(-32768), I16 ? sizeof(long) : sizeof(int));
    CHECK(sizeof(0x7FFFFFFF), I16 ? sizeof(long) : sizeof(int));
    CHECK(sizeof(0x80000000), I16 ? sizeof(unsigned long) : sizeof(unsigned));
    CHECK((0x80000000 < -1), 1);
    CHECK((0xFFFFFFFF > 0), 1);
    CHECK((-1 < 0xFFFFFFFF), 0);
    CHECK(017777777777, 0x7FFFFFFF);
    CHECK(0x10000 >> 16, 1);
    CHECK((unsigned)-1 >> 15, I16 ? 1u : 0x1FFFFu);
    CHECK(sizeof(1L), sizeof(long));
    CHECK(sizeof(1UL), sizeof(unsigned long));
    CHECK(sizeof(1u), sizeof(unsigned));
    CHECK((-0x8000L < 0), 1);
    CHECK((-0x8000 < 0), I16 ? 0 : 1);
    CHECK((-0x8000u > 0), 1);
    CHECK(0X7fFfL, 32767);
    CHECK(0lu + 0Lu + 0uL + 0UL, 0);
    CHECK(00, 0);
    CHECK(0x0, 0);
    return adv_end();
}
