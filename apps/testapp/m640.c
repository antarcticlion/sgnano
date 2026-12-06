// マンデルブロ集合 640 x 480 の C 版（外部実行ファイル、2026-10-25）。S:/testapp/M640.RB をそのまま写した。
// 実軸について対称なので上半分を計算して写す。主のカージオイドと周期 2 の円の中（発散しない）は計算を飛ばす
#include "sgx_api.h"
#include <stdio.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

#define MAXIT 64

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (api->set_mode(SGX_MODE_TEXT_FB))
        return 1;
    api->fb_clear(0);
    uint32_t pal[MAXIT + 1];
    for (int i = 0; (i < MAXIT); (i++)) {
        const double t = (((double)i / MAXIT)), u = ((1.0 - t));
        pal[i] = api->rgb((unsigned)(((((9.0 * u) * t) * t) * t) * 255),
                          (unsigned)(((((15.0 * u) * u) * t) * t) * 255),
                          (unsigned)(((((8.5 * u) * u) * u) * t) * 255));
    }
    pal[MAXIT] = 0;
    const int w = 640, h = 480;
    const double x0 = -2.2, dx = ((3.2 / w)), y0 = -1.2, dy = ((2.4 / h));
    for (int py = 0; (py < (h / 2)); (py++)) {
        const double ci = ((y0 + ((py + 0.5) * dy))), ci2 = ((ci * ci));
        for (int px = 0; (px < w); (px++)) {
            const double cr = ((x0 + (px * dx)));
            const double q = ((((cr - 0.25) * (cr - 0.25)) + ci2));
            int n;
            if ((((q * (q + (cr - 0.25))) <= (0.25 * ci2)) ||
                 ((((cr + 1.0) * (cr + 1.0)) + ci2) <= 0.0625)))
                n = MAXIT;
            else {
                double zr = 0.0, zi = 0.0;
                for ((n = 0); (n < MAXIT); (n++)) {
                    const double zr2 = ((zr * zr)), zi2 = ((zi * zi));
                    if (((zr2 + zi2) > 4.0))
                        break;
                    zi = ((((2.0 * zr) * zi) + ci));
                    zr = (((zr2 - zi2) + cr));
                }
            }
            api->fb_pset(px, py, pal[n]);
            api->fb_pset(px, ((h - 1) - py), pal[n]);
        }
        if (api->stop_requested())
            return 0;
    }
    api->term_write("done\n", 5);
    return 0;
}
