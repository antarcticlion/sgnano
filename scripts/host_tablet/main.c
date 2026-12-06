/* Graphire4 の板のホイールの読み取り（src/input/usbtablet.h の usbtab_wheel_step）のホスト試験。
   実機の 1 レポートが 1 刻みになること、向き（bit5 = 手前）が変わらないこと、板のボタンと混ざらないことを見る。 */
#include <stdio.h>
#include "input/usbtablet.h"

static int fails;

static void step(uint8_t b7, int want, const char *what) {
    const int got = usbtab_wheel_step(b7);
    if (got != want) {
        printf("NG  %s: byte %02X -> %d (want %d)\n", what, b7, got, want);
        fails++;
    } else {
        printf("OK  %s: byte %02X -> %+d\n", what, b7, got);
    }
}

int main(void) {
    step(0x00, 0, "no wheel bits");
    step(0x08, +1, "forward, low bit");
    step(0x10, +1, "forward, high bit");
    step(0x18, +1, "forward, both bits");
    step(0x20, -1, "backward");
    step(0x28, -1, "backward with bit3");
    step(0x38, -1, "backward with both forward bits");
    step(0x40, 0, "pad button 1 only");
    step(0x80, 0, "pad button 2 only");
    step(0xC0, 0, "both pad buttons");
    step(0x48, +1, "pad button 1 + forward");
    step(0xA0, -1, "pad button 2 + backward");
    if (fails) { printf("tablet wheel: %d NG\n", fails); return 1; }
    printf("tablet wheel: OK\n");
    return 0;
}
