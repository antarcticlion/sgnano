#include <stdio.h>
#include <math.h>
#include <float.h>

/* sgcc の倍精度 double（RP2350 DCP）の確かめ */
double g_neg = -1.5;
double g_third = 1.0 / 3.0;
double g_arr[3] = { 0.5, 2.0, 1e300 };
float g_f = 0.1f;
struct Mix { char c; double d; int i; } g_mix = { 'x', 2.25, 7 };

static double mixed(int a, double b, int c, double d, int e, double f) {
    return a + b * c + d / e - f;
}
static double ret_d(int k) { return k > 0 ? 0.25 * k : -1; }
static float to_f(double x) { return (float)x; }

int main(void) {
    int bad = 0;
    if (sizeof(double) != 8) bad |= 1;
    double big = 1e15;
    if (big + 1.0 == big) bad |= 2;                 /* 単精度なら同じになる */
    double s = 0.1 + 0.2;
    if (!(s > 0.3 && s < 0.30000000000000010)) bad |= 4;
    if (g_neg != -1.5 || g_mix.d != 2.25 || g_mix.i != 7) bad |= 8;
    if (fabs(g_third * 3.0 - 1.0) > 1e-15) bad |= 16;
    double m = mixed(1, 2.5, 3, 9.0, 4, 0.75);     /* 1 + 7.5 + 2.25 - 0.75 = 10 */
    if (m != 10.0) bad |= 32;
    if (ret_d(3) != 0.75 || ret_d(0) != -1.0) bad |= 64;
    int i = (int)-2.75; unsigned u = (unsigned)3e9;
    if (i != -2 || u != 3000000000u) bad |= 128;
    double fd = g_f;                                /* float -> double */
    if (fabs(fd - 0.1) > 1e-8 || fd == 0.1) bad |= 256;
    float tiny = 1e-40f;                            /* 非正規化数の float */
    double td = tiny;
    if (!(td > 9.9e-41 && td < 1.01e-40)) bad |= 512;
    if (to_f(0.5) != 0.5f) bad |= 1024;
    double r2 = sqrt(2.0);
    if (fabs(r2 * r2 - 2.0) > 5e-16) bad |= 2048;
    double z = 0.0, nan = z / z;
    if (nan == nan || !(nan != nan)) bad |= 4096;
    if (!(g_arr[2] > 1e299) || DBL_MAX < 1e308) bad |= 8192;
    double acc = 0.0;
    for (int k = 1; k <= 10; k++) acc += 1.0 / k;   /* 調和数 H10 */
    printf("DCP s=%.17g H10=%.15f r2=%.16f m=%g bad=%d\n", s, acc, r2, m, bad);
    printf("DCP_%s\n", bad == 0 ? "PASS" : "FAIL");
    return bad;
}
