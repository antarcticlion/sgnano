// 文字のマンデルブロ集合の C 版（外部実行ファイル、2026-10-25）。S:/testapp/MANDEL.RB をそのまま写した。79 桁 x 24 行を端末へ
#include "sgx_api.h"
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    static const char chars[] = " .,:-=+*%#";
    const int iter = 40, h = 24, w = 79, nc = (int)strlen(chars);
    for (int y = 0; (y < h); (y++)) {
        const double ci = ((((y - (h / 2)) * 2.4) / h));
        char line[81];
        for (int x = 0; (x < w); (x++)) {
            const double cr = ((((x - (w * 0.65)) * 3.2) / w));
            double zr = 0.0, zi = 0.0;
            int n = 0;
            while (((n < iter) && (((zr * zr) + (zi * zi)) < 4.0))) {
                const double t = ((((zr * zr) - (zi * zi)) + cr));
                zi = ((((2.0 * zr) * zi) + ci));
                zr = t;
                n++;
            }
            line[x] = (((n == iter) ? '@' : chars[(n % nc)]));
        }
        line[w] = '\n';
        api->term_write(line, ((unsigned)w + 1u));
    }
    return 0;
}
