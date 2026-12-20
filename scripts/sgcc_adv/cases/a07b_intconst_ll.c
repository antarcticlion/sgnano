// @item: 7 integer_constants (long long)
// @ll
#include "adv.h"
int main(void) {
    CHECK(sizeof(2147483648), 8);
    CHECK(sizeof(4294967295), 8);
    CHECK(sizeof(0xFFFFFFFF), 4);
    CHECK(sizeof(0x100000000), 8);
    CHECK((-1 < 2147483648), 1);
    CHECK((-1 < 4294967295), 1);
    CHECK(sizeof(9223372036854775807), 8);
    CHECK((-1 < 0xFFFFFFFFFFFFFFFF), 0);
    CHECK((-1 < 0x7FFFFFFFFFFFFFFF), 1);
    CHECK(sizeof(1LL), 8); CHECK(sizeof(1ull), 8); CHECK(sizeof(1LLU), 8);
    CHECK64(3000000000, 3000000000ULL);
    CHECK64(-2147483648, -2147483647LL - 1);
    CHECK((-2147483648 < 0), 1);
    CHECK64(0x8000000000000000 >> 63, 1);
    CHECK64(01777777777777777777777, 0xFFFFFFFFFFFFFFFFULL);
    CHECK64(1000000000000LL / 1000, 1000000000);
    return adv_end();
}
