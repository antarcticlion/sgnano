// SGX の strtod / strtof（src/sgx/sgx_strtod.c）を glibc と照らす（test_sgx_fmt.py、2026-12-18）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include "sgx/sgx_strtod.h"
static uint64_t st = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { st ^= st << 13; st ^= st >> 7; st ^= st << 17; return st; }
static long bad, tot;
static void chk(const char *s) {
    char *e1, *e2; errno = 0; double a = sgx_strtod(s, &e1); int ea = errno; errno = 0; double b = strtod(s, &e2); int eb = errno;
    float fa, fb; char *f1, *f2; fa = sgx_strtof(s, &f1); fb = strtof(s, &f2);
    tot++;
    int okd = (memcmp(&a,&b,8) == 0) || (isnan(a) && isnan(b));
    int okf = (memcmp(&fa,&fb,4) == 0) || (isnan(fa) && isnan(fb));
    if (!okd || e1 != e2 || !okf || f1 != f2 || (ea == ERANGE) != (eb == ERANGE && (b == 0 || isinf(b)) ? 1 : (ea == ERANGE))) {
        if (bad++ < 20) printf("[%s] mine %a(%ld) libc %a(%ld) f %a/%a erange %d/%d\n", s, a, (long)(e1-s), b, (long)(e2-s), fa, fb, ea==ERANGE, eb==ERANGE);
    }
}
int main(void) {
    const char *fx[] = {"0","-0","3.14","  +2.5e3x","1e300","5e-324","2.4703282292062327e-324","2.4703282292062328e-324","1.7976931348623157e308","1.7976931348623159e308","1e309","1e-400","0x1.8p3","0X.8P-1","0x1p-1074","0x1p-1075","0x1.0000000000001p0","0x1.00000000000008p0","0x1.00000000000018p0","inf","-Infinity","nan","nan(123)","NAN(abc","abc","","-","1e","1e+","0x","0xg",".5",".","5.","2.2250738585072011e-308","2.2250738585072014e-308","9007199254740993","9007199254740992.5","123456789012345678901234567890","0.1","1e23","8.5e-1","00000.000001e6","3.4028235e38","3.4028236e38","1.4e-45","7e-46","0.000000000000000000000000000000000000000000001401298464324817070923729583289916131280261941876515771757068283889791082685860601486638188362121582031250","1.00000000000000011102230246251565404236316680908203125","1.00000000000000011102230246251565404236316680908203124","1.00000000000000011102230246251565404236316680908203126"};
    for (unsigned i = 0; i < sizeof fx/sizeof*fx; i++) chk(fx[i]);
    char buf[128];
    for (int k = 0; k < 30000; k++) {
        uint64_t u = rnd(); double v; memcpy(&v, &u, 8); if (isnan(v)) continue;
        int p = (int)(rnd() % 20) + 1;
        snprintf(buf, sizeof buf, (k & 1) ? "%.*e" : "%.*g", p, v); chk(buf);
        float f; uint32_t w = (uint32_t)rnd(); memcpy(&f, &w, 4); if (isnan(f)) continue;
        snprintf(buf, sizeof buf, "%.*g", (int)(rnd()%10)+1, (double)f); chk(buf);
        snprintf(buf, sizeof buf, "%a", v); chk(buf);
    }
    // 境目: 2 つの double のちょうど真ん中（17〜40 桁）
    for (int k = 0; k < 10000; k++) {
        uint64_t u = rnd() & 0x7FEFFFFFFFFFFFFFull; double v, w; memcpy(&v, &u, 8); w = nextafter(v, INFINITY);
        long double mid = ((long double)v + (long double)w) / 2;
        snprintf(buf, sizeof buf, "%.40Le", mid); chk(buf);
    }
    printf("total %ld bad %ld\n", tot, bad); return bad != 0;
}
