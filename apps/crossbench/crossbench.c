// crossbench.c — x86 / 6502 / Z80 / 68000 共通のテキスト系ベンチマーク（2026-12-16）
//
// sgcc の 4 ターゲットで同じソースを組み、同じ出力・チェックサムになることを確かめる。
// レトロ PC の画面・CP/M や DOS のリダイレクト先でも読めるよう、次を守る。
//   - 文字出力は putchar / puts / putint と自前の補助だけ（printf・浮動小数点・malloc なし）
//   - 改行は CR LF、ANSI エスケープなし、1 行 80 桁以内
//   - 32 ビット値は unsigned long（全ターゲットで 32 ビット）で計算し、16 ビット int に依存しない
// 内容はエラトステネスの篩（2000 まで）・挿入ソート（96 個）・文字列/メモリ自己検査・CRC32（256 B）。
#include <stdio.h>
#include <string.h>

#define SIEVE_N 2000
#define SORT_N 96
#define CRC_N 256

static unsigned char sieve[SIEVE_N + 1];
static unsigned int sort_a[SORT_N];
static unsigned char crc_data[CRC_N];
static char str_a[80];
static char str_b[80];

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
static void pad_uint(unsigned int v, int width) {
    char b[8];
    int n = 0;
    int k;
    if (v == 0u) b[n++] = '0';
    while (v > 0u) {
        b[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (k = n; k < width; k++) putchar(' ');
    while (n > 0) putchar((unsigned char)b[--n]);
}

static int test_sieve(void) {
    int i, j, count, col;
    unsigned long sum = 0UL;
    line("SIEVE 2000");
    sieve[0] = 1u;
    sieve[1] = 1u;
    for (i = 2; i <= SIEVE_N; i++) sieve[i] = 0u;
    for (i = 2; i * i <= SIEVE_N; i++) {
        if (!sieve[i]) {
            for (j = i * i; j <= SIEVE_N; j += i) sieve[j] = 1u;
        }
    }
    count = 0;
    for (i = 2; i <= SIEVE_N; i++) {
        if (!sieve[i]) {
            count++;
            sum += (unsigned long)i;
        }
    }
    out_s("count=");
    putint(count);
    out_s(" sum=0x");
    hex32(sum);
    nl();
    if (count != 303 || sum != 277050UL) {
        line("SIEVE FAIL");
        return 1;
    }
    line("SIEVE PASS");
    line("primes:");
    col = 0;
    for (i = 2; i <= SIEVE_N; i++) {
        if (!sieve[i]) {
            if (col == 0) out_s("  ");
            pad_uint((unsigned int)i, 4);
            col++;
            if (col == 12) {
                nl();
                col = 0;
            } else {
                putchar(' ');
            }
        }
    }
    if (col != 0) nl();
    return 0;
}

static int test_sort(void) {
    int i, j, swaps = 0, comps = 0, ok = 1;
    unsigned int seed = 0x1234u;
    unsigned long hash = 2166136261UL;
    unsigned long sum = 0UL;
    line("SORT 96");
    for (i = 0; i < SORT_N; i++) {
        seed = (seed * 25173u + 13849u) & 0xFFFFu;
        sort_a[i] = seed;
    }
    for (i = 1; i < SORT_N; i++) {
        unsigned int key = sort_a[i];
        j = i;
        while (j > 0) {
            comps++;
            if (sort_a[j - 1] <= key) break;
            sort_a[j] = sort_a[j - 1];
            swaps++;
            j--;
        }
        sort_a[j] = key;
    }
    for (i = 0; i < SORT_N; i++) {
        if (i > 0 && sort_a[i - 1] > sort_a[i]) ok = 0;
        hash = (hash ^ (unsigned long)sort_a[i]) * 16777619UL;
        sum += (unsigned long)sort_a[i];
    }
    out_s("swaps=");
    putint(swaps);
    out_s(" comps=");
    putint(comps);
    out_s(" sum=0x");
    hex32(sum);
    nl();
    out_s("hash=0x");
    hex32(hash);
    nl();
    out_s("first:");
    for (i = 0; i < 8; i++) {
        putchar(' ');
        pad_uint(sort_a[i], 5);
    }
    nl();
    out_s("last:");
    for (i = SORT_N - 8; i < SORT_N; i++) {
        putchar(' ');
        pad_uint(sort_a[i], 5);
    }
    nl();
    if (!ok || swaps == 0) {
        line("SORT FAIL");
        return 1;
    }
    line("SORT PASS");
    return 0;
}

static int test_strmem(void) {
    int fail = 0;
    unsigned int n = 0u;
    line("STRMEM");
    strcpy(str_a, "SGCC CROSSBENCH");
    n = (unsigned int)strlen(str_a);
    if (n != 15u) fail++;
    strncpy(str_b, "0123456789", 4u);
    str_b[4] = 0;
    if (strcmp(str_b, "0123") != 0) fail++;
    if (strcmp("abc", "abd") >= 0) fail++;
    if (strcmp("same", "same") != 0) fail++;
    memset(str_b, 'A', 8u);
    str_b[8] = 0;
    if (strlen(str_b) != 8u || strcmp(str_b, "AAAAAAAA") != 0) fail++;
    memcpy(str_b, str_a, 16u);
    if (strcmp(str_b, str_a) != 0) fail++;
    if (memcmp(str_a, "SGCC CROSSBENCH", 16u) != 0) fail++;
    memcpy(str_b, "xxxx", 4u);
    if (memcmp(str_b, "xxxx", 4u) != 0) fail++;
    if (memcmp(str_a, str_b, 4u) == 0) fail++;
    out_s("strlen=");
    putint((int)n);
    out_s(" fail=");
    putint(fail);
    nl();
    if (fail != 0) {
        line("STRMEM FAIL");
        return 1;
    }
    line("STRMEM PASS");
    return 0;
}

static int test_crc32(void) {
    int i, b;
    unsigned int x = 0x5Au;
    unsigned long crc = 0xFFFFFFFFUL;
    line("CRC32 256");
    for (i = 0; i < CRC_N; i++) {
        x = (x * 17u + 31u) & 0xFFu;
        crc_data[i] = (unsigned char)x;
    }
    for (i = 0; i < CRC_N; i++) {
        crc ^= (unsigned long)crc_data[i];
        for (b = 0; b < 8; b++) {
            if (crc & 1UL) crc = (crc >> 1) ^ 0xEDB88320UL;
            else crc >>= 1;
        }
    }
    crc ^= 0xFFFFFFFFUL;
    out_s("crc=0x");
    hex32(crc);
    nl();
    if (crc == 0UL) {
        line("CRC32 FAIL");
        return 1;
    }
    line("CRC32 PASS");
    return 0;
}

int main(void) {
    int fail = 0;
    line("CROSSBENCH 1.0");
    fail += test_sieve();
    fail += test_sort();
    fail += test_strmem();
    fail += test_crc32();
    out_s("RESULT ");
    if (fail == 0) line("PASS");
    else {
        out_s("FAIL ");
        putint(fail);
        nl();
    }
    line("CROSSBENCH END");
    return (fail == 0) ? 0 : 1;
}
