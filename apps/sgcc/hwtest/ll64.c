#include <stdio.h>
#include <stdarg.h>

long long g_ll = -123456789012345LL;
unsigned long long g_ull = 0xFEDCBA9876543210ULL;

static long long add64(long long a, long long b) { return a + b; }
static long long sub64(long long a, long long b) { return a - b; }
static long long mul64(long long a, long long b) { return a * b; }
static long long div64(long long a, long long b) { return a / b; }
static long long mod64(long long a, long long b) { return a % b; }
static unsigned long long udiv64(unsigned long long a, unsigned long long b) { return a / b; }
static unsigned long long umod64(unsigned long long a, unsigned long long b) { return a % b; }
static long long shl64(long long a, int n) { return a << n; }
static long long shr64(long long a, int n) { return a >> n; }
static unsigned long long lshr64(unsigned long long a, int n) { return a >> n; }
static long long vsum64(int n, ...) {
    va_list ap;
    va_start(ap, n);
    long long s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, long long);
    va_end(ap);
    return s;
}

int main(void) {
    int bad = 0;
    long long a = 123456789012345LL;
    long long b = 987654321098765LL;
    if (sizeof(long long) != 8) bad |= 1;
    if (add64(a, b) != 1111111110111110LL) bad |= 2;
    if (sub64(b, a) != 864197532086420LL) bad |= 4;
    if (mul64(a, 3) != 370370367037035LL) bad |= 8;
    if (mul64(-5, 10000000000LL) != -50000000000LL) bad |= 16;
    long long dv = div64(-123456789012345LL, 1000);
    long long md = mod64(-123456789012345LL, 1000);
    if (dv != -123456789012LL || md != -345LL) bad |= 32;
    if (udiv64(0xFEDCBA9876543210ULL, 0x100000000ULL) != 0xFEDCBA98ULL) bad |= 64;
    if (umod64(0xFEDCBA9876543210ULL, 0x100000000ULL) != 0x76543210ULL) bad |= 128;
    long long sh = shl64(1, 40);
    if (sh != 0x10000000000LL) bad |= 256;
    if (shl64(-1, 33) != -0x200000000LL) bad |= 512;
    if (shr64(-0x10000000000LL, 8) != -0x100000000LL) bad |= 1024;
    if (lshr64(0x8000000000000000ULL, 4) != 0x0800000000000000ULL) bad |= 2048;
    if ((shl64(a, 0)) != a || (shr64(a, 0)) != a) bad |= 4096;
    long long x = 0x123456789ABCDEF0LL;
    if ((x & 0xFFFF000000000000LL) != 0x1234000000000000LL) bad |= 8192;
    if ((x | 0x000000000000000FLL) != 0x123456789ABCDEFFLL) bad |= 16384;
    if ((x ^ 0xFFFFFFFFFFFFFFFFLL) != ~x) bad |= 32768;
    if (!(a < b) || !(a <= b) || (a > b) || (b < a)) bad |= 65536;
    unsigned long long ua = 3, ub = 5;
    if (!(ua < ub) || (ua > ub) || ua >= ub) bad |= 131072;
    if (!((unsigned long long)-1 > 0x7FFFFFFFFFFFFFFFULL)) bad |= 262144;
    if (!(-1LL < 0)) bad |= 524288;
    if ((double)a <= 0.0 || (long long)(double)a != a) bad |= 1048576;
    double dd = (double)0x10000000000001LL;
    if ((long long)dd != 0x10000000000001LL) bad |= 2097152;
    if (((int)0x123456789ABCDEF0LL & 0xFFFF) != 0xDEF0) bad |= 4194304;
    if (vsum64(3, 1LL, 1000000000000LL, -7LL) != 999999999994LL) bad |= 8388608;
    if (g_ll != -123456789012345LL || g_ull != 0xFEDCBA9876543210ULL) bad |= 16777216;
    long long arr[2] = { -1LL, 0x7FFFFFFFFFFFFFFFLL };
    if (arr[0] != -1LL || arr[1] != 0x7FFFFFFFFFFFFFFFLL) bad |= 33554432;
    long long t = a < b ? a : b;
    if (t != a) bad |= 67108864;
    long long z = 0;
    if (z && 1) bad |= 1 << 27;
    if (!(a && 1)) bad |= 1 << 28;
    printf("LL a=%lld div=%lld bad=%d\n", a, dv, bad);
    printf("LL_%s\n", bad == 0 ? "PASS" : "FAIL");
    return bad;
}
