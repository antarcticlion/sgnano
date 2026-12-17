#include <stdio.h>
#include <stdarg.h>

static double vsumd(int n, ...) {
    va_list ap;
    va_start(ap, n);
    double s = 0.0;
    for (int i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}
static int vsumi(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int);
    va_end(ap);
    return s;
}
static double vmix(int tag, ...) {
    va_list ap;
    va_start(ap, tag);
    int a = va_arg(ap, int);
    double d = va_arg(ap, double);
    int b = va_arg(ap, int);
    double e = va_arg(ap, double);
    va_end(ap);
    return (double)a + d * 10.0 + (double)b * 100.0 + e * 1000.0;
}
static double vmany(int a, int b, int c, int d, int e, ...) {
    va_list ap;
    va_start(ap, e);
    double x = va_arg(ap, double);
    int y = va_arg(ap, int);
    va_end(ap);
    return (double)(a + b + c + d + e) + x * 10.0 + (double)y;
}
int main(void) {
    int bad = 0;
    double d = vsumd(3, 1.5, 2.25, 4.0);
    if (d < 7.74999 || d > 7.75001) bad |= 1;
    int s = vsumi(4, 10, 20, 30, 40);
    if (s != 100) bad |= 2;
    double m = vmix(7, 1, 2.5, 3, 0.25);
    if (m < 575.9999 || m > 576.0001) bad |= 4;
    double w = vmany(1, 2, 3, 4, 5, 1.5, 7);
    if (w < 36.9999 || w > 37.0001) bad |= 8;
    double f = vsumd(5, 1.0, 2.0, 3.0, 4.0, 5.0);
    if (f != 15.0) bad |= 16;
    char c = 'A';
    int ic = vsumi(2, c, (int)c);
    if (ic != 130) bad |= 32;
    printf("VAR d=%g s=%d m=%g w=%g bad=%d\n", d, s, m, w, bad);
    printf("VAR_%s\n", bad == 0 ? "PASS" : "FAIL");
    return bad;
}
