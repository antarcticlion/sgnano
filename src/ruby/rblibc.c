// 取り込んだもの（third_party/）が使う libc の関数の代わり（2026-10-11、SPEC_mruby.md）。フラッシュ。
// CMakeLists.txt で third_party のソースだけに -Dstrtod=rb_strtod などを付けて、ここへ向ける。
// newlib の strtod は malloc と libc の状態（reent・locale、.data に約 2KB）を、fprintf は stdio 一式を引き込み、
// それらはプログラム全体を SRAM に写す既定で SRAM に入った（約 40KB）。ここの実装は malloc も locale も使わない
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <limits.h>
#include <locale.h>
#include <errno.h>

// errno と localeconv（Prism が浮動小数点の読み取りで使う）。newlib のものは libc の状態一式（reent・locale）を引き込む
int *rb_errno_ptr(void) {
    static int e;
    return (&e);
}
// stderr（= _impure_ptr->_stderr）の代わり。rb_prism_fprintf / fputs は FILE を見ないので中身は要らない（libc の状態 1KB を引き込まない）
struct _reent;
struct _reent *rb_impure_ptr;
struct lconv *rb_localeconv(void) {
    static struct lconv l = {.decimal_point = (char *)"."};
    return (&l);
}

// ctype のマクロは newlib の locale を引くので使わない
static bool is_sp(char c) {
    return (((c == ' ') || ((c >= '\t') && (c <= '\r'))));
}
static bool is_hex(char c) {
    return ((((c >= '0') && (c <= '9')) ||
             (((c | 32) >= 'a') && ((c | 32) <= 'f'))));
}

void mrbc_hal_abort(const char *s);

// ---- 数の変換 ----
static const double pow10_tab[] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
};

static double scale10(double v, int e) {
    // 10^22 までは double で割り切れる（正確）。それより大きい桁は 22 ずつ掛ける（最後の桁で丸めの誤差が出ることがある）
    while ((e > 22)) {
        v *= 1e22;
        e -= 22;
        if ((v > 1.7976931348623157e308))
            return v;
    }
    while ((e < -22)) {
        v /= 1e22;
        e += 22;
        if ((v == 0.0))
            return v;
    }
    return (((e >= 0) ? (v * pow10_tab[e]) : (v / pow10_tab[(-e)])));
}

// 10 進の浮動小数点（符号・整数部・小数部・指数、inf / nan）。有効数字は 19 桁まで見て、あとは桁の数だけ数える
double rb_strtod(const char *s, char **end) {
    const char *p = s;
    while (is_sp((*p)))
        p++;
    bool neg = false;
    if ((((*p) == '+') || ((*p) == '-')))
        neg = (((*(p++)) == '-'));
    if (((((p[0] | 32) == 'i') && ((p[1] | 32) == 'n')) &&
         ((p[2] | 32) == 'f'))) {
        p += 3;
        if (((((((p[0] | 32) == 'i') && ((p[1] | 32) == 'n')) &&
               ((p[2] | 32) == 'i')) &&
              ((p[3] | 32) == 't')) &&
             ((p[4] | 32) == 'y')))
            p += 5;
        if (end)
            *end = (char *)p;
        return ((neg ? (-__builtin_inf()) : __builtin_inf()));
    }
    if (((((p[0] | 32) == 'n') && ((p[1] | 32) == 'a')) &&
         ((p[2] | 32) == 'n'))) {
        if (end)
            *end = (char *)(p + 3);
        return __builtin_nan("");
    }
    uint64_t mant = 0;
    int digits = 0, dexp = 0;
    bool any = false;
    for (; (((*p) >= '0') && ((*p) <= '9')); (p++)) {
        any = true;
        if ((digits < 19)) {
            mant = (((mant * 10u) + (uint64_t)((*p) - '0')));
            if (mant)
                digits++;
        } else
            dexp++;
    }
    if (((*p) == '.')) {
        p++;
        for (; (((*p) >= '0') && ((*p) <= '9')); (p++)) {
            any = true;
            if ((digits < 19)) {
                mant = (((mant * 10u) + (uint64_t)((*p) - '0')));
                if (mant)
                    digits++;
                dexp--;
            }
        }
    }
    if ((!any)) {
        if (end)
            *end = (char *)s;
        return 0.0;
    }
    if ((((*p) | 32) == 'e')) {
        const char *q = ((p + 1));
        bool eneg = false;
        if ((((*q) == '+') || ((*q) == '-')))
            eneg = (((*(q++)) == '-'));
        if ((((*q) >= '0') && ((*q) <= '9'))) {
            int e = 0;
            for (; (((*q) >= '0') && ((*q) <= '9')); (q++))
                if ((e < 100000))
                    e = (((e * 10) + ((*q) - '0')));
            dexp += ((eneg ? (-e) : e));
            p = q;
        }
    }
    if (end)
        *end = (char *)p;
    const double v = ((mant ? scale10((double)mant, dexp) : 0.0));
    if (((v > 1.7976931348623157e308) || (mant && (v == 0.0))))
        *rb_errno_ptr() = ERANGE; // あふれ・下にあふれ
    return ((neg ? (-v) : v));
}

float rb_strtof(const char *s, char **end) {
    return (float)rb_strtod(s, end);
}

static unsigned long long to_ull(const char *s, char **end, int base, bool *neg,
                                 bool *ovf, unsigned long long limit) {
    const char *p = s;
    while (is_sp((*p)))
        p++;
    *neg = false;
    *ovf = false;
    if ((((*p) == '+') || ((*p) == '-')))
        *neg = (((*(p++)) == '-'));
    if ((((((base == 0) || (base == 16)) && (p[0] == '0')) &&
          ((p[1] | 32) == 'x')) &&
         is_hex(p[2]))) {
        p += 2;
        base = 16;
    } else if (((((base == 0) && (p[0] == '0')) && ((p[1] | 32) == 'b')) &&
                ((p[2] == '0') || (p[2] == '1')))) {
        p += 2;
        base = 2;
    } else if ((base == 0))
        base = (((p[0] == '0') ? 8 : 10));
    unsigned long long v = 0;
    const char *start = p;
    for (;; (p++)) {
        int d;
        if ((((*p) >= '0') && ((*p) <= '9')))
            d = (((*p) - '0'));
        else if (((((*p) | 32) >= 'a') && (((*p) | 32) <= 'z')))
            d = (((((*p) | 32) - 'a') + 10));
        else
            break;
        if ((d >= base))
            break;
        if ((v > ((limit - (unsigned)d) / (unsigned)base)))
            *ovf = true;
        else
            v = (((v * (unsigned)base) + (unsigned)d));
    }
    if (end)
        *end = (char *)((p == start) ? s : p);
    return v;
}

unsigned long rb_strtoul(const char *s, char **end, int base) {
    bool neg, ovf;
    const unsigned long long v =
        to_ull(s, end, base, (&neg), (&ovf), ULONG_MAX);
    if (ovf)
        return ULONG_MAX;
    return ((neg ? (unsigned long)(-(long long)v) : (unsigned long)v));
}

long rb_strtol(const char *s, char **end, int base) {
    bool neg, ovf;
    const unsigned long long v = to_ull(s, end, base, (&neg), (&ovf),
                                        ((unsigned long long)LONG_MAX + 1u));
    if ((ovf || ((!neg) && (v > (unsigned long long)LONG_MAX))))
        return ((neg ? LONG_MIN : LONG_MAX));
    return ((neg ? (long)(0 - v) : (long)v));
}

long rb_atol(const char *s) {
    return rb_strtol(s, NULL, 10);
}
int rb_atoi(const char *s) {
    return (int)rb_strtol(s, NULL, 10);
}

// ---- 止まる・書く ----
// Prism はメモリが取れないと abort() する。本体では Ruby の実行を「中断」で終わらせる（rbrun.c の longjmp）
void rb_prism_abort(void) {
    mrbc_hal_abort("out of memory (compiler)");
    for (;;) {
    } // ここへは来ない
}

int rb_prism_fprintf(FILE *f, const char *fmt, ...) {
    (void)f;
    va_list ap;
    va_start(ap, fmt);
    const int n = vprintf(fmt, ap); // pico の printf（UART のログ）
    va_end(ap);
    return n;
}

int rb_prism_fputs(const char *s, FILE *f) {
    (void)f;
    return printf("%s", s);
}
