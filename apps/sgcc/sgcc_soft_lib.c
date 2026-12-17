/* sgcc_soft_lib.c — M33 以外向け math.h の実装（sgcc 自身で解析・ソフト浮動小数点へ下ろす）
 * 2026-12-16 (MIT License)
 * 名前はすべて __sgcc_std_*。利用者が同じ名前の関数を定義していないときだけ呼び出しを
 * この名前へ付け替える（sgcc_soft.c）。
 */
static double __sgcc_l_inf(void) {
    double d;
    __sgcc_rt_sethi(&d, 0x7FF00000u);
    __sgcc_rt_setlo(&d, 0u);
    return d;
}
static double __sgcc_l_nan(void) {
    double d;
    __sgcc_rt_sethi(&d, 0x7FF80000u);
    __sgcc_rt_setlo(&d, 0u);
    return d;
}
static double __sgcc_l_absd(double x) {
    __sgcc_rt_sethi(&x, __sgcc_rt_hi(&x) & 0x7FFFFFFFu);
    return x;
}
static long __sgcc_l_isnan(double x) { return x != x; }
static long __sgcc_l_isinf(double x) {
    u32 h = __sgcc_rt_hi(&x);
    return (h & 0x7FFFFFFFu) == 0x7FF00000u && __sgcc_rt_lo(&x) == 0u;
}
static long __sgcc_l_signbit(double x) {
    return (long)(__sgcc_rt_hi(&x) >> 31);
}

double __sgcc_std_fabs(double x) { return __sgcc_l_absd(x); }
float __sgcc_std_fabsf(float x) { return (float)__sgcc_l_absd((double)x); }
double __sgcc_std_sqrt(double x) {
    double r;
    __sgcc_f64_sqrt(&r, &x);
    return r;
}
float __sgcc_std_sqrtf(float x) {
    float r;
    __sgcc_f32_sqrt(&r, &x);
    return r;
}
double __sgcc_std_copysign(double x, double y) {
    u32 h = (__sgcc_rt_hi(&x) & 0x7FFFFFFFu) | (__sgcc_rt_hi(&y) & 0x80000000u);
    __sgcc_rt_sethi(&x, h);
    return x;
}

/* 2 の整数乗を掛ける */
double __sgcc_std_ldexp(double x, int n) {
    u32 h = __sgcc_rt_hi(&x), l = __sgcc_rt_lo(&x);
    long eh = (long)((h >> 20) & 0x7FFu);
    if (eh == 0x7FF || ((h & 0x7FFFFFFFu) == 0u && l == 0u)) return x;
    u32 sign = h & 0x80000000u;
    u32 fh = h & 0xFFFFFu;
    if (eh == 0) {
        x = x * 18014398509481984.0;
        h = __sgcc_rt_hi(&x); l = __sgcc_rt_lo(&x);
        eh = (long)((h >> 20) & 0x7FFu) - 54;
        fh = h & 0xFFFFFu;
    }
    long ne = eh + n;
    if (ne >= 0x7FF) {
        __sgcc_rt_sethi(&x, sign | 0x7FF00000u);
        __sgcc_rt_setlo(&x, 0u);
        return x;
    }
    if (ne > 0) {
        __sgcc_rt_sethi(&x, sign | ((u32)ne << 20) | fh);
        __sgcc_rt_setlo(&x, l);
        return x;
    }
    long sh = 1 - ne;
    u32 mh = fh | 0x100000u, ml = l;
    if (sh >= 54) {
        __sgcc_rt_sethi(&x, sign);
        __sgcc_rt_setlo(&x, 0u);
        return x;
    }
    u32 lost = 0u;
    long i;
    for (i = 1; i < sh; i++) {
        lost |= ml & 1u;
        ml = (ml >> 1) | (mh << 31);
        mh >>= 1;
    }
    u32 guard = ml & 1u;
    ml = (ml >> 1) | (mh << 31);
    mh >>= 1;
    if (guard && (lost || (ml & 1u))) {
        ml++;
        if (ml == 0u) mh++;
    }
    if (mh & 0x100000u) {
        __sgcc_rt_sethi(&x, sign | 0x00100000u);
        __sgcc_rt_setlo(&x, 0u);
    } else {
        __sgcc_rt_sethi(&x, sign | mh);
        __sgcc_rt_setlo(&x, ml);
    }
    return x;
}

/* 切り捨て（0 方向） */
double __sgcc_std_trunc(double x) {
    u32 h = __sgcc_rt_hi(&x), l = __sgcc_rt_lo(&x);
    long e = (long)((h >> 20) & 0x7FFu) - 1023;
    if (e < 0) {
        __sgcc_rt_sethi(&x, h & 0x80000000u);
        __sgcc_rt_setlo(&x, 0u);
        return x;
    }
    if (e >= 52) return x;
    long k = 52 - e;
    if (k <= 32) {
        if (k < 32) l &= ~((1UL << k) - 1u);
        else l = 0u;
    } else {
        long k2 = k - 32;
        if (k2 >= 20) h &= ~0xFFFFFu;
        else h &= ~((1UL << k2) - 1u);
        l = 0u;
    }
    __sgcc_rt_sethi(&x, h);
    __sgcc_rt_setlo(&x, l);
    return x;
}
double __sgcc_std_floor(double x) {
    double t = __sgcc_std_trunc(x);
    if (x < 0.0 && t != x) return t - 1.0;
    return t;
}
double __sgcc_std_ceil(double x) {
    double t = __sgcc_std_trunc(x);
    if (x > 0.0 && t != x) return t + 1.0;
    return t;
}
double __sgcc_std_round(double x) {
    if (x >= 0.0) return __sgcc_std_floor(x + 0.5);
    return __sgcc_std_ceil(x - 0.5);
}
long __sgcc_l_trunc_long(double x) { return (long)__sgcc_std_trunc(x); }

double __sgcc_std_fmod(double x, double y) {
    if (__sgcc_l_isnan(x) || __sgcc_l_isnan(y) || y == 0.0) return __sgcc_l_nan();
    double ax = __sgcc_l_absd(x), ay = __sgcc_l_absd(y);
    if (__sgcc_l_isinf(x)) return __sgcc_l_nan();
    if (ax < ay) return x;
    if (__sgcc_l_isinf(y)) return x;
    double d = ay;
    while (d <= ax * 0.5) d = d * 2.0;
    while (ax >= ay) {
        if (ax >= d) ax = ax - d;
        d = d * 0.5;
    }
    if (__sgcc_l_signbit(x)) ax = -ax;
    return ax;
}
double __sgcc_std_remainder(double x, double y) {
    double r = __sgcc_std_fmod(x, y);
    double ay = __sgcc_l_absd(y);
    double ar = __sgcc_l_absd(r);
    if (ar + ar > ay) {
        if (r < 0.0) r = r + ay; else r = r - ay;
    }
    return r;
}

/* ---- 三角関数 ---- */
static double __sgcc_l_sin_poly(double r) {
    double r2 = r * r;
    return r * (1.0 + r2 * (-1.66666666666666657415e-1 +
        r2 * (8.33333333333333321769e-3 +
        r2 * (-1.98412698412698412528e-4 +
        r2 * (2.75573192239858925170e-6 +
        r2 * (-2.50521083854417202297e-8 +
        r2 * (1.60590438368216133400e-10 +
        r2 * (-7.64716373181981642014e-13))))))));
}
static double __sgcc_l_cos_poly(double r) {
    double r2 = r * r;
    return 1.0 + r2 * (-0.5 + r2 * (4.16666666666666643537e-2 +
        r2 * (-1.38888888888888894189e-3 +
        r2 * (2.48015873015873015657e-5 +
        r2 * (-2.75573192239858925170e-7 +
        r2 * (2.08767569878681008780e-9 +
        r2 * (-1.14707455977297245302e-11)))))));
}
/* x を n*(pi/2) + r（|r|<=pi/4）に分ける。n は 4 を法とする */
static double __sgcc_l_trig_reduce(double x, long *quad) {
    /* pi/2 の 2 分割定数（Cody-Waite） */
    const double p2_1 = 1.57079632673412561417;
    const double p2_2 = 6.07710050650619224932e-11;
    const double p2_3 = 2.02226624879595063154e-21;
    double k = x * 0.63661977236758134308;
    long n = (long)__sgcc_std_round(k);
    double fn = (double)n;
    double r = ((x - fn * p2_1) - fn * p2_2) - fn * p2_3;
    *quad = n & 3;
    return r;
}
double __sgcc_std_sin(double x) {
    if (__sgcc_l_isnan(x) || __sgcc_l_isinf(x)) return __sgcc_l_nan();
    long q;
    double r = __sgcc_l_trig_reduce(x, &q);
    if (q == 0) return __sgcc_l_sin_poly(r);
    if (q == 1) return __sgcc_l_cos_poly(r);
    if (q == 2) return -__sgcc_l_sin_poly(r);
    return -__sgcc_l_cos_poly(r);
}
double __sgcc_std_cos(double x) {
    if (__sgcc_l_isnan(x) || __sgcc_l_isinf(x)) return __sgcc_l_nan();
    long q;
    double r = __sgcc_l_trig_reduce(x, &q);
    if (q == 0) return __sgcc_l_cos_poly(r);
    if (q == 1) return -__sgcc_l_sin_poly(r);
    if (q == 2) return -__sgcc_l_cos_poly(r);
    return __sgcc_l_sin_poly(r);
}
double __sgcc_std_tan(double x) {
    double s = __sgcc_std_sin(x), c = __sgcc_std_cos(x);
    return s / c;
}
double __sgcc_std_atan(double x) {
    if (__sgcc_l_isnan(x)) return x;
    double a = __sgcc_l_absd(x);
    long neg = x < 0.0;
    long inv = 0;
    if (a > 1.0) { a = 1.0 / a; inv = 1; }
    long k = 0;
    while (a > 0.25) {
        a = a / (1.0 + __sgcc_std_sqrt(1.0 + a * a));
        k++;
    }
    double a2 = a * a;
    double t = a * (1.0 + a2 * (-0.33333333333333333333 +
        a2 * (0.2 + a2 * (-0.14285714285714285714 +
        a2 * (0.11111111111111111111 + a2 * (-0.09090909090909090909 +
        a2 * (0.07692307692307692308 + a2 * (-0.06666666666666666667 +
        a2 * (0.05882352941176470588 + a2 * (-0.05263157894736842105))))))))));
    while (k-- > 0) t = t + t;
    if (inv) t = 1.57079632679489661923 - t;
    if (neg) t = -t;
    return t;
}
double __sgcc_std_asin(double x) {
    if (__sgcc_l_isnan(x)) return x;
    if (x > 1.0 || x < -1.0) return __sgcc_l_nan();
    if (x == 1.0) return 1.57079632679489661923;
    if (x == -1.0) return -1.57079632679489661923;
    return __sgcc_std_atan(x / __sgcc_std_sqrt(1.0 - x * x));
}
double __sgcc_std_acos(double x) {
    return 1.57079632679489661923 - __sgcc_std_asin(x);
}
double __sgcc_std_atan2(double y, double x) {
    if (__sgcc_l_isnan(x) || __sgcc_l_isnan(y)) return __sgcc_l_nan();
    if (x > 0.0) return __sgcc_std_atan(y / x);
    if (x < 0.0) {
        double a = __sgcc_std_atan(y / x);
        if (y >= 0.0) return a + 3.14159265358979323846;
        return a - 3.14159265358979323846;
    }
    if (y > 0.0) return 1.57079632679489661923;
    if (y < 0.0) return -1.57079632679489661923;
    return 0.0;
}

/* ---- 指数・対数 ---- */
double __sgcc_std_exp(double x) {
    if (__sgcc_l_isnan(x)) return x;
    if (x > 709.782712893383973096) return __sgcc_l_inf();
    if (x < -745.13321910194110842) return 0.0;
    long k = (long)__sgcc_std_round(x * 1.44269504088896340736);
    double fk = (double)k;
    double r = ((x - fk * 0.693147180559945286226764) - fk * 2.31904681384629955842e-17);
    double p = 1.0 + r * (1.0 + r * (0.5 + r * (0.16666666666666666667 +
        r * (0.041666666666666666667 + r * (0.0083333333333333333333 +
        r * (0.0013888888888888888889 + r * (0.00019841269841269841270 +
        r * (2.4801587301587301587e-5 + r * (2.7557319223985890653e-6 +
        r * (2.7557319223985890653e-7 + r * (2.5052108385441718775e-8)))))))))));
    return __sgcc_std_ldexp(p, k);
}
double __sgcc_std_exp2(double x) { return __sgcc_std_exp(x * 0.69314718055994530942); }
double __sgcc_std_expm1(double x) {
    if (__sgcc_l_absd(x) < 0.25) {
        double p = x, term = x;
        long n;
        for (n = 2; n < 18; n++) {
            term = term * x / (double)n;
            p = p + term;
        }
        return p;
    }
    return __sgcc_std_exp(x) - 1.0;
}
double __sgcc_std_log(double x) {
    if (__sgcc_l_isnan(x)) return x;
    if (x < 0.0) return __sgcc_l_nan();
    if (x == 0.0) return -__sgcc_l_inf();
    if (__sgcc_l_isinf(x)) return x;
    u32 h = __sgcc_rt_hi(&x), l = __sgcc_rt_lo(&x);
    long k = (long)((h >> 20) & 0x7FFu) - 1023;
    if (k == -1023) {
        x = x * 18014398509481984.0;
        h = __sgcc_rt_hi(&x); l = __sgcc_rt_lo(&x);
        k = (long)((h >> 20) & 0x7FFu) - 1023 - 54;
    }
    double m;
    __sgcc_rt_sethi(&m, 0x3FF00000u | (h & 0xFFFFFu));
    __sgcc_rt_setlo(&m, l);
    if (m > 1.41421356237309504880) { m = m * 0.5; k++; }
    double f = (m - 1.0) / (m + 1.0);
    double f2 = f * f;
    double s = f * (1.0 + f2 * (0.33333333333333333333 + f2 * (0.2 +
        f2 * (0.14285714285714285714 + f2 * (0.11111111111111111111 +
        f2 * (0.09090909090909090909 + f2 * (0.07692307692307692308 +
        f2 * (0.06666666666666666667))))))));
    return 2.0 * s + (double)k * 0.69314718055994530942;
}
double __sgcc_std_log2(double x) { return __sgcc_std_log(x) * 1.44269504088896340736; }
double __sgcc_std_log10(double x) { return __sgcc_std_log(x) * 0.43429448190325182765; }
double __sgcc_std_log1p(double x) {
    if (__sgcc_l_absd(x) < 0.25) {
        double term = x, s = x;
        long n;
        for (n = 2; n < 24; n++) {
            term = -term * x;
            s = s + term / (double)n;
        }
        return s;
    }
    return __sgcc_std_log(1.0 + x);
}
double __sgcc_std_pow(double x, double y) {
    if (__sgcc_l_isnan(x) || __sgcc_l_isnan(y)) return __sgcc_l_nan();
    if (y == 0.0) return 1.0;
    if (x == 1.0) return 1.0;
    /* 小さな整数乗は繰り返し二乗で正確に */
    double ty = __sgcc_std_trunc(y);
    if (ty == y && ty >= -1024.0 && ty <= 1024.0) {
        long n = (long)ty;
        long neg = n < 0;
        if (neg) n = -n;
        double r = 1.0, base = x;
        while (n > 0) {
            if (n & 1) r = r * base;
            base = base * base;
            n >>= 1;
        }
        return neg ? 1.0 / r : r;
    }
    if (x == 0.0) {
        if (y > 0.0) return 0.0;
        return __sgcc_l_inf();
    }
    if (x < 0.0) return __sgcc_l_nan();
    if (__sgcc_l_isinf(y)) {
        if (x > 1.0) return y > 0.0 ? __sgcc_l_inf() : 0.0;
        return y > 0.0 ? 0.0 : __sgcc_l_inf();
    }
    return __sgcc_std_exp(y * __sgcc_std_log(x));
}
double __sgcc_std_hypot(double x, double y) {
    double ax = __sgcc_l_absd(x), ay = __sgcc_l_absd(y);
    if (ax < ay) { double t = ax; ax = ay; ay = t; }
    if (ax == 0.0) return 0.0;
    double r = ay / ax;
    return ax * __sgcc_std_sqrt(1.0 + r * r);
}
double __sgcc_std_cbrt(double x) {
    if (x == 0.0 || __sgcc_l_isnan(x) || __sgcc_l_isinf(x)) return x;
    long neg = x < 0.0;
    double a = __sgcc_l_absd(x);
    double y = __sgcc_std_exp(__sgcc_std_log(a) / 3.0);
    long i;
    for (i = 0; i < 3; i++) y = (2.0 * y + a / (y * y)) / 3.0;
    return neg ? -y : y;
}
double __sgcc_std_sinh(double x) {
    double e = __sgcc_std_exp(x);
    return (e - 1.0 / e) * 0.5;
}
double __sgcc_std_cosh(double x) {
    double e = __sgcc_std_exp(x);
    return (e + 1.0 / e) * 0.5;
}
double __sgcc_std_tanh(double x) {
    if (x > 20.0) return 1.0;
    if (x < -20.0) return -1.0;
    double e = __sgcc_std_exp(2.0 * x);
    return (e - 1.0) / (e + 1.0);
}
double __sgcc_std_asinh(double x) {
    long neg = x < 0.0;
    double a = __sgcc_l_absd(x);
    double r = __sgcc_std_log(a + __sgcc_std_sqrt(a * a + 1.0));
    return neg ? -r : r;
}
double __sgcc_std_acosh(double x) {
    if (x < 1.0) return __sgcc_l_nan();
    return __sgcc_std_log(x + __sgcc_std_sqrt(x * x - 1.0));
}
double __sgcc_std_atanh(double x) {
    if (x >= 1.0 || x <= -1.0) {
        if (x == 1.0) return __sgcc_l_inf();
        if (x == -1.0) return -__sgcc_l_inf();
        return __sgcc_l_nan();
    }
    return 0.5 * __sgcc_std_log((1.0 + x) / (1.0 - x));
}
double __sgcc_std_fma(double x, double y, double z) { return x * y + z; }
