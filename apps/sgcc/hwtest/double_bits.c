#include <stdio.h>
#include <math.h>
static void show(const char *name, double v) {
    unsigned *w = (unsigned *)&v;
    printf("%s %08x%08x\n", name, w[1], w[0]);
}
int main(void) {
    double a = 0.1, b = 0.2;
    show("c01", a);
    show("c02", b);
    show("add", a + b);
    show("sub", 1.0 - a);
    show("mul", a * 3.0);
    show("div", 1.0 / 3.0);
    show("sqrt2", sqrt(2.0));
    show("big", 1e15 + 1.0);
    show("i2d", (double)123456789);
    show("f2d", (double)0.1f);
    printf("lt %d le %d eq %d\n", a + b > 0.3, 0.3 < a + b, a + b == 0.3);
    return 0;
}
