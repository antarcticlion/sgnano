// @item: 18 bool_conv
// _Bool への変換（下のバイトが 0 の値・ポインタ）と、++ / -- / 複合代入。
#include "adv.h"
int main(void) {
    {
        _Bool b = 256, e; int v = 256; long w = 65536L; unsigned char a[2];
        CHECK(b, 1); e = v; CHECK(e, 1); e = w; CHECK(e, 1); e = 0; CHECK(e, 0);
        e--; CHECK(e, 1); e = 0; e++; e++; CHECK(e, 1); e += 2; CHECK(e, 1);
        CHECK((_Bool)v, 1); CHECK((_Bool)(v - 256), 0); e = &a[0]; CHECK(e, 1);
    }
    return adv_end();
}
