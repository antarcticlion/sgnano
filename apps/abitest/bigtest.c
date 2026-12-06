// 大きな像（約 1.5MB）の読み込みの試し（2026-11-06、ABI 4.0 の実装: ファイルから置き場へ直に読む）。
// 以前はファイラーが .sgx を丸ごと PSRAM へ読んでから写したので、1MB を越えると走らなかった。像の中身を確かめ、結果を bigtest.out にも書いて終わる
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

#define BIG (1536u * 1024u)
// 頭と終わりの近くに印を置く（間は 0。それでも像の中に全部入る）
static const uint8_t blob[BIG] = {[0] = 0x5A,
                                  [1] = 0xA5,
                                  [(BIG / 2)] = 0x33,
                                  [(BIG - 2)] = 0xC3,
                                  [(BIG - 1)] = 0x3C};

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t sum = 0;
    for (uint32_t i = 0; (i < BIG); (i++))
        sum += blob[i];
    char b[120];
    const bool ok = (((sum == ((((0x5Au + 0xA5u) + 0x33u) + 0xC3u) + 0x3Cu)) &&
                      (blob[(BIG - 1)] == 0x3C)));
    sgx_mem_info_t mi;
    memset((&mi), 0, sizeof mi);
    api->mem_info((&mi)); // 走っている間の PSRAM の空き（像を置いたあと）
    snprintf(
        b, sizeof b,
        "BIGTEST RESULT: %s (image %u KB, sum 0x%lx, PSRAM free %lu KB largest %lu KB)\n",
        (ok ? "PASS" : "FAIL"), (unsigned)(BIG / 1024u), (unsigned long)sum,
        (unsigned long)(mi.psram_free / 1024u),
        (unsigned long)(mi.psram_largest / 1024u));
    api->term_write(b, (unsigned)strlen(b));
    (void)api->write_file(
        "bigtest.out", b,
        (unsigned)strlen(
            b)); // 結果をプログラムのフォルダにも残す（ファイラーから走らせたとき見るため）
    return ((ok ? 0 : 1));
}
