// exFAT の割り当て表と NTFS の $Bitmap で共通に使う、0 ビット（空きクラスタ）の数え方のホスト試験。
#include "fs/fs_int.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void check(const char *name, uint32_t got, uint32_t want) {
    if (got == want) {
        printf("  OK  %s\n", name);
    } else {
        printf("  NG  %s: got %u, want %u\n", name, got, want);
        failures++;
    }
}

int main(void) {
    uint8_t bm[8];
    memset(bm, 0, sizeof bm);
    check("all zero", fs_count_free_bits(bm, 64), 64);
    check("zero bits", fs_count_free_bits(bm, 0), 0);

    bm[0] = 0xA5;                                   // 1010 0101: 4 つ使用
    check("0xA5, 8 bits", fs_count_free_bits(bm, 8), 4);
    check("0xA5, 1 bit", fs_count_free_bits(bm, 1), 0);
    check("0xA5, 5 bits", fs_count_free_bits(bm, 5), 3);

    memset(bm, 0xFF, 4);
    check("32 ones", fs_count_free_bits(bm, 32), 0);
    check("31 ones", fs_count_free_bits(bm, 31), 0);
    bm[4] = 0x00;
    check("32 ones + 1 zero", fs_count_free_bits(bm, 33), 1);

    memset(bm, 0xAA, 1);                            // 1010 1010
    check("0xAA, 8 bits", fs_count_free_bits(bm, 8), 4);
    check("0xAA, first 5 bits", fs_count_free_bits(bm, 5), 3);

    // 整列していない先頭から 32 ビット（memcpy で読む道）
    memset(bm, 0xFF, sizeof bm);
    check("unaligned 32 ones", fs_count_free_bits(bm + 1, 32), 0);

    printf(failures ? "fs_bitmap: NG\n" : "fs_bitmap: all ok\n");
    return failures ? 1 : 0;
}
