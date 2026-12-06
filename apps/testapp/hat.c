// メキシカンハットの C 版（外部実行ファイル、2026-10-25）。S:/testapp/HAT.RB をそのまま写した。
// z = 100 cos(r) - 30 cos(3r) を、昔ながらの隠れ線の消し方で描く（手前から奥へ。列ごとに、それまでに描いたものより上の点だけ描く）
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (api->set_mode(SGX_MODE_TEXT_FB))
        return 1;
    api->fb_clear(0);
    static int top[640];
    for (int i = 0; (i < 640); (i++))
        top[i] = 480;
    const double d2r = ((M_PI / 180.0));
    for (int y = -180; (y <= 180); (y += 6)) {
        for (double x = -180.0; (x <= 180.0); (x += 0.5)) {
            const double r = ((d2r * sqrt(((x * x) + (double)(y * y)))));
            const double z = (((100.0 * cos(r)) - (30.0 * cos((3.0 * r)))));
            const int sx = (int)((320.0 + (x * 1.2)) + (y * 0.5));
            const int sy = (int)((260.0 - (y * 0.5)) - (z * 0.9));
            if ((((sx >= 0) && (sx < 640)) && (sy < top[sx]))) {
                top[sx] = sy;
                const int k = (int)(((z + 130.0) * 255.0) / 260.0);
                api->fb_pset(sx, sy,
                             api->rgb((unsigned)k, (unsigned)(255 - k), 255));
            }
        }
        if (api->stop_requested())
            return 0;
    }
    api->term_write("done\n", 5);
    return 0;
}
