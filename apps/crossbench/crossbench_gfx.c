// crossbench_gfx.c — x86 / 6502 / Z80 / 68000 共通のグラフィック版ベンチマーク（2026-12-16）
//
// sgnano 専用。comrun のグラフィックブリッジ（<gfx.h> の gfx_*）を通して、
// sgnano のモード 7（320x200x8 ビットマップ）へ描く。x86 / 6502 / Z80 / 68000 の
// sgcc で同じソースを組み、同じ絵・同じ画面チェックサムになることを確かめる。
// 文字出力は putchar / puts / putint と自前の補助だけ、改行は CR LF。
#include <stdio.h>
#include <gfx.h>

static void out_s(const char *s) {
    while (*s) putchar((unsigned char)*s++);
}
static void nl(void) {
    putchar('\r');
    putchar('\n');
}
static void line(const char *s) {
    out_s(s);
    nl();
}
static void hex32(unsigned long v) {
    int i;
    for (i = 28; i >= 0; i -= 4) {
        unsigned int d = (unsigned int)((v >> i) & 15UL);
        putchar((d < 10u) ? (int)('0' + d) : (int)('A' + (d - 10u)));
    }
}

static void set_palette(void) {
    int i;
    for (i = 0; i < 64; i++) {
        int r = (i & 3) * 85;
        int g = ((i >> 2) & 3) * 85;
        int b = ((i >> 4) & 3) * 85;
        gfx_palette(i, r, g, b);
    }
}

// 80x50 の 4x4 ブロックで、整数の波模様を描く（4000 回の矩形描画）
static unsigned long draw_plasma(void) {
    int x, y;
    gfx_clear(0);
    for (y = 0; y < 50; y++) {
        for (x = 0; x < 80; x++) {
            int v = (x * 3 + y * 5 + ((x * y) >> 3)) & 63;
            gfx_fill_rect(x * 4, y * 4, 4, 4, v);
        }
    }
    return gfx_checksum();
}

// 直線 64 本・矩形 20 個・点 128 個を重ねる
static unsigned long draw_primitives(void) {
    int i;
    for (i = 0; i < 64; i++) {
        int x0 = (i * 5) & 319;
        int y0 = (i * 7) & 199;
        int x1 = 319 - x0;
        int y1 = 199 - y0;
        gfx_line(x0, y0, x1, y1, 48 + (i & 15));
    }
    for (i = 0; i < 20; i++) {
        int x = 16 + i * 14;
        int y = 12 + ((i * 29) & 127);
        gfx_fill_rect(x, y, 20, 10, 32 + (i & 31));
    }
    for (i = 0; i < 128; i++) {
        int x = (i * 37) & 319;
        int y = (i * 53) & 199;
        gfx_pixel(x, y, 63 - (i & 31));
    }
    return gfx_checksum();
}

int main(void) {
    unsigned long t0, t1, t2, sum1, sum2;
    int fail = 0;
    line("CROSSBENCH GFX 1.0");
    if (gfx_open() != 0) {
        line("OPEN FAIL");
        return 1;
    }
    line("OPEN OK");
    set_palette();
    t0 = gfx_ms();
    sum1 = draw_plasma();
    t1 = gfx_ms();
    sum2 = draw_primitives();
    t2 = gfx_ms();
    gfx_present();
    out_s("PLASMA ms=0x");
    hex32(t1 - t0);
    out_s(" sum=0x");
    hex32(sum1);
    nl();
    out_s("PRIMS  ms=0x");
    hex32(t2 - t1);
    out_s(" sum=0x");
    hex32(sum2);
    nl();
    out_s("TOTAL  ms=0x");
    hex32(t2 - t0);
    nl();
    if (sum1 != 0xAE352705UL || sum2 != 0x1071CC87UL) fail = 1;
    if (fail == 0) line("RESULT PASS");
    else line("RESULT FAIL");
    line("press key");
    (void)gfx_key();
    line("CROSSBENCH GFX END");
    return (fail == 0) ? 0 : 1;
}
