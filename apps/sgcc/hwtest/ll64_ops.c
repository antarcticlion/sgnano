#include <stdio.h>
#include <stdarg.h>
struct S { int x; long long y; int z; };
static long long sdiv(long long a, long long b) { return a / b; }
static long long smod(long long a, long long b) { return a % b; }
static unsigned long long udiv(unsigned long long a, unsigned long long b) { return a / b; }
static unsigned long long umod(unsigned long long a, unsigned long long b) { return a % b; }
static long long shl(long long a, int n) { return a << n; }
static long long sar(long long a, int n) { return a >> n; }
static unsigned long long shr(unsigned long long a, int n) { return a >> n; }
static long long mix(int a, long long b, int c, long long d, int e, long long f) {
    return a + b + c + d + e + f;
}
int main(void) {
    int bad = 0;
    if (sdiv(100, 7) != 14) bad |= 1;
    if (sdiv(-100, 7) != -14) bad |= 2;
    if (sdiv(100, -7) != -14) bad |= 4;
    if (sdiv(-100, -7) != 14) bad |= 8;
    if (smod(-100, 7) != -2) bad |= 16;
    if (smod(100, -7) != 2) bad |= 32;
    if (smod(-100, -7) != -2) bad |= 64;
    if (udiv(0xFFFFFFFFFFFFFFFFULL, 10) != 1844674407370955161ULL) bad |= 128;
    if (umod(0xFFFFFFFFFFFFFFFFULL, 10) != 5ULL) bad |= 256;
    if (shl(1, 31) != 0x80000000LL) bad |= 512;
    if (shl(1, 32) != 0x100000000LL) bad |= 1024;
    if (shl(1, 63) != (long long)0x8000000000000000ULL) bad |= 2048;
    if ((unsigned long long)shl(0x123456789ABCDEF0LL, 4) != 0x23456789abcdef00ULL) bad |= 4096;
    if ((unsigned long long)shl(0x123456789ABCDEF0LL, 36) != 0xabcdef0000000000ULL) bad |= 8192;
    if (shl(0x12345678LL, 0) != 0x12345678LL) bad |= 16384;
    if (sar(-1LL, 1) != -1LL) bad |= 32768;
    if (sar(-100LL, 2) != -25LL) bad |= 65536;
    if (sar(-0x123456789ABCDEF0LL, 33) != -152709949LL) bad |= 131072;
    if (sar((long long)0x8000000000000000ULL, 63) != -1LL) bad |= 262144;
    if (sar(0x7FFFFFFFFFFFFFFFLL, 62) != 1LL) bad |= 1048576;
    if ((long long)shr(0x8000000000000000ULL, 1) != (long long)0x4000000000000000ULL) bad |= 2097152;
    if ((long long)shr(0x8000000000000000ULL, 31) != 4294967296LL) bad |= 4194304;
    if ((long long)shr(0x8000000000000000ULL, 32) != 2147483648LL) bad |= 8388608;
    if ((long long)shr(0x8000000000000000ULL, 63) != 1LL) bad |= 16777216;
    if (!(0x100000000ULL > 0xFFFFFFFFULL)) bad |= 67108864;
    if (0x100000000ULL < 0xFFFFFFFFULL) bad |= 1 << 27;
    if (mix(1, 100000000000LL, 2, 200000000000LL, 3, 300000000000LL) != 600000000006LL) bad |= 1 << 28;
    struct S s = { 1, 0x123456789ABCDEF0LL, 3 };
    if (s.x != 1 || (unsigned long long)s.y != 0x123456789ABCDEF0ULL || s.z != 3) bad |= 1 << 29;
    if (sizeof(struct S) != 24) bad |= 1 << 30;
    int ni = -7;
    long long nl = ni;
    unsigned int ui = 0xFFFFFFFFu;
    long long ul = ui;
    long long sl = -1;
    unsigned long long uu = sl;
    if (nl != -7LL || ul != 4294967295LL || uu != 0xFFFFFFFFFFFFFFFFULL) bad |= 1 << 29;
    if (-1LL > (unsigned int)0) bad |= 1 << 28; /* unsigned int converts to signed long long */
    if ((long long)(double)0x1000000000000000ULL != 0x1000000000000000LL) bad |= 512;
    if ((long long)(float)0x10000000000LL != 0x10000000000LL) bad |= 1024;
    printf("LL2 bad=%d y=%llx mix=%lld\n", bad, (unsigned long long)s.y,
           mix(1, 100000000000LL, 2, 200000000000LL, 3, 300000000000LL));
    printf("LL2_%s\n", bad == 0 ? "PASS" : "FAIL");
    return bad;
}
