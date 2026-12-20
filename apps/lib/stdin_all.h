// 標準入力を終わりまで読む（SGX のプログラム用、2026-12-19）。sed・awk・grep・diff・uuencode・
// uudecode・shutils が同じものを写しで持っていて、どれもメモリが尽きたり上限に届いたりすると、
// 読めた所までを「全部」として返していた（後ろの行が黙って消える）。入りきらなければ知らせを
// 出して NULL を返す。返した塊は free() で返す。終わりに 0 を 1 つ足してある
#pragma once
#include "sgx_api.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline char *stdin_all(const sgx_api_t *api, uint32_t max,
                              uint32_t *out_len) {
    static const char msg[] = "standard input: too large for the memory\n";
    uint32_t cap = 16384u, n = 0;
    char *b = malloc((cap + 1u));
    while (b) {
        if ((((cap - n) < 4096u) && (cap <= max))) {
            // 上限の先にもう 1 バイトでもあれば入りきらないと分かるよう、1 つ余分に持つ
            const uint32_t nc = (((cap * 2u) <= max) ? (cap * 2u) : (max + 1u));
            char *nb = realloc(b, (nc + 1u));
            if ((!nb))
                break;
            b = nb;
            cap = nc;
        }
        const int r = (((!api->stdin_read) || api->stop_requested())
                           ? 0
                           : api->stdin_read((b + n), (cap - n)));
        if ((r <= 0)) {
            b[n] = 0;
            *out_len = n;
            return b;
        }
        n += (uint32_t)r;
        if ((n > max))
            break;
    }
    free(b);
    if (api->term_write_err)
        api->term_write_err(msg, (unsigned)(sizeof msg - 1u));
    else
        api->term_write(msg, (unsigned)(sizeof msg - 1u));
    return NULL;
}
