// SGX の vsnprintf（src/sgx/sgx_fmt.c）を glibc と照らす（test_sgx_fmt.py、2026-12-18）
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include "sgx/sgx_fmt.h"
static int S(char *b, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = sgx_fmt_vsnprintf(b, n, f, ap); va_end(ap); return r; }
static uint64_t st = 88172645463325252ull;
static uint64_t rnd(void) { st ^= st << 13; st ^= st >> 7; st ^= st << 17; return st; }
int main(void) {
    const char *fm[] = {"%g","%.6g","%G","%.3g","%10g","%-10g|","%#g","%.0g","%.10g","%+g","% g","%e","%E","%.0e","%#.0e","%.3e","%f","%.2f","%.0f","%#.0f","%012.4f","%-12.3e|","%.17g","%.20e","%.1f","%015g","%.40f","%5.1f"};
    double fixed[] = {4.75,2000,0.1,1e-5,123456,1234567,1e20,0,-0.0,-2.5,100,0.0001,3.14159265,1e300,1.0/0.0,-1.0/0.0,NAN,0.5,1.5,2.5,0.125,9.9999999,0.00001234,5e-324,1.7976931348623157e308,2.2250738585072014e-308,0.05,0.15,0.25,0.35,1e15,1e16,123.456,9.5,99.5,0.95,0.995};
    long bad = 0, tot = 0; char a[2048], b[2048];
    for (unsigned i = 0; i < sizeof fm/sizeof*fm; i++) {
        for (unsigned j = 0; j < sizeof fixed/sizeof*fixed; j++) {
            int ra = S(a, sizeof a, fm[i], fixed[j]); int rb = snprintf(b, sizeof b, fm[i], fixed[j]); tot++;
            if (strcmp(a,b) || ra != rb) { if (bad++ < 15) printf("%s %.17g: mine[%s] libc[%s]\n", fm[i], fixed[j], a, b); }
        }
        for (int k = 0; k < 4000; k++) {
            uint64_t u = rnd(); if ((k & 3) == 0) u = (u & 0x800FFFFFFFFFFFFFull) | ((uint64_t)(1023 + (int)(rnd() % 60) - 30) << 52);
            double v; memcpy(&v, &u, 8);
            int ra = S(a, sizeof a, fm[i], v); int rb = snprintf(b, sizeof b, fm[i], v); tot++;
            if (strcmp(a,b) || ra != rb) { if (bad++ < 15) printf("%s %a: mine[%s] libc[%s]\n", fm[i], v, a, b); }
        }
    }
    // %#g の 999999.5 は glibc が "1.e+06" と書く（C の決まりは 1.00000e+06）ので値で見る
    S(a, sizeof a, "%#g", 999999.5); if (strcmp(a, "1.00000e+06")) { bad++; printf("alt g [%s]\n", a); }
    // 混ぜた書式と * と切り詰め
    struct { const char *f; } mx[] = {{"x=%d y=%5.2f s=%s %%"},{"[%*.*f]"},{"%ld %g %lld %c"}};
    S(a, sizeof a, mx[0].f, 42, 3.14159, "ab"); snprintf(b, sizeof b, mx[0].f, 42, 3.14159, "ab"); if (strcmp(a,b)) { bad++; printf("mix0 [%s][%s]\n",a,b);} 
    S(a, sizeof a, mx[1].f, -10, 3, 2.71828); snprintf(b, sizeof b, mx[1].f, -10, 3, 2.71828); if (strcmp(a,b)) { bad++; printf("mix1 [%s][%s]\n",a,b);} 
    S(a, sizeof a, mx[2].f, 123456789L, 0.001, 1LL<<40, 'Z'); snprintf(b, sizeof b, mx[2].f, 123456789L, 0.001, 1LL<<40, 'Z'); if (strcmp(a,b)) { bad++; printf("mix2 [%s][%s]\n",a,b);} 
    int r1 = S(a, 6, "%f", 3.14159); int r2 = snprintf(b, 6, "%f", 3.14159); if (strcmp(a,b) || r1 != r2) { bad++; printf("trunc [%s]%d [%s]%d\n",a,r1,b,r2);} 
    r1 = S(NULL, 0, "%g", 1.5); if (r1 != 3) { bad++; printf("null n=0 %d\n", r1); }
    // 長さの印（2026-12-19）。ファームと同じく char が符号なしでも %hhd が負になること（test_sgx_fmt.py は -funsigned-char で組む）
    const char *lf[] = {"%hhd|%hd|%zu|%td|%jd|%lld|%llx", "%5hhd|%-6hd|%08zx|%+td|%jd|%lld|%llx", "%hhi|%hi|%zd|%ti|%ji|%lli|%llo"};
    for (unsigned i = 0; i < 3; i++) {
        int x = S(a, sizeof a, lf[i], -1, -2, sizeof(int), (ptrdiff_t)-3, (intmax_t)-4, -5LL, 0x123456789abcULL);
        int y = snprintf(b, sizeof b, lf[i], -1, -2, sizeof(int), (ptrdiff_t)-3, (intmax_t)-4, -5LL, 0x123456789abcULL);
        if (strcmp(a, b) || x != y) { bad++; printf("len [%s][%s]\n", a, b); }
    }
    printf("total %ld bad %ld\n", tot, bad);
    return bad != 0;
}
