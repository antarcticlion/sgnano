// 引数をそのまま出す（2026-11-06、ファイラーの拡張子の対応表 FileTypes.cfg の試し）。
// 端末に出し、プログラムのフォルダの argecho.out にも書く（ファイラーから走らせたときに見るため）
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    char b[1024];
    int n = snprintf(b, sizeof b, "ARGECHO argc=%d\n", argc);
    for (int i = 0; ((i < argc) && (n < (int)sizeof b)); (i++))
        n += snprintf((b + n), (sizeof b - (size_t)n), "argv[%d]=%s\n", i,
                      argv[i]);
    api->term_write(b, (unsigned)strlen(b));
    (void)api->write_file("argecho.out", b, (unsigned)strlen(b));
    return 0;
}
