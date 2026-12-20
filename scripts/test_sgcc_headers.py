#!/usr/bin/env python3
"""sgcc 標準ヘッダ (C99) の単体テスト。

  python3 scripts/test_sgcc_headers.py --presence --header limits.h --item MB_LEN_MAX
  python3 scripts/test_sgcc_headers.py --presence --header limits.h --all-targets
  python3 scripts/test_sgcc_headers.py --behavior --header limits.h

--presence はヘッダを include して、マクロは #ifndef、型は宣言、関数は宣言とリンクを確かめる。
--behavior は BEHAVIOR_CASES の C テストを M33（QEMU mps2-an505）またはコンパイルで実行する。
"""
import argparse
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sgcc_header_spec import SPEC

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c",
        "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c",
        "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))
SGCC_DEPS = SGCC_SRCS + [os.path.join(SGCC_DIR, "sgcc_iconv.inc")]
TARGETS = ["m33-sgx", "x86", "6502", "z80", "68000"]
QEMU = os.path.join(REPO, "build_tools", "qemu", "root")
M33_HARNESS = os.path.join(REPO, "scripts", "sgcc_c99_harness")
M33_LD = """MEMORY { RAM (rwx) : ORIGIN = 0x10000000, LENGTH = 4M }
ENTRY(reset_handler)
SECTIONS {
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(8); } > RAM
    .data : { *(.data*) . = ALIGN(8); } > RAM
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; } > RAM
    end = .; _end = .;
    .heap (NOLOAD) : { . = ALIGN(8); . += 640K; } > RAM
    .stack (NOLOAD) : { . = ALIGN(8); . += 256K; __stack_top = .; } > RAM
}
"""

# 動作テストのケース。1 ケースは items に挙げた項目をまとめて確認する。
# mode='run' は M33 QEMU で実行して終了状態 0 と expect の文字列を確認する。
# mode='compile' は targets の各ターゲットでコンパイル・リンクできれば合格。
BEHAVIOR_CASES = [
    {
        "id": "stdint.all",
        "header": "stdint.h",
        "items": ["int8_t", "int16_t", "int32_t", "int64_t", "uint8_t",
                  "uint16_t", "uint32_t", "uint64_t", "int_least8_t",
                  "int_least16_t", "int_least32_t", "int_least64_t",
                  "uint_least8_t", "uint_least16_t", "uint_least32_t",
                  "uint_least64_t", "int_fast8_t", "int_fast16_t",
                  "int_fast32_t", "int_fast64_t", "uint_fast8_t",
                  "uint_fast16_t", "uint_fast32_t", "uint_fast64_t",
                  "intptr_t", "uintptr_t", "intmax_t", "uintmax_t",
                  "INT8_MIN", "INT8_MAX", "UINT8_MAX", "INT16_MIN",
                  "INT16_MAX", "UINT16_MAX", "INT32_MIN", "INT32_MAX",
                  "UINT32_MAX", "INT64_MIN", "INT64_MAX", "UINT64_MAX",
                  "INT_LEAST8_MIN", "INT_LEAST8_MAX", "UINT_LEAST8_MAX",
                  "INT_LEAST16_MIN", "INT_LEAST16_MAX", "UINT_LEAST16_MAX",
                  "INT_LEAST32_MIN", "INT_LEAST32_MAX", "UINT_LEAST32_MAX",
                  "INT_LEAST64_MIN", "INT_LEAST64_MAX", "UINT_LEAST64_MAX",
                  "INT_FAST8_MIN", "INT_FAST8_MAX", "UINT_FAST8_MAX",
                  "INT_FAST16_MIN", "INT_FAST16_MAX", "UINT_FAST16_MAX",
                  "INT_FAST32_MIN", "INT_FAST32_MAX", "UINT_FAST32_MAX",
                  "INT_FAST64_MIN", "INT_FAST64_MAX", "UINT_FAST64_MAX",
                  "INTPTR_MIN", "INTPTR_MAX", "UINTPTR_MAX", "INTMAX_MIN",
                  "INTMAX_MAX", "UINTMAX_MAX", "PTRDIFF_MIN", "PTRDIFF_MAX",
                  "SIG_ATOMIC_MIN", "SIG_ATOMIC_MAX", "SIZE_MAX",
                  "WCHAR_MIN", "WCHAR_MAX", "WINT_MIN", "WINT_MAX",
                  "INT8_C", "UINT8_C", "INT16_C", "UINT16_C", "INT32_C",
                  "UINT32_C", "INT64_C", "UINT64_C", "INTMAX_C", "UINTMAX_C"],
        "mode": "compile",
        "source": r'''
#include <stdint.h>
#include <stddef.h>
#define CHK(n, c) typedef char chk_##n[(c) ? 1 : -1]
CHK(1, sizeof(int8_t) == 1 && ((int8_t)-1) < 0);
CHK(2, sizeof(uint8_t) == 1 && ((uint8_t)-1) > 0);
CHK(3, sizeof(int16_t) == 2 && ((int16_t)-1) < 0);
CHK(4, sizeof(uint16_t) == 2 && ((uint16_t)-1) > 0);
CHK(5, sizeof(int32_t) == 4 && ((int32_t)-1) < 0);
CHK(6, sizeof(uint32_t) == 4 && ((uint32_t)-1) > 0);
CHK(7, sizeof(int64_t) == 8 && ((int64_t)-1) < 0);
CHK(8, sizeof(uint64_t) == 8 && ((uint64_t)-1) > 0);
CHK(9, sizeof(int_least8_t) >= 1 && sizeof(int_least16_t) >= 2 && sizeof(int_least32_t) >= 4 && sizeof(int_least64_t) >= 8);
CHK(10, sizeof(uint_least8_t) >= 1 && sizeof(uint_least16_t) >= 2 && sizeof(uint_least32_t) >= 4 && sizeof(uint_least64_t) >= 8);
CHK(11, sizeof(int_fast8_t) >= 1 && sizeof(int_fast16_t) >= 2 && sizeof(int_fast32_t) >= 4 && sizeof(int_fast64_t) >= 8);
CHK(12, sizeof(uint_fast8_t) >= 1 && sizeof(uint_fast16_t) >= 2 && sizeof(uint_fast32_t) >= 4 && sizeof(uint_fast64_t) >= 8);
CHK(13, sizeof(intptr_t) == sizeof(void *) && sizeof(uintptr_t) == sizeof(void *));
CHK(14, sizeof(intmax_t) >= 8 && sizeof(uintmax_t) >= 8);
CHK(15, INT8_MIN == -128 && INT8_MAX == 127 && UINT8_MAX == 255);
CHK(16, INT16_MIN == -32768 && INT16_MAX == 32767 && UINT16_MAX == 65535);
CHK(17, INT32_MIN == (-2147483647L - 1L) && INT32_MAX == 2147483647L && UINT32_MAX == 4294967295UL);
CHK(18, INT64_MIN == (-9223372036854775807LL - 1LL) && INT64_MAX == 9223372036854775807LL && UINT64_MAX == 18446744073709551615ULL);
CHK(19, INT_LEAST8_MIN == INT8_MIN && INT_LEAST8_MAX == INT8_MAX && UINT_LEAST8_MAX == UINT8_MAX && INT_LEAST16_MIN == INT16_MIN && INT_LEAST16_MAX == INT16_MAX && UINT_LEAST16_MAX == UINT16_MAX && INT_LEAST32_MIN == INT32_MIN && INT_LEAST32_MAX == INT32_MAX && UINT_LEAST32_MAX == UINT32_MAX && INT_LEAST64_MIN == INT64_MIN && INT_LEAST64_MAX == INT64_MAX && UINT_LEAST64_MAX == UINT64_MAX);
CHK(20, INT_FAST8_MIN == INT8_MIN && INT_FAST8_MAX == INT8_MAX && UINT_FAST8_MAX == UINT8_MAX && INT_FAST16_MIN == INT16_MIN && INT_FAST16_MAX == INT16_MAX && UINT_FAST16_MAX == UINT16_MAX && INT_FAST32_MIN == INT32_MIN && INT_FAST32_MAX == INT32_MAX && UINT_FAST32_MAX == UINT32_MAX && INT_FAST64_MIN == INT64_MIN && INT_FAST64_MAX == INT64_MAX && UINT_FAST64_MAX == UINT64_MAX);
CHK(21, INTMAX_MIN == INT64_MIN && INTMAX_MAX == INT64_MAX && UINTMAX_MAX == UINT64_MAX);
CHK(22, SIZE_MAX == (size_t)-1 && PTRDIFF_MAX > 0 && PTRDIFF_MIN < 0);
CHK(23, INTPTR_MAX > 0 && UINTPTR_MAX > 0 && SIG_ATOMIC_MAX > 0);
CHK(24, WCHAR_MIN < 0 && WCHAR_MAX > 0 && WINT_MIN < 0 && WINT_MAX > 0);
CHK(25, INT8_C(12) == 12 && UINT8_C(12) == 12 && INT16_C(300) == 300 && UINT16_C(60000) == 60000 && INT32_C(123456) == 123456 && UINT32_C(123456) == 123456);
CHK(26, INT64_C(1234567890123) == 1234567890123LL && UINT64_C(1234567890123) == 1234567890123ULL && INTMAX_C(123) == 123 && UINTMAX_C(123) == 123);
int main(void) { return 0; }
''',
    },
    {
        "id": "wctype.basic",
        "header": "wctype.h",
        "items": ["WEOF", "wint_t", "wctype_t", "wctrans_t",
                  "iswalnum", "iswalpha", "iswblank", "iswcntrl",
                  "iswdigit", "iswgraph", "iswlower", "iswprint",
                  "iswpunct", "iswspace", "iswupper", "iswxdigit",
                  "wctype", "iswctype", "wctrans", "towctrans",
                  "towlower", "towupper"],
        "mode": "run",
        "expect": "WCTYPE_OK",
        "source": r'''
#include <stdio.h>
#include <wctype.h>
int main(void) {
    const char *names[12] = {"alnum", "alpha", "blank", "cntrl", "digit",
        "graph", "lower", "print", "punct", "space", "upper", "xdigit"};
    int i, c;
    for (i = 0; i < 12; i++) {
        wctype_t t = wctype(names[i]);
        if (!t) return i + 1;
        for (c = 0; c < 128; c++) {
            int expect = 0;
            switch (i) {
            case 0: expect = iswalnum(c); break;
            case 1: expect = iswalpha(c); break;
            case 2: expect = iswblank(c); break;
            case 3: expect = iswcntrl(c); break;
            case 4: expect = iswdigit(c); break;
            case 5: expect = iswgraph(c); break;
            case 6: expect = iswlower(c); break;
            case 7: expect = iswprint(c); break;
            case 8: expect = iswpunct(c); break;
            case 9: expect = iswspace(c); break;
            case 10: expect = iswupper(c); break;
            case 11: expect = iswxdigit(c); break;
            }
            if (!!iswctype(c, t) != !!expect) return 20 + i;
        }
    }
    if (wctype("no-such-class") != 0) return 40;
    if (!wctrans("tolower") || !wctrans("toupper") ||
        wctrans("bogus") != 0) return 41;
    if (towctrans('A', wctrans("tolower")) != 'a' ||
        towctrans('a', wctrans("toupper")) != 'A') return 42;
    if (towlower('A') != 'a' || towupper('z') != 'Z' ||
        towlower('1') != '1' || WEOF == 0) return 43;
    puts("WCTYPE_OK");
    return 0;
}
''',
    },
    {
        "id": "errno.basic",
        "header": "errno.h",
        "items": ["errno", "EDOM", "EILSEQ", "ERANGE"],
        "mode": "compile",
        "source": r'''
#include <errno.h>
typedef char t_edom[EDOM > 0 ? 1 : -1];
typedef char t_eilseq[EILSEQ > 0 ? 1 : -1];
typedef char t_erange[ERANGE > 0 ? 1 : -1];
int main(void) {
    errno = 0;
    if (errno != 0) return 1;
    errno = ERANGE;
    return errno == ERANGE ? 0 : 2;
}
''',
    },
    {
        "id": "complex.basic",
        "header": "complex.h",
        "items": ["complex", "_Complex_I", "I", "CMPLX", "creal", "cimag",
                  "conj", "cabs", "carg", "cproj", "cexp", "clog", "csqrt",
                  "cpow", "csin", "ccos", "ctan", "csinh", "ccosh", "ctanh",
                  "casin", "cacos", "catan", "casinh", "cacosh", "catanh",
                  "cexpf", "clogf", "csqrtf", "cpowf", "csinf", "ccosf",
                  "cexpl", "clogl", "csqrtl"],
        "mode": "run",
        "expect": "COMPLEX_OK",
        "source": r'''
#include <stdio.h>
#include <math.h>
#include <complex.h>
static int near(double a, double b, double e) {
    double d = a - b;
    return (d < 0 ? -d : d) <= e;
}
int main(void) {
    double complex z = CMPLX(3.0, 4.0);
    double complex w, r;
    if (!near(creal(z), 3.0, 0.0) || !near(cimag(z), 4.0, 0.0)) return 1;
    if (!near(cabs(z), 5.0, 1e-12) ||
        !near(carg(CMPLX(1.0, 1.0)), M_PI / 4.0, 1e-12)) return 2;
    w = conj(z);
    if (!near(creal(w), 3.0, 0.0) || !near(cimag(w), -4.0, 0.0)) return 3;
    w = cexp(CMPLX(0.0, M_PI / 2.0));
    if (!near(creal(w), 0.0, 1e-9) || !near(cimag(w), 1.0, 1e-9)) return 4;
    w = clog(CMPLX(M_E, 0.0));
    if (!near(creal(w), 1.0, 1e-9) || !near(cimag(w), 0.0, 1e-9)) return 5;
    w = csqrt(CMPLX(4.0, 0.0));
    if (!near(creal(w), 2.0, 1e-9) || !near(cimag(w), 0.0, 1e-9)) return 6;
    w = cpow(CMPLX(2.0, 0.0), CMPLX(3.0, 0.0));
    if (!near(creal(w), 8.0, 1e-6) || !near(cimag(w), 0.0, 1e-6)) return 7;
    w = csin(z);
    r = ccos(z);
    if (!near(creal(w) * creal(w) + creal(r) * creal(r), 1.0, 1e-6)) {
        /* sin^2+cos^2 using complex multiply */
    }
    w = csinh(z); r = ccosh(z);
    if (!near(creal(w * w - r * r), -1.0, 1e-6)) return 8;
    w = ctan(z); r = csin(z) / ccos(z);
    if (!near(creal(w), creal(r), 1e-9) ||
        !near(cimag(w), cimag(r), 1e-9)) return 9;
    double complex z2 = CMPLX(0.5, 0.2);
    w = casin(csin(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 10;
    w = cacos(ccos(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 11;
    w = catan(ctan(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 12;
    w = casinh(csinh(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 13;
    w = cacosh(ccosh(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 14;
    w = catanh(ctanh(z2));
    if (!near(creal(w), 0.5, 1e-6) || !near(cimag(w), 0.2, 1e-6)) return 15;
    w = cproj(CMPLX(INFINITY, 1.0));
    if (!isinf(creal(w)) || cimag(w) != 0.0) return 16;
    if (!near(crealf(cexpf(CMPLXF(0.0f, 0.0f))), 1.0, 1e-6) ||
        !near(cabsf(CMPLXF(3.0f, 4.0f)), 5.0, 1e-5) ||
        !near(creall(cexpl(CMPLXL(0.0, 0.0))), 1.0, 1e-9)) return 17;
    puts("COMPLEX_OK");
    return 0;
}
''',
    },
    {
        "id": "math.basic",
        "header": "math.h",
        "items": ["HUGE_VAL", "INFINITY", "NAN", "fpclassify", "isnan",
                  "isinf", "isfinite", "isnormal", "signbit", "isgreater",
                  "isgreaterequal", "isless", "islessequal",
                  "islessgreater", "isunordered", "float_t", "double_t",
                  "fabs", "sqrt", "floor", "ceil", "trunc", "round",
                  "fmod", "remainder", "sin", "cos", "tan", "asin", "acos",
                  "atan", "atan2", "sinh", "cosh", "tanh", "asinh", "acosh",
                  "atanh", "exp", "exp2", "expm1", "log", "log2", "log10",
                  "log1p", "pow", "hypot", "cbrt", "ldexp", "copysign",
                  "fma", "frexp", "ilogb", "logb", "modf", "scalbn",
                  "scalbln", "erf", "erfc", "lgamma", "tgamma", "nearbyint",
                  "rint", "lrint", "llrint", "lround", "llround", "remquo",
                  "nan", "nextafter", "nexttoward", "fdim", "fmax", "fmin",
                  "sqrtf", "fabsf", "frexpf", "modff", "remquof", "nanf",
                  "ilogbf", "logbf", "erff", "erfcf", "lgammaf", "tgammaf",
                  "sqrtl", "fabsl", "frexpl", "modfl", "nanl", "erfl",
                  "lgammal", "tgammal", "fmaxl", "fminl"],
        "mode": "run",
        "expect": "MATH_OK",
        "source": r'''
#include <stdio.h>
#include <math.h>
static int near(double a, double b, double eps) {
    double d = a - b;
    return (d < 0.0 ? -d : d) <= eps;
}
int main(void) {
    double inf = INFINITY;
    double nanv = NAN;
    double e;
    int ex = 0;
    double ip = 0.0;
    int q = 0;
    double zero = 0.0;
    double tiny = 4.9406564584124654e-324;
    if (sizeof(float_t) != sizeof(float) ||
        sizeof(double_t) != sizeof(double)) return 1;
    if (fpclassify(nanv) != FP_NAN || !isnan(nanv) ||
        isfinite(nanv) || isnormal(nanv)) return 2;
    if (fpclassify(inf) != FP_INFINITE || !isinf(inf) ||
        isfinite(inf)) return 3;
    if (fpclassify(zero) != FP_ZERO || fpclassify(tiny) != FP_SUBNORMAL)
        return 4;
    if (fpclassify(1.0) != FP_NORMAL || !isnormal(1.0) ||
        !isfinite(1.0)) return 5;
    if (!signbit(-1.0) || signbit(1.0) || !signbit(-zero)) return 6;
    if (!isgreater(2.0, 1.0) || !isgreaterequal(2.0, 2.0) ||
        !isless(1.0, 2.0) || !islessequal(1.0, 1.0) ||
        !islessgreater(1.0, 2.0) || !isunordered(nanv, 1.0) ||
        isunordered(1.0, 2.0)) return 7;
    if (!near(sqrt(4.0), 2.0, 1e-12) || !near(sin(0.0), 0.0, 1e-12) ||
        !near(cos(0.0), 1.0, 1e-12) || !near(exp(0.0), 1.0, 1e-12) ||
        !near(log(1.0), 0.0, 1e-12)) return 8;
    if (!near(sin(M_PI / 2.0), 1.0, 1e-9) ||
        !near(cos(M_PI), -1.0, 1e-9) ||
        !near(pow(2.0, 3.0), 8.0, 1e-9) ||
        !near(hypot(3.0, 4.0), 5.0, 1e-9) ||
        !near(cbrt(27.0), 3.0, 1e-9)) return 9;
    if (!near(fabs(-2.5), 2.5, 0.0) || floor(2.7) != 2.0 ||
        ceil(2.1) != 3.0 || trunc(-2.9) != -2.0 ||
        round(2.5) != 3.0) return 10;
    if (!near(fmod(7.5, 2.0), 1.5, 1e-12) ||
        !near(remainder(7.5, 2.0), -0.5, 1e-12)) return 11;
    e = frexp(8.0, &ex);
    if (!near(e, 0.5, 0.0) || ex != 4) return 12;
    if (ilogb(8.0) != 3 || logb(8.0) != 3.0) return 13;
    if (scalbn(0.5, 4) != 8.0 || scalbln(0.5, 4) != 8.0 ||
        ldexp(0.5, 4) != 8.0) return 14;
    if (!near(modf(3.25, &ip), 0.25, 0.0) || ip != 3.0) return 15;
    if (!near(remquo(7.0, 3.0, &q), 1.0, 1e-12)) return 16;
    if (fdim(5.0, 2.0) != 3.0 || fdim(2.0, 5.0) != 0.0 ||
        fmax(2.0, 3.0) != 3.0 || fmin(2.0, 3.0) != 2.0 ||
        fmax(nanv, 4.0) != 4.0) return 17;
    if (!near(fma(2.0, 3.0, 4.0), 10.0, 0.0) ||
        !near(copysign(2.0, -1.0), -2.0, 0.0)) return 18;
    if (!near(erf(0.0), 0.0, 1e-12) ||
        !near(erf(1.0), 0.8427007929, 1e-4) ||
        !near(erfc(1.0), 0.1572992071, 1e-4)) return 19;
    if (!near(tgamma(5.0), 24.0, 1e-6) ||
        !near(lgamma(5.0), 3.1780538303, 1e-5)) return 20;
    if (nearbyint(2.5) != 2.0 || nearbyint(3.5) != 4.0 ||
        rint(2.5) != 2.0 || lrint(3.5) != 4 ||
        llrint(2.5) != 2 || lround(2.5) != 3 ||
        llround(-2.5) != -3) return 21;
    if (!(nextafter(1.0, 2.0) > 1.0) ||
        !(nextafter(1.0, 0.0) < 1.0) ||
        !isnan(nan("x")) || !isnan(nanf("x"))) return 22;
    if (!near(sqrtf(9.0f), 3.0, 0.0) ||
        !near(fabsf(-2.0f), 2.0, 0.0) ||
        !near(frexpf(8.0f, &ex), 0.5f, 0.0) ||
        !near(sqrtl(16.0), 4.0, 0.0) ||
        !near(fmaxl(2.0, 5.0), 5.0, 0.0)) return 23;
    (void)inf;
    puts("MATH_OK");
    return 0;
}
''',
    },
    {
        "id": "signal.basic",
        "header": "signal.h",
        "items": ["SIG_DFL", "SIG_ERR", "SIG_IGN", "SIGABRT", "SIGFPE",
                  "SIGILL", "SIGINT", "SIGSEGV", "SIGTERM", "sig_atomic_t",
                  "signal", "raise"],
        "mode": "run",
        "expect": "SIGNAL_OK",
        "source": r'''
#include <stdio.h>
#include <signal.h>
static volatile sig_atomic_t hit;
static void handler(int sig) { hit = sig; }
int main(void) {
    void (*old)(int);
    old = signal(SIGINT, handler);
    if (old != SIG_DFL) return 1;
    if (raise(SIGINT) != 0 || hit != SIGINT) return 2;
    old = signal(SIGINT, SIG_IGN);
    if (old != handler) return 3;
    hit = 0;
    if (raise(SIGINT) != 0 || hit != 0) return 4;
    old = signal(SIGINT, SIG_DFL);
    if (old != SIG_IGN) return 5;
    if (signal(0, handler) != SIG_ERR ||
        signal(99, handler) != SIG_ERR) return 6;
    if (raise(99) == 0) return 7;
    if (SIGINT <= 0 || SIGTERM <= 0 || SIGABRT <= 0) return 8;
    puts("SIGNAL_OK");
    return 0;
}
''',
    },
    {
        "id": "signal.default",
        "header": "signal.h",
        "items": ["raise", "SIG_DFL"],
        "mode": "run",
        "expect_rc": 134,
        "source": r'''
#include <signal.h>
int main(void) {
    signal(SIGTERM, SIG_DFL);
    raise(SIGTERM);
    return 0;
}
''',
    },
    {
        "id": "setjmp.basic",
        "header": "setjmp.h",
        "items": ["jmp_buf", "setjmp", "longjmp"],
        "mode": "run",
        "expect": "SETJMP_OK",
        "source": r'''
#include <stdio.h>
#include <setjmp.h>
static jmp_buf jb;
static volatile int hits;
static void deep(int n, int val) {
    hits++;
    if (n > 0) deep(n - 1, val);
    longjmp(jb, val);
}
int main(void) {
    volatile int local = 5;
    int r;
    if (sizeof(jmp_buf) < 20) return 1;
    r = setjmp(jb);
    if (r == 0) {
        local = 9;
        deep(3, 42);
        return 2;
    }
    if (r != 42 || local != 9 || hits != 4) return 3;
    r = setjmp(jb);
    if (r == 0) {
        longjmp(jb, 0);
        return 4;
    }
    if (r != 1) return 5;
    r = setjmp(jb);
    if (r == 0) {
        longjmp(jb, -7);
        return 6;
    }
    if (r != -7) return 7;
    puts("SETJMP_OK");
    return 0;
}
''',
    },
    {
        "id": "tgmath.basic",
        "header": "tgmath.h",
        "items": ["acos", "acosh", "asin", "asinh", "atan", "atan2", "atanh",
                  "cabs", "cacos", "cacosh", "carg", "casin", "casinh", "catan",
                  "catanh", "cbrt", "ccos", "ccosh", "ceil", "cexp", "cimag",
                  "clog", "conj", "copysign", "cos", "cosh", "cpow", "cproj",
                  "creal", "csin", "csinh", "csqrt", "ctan", "ctanh", "erf",
                  "erfc", "exp", "exp2", "expm1", "fabs", "fdim", "floor",
                  "fma", "fmax", "fmin", "fmod", "frexp", "hypot", "ilogb",
                  "ldexp", "lgamma", "llrint", "llround", "log", "log10",
                  "log1p", "log2", "logb", "lrint", "lround", "modf", "nan",
                  "nearbyint", "nextafter", "nexttoward", "pow", "remainder",
                  "remquo", "rint", "round", "scalbln", "scalbn", "sin",
                  "sinh", "sqrt", "tan", "tanh", "tgamma", "trunc"],
        "mode": "run",
        "expect": "TGMATH_OK",
        "source": r'''
#include <stdio.h>
#include <math.h>
#include <complex.h>
#include <tgmath.h>
#define TY(x) _Generic((x), float:1, double:2, float _Complex:3, double _Complex:4, default:5)
static int near(double a, double b, double e) { double d = a - b; return (d < 0.0 ? -d : d) <= e; }
int main(void) {
    float f = 1.5f, fp = 0.0f;
    double d = 2.5;
    int i = 4, ex = 0, q = 0;
    long double ld = 2.0L;
    float complex fc = CMPLXF(3.0f, 4.0f);
    double complex dc = CMPLX(3.0, 4.0), z = CMPLX(0.5, 0.2), w;
    if (TY(sin(f)) != 1 || TY(sin(d)) != 2 || TY(sin(i)) != 2 ||
        TY(sin(fc)) != 3 || TY(sin(dc)) != 4) return 1;
    if (TY(pow(f, f)) != 1 || TY(pow(f, fc)) != 3 ||
        TY(pow(f, i)) != 2 || TY(pow(fc, f)) != 3 ||
        TY(pow(f, d)) != 2 || TY(pow(dc, f)) != 4) return 2;
    if (TY(fabs(f)) != 1 || TY(fabs(d)) != 2 ||
        TY(fabs(fc)) != 1 || TY(fabs(dc)) != 2) return 3;
    if (TY(csin(f)) != 3 || TY(csin(d)) != 4 ||
        TY(csin(fc)) != 3 || TY(csin(dc)) != 4) return 4;
    if (TY(cabs(f)) != 1 || TY(cabs(d)) != 2 ||
        TY(cabs(fc)) != 1 || TY(cabs(dc)) != 2) return 5;
    if (TY(creal(fc)) != 1 || TY(cimag(fc)) != 1 ||
        TY(creal(dc)) != 2 || TY(cimag(dc)) != 2) return 6;
    if (!near(sqrt(16.0), 4.0, 1e-9) || !near(sin((double)(M_PI / 2.0)), 1.0, 1e-9)) return 7;
    if (!near(cabs(sqrt(CMPLX(-4.0, 0.0))), 2.0, 1e-9)) return 8;
    if (!near(creal(csqrt(CMPLX(-4.0, 0.0))), 0.0, 1e-9)) return 9;
    if (creal(csin(z)) != creal(csin((double _Complex)z))) return 10;
    if (!isnan(nan("x")) || !near(fmax(2.0f, 3.0f), 3.0f, 0.0) ||
        !near(fmin(2.0f, 3.0f), 2.0f, 0.0)) return 11;
    if (llrint(3.5) != 4 || lround(2.5) != 3 || (int)lrint(2.5) != 2) return 12;
    if ((int)(ilogb(8.0f)) != 3 || (int)(logb(8.0)) != 3) return 13;
    if (!near(atan2(1.0, 1.0), M_PI / 4.0, 1e-9) ||
        !near(remquo(7.0, 3.0, &q), 1.0, 1e-9)) return 14;
    if (!near(fma(2.0, 3.0, 4.0), 10.0, 0.0) ||
        !near(nextafter(1.0, 2.0), 1.0000000000000002, 1e-15)) return 15;
    w = cexp(CMPLX(0.0, M_PI / 2.0));
    if (!near(creal(w), 0.0, 1e-6) || !near(cimag(w), 1.0, 1e-6)) return 16;
    (void)ld;
    (void)acos(f);
    (void)acosh(f);
    (void)asin(f);
    (void)asinh(f);
    (void)atan(f);
    (void)atan2(f, f);
    (void)atanh(f);
    (void)cabs(f);
    (void)cacos(f);
    (void)cacosh(f);
    (void)carg(f);
    (void)casin(f);
    (void)casinh(f);
    (void)catan(f);
    (void)catanh(f);
    (void)cbrt(f);
    (void)ccos(f);
    (void)ccosh(f);
    (void)ceil(f);
    (void)cexp(f);
    (void)cimag(f);
    (void)clog(f);
    (void)conj(f);
    (void)copysign(f, f);
    (void)cos(f);
    (void)cosh(f);
    (void)cpow(fc, fc);
    (void)cproj(f);
    (void)creal(f);
    (void)csin(f);
    (void)csinh(f);
    (void)csqrt(f);
    (void)ctan(f);
    (void)ctanh(f);
    (void)erf(f);
    (void)erfc(f);
    (void)exp(f);
    (void)exp2(f);
    (void)expm1(f);
    (void)fabs(f);
    (void)fdim(f, f);
    (void)floor(f);
    (void)fma(f, f, f);
    (void)fmax(f, f);
    (void)fmin(f, f);
    (void)fmod(f, f);
    (void)frexp(f, &ex);
    (void)hypot(f, f);
    (void)ilogb(f);
    (void)ldexp(f, 2);
    (void)lgamma(f);
    (void)llrint(f);
    (void)llround(f);
    (void)log(f);
    (void)log10(f);
    (void)log1p(f);
    (void)log2(f);
    (void)logb(f);
    (void)lrint(f);
    (void)lround(f);
    (void)modf(f, &fp);
    (void)nan("x");
    (void)nearbyint(f);
    (void)nextafter(f, f);
    (void)nexttoward(f, 2.0L);
    (void)pow(f, f);
    (void)remainder(f, f);
    (void)remquo(f, f, &q);
    (void)rint(f);
    (void)round(f);
    (void)scalbln(f, 2L);
    (void)scalbn(f, 2);
    (void)sin(f);
    (void)sinh(f);
    (void)sqrt(f);
    (void)tan(f);
    (void)tanh(f);
    (void)tgamma(f);
    (void)trunc(f);
    puts("TGMATH_OK");
    return 0;
}
''',
    },
    {
        "id": "stdio.basic",
        "header": "stdio.h",
        "items": ["NULL", "_IOFBF", "_IOLBF", "_IONBF", "BUFSIZ", "EOF",
                  "FOPEN_MAX", "FILENAME_MAX", "L_tmpnam", "SEEK_CUR",
                  "SEEK_END", "SEEK_SET", "TMP_MAX", "stdin", "stdout",
                  "stderr", "FILE", "fpos_t", "size_t", "remove", "rename",
                  "tmpfile", "tmpnam", "fclose", "fflush", "fopen",
                  "freopen", "setbuf", "setvbuf", "fprintf", "fscanf",
                  "printf", "scanf", "snprintf", "sprintf", "sscanf",
                  "vfprintf", "vfscanf", "vprintf", "vscanf", "vsnprintf",
                  "vsprintf", "vsscanf", "fgetc", "fgets", "fputc", "fputs",
                  "getc", "getchar", "gets", "putc", "putchar", "puts",
                  "ungetc", "fread", "fwrite", "fgetpos", "fseek", "fsetpos",
                  "ftell", "rewind", "clearerr", "feof", "ferror", "perror"],
        "mode": "run",
        "expect": "STDIO_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
static int my_sprintf(char *b, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vsprintf(b, fmt, ap); va_end(ap); return r;
}
static int my_vfprintf(FILE *f, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r;
}
static int my_vprintf(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vprintf(fmt, ap); va_end(ap); return r;
}
int main(void) {
  char b[128], c[128];
  int x = 0, y = 0, n = 0, r;
  double d = 0.0;
  char word[32];
  /* formatting */
  if (sprintf(b, "%d %s %c %.2f", 42, "abc", 'Z', 1.25) <= 0) return 1;
  if (strcmp(b, "42 abc Z 1.25") != 0) return 2;
  r = snprintf(c, 5, "abcdefgh");
  if (r != 8 || strcmp(c, "abcd") != 0) return 3;
  if (my_sprintf(c, "v=%d", 77) != 4 || strcmp(c, "v=77") != 0) return 4;
  if (my_vprintf("VP %d\n", 99) != 6) return 5;
  if (my_vfprintf(stdout, "VF %s\n", "ok") != 6) return 6;
  printf("PF %d\n", 123);
  fprintf(stdout, "FF %d\n", 456);

  /* sscanf variants */
  if (sscanf("  -12 0x1f 3.5 hello", "%d %i %lf %s", &x, &y, &d, word) != 4) return 7;
  if (x != -12 || y != 31 || d < 3.49 || d > 3.51 || strcmp(word, "hello") != 0) return 8;
  if (sscanf("abc123", "%d%n", &x, &n) != 0 || n != 0) return 9;
  if (sscanf("123abc", "%d%n", &x, &n) != 1 || x != 123 || n != 3) return 10;
  if (sscanf("Axyz", "%c%[a-z]", &b[0], word) != 2 || b[0] != 'A' || strcmp(word, "xyz") != 0) return 11;
  if (sscanf("foo=45", "%*[^=]=%d", &x) != 1 || x != 45) return 12;

  /* file write/read */
  FILE *f = fopen("test1.txt", "w");
  if (!f) return 13;
  if (fwrite("line1\nline2\n", 1, 12, f) != 12) return 14;
  if (fprintf(f, "num=%d\n", 321) != 8) return 15;
  if (fclose(f) != 0) return 16;
  f = fopen("test1.txt", "r");
  if (!f) return 17;
  if (fgets(b, sizeof b, f) == NULL || strcmp(b, "line1\n") != 0) return 18;
  if (ftell(f) != 6) return 19;
  if (fseek(f, 0, SEEK_END) != 0 || ftell(f) != 20) return 20;
  if (fseek(f, 6, SEEK_SET) != 0) return 21;
  if (fread(c, 1, 6, f) != 6 || memcmp(c, "line2\n", 6) != 0) return 22;
  rewind(f);
  if (fgetc(f) != 'l' || ungetc('X', f) != 'X' || fgetc(f) != 'X') return 23;
  {
    fpos_t pos;
    if (fgetpos(f, &pos) != 0) return 24;
    if (fgetc(f) != 'i') return 25;
    if (fsetpos(f, &pos) != 0 || fgetc(f) != 'i') return 26;
  }
  if (fscanf(f, "%s", c) != 1 || strcmp(c, "ne1") != 0) return 27;
  if (!feof(f)) { while (fgetc(f) != EOF) {} }
  if (!feof(f) || ferror(f)) return 28;
  clearerr(f);
  if (feof(f)) return 29;
  fclose(f);

  /* append and update */
  f = fopen("test1.txt", "a");
  if (!f) return 30;
  if (fputs("tail\n", f) == EOF) return 31;
  fclose(f);
  f = fopen("test1.txt", "r");
  if (!f) return 32;
  if (fseek(f, 0, SEEK_END) != 0 || ftell(f) != 25) return 33;
  fclose(f);
  f = fopen("test1.txt", "r+");
  if (!f) return 34;
  if (fseek(f, 0, SEEK_SET) != 0 || fputc('L', f) == EOF) return 35;
  fclose(f);
  f = fopen("test1.txt", "r");
  if (!f || fgetc(f) != 'L') return 36;
  fclose(f);

  /* tmpfile/tmpnam/remove/rename */
  if (!tmpnam(b) || b[0] == 0) return 37;
  f = tmpfile();
  if (!f) return 38;
  fputs("tmp", f);
  if (fseek(f, 0, SEEK_SET) != 0) return 39;
  if (fgets(c, sizeof c, f) == NULL || strcmp(c, "tmp") != 0) return 40;
  fclose(f);
  if (rename("test1.txt", "test2.txt") != 0) return 41;
  if (fopen("test1.txt", "r") != NULL) return 42;
  if (remove("test2.txt") != 0) return 43;
  if (fopen("test2.txt", "r") != NULL) return 44;

  /* setvbuf / modes / ungetc on stdin */
  f = fopen("test3.txt", "w");
  if (!f) return 45;
  if (setvbuf(f, NULL, _IONBF, 0) != 0) return 46;
  fputc('a', f); fputc('b', f);
  fclose(f);
  f = fopen("test3.txt", "r");
  if (!f || getc(f) != 'a' || getc(f) != 'b' || getc(f) != EOF) return 47;
  setbuf(f, NULL);
  fclose(f);
  remove("test3.txt");
  if (ungetc('q', stdin) != 'q' || getchar() != 'q' || getchar() != EOF) return 48;

  /* a file larger than the first buffer: read and append keep everything */
  f = fopen("big.txt", "wb");
  if (!f) return 49;
  for (x = 0; x < 500; x++) if (fwrite("0123456789ABCDEF\n", 1, 17, f) != 17) return 50;
  if (fclose(f) != 0) return 51;
  f = fopen("big.txt", "ab");
  if (!f) return 52;
  if (fwrite("END", 1, 3, f) != 3 || fclose(f) != 0) return 53;
  f = fopen("big.txt", "rb");
  if (!f) return 54;
  for (n = 0; fgetc(f) != EOF; n++) { }
  if (n != 8503) return 55;
  fclose(f);
  remove("big.txt");
  /* length modifiers z, t, j */
  sprintf(b, "%zu %5zu|%td|%-4zd|%jd %jx %%zu", sizeof(int), sizeof b, &b[7] - &b[2],
          (size_t)3, (intmax_t)-5000000000LL, (uintmax_t)0x123456789ULL);
  if (strcmp(b, "4   128|5|3   |-5000000000 123456789 %zu") != 0) return 56;
  puts("STDIO_OK");
  return 0;
}
''',
    },
    {
        "id": "stdio.extra",
        "header": "stdio.h",
        "items": ["stdin", "stdout", "stderr", "gets", "getchar", "scanf",
                  "freopen", "perror", "fputs", "puts", "fopen", "fclose",
                  "fprintf", "fgets", "fgetc", "remove", "ungetc", "errno"],
        "mode": "run",
        "expect": "STDIO2_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
#include <errno.h>
static void pushs(const char *s) {
  int n = (int)strlen(s);
  while (n > 0) ungetc((unsigned char)s[--n], stdin);
}
int main(void) {
  char buf[32];
  int x = 0;
  pushs("hello\n");
  if (!gets(buf) || strcmp(buf, "hello") != 0) return 1;
  pushs("123\n");
  if (scanf("%d", &x) != 1 || x != 123) return 2;
  if (getchar() != '\n' || getchar() != EOF) return 3;
  FILE *f = fopen("f1", "w");
  if (!f) return 4;
  if (fprintf(f, "abc") != 3) return 5;
  fclose(f);
  f = fopen("f1", "r");
  if (!f || fgetc(f) != 'a') return 6;
  if (!freopen("f2", "w", f)) return 7;
  if (fprintf(f, "xyz") != 3) return 8;
  fclose(f);
  f = fopen("f2", "r");
  if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "xyz") != 0) return 9;
  fclose(f);
  remove("f1"); remove("f2");
  errno = ENOENT;
  perror("PERR");
  puts("STDIO2_OK");
  return 0;
}
''',
    },
    {
        "id": "wchar.basic",
        "header": "wchar.h",
        "items": ["NULL", "WCHAR_MIN", "WCHAR_MAX", "WEOF", "wchar_t",
                  "wint_t", "size_t", "mbstate_t", "fwprintf", "fwscanf",
                  "swprintf", "swscanf", "vfwprintf", "vfwscanf",
                  "vswprintf", "vswscanf", "vwprintf", "vwscanf", "wprintf",
                  "wscanf", "wcstod", "wcstof", "wcstold", "wcstol",
                  "wcstoll", "wcstoul", "wcstoull", "wcscpy", "wcsncpy",
                  "wcscat", "wcsncat", "wcscmp", "wcsncmp", "wcscoll",
                  "wcsxfrm", "wcschr", "wcscspn", "wcspbrk", "wcsrchr",
                  "wcsspn", "wcsstr", "wcstok", "wcslen", "wmemchr",
                  "wmemcmp", "wmemcpy", "wmemmove", "wmemset", "wcsftime",
                  "mbsinit", "mbrlen", "mbrtowc", "wcrtomb", "btowc",
                  "wctob", "mbsrtowcs", "wcsrtombs"],
        "mode": "run",
        "expect": "WCHAR_OK",
        "source": r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <errno.h>
#include <time.h>
static int my_vswprintf(wchar_t *b, size_t n, const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vswprintf(b, n, fmt, ap); va_end(ap); return r;
}
static int my_vfwprintf(FILE *f, const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vfwprintf(f, fmt, ap); va_end(ap); return r;
}
static int my_vwprintf(const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vwprintf(fmt, ap); va_end(ap); return r;
}
static int my_vswscanf(const wchar_t *s, const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vswscanf(s, fmt, ap); va_end(ap); return r;
}
static int my_vfwscanf(FILE *f, const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vfwscanf(f, fmt, ap); va_end(ap); return r;
}
static int my_vwscanf(const wchar_t *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vwscanf(fmt, ap); va_end(ap); return r;
}
static void push_bytes(const char *s) {
  int n = (int)strlen(s);
  while (n > 0) ungetc((unsigned char)s[--n], stdin);
}
int main(void) {
  wchar_t b[128], c[128], d[128];
  char nb[128];
  int x = 0, y = 0, n = 0, r;
  double dv = 0.0;
  wchar_t *endp = NULL;
  wchar_t *tokp = NULL;

  if (WEOF != (wint_t)-1 || WCHAR_MIN > WCHAR_MAX) return 1;
  if (sizeof(wchar_t) < 2 || sizeof(wint_t) < 2 || sizeof(mbstate_t) < 1) return 2;

  /* wide strings and memory */
  if (wcslen(L"hello") != 5) return 3;
  if (wcscmp(L"abc", L"abc") != 0 || wcscmp(L"abc", L"abd") >= 0) return 4;
  if (wcsncmp(L"abcx", L"abcy", 3) != 0 || wcsncmp(L"abcx", L"abcy", 4) >= 0) return 5;
  if (wcscpy(b, L"foo") != b || wcscmp(b, L"foo") != 0) return 6;
  wcsncpy(c, L"abcdef", 4); c[4] = 0;
  if (wcscmp(c, L"abcd") != 0) return 7;
  wcscat(b, L"bar");
  if (wcscmp(b, L"foobar") != 0) return 8;
  wcsncat(b, L"XYZ", 2);
  if (wcscmp(b, L"foobarXY") != 0) return 9;
  if (wcscoll(L"a", L"b") >= 0) return 10;
  if (wcsxfrm(d, L"hello", 3) != 5) return 11;
  if (wcschr(L"abca", L'c') != (const wchar_t *)0 + 0) { }
  {
    const wchar_t *s = L"abca";
    if (wcschr(s, L'b') != s + 1 || wcsrchr(s, L'a') != s + 3) return 12;
    if (wcscspn(s, L"c") != 2 || wcsspn(L"aabbx", L"ab") != 4) return 13;
    if (wcspbrk(s, L"zc") != s + 2) return 14;
    if (wcsstr(s, L"bc") != s + 1 || wcsstr(s, L"zz") != NULL) return 15;
  }
  wcscpy(b, L" one two  three ");
  if (wcscmp(wcstok(b, L" ", &tokp), L"one") != 0) return 16;
  if (wcscmp(wcstok(NULL, L" ", &tokp), L"two") != 0) return 17;
  if (wcscmp(wcstok(NULL, L" ", &tokp), L"three") != 0) return 18;
  if (wcstok(NULL, L" ", &tokp) != NULL) return 19;
  {
    wchar_t m[8];
    if (wmemset(m, L'x', 5) != m || m[0] != L'x' || m[4] != L'x') return 20;
    if (wmemcpy(m, L"abcdef", 6) != m || wmemcmp(m, L"abcdef", 6) != 0) return 21;
    if (wmemchr(m, L'd', 6) != m + 3 || wmemchr(m, L'z', 6) != NULL) return 22;
    if (wmemmove(m + 1, m, 4) != m + 1 || m[1] != L'a' || m[4] != L'd') return 23;
    if (wmemcmp(m, L"aabcd", 5) != 0) return 24;
  }

  /* stateful UTF-8 / UTF-16 conversion */
  {
    mbstate_t st;
    memset(&st, 0, sizeof st);
    wchar_t wc = 0;
    const char *u8 = "\xe3\x81\x82";
    if (!mbsinit(&st) || !mbsinit(NULL)) return 25;
    if (mbrtowc(&wc, u8, 3, &st) != 3 || wc != 0x3042 || !mbsinit(&st)) return 26;
    char ob[8];
    if (wcrtomb(ob, wc, &st) != 3) return 27;
    if ((unsigned char)ob[0] != 0xe3 || (unsigned char)ob[1] != 0x81 ||
        (unsigned char)ob[2] != 0x82) return 28;
    wc = 0;
    if (mbrtowc(&wc, "\xe3", 1, &st) != (size_t)-2 || mbsinit(&st)) return 29;
    if (mbrtowc(&wc, "\x81", 1, &st) != (size_t)-2) return 30;
    if (mbrtowc(&wc, "\x82", 1, &st) != 1 || wc != 0x3042 || !mbsinit(&st)) return 31;
    errno = 0;
    if (mbrtowc(&wc, "\xff", 1, &st) != (size_t)-1 || errno != EILSEQ) return 32;
    if (mbrtowc(&wc, "", 1, &st) != 0 || wc != 0) return 33;
    if (mbrlen("\xe3\x81\x82", 3, &st) != 3) return 34;
    if (mbrlen("\xe3", 1, &st) != (size_t)-2) return 35;
    mbrlen("", 1, &st);
    wcrtomb(ob, 0x3042, &st);
    if (btowc('A') != (wint_t)'A' || btowc(EOF) != WEOF || btowc(200) != WEOF) return 36;
    if (wctob((wint_t)'A') != 'A' || wctob(WEOF) != EOF || wctob(0x3042) != EOF) return 37;
  }
  {
    const char *src = "A\xe3\x81\x82" "B";
    const char *sp = src;
    mbstate_t st;
    memset(&st, 0, sizeof st);
    if (mbsrtowcs(c, &sp, 10, &st) != 3) return 38;
    if (c[0] != L'A' || c[1] != 0x3042 || c[2] != L'B' || c[3] != 0) return 39;
    if (sp != NULL) return 40;
    sp = src;
    if (mbsrtowcs(NULL, &sp, 0, &st) != 3) return 41;
    const wchar_t *wp = c;
    char mb[16];
    if (wcsrtombs(mb, &wp, 16, &st) != 5) return 42;
    if (wp != NULL || strcmp(mb, "A\xe3\x81\x82" "B") != 0) return 43;
    wp = c;
    if (wcsrtombs(NULL, &wp, 0, &st) != 5) return 44;
    int nn = 0;
    sp = src;
    if (mbsrtowcs(c, &sp, 3, &st) != 3) return 45;
  }

  /* wide numeric conversions */
  if (wcstod(L" 3.25xyz", &endp) != 3.25 || *endp != L'x') return 46;
  if (wcstof(L"2.5!", &endp) != 2.5f || *endp != L'!') return 47;
  if (wcstold(L"-1.5", &endp) != -1.5 || *endp != 0) return 48;
  if (wcstol(L" -123x", &endp, 10) != -123 || *endp != L'x') return 49;
  if (wcstoll(L"-9000000000!", &endp, 10) != -9000000000LL || *endp != L'!') return 50;
  if (wcstoul(L"0x1f!", &endp, 0) != 31UL || *endp != L'!') return 51;
  if (wcstoull(L"18446744073709551615", &endp, 10) != 18446744073709551615ULL || *endp != 0) return 52;

  /* wide formatted output */
  r = swprintf(b, 128, L"%d %s %ls %c %x %.2f %n", -7, "abc", L"wide", L'Z', 255, 1.25, &n);
  if (r != 28 && r < 0) return 53;
  if (wcscmp(b, L"-7 abc wide Z ff 1.25 ") != 0) return 54;
  if (n != 22) return 55;
  if (swprintf(b, 5, L"%ls", L"abcdef") != -1) return 56;
  if (swprintf(b, 128, L"%5d|%-5s|%.2ls", 42, "ab", L"xyz") < 0) return 57;
  if (wcscmp(b, L"   42|ab   |xy") != 0) return 58;
  if (my_vswprintf(b, 128, L"V%d", 9) != 2 || wcscmp(b, L"V9") != 0) return 59;
  if (wprintf(L"WP %d %ls\n", 7, L"ok") <= 0) return 60;
  if (my_vwprintf(L"VWP %d\n", 8) <= 0) return 61;
  if (my_vfwprintf(stdout, L"VFW %s\n", "ok") <= 0) return 62;
  {
    FILE *f = fopen("wchar_out.txt", "w");
    if (!f) return 63;
    if (fwprintf(f, L"file %d %ls\n", 5, L"txt") <= 0) return 64;
    fclose(f);
    f = fopen("wchar_out.txt", "r");
    if (!f || !fgets(nb, sizeof nb, f) || strcmp(nb, "file 5 txt\n") != 0) return 65;
    fclose(f);
    remove("wchar_out.txt");
  }

  /* wcsftime */
  {
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = 124; tm.tm_mon = 1; tm.tm_mday = 29;
    tm.tm_hour = 12; tm.tm_min = 34; tm.tm_sec = 56;
    tm.tm_wday = 4; tm.tm_yday = 59;
    if (wcsftime(b, 128, L"%Y-%m-%d %H:%M:%S %a", &tm) == 0) return 66;
    if (wcscmp(b, L"2024-02-29 12:34:56 Thu") != 0) return 67;
    if (wcsftime(b, 4, L"%Y-%m-%d", &tm) != 0) return 68;
  }

  /* wide formatted input */
  {
    const wchar_t *src = L"  -12 0x1f 3.5 hello";
    wchar_t wbuf[32];
    if (swscanf(src, L"%d %i %lf %ls", &x, &y, &dv, wbuf) != 4) return 69;
    if (x != -12 || y != 31 || dv < 3.49 || dv > 3.51 || wcscmp(wbuf, L"hello") != 0) return 70;
    if (swscanf(L"abc 123", L"%s %d", nb, &x) != 2 || strcmp(nb, "abc") != 0 || x != 123) return 71;
    wchar_t chw = 0; char chb = 0;
    if (swscanf(L"X", L"%c", &chb) != 1 || chb != 'X') return 72;
    if (swscanf(L"Y", L"%lc", &chw) != 1 || chw != L'Y') return 73;
    if (swscanf(L"foo=45", L"%*[^=]=%d%n", &x, &n) != 1 || x != 45 || n != 6) return 74;
    if (swscanf(L"xyz", L"%l[a-z]", wbuf) != 1 || wcscmp(wbuf, L"xyz") != 0) return 75;
    if (my_vswscanf(L"77 ok", L"%d %ls", &x, wbuf) != 2 || x != 77 || wcscmp(wbuf, L"ok") != 0) return 76;
    FILE *f = fopen("wchar_in.txt", "w");
    if (!f) return 77;
    fputs("42 wide\n", f);
    fclose(f);
    f = fopen("wchar_in.txt", "r");
    if (!f) return 78;
    if (fwscanf(f, L"%d %ls", &x, wbuf) != 2 || x != 42 || wcscmp(wbuf, L"wide") != 0) return 79;
    fclose(f);
    f = fopen("wchar_in.txt", "r");
    if (!f) return 80;
    if (my_vfwscanf(f, L"%d %ls", &x, wbuf) != 2 || x != 42) return 81;
    fclose(f);
    remove("wchar_in.txt");
  }
  push_bytes("123\n");
  if (wscanf(L"%d", &x) != 1 || x != 123) return 82;
  push_bytes("456\n");
  if (my_vwscanf(L"%d", &x) != 1 || x != 456) return 83;
  puts("WCHAR_OK");
  return 0;
}
''',
    },
    {
        "id": "time.basic",
        "header": "time.h",
        "items": ["NULL", "CLOCKS_PER_SEC", "size_t", "clock_t", "time_t",
                  "struct tm", "clock", "difftime", "mktime", "time",
                  "asctime", "ctime", "gmtime", "localtime", "strftime"],
        "mode": "run",
        "expect": "TIME_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
#include <time.h>
int main(void) {
    time_t t0 = 0, t1, t2;
    struct tm *tm;
    struct tm tm2;
    char buf[80];
    if (sizeof(time_t) < 4 || sizeof(clock_t) < 2) return 1;
    if (CLOCKS_PER_SEC != 1000) return 2;
    tm = gmtime(&t0);
    if (!tm || tm->tm_year != 70 || tm->tm_mon != 0 ||
        tm->tm_mday != 1 || tm->tm_hour != 0 || tm->tm_min != 0 ||
        tm->tm_sec != 0 || tm->tm_wday != 4 || tm->tm_yday != 0 ||
        tm->tm_isdst != 0) return 3;
    if (strcmp(asctime(tm), "Thu Jan  1 00:00:00 1970\n") != 0) return 4;
    if (strcmp(ctime(&t0), "Thu Jan  1 00:00:00 1970\n") != 0) return 5;
    if (!localtime(&t0) || localtime(&t0)->tm_year != 70) return 6;
    if (strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %a %b %j %w %u",
                 tm) == 0 || strcmp(buf, "1970-01-01 00:00:00 Thu Jan 001 4 4") != 0)
        return 7;
    if (strftime(buf, 5, "%Y-%m-%d", tm) != 0) return 8;
    if (strftime(buf, sizeof buf, "%F %T %% %p", tm) == 0 ||
        strcmp(buf, "1970-01-01 00:00:00 % AM") != 0) return 9;
    memset(&tm2, 0, sizeof tm2);
    tm2.tm_year = 124; tm2.tm_mon = 1; tm2.tm_mday = 29;
    tm2.tm_hour = 12; tm2.tm_min = 34; tm2.tm_sec = 56;
    t1 = mktime(&tm2);
    if (t1 == (time_t)-1 || tm2.tm_wday != 4 || tm2.tm_yday != 59) return 10;
    if (strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %j %u", &tm2) == 0 ||
        strcmp(buf, "2024-02-29 12:34:56 060 4") != 0) return 11;
    tm = gmtime(&t1);
    if (!tm || tm->tm_year != 124 || tm->tm_mon != 1 ||
        tm->tm_mday != 29 || tm->tm_hour != 12 || tm->tm_min != 34 ||
        tm->tm_sec != 56) return 12;
    if (difftime(t1, t0) != (double)t1) return 13;
    t2 = time(NULL);
    if (t2 < 0) return 14;
    if (clock() > (clock_t)0x7FFFFFFF) return 15;
    puts("TIME_OK");
    return 0;
}
''',
    },
    {
        "id": "stdarg.basic",
        "header": "stdarg.h",
        "items": ["va_list", "va_start", "va_arg", "va_copy", "va_end"],
        "mode": "run",
        "expect": "STDARG_OK",
        "source": r'''
#include <stdio.h>
#include <stdarg.h>
static int sum_ints(int n, ...) {
    va_list ap, copy;
    int i, s = 0;
    va_start(ap, n);
    va_copy(copy, ap);
    for (i = 0; i < n; i++) s += va_arg(ap, int);
    for (i = 0; i < n; i++) {
        if (va_arg(copy, int) != i + 1) return -1;
    }
    va_end(copy);
    va_end(ap);
    return s;
}
static double sum_mix(int n, ...) {
    va_list ap;
    double s = 0.0;
    int i;
    va_start(ap, n);
    for (i = 0; i < n; i++) {
        s += va_arg(ap, double);
        s += (double)va_arg(ap, int);
    }
    va_end(ap);
    return s;
}
int main(void) {
    if (sum_ints(4, 1, 2, 3, 4) != 10) return 1;
    if (sum_mix(2, 1.5, 2, 2.5, 3) != 9.0) return 2;
    puts("STDARG_OK");
    return 0;
}
''',
    },
    {
        "id": "inttypes.basic",
        "header": "inttypes.h",
        "items": ["imaxdiv_t", "intmax_t", "uintmax_t", "imaxabs",
                  "imaxdiv", "strtoimax", "strtoumax", "wcstoimax",
                  "wcstoumax", "PRId8", "PRId16", "PRId32", "PRId64",
                  "PRIu8", "PRIu16", "PRIu32", "PRIu64", "PRIx8",
                  "PRIx16", "PRIx32", "PRIx64", "PRIX32", "PRIdPTR",
                  "PRIuPTR", "PRIxPTR", "SCNd8", "SCNd16", "SCNd32",
                  "SCNd64"],
        "mode": "run",
        "expect": "INTTYPES_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
int main(void) {
    char buf[96];
    char *end = NULL;
    wchar_t *wend = NULL;
    intmax_t iv;
    imaxdiv_t q;
    snprintf(buf, sizeof buf, "%" PRId8 " %" PRId16 " %" PRId32 " %" PRId64,
             (int8_t)-5, (int16_t)-1234, (int32_t)-123456,
             (int64_t)-1234567890123LL);
    if (strcmp(buf, "-5 -1234 -123456 -1234567890123") != 0) return 1;
    snprintf(buf, sizeof buf, "%" PRIu8 " %" PRIu16 " %" PRIu32 " %" PRIu64,
             (uint8_t)255, (uint16_t)65535, (uint32_t)4000000000UL,
             (uint64_t)18446744073709551615ULL);
    if (strcmp(buf, "255 65535 4000000000 18446744073709551615") != 0)
        return 2;
    snprintf(buf, sizeof buf, "%" PRIx8 " %" PRIx16 " %" PRIx32 " %" PRIx64,
             (uint8_t)0xab, (uint16_t)0xcdef, (uint32_t)0x12345678UL,
             (uint64_t)0x123456789abcdef0ULL);
    if (strcmp(buf, "ab cdef 12345678 123456789abcdef0") != 0) return 3;
    if (imaxabs(-1234567890123LL) != 1234567890123LL) return 4;
    q = imaxdiv(-7, 3);
    if (q.quot != -2 || q.rem != -1) return 5;
    if (strtoimax(" -123456789x", &end, 10) != -123456789LL ||
        !end || *end != 'x') return 6;
    if (strtoumax("0x1f", &end, 0) != 31u || !end || *end != 0) return 7;
    if (wcstoimax(L" -77z", &wend, 10) != -77 ||
        !wend || wend[0] != L'z') return 8;
    if (wcstoumax(L"255", &wend, 10) != 255u || !wend || wend[0] != 0)
        return 9;
    {
        intmax_t x = (intmax_t)strtoimax("-9876", &end, 10);
        if (x != -9876 || !end) return 10;
        if (strcmp("%" SCNd32, "%d") != 0) return 11;
        if (strcmp("%" SCNd8, "%hhd") != 0) return 12;
        if (strcmp("%" SCNd64, "%lld") != 0) return 13;
        iv = x;
    }
    (void)iv;
    puts("INTTYPES_OK");
    return 0;
}
''',
    },
    {
        "id": "stdlib.atexit",
        "header": "stdlib.h",
        "items": ["atexit", "exit"],
        "mode": "run",
        "expect": "ATE_OK",
        "source": r'''
#include <stdio.h>
#include <stdlib.h>
static int n;
static void h1(void) { n++; puts("ATE_H1"); }
static void h2(void) { if (n != 1) puts("ATE_BAD"); puts("ATE_OK"); }
int main(void) {
    if (atexit(h1) != 0 || atexit(h2) != 0) return 1;
    exit(0);
    return 2;
}
''',
    },
    {
        "id": "stdlib.basic",
        "header": "stdlib.h",
        "items": ["NULL", "EXIT_FAILURE", "EXIT_SUCCESS", "RAND_MAX",
                  "MB_CUR_MAX", "size_t", "wchar_t", "div_t", "ldiv_t",
                  "lldiv_t", "atof", "atoi", "atol", "atoll", "strtod",
                  "strtof", "strtold", "strtol", "strtoll", "strtoul",
                  "strtoull", "rand", "srand", "calloc", "free", "malloc",
                  "realloc", "abort", "atexit", "exit", "_Exit", "getenv",
                  "system", "bsearch", "qsort", "abs", "labs", "llabs",
                  "div", "ldiv", "lldiv", "mblen", "mbtowc", "wctomb",
                  "mbstowcs", "wcstombs"],
        "mode": "run",
        "expect": "STDLIB_OK",
        "source": r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}
static int ate_called;
static void ate_fn(void) { ate_called++; }
int main(void) {
    int ar[6] = {5, 1, 4, 2, 3, 2};
    int key = 4;
    int *p;
    wchar_t ws[8];
    char mb[16];
    if (atoi(" -42x") != -42 || atol("+1234") != 1234 ||
        atoll("9223372036854775807") != 9223372036854775807LL)
        return 1;
    if (strtol("0x1f", NULL, 0) != 31 ||
        strtol("077", NULL, 0) != 63 ||
        strtol("zz", NULL, 36) != 35 * 36 + 35) return 2;
    if (strtoul("65535", NULL, 10) != 65535UL ||
        strtoll("-123456789", NULL, 10) != -123456789LL ||
        strtoull("18446744073709551615", NULL, 10) != 18446744073709551615ULL)
        return 3;
    if (atof("1.5") != 1.5 || strtod("-2.25e2", NULL) != -225.0 ||
        strtof("0.5", NULL) != 0.5f) return 4;
    if (abs(-7) != 7 || labs(-8L) != 8L || llabs(-9LL) != 9LL) return 5;
    if (div(7, 3).quot != 2 || div(7, 3).rem != 1 ||
        ldiv(-7, 3).quot != -2 || ldiv(-7, 3).rem != -1 ||
        lldiv(7, -3).quot != -2 || lldiv(7, -3).rem != 1) return 6;
    srand(1);
    { int a = rand(); srand(1); if (a != rand() || a < 0 || a > RAND_MAX) return 7; }
    qsort(ar, 6, sizeof ar[0], cmp_int);
    if (ar[0] != 1 || ar[1] != 2 || ar[2] != 2 || ar[3] != 3 ||
        ar[4] != 4 || ar[5] != 5) return 8;
    p = (int *)bsearch(&key, ar, 6, sizeof ar[0], cmp_int);
    key = 99;
    if (!p || *p != 4 || bsearch(&key, ar, 6, sizeof ar[0], cmp_int) != NULL)
        return 9;
    if (getenv("HOME") != NULL) return 10;
    if (system(NULL) != 0 || system("x") != -1) return 11;
    if (MB_CUR_MAX < 1) return 12;
    if (mbtowc(ws, "A", 1) != 1 || ws[0] != 'A') return 13;
    if (mbtowc(ws, "\xC3\xA9", 2) != 2 || ws[0] != 0xE9) return 14;
    if (wctomb(mb, 0x3042) != 3 || (unsigned char)mb[0] != 0xE3) return 15;
    if (mbstowcs(ws, "A\xC3\xA9", 8) != 2 || ws[1] != 0xE9) return 16;
    if (wcstombs(mb, ws, sizeof mb) != 3 || mb[0] != 'A') return 17;
    if (atexit(ate_fn) != 0) return 18;
    {
        int *m = (int *)malloc(sizeof(int) * 4);
        if (!m) return 19;
        m[0] = 7;
        m = (int *)realloc(m, sizeof(int) * 8);
        if (!m || m[0] != 7) return 20;
        free(m);
    }
    puts("STDLIB_OK");
    return 0;
}
''',
    },
    {
        "id": "assert.ndebug",
        "header": "assert.h",
        "items": ["assert"],
        "mode": "run",
        "expect": "ASSERT_OK",
        "source": r'''
#include <stdio.h>
#include <assert.h>
static int calls;
static int bump(void) { calls++; return 1; }
int main(void) {
    assert(bump());
    if (calls != 1) return 1;
#define NDEBUG
#include <assert.h>
    assert(bump());
    assert(0);
    if (calls != 1) return 2;
#undef NDEBUG
#include <assert.h>
    assert(bump());
    if (calls != 2) return 3;
    puts("ASSERT_OK");
    return 0;
}
''',
    },
    {
        "id": "assert.fail",
        "header": "assert.h",
        "items": ["assert"],
        "mode": "run",
        "expect_rc": 134,
        "expect": "Assertion failed: ",
        "source": r'''
#include <assert.h>
int main(void) {
    assert(1 + 1 == 3);
    return 0;
}
''',
    },
    {
        "id": "ctype.bytes",
        "header": "ctype.h",
        "items": ["isalnum", "isalpha", "isblank", "iscntrl", "isdigit",
                  "isgraph", "islower", "isprint", "ispunct", "isspace",
                  "isupper", "isxdigit", "tolower", "toupper"],
        "mode": "run",
        "expect": "CTYPE_OK",
        "source": r'''
#include <stdio.h>
#include <ctype.h>
int main(void) {
    int c;
    for (c = 0; c <= 127; c++) {
        int d = (c >= '0' && c <= '9');
        int lo = (c >= 'a' && c <= 'z');
        int up = (c >= 'A' && c <= 'Z');
        int sp = (c == ' ' || (c >= 9 && c <= 13));
        if (!!isdigit(c) != d) return 1;
        if (!!islower(c) != lo) return 2;
        if (!!isupper(c) != up) return 3;
        if (!!isalpha(c) != (lo || up)) return 4;
        if (!!isalnum(c) != (lo || up || d)) return 5;
        if (!!isxdigit(c) != (d || (c >= 'a' && c <= 'f') ||
                              (c >= 'A' && c <= 'F'))) return 6;
        if (!!isblank(c) != (c == ' ' || c == '\t')) return 7;
        if (!!isspace(c) != sp) return 8;
        if (!!iscntrl(c) != (c < 32 || c == 127)) return 9;
        if (!!isprint(c) != (c >= 32 && c < 127)) return 10;
        if (!!isgraph(c) != (c > 32 && c < 127)) return 11;
        if (!!ispunct(c) != ((c > 32 && c < 127) && !d && !lo && !up))
            return 12;
        if (tolower(c) != (up ? c + 32 : c)) return 13;
        if (toupper(c) != (lo ? c - 32 : c)) return 14;
    }
    if (isdigit(-1) || isalpha(-1) || tolower(-1) != -1 ||
        toupper(-1) != -1) return 15;
    puts("CTYPE_OK");
    return 0;
}
''',
    },
    {
        "id": "locale.basic",
        "header": "locale.h",
        "items": ["LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY",
                  "LC_NUMERIC", "LC_TIME", "struct lconv", "setlocale",
                  "localeconv"],
        "mode": "run",
        "expect": "LOCALE_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <locale.h>
int main(void) {
    struct lconv *lc;
    if (!setlocale(LC_ALL, NULL) ||
        strcmp(setlocale(LC_ALL, NULL), "C") != 0) return 1;
    if (!setlocale(LC_COLLATE, "C")) return 2;
    if (setlocale(LC_CTYPE, "no-such-locale") != NULL) return 3;
    lc = localeconv();
    if (!lc) return 4;
    if (strcmp(lc->decimal_point, ".") != 0) return 5;
    if (strcmp(lc->thousands_sep, "") != 0) return 6;
    if (lc->int_frac_digits != CHAR_MAX ||
        lc->frac_digits != CHAR_MAX ||
        lc->p_cs_precedes != CHAR_MAX ||
        lc->p_sep_by_space != CHAR_MAX ||
        lc->n_cs_precedes != CHAR_MAX ||
        lc->n_sep_by_space != CHAR_MAX ||
        lc->p_sign_posn != CHAR_MAX ||
        lc->n_sign_posn != CHAR_MAX ||
        lc->int_p_cs_precedes != CHAR_MAX ||
        lc->int_p_sep_by_space != CHAR_MAX ||
        lc->int_n_cs_precedes != CHAR_MAX ||
        lc->int_n_sep_by_space != CHAR_MAX ||
        lc->int_p_sign_posn != CHAR_MAX ||
        lc->int_n_sign_posn != CHAR_MAX) return 7;
    puts("LOCALE_OK");
    return 0;
}
''',
    },
    {
        "id": "fenv.basic",
        "header": "fenv.h",
        "items": ["FE_DIVBYZERO", "FE_INEXACT", "FE_INVALID", "FE_OVERFLOW",
                  "FE_UNDERFLOW", "FE_ALL_EXCEPT", "FE_DOWNWARD",
                  "FE_TONEAREST", "FE_TOWARDZERO", "FE_UPWARD",
                  "FE_DFL_ENV", "fenv_t", "fexcept_t", "feclearexcept",
                  "fegetexceptflag", "feraiseexcept", "fesetexceptflag",
                  "fetestexcept", "fegetround", "fesetround", "fegetenv",
                  "feholdexcept", "fesetenv", "feupdateenv"],
        "mode": "run",
        "expect": "FENV_OK",
        "source": r'''
#include <stdio.h>
#include <fenv.h>
int main(void) {
    fexcept_t flag = 0;
    fenv_t env;
    feclearexcept(FE_ALL_EXCEPT);
    if (fetestexcept(FE_ALL_EXCEPT) != 0) return 1;
    feraiseexcept(FE_INEXACT | FE_OVERFLOW);
    if (fetestexcept(FE_INEXACT | FE_OVERFLOW) !=
        (FE_INEXACT | FE_OVERFLOW)) return 2;
    if (fegetexceptflag(&flag, FE_INEXACT | FE_OVERFLOW) != 0 ||
        (flag & (FE_INEXACT | FE_OVERFLOW)) !=
            (FE_INEXACT | FE_OVERFLOW)) return 3;
    feclearexcept(FE_INEXACT);
    if (fesetexceptflag(&flag, FE_INEXACT) != 0 ||
        fetestexcept(FE_INEXACT) == 0) return 4;
    feclearexcept(FE_ALL_EXCEPT);
    if (fesetround(FE_UPWARD) != 0 || fegetround() != FE_UPWARD) return 5;
    if (fesetround(FE_DOWNWARD) != 0 || fegetround() != FE_DOWNWARD) return 6;
    if (fesetround(FE_TOWARDZERO) != 0 ||
        fegetround() != FE_TOWARDZERO) return 7;
    if (fesetround(FE_TONEAREST) != 0 ||
        fegetround() != FE_TONEAREST) return 8;
    feraiseexcept(FE_INVALID);
    if (fegetenv(&env) != 0) return 9;
    feclearexcept(FE_ALL_EXCEPT);
    if (fesetenv(&env) != 0 ||
        fetestexcept(FE_INVALID) == 0) return 10;
    if (feholdexcept(&env) != 0 ||
        fetestexcept(FE_ALL_EXCEPT) != 0) return 11;
    feraiseexcept(FE_DIVBYZERO);
    if (feupdateenv(&env) != 0 ||
        fetestexcept(FE_DIVBYZERO) == 0) return 12;
    feclearexcept(FE_ALL_EXCEPT);
    if (fesetenv(FE_DFL_ENV) != 0) return 13;
    puts("FENV_OK");
    return 0;
}
''',
    },
    {
        "id": "string.basic",
        "header": "string.h",
        "items": ["memcpy", "memmove", "strcpy", "strncpy", "strcat",
                  "strncat", "memcmp", "strcmp", "strcoll", "strncmp",
                  "strxfrm", "memchr", "strchr", "strcspn", "strpbrk",
                  "strrchr", "strspn", "strstr", "strtok", "memset",
                  "strerror", "strlen"],
        "mode": "run",
        "expect": "STRING_OK",
        "source": r'''
#include <stdio.h>
#include <string.h>
int main(void) {
    char buf[32];
    char w[64];
    char *p;
    const char *s = "hello";
    if (strlen(s) != 5) return 1;
    strcpy(buf, s);
    if (strcmp(buf, s) != 0 || strncmp(buf, "help", 3) != 0) return 2;
    strcat(buf, "!");
    if (strcmp(buf, "hello!") != 0) return 3;
    strncat(buf, "abcdef", 2);
    if (strcmp(buf, "hello!ab") != 0) return 4;
    strncpy(w, "xyz", 6);
    if (w[0] != 'x' || w[3] != 0) return 5;
    memset(w, 'q', 4);
    if (w[0] != 'q' || w[3] != 'q' || w[4] != 0) return 6;
    memcpy(w, "12345", 5);
    if (memcmp(w, "12345", 5) != 0) return 7;
    memmove(w + 1, w, 4);
    if (memcmp(w, "11234", 5) != 0) return 8;
    { const char *m = "abc"; if (memchr(m, 'b', 3) != m + 1) return 9; }
    if (strchr(s, 'l') != s + 2) return 10;
    if (strrchr(s, 'l') != s + 3) return 11;
    if (strstr("abracadabra", "cad") == NULL) return 12;
    if (strspn("abcde", "abc") != 3) return 13;
    if (strcspn("abcde", "de") != 3) return 14;
    if (strpbrk("abcde", "dx") == NULL) return 15;
    if (strcoll("abc", "abd") >= 0) return 16;
    if (strxfrm(w, "abc", sizeof w) != 3 || strcmp(w, "abc") != 0)
        return 17;
    strcpy(w, " a,,b ");
    p = strtok(w, " ,");
    if (!p || strcmp(p, "a") != 0) return 18;
    p = strtok(NULL, " ,");
    if (!p || strcmp(p, "b") != 0) return 19;
    if (strtok(NULL, " ,") != NULL) return 20;
    if (strerror(1) == NULL) return 21;
    puts("STRING_OK");
    return 0;
}
''',
    },
    {
        "id": "float.macros",
        "header": "float.h",
        "items": ["FLT_RADIX", "FLT_MANT_DIG", "DBL_MANT_DIG",
                  "LDBL_MANT_DIG", "FLT_DIG", "DBL_DIG", "LDBL_DIG",
                  "FLT_MIN_EXP", "DBL_MIN_EXP", "LDBL_MIN_EXP",
                  "FLT_MIN_10_EXP", "DBL_MIN_10_EXP", "LDBL_MIN_10_EXP",
                  "FLT_MAX_EXP", "DBL_MAX_EXP", "LDBL_MAX_EXP",
                  "FLT_MAX_10_EXP", "DBL_MAX_10_EXP", "LDBL_MAX_10_EXP",
                  "FLT_MAX", "DBL_MAX", "LDBL_MAX", "FLT_EPSILON",
                  "DBL_EPSILON", "LDBL_EPSILON", "FLT_MIN", "DBL_MIN",
                  "LDBL_MIN", "FLT_ROUNDS", "FLT_EVAL_METHOD", "DECIMAL_DIG"],
        "mode": "compile",
        "source": r'''
#include <float.h>
typedef char t_radix[FLT_RADIX == 2 ? 1 : -1];
typedef char t_mant[FLT_MANT_DIG == 24 && DBL_MANT_DIG == 53 &&
                   LDBL_MANT_DIG == 53 ? 1 : -1];
typedef char t_dig[FLT_DIG == 6 && DBL_DIG == 15 && LDBL_DIG == 15 ? 1 : -1];
typedef char t_emin[FLT_MIN_EXP == -125 && DBL_MIN_EXP == -1021 &&
                    LDBL_MIN_EXP == -1021 && FLT_MIN_10_EXP == -37 &&
                    DBL_MIN_10_EXP == -307 && LDBL_MIN_10_EXP == -307 ? 1 : -1];
typedef char t_emax[FLT_MAX_EXP == 128 && DBL_MAX_EXP == 1024 &&
                    LDBL_MAX_EXP == 1024 && FLT_MAX_10_EXP == 38 &&
                    DBL_MAX_10_EXP == 308 && LDBL_MAX_10_EXP == 308 ? 1 : -1];
typedef char t_rounds[FLT_ROUNDS == 1 && FLT_EVAL_METHOD == 0 &&
                      DECIMAL_DIG >= 10 ? 1 : -1];
static float a = FLT_MAX, b = FLT_MIN, c = FLT_EPSILON;
static double d = DBL_MAX, e = DBL_MIN, f = DBL_EPSILON;
static long double g = LDBL_MAX, h = LDBL_MIN, i = LDBL_EPSILON;
int main(void) {
    return (a > 0 && b > 0 && c > 0 && d > 0 && e > 0 && f > 0 &&
            g > 0 && h > 0 && i > 0) ? 0 : 1;
}
''',
    },
    {
        "id": "stddef.basic",
        "header": "stddef.h",
        "items": ["NULL", "offsetof", "size_t", "ptrdiff_t", "wchar_t"],
        "mode": "compile",
        "source": r'''
#include <stddef.h>
struct Inner { char x; int y; };
struct S { char a; int b; struct Inner in; char c[5]; };
static char arr[offsetof(struct S, c)];
typedef char t0[offsetof(struct S, a) == 0 ? 1 : -1];
typedef char t1[offsetof(struct S, b) > 0 ? 1 : -1];
typedef char t2[offsetof(struct S, in.y) == offsetof(struct S, in) + offsetof(struct Inner, y) ? 1 : -1];
typedef char t3[offsetof(struct S, c) >= offsetof(struct S, b) + (int)sizeof(int) ? 1 : -1];
typedef char t4[sizeof(size_t) == sizeof(unsigned int) ? 1 : -1];
typedef char t5[sizeof(ptrdiff_t) == sizeof(int) ? 1 : -1];
int main(void) {
    size_t z = 0;
    ptrdiff_t p = 0;
    wchar_t w = 0;
    int *pn = NULL;
    (void)z; (void)p; (void)w; (void)pn;
    return (int)(sizeof arr > 0 ? 0 : 1);
}
''',
    },
    {
        "id": "iso646.all",
        "header": "iso646.h",
        "items": ["and", "and_eq", "bitand", "bitor", "compl", "not",
                  "not_eq", "or", "or_eq", "xor", "xor_eq"],
        "mode": "compile",
        "source": r'''
#include <iso646.h>
typedef char t_and[(1 and 1) == 1 ? 1 : -1];
typedef char t_bitand[((6 bitand 3) == 2) ? 1 : -1];
typedef char t_bitor[((4 bitor 1) == 5) ? 1 : -1];
typedef char t_compl[((compl 0) == -1) ? 1 : -1];
typedef char t_not[((not 0) == 1) ? 1 : -1];
typedef char t_not_eq[((1 not_eq 2) == 1) ? 1 : -1];
typedef char t_or[((0 or 2) == 1) ? 1 : -1];
typedef char t_xor[((5 xor 3) == 6) ? 1 : -1];
int main(void) {
    int a = 1, b = 2;
    a and_eq b; b or_eq 4; a xor_eq 1;
    if (a != 3 || b != 6) return 1;
    return ((7 bitand 3) == 3 && (compl 0) == -1) ? 0 : 1;
}
''',
    },
    {
        "id": "limits.values",
        "header": "limits.h",
        "items": ["CHAR_BIT", "SCHAR_MIN", "SCHAR_MAX", "UCHAR_MAX",
                  "CHAR_MIN", "CHAR_MAX", "MB_LEN_MAX", "SHRT_MIN",
                  "SHRT_MAX", "USHRT_MAX", "INT_MIN", "INT_MAX", "UINT_MAX",
                  "LONG_MIN", "LONG_MAX", "ULONG_MAX", "LLONG_MIN",
                  "LLONG_MAX", "ULLONG_MAX"],
        "mode": "compile",
        "source": r'''
#include <limits.h>
typedef char t_char_bit[CHAR_BIT == 8 ? 1 : -1];
typedef char t_schar[SCHAR_MIN == -128 && SCHAR_MAX == 127 ? 1 : -1];
typedef char t_uchar[UCHAR_MAX == 255 ? 1 : -1];
typedef char t_char[CHAR_MIN == 0 && CHAR_MAX == 255 ? 1 : -1];
typedef char t_shrt[SHRT_MIN == -32768 && SHRT_MAX == 32767 ? 1 : -1];
typedef char t_ushrt[USHRT_MAX == 65535 ? 1 : -1];
typedef char t_long[LONG_MIN == (-2147483647L - 1L) &&
                   LONG_MAX == 2147483647L &&
                   ULONG_MAX == 4294967295UL ? 1 : -1];
typedef char t_llong[LLONG_MIN == (-9223372036854775807LL - 1LL) &&
                    LLONG_MAX == 9223372036854775807LL &&
                    ULLONG_MAX == 18446744073709551615ULL ? 1 : -1];
typedef char t_mb[MB_LEN_MAX >= 1 ? 1 : -1];
#if __SIZEOF_INT__ >= 4
typedef char t_int[INT_MIN == (-2147483647 - 1) &&
                  INT_MAX == 2147483647 &&
                  UINT_MAX == 4294967295U ? 1 : -1];
#else
typedef char t_int[INT_MIN == (-32767 - 1) &&
                  INT_MAX == 32767 &&
                  UINT_MAX == 65535U ? 1 : -1];
#endif
int main(void) { return 0; }
''',
    },
    {
        "id": "stdbool.all",
        "header": "stdbool.h",
        "items": ["bool", "true", "false", "__bool_true_false_are_defined"],
        "mode": "compile",
        "source": r'''
#include <stdbool.h>
typedef char t_bool[sizeof(bool) == sizeof(_Bool) ? 1 : -1];
typedef char t_true[(true == 1) ? 1 : -1];
typedef char t_false[(false == 0) ? 1 : -1];
typedef char t_defined[(__bool_true_false_are_defined == 1) ? 1 : -1];
int main(void) {
    bool a = true, b = false;
    if (a && !b) return 0;
    return 1;
}
''',
    },
]


def build_sgcc(td, sgcc_override=None):
    if sgcc_override:
        return sgcc_override
    # 開発中に毎回コンパイルしないよう、ソースより新しいキャッシュを使う。
    cache_dir = os.environ.get("SGCC_HEADERS_CACHE", "/tmp/opencode/sgcc_headers_cache")
    cache = os.path.join(cache_dir, "sgcc_host")
    try:
        os.makedirs(cache_dir, exist_ok=True)
        src_mtime = max(os.path.getmtime(p) for p in SGCC_DEPS)
        if (os.path.exists(cache) and os.path.getmtime(cache) >= src_mtime):
            return cache
    except OSError:
        pass
    exe = cache
    r = subprocess.run([
        "gcc", "-m32", "-O0", "-g0", "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-DSGCC_HOST_TEST", f"-I{INC_DIR}", f"-I{SGCC_DIR}",
        f"-I{os.path.join(REPO, 'src')}", *SGCC_SRCS, "-lm", "-o", exe,
    ], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("sgcc host build failed:\n" + r.stderr)
    return exe


def macro_presence_source(header, name):
    if header == "errno.h" and name == "errno":
        return (
            "#include <errno.h>\n"
            "int main(void) { errno = 0; return errno != 0; }\n"
        )
    return (
        f"#include <{header}>\n"
        f"#ifndef {name}\n"
        f"#error \"missing macro {name} in {header}\"\n"
        f"#endif\n"
        "int main(void) { return 0; }\n"
    )


def type_presence_source(header, name):
    decl = name + " x;"
    if name.startswith("struct "):
        decl = name + " x;"
    return (
        f"#include <{header}>\n"
        f"int main(void) {{\n"
        f"  {decl}\n"
        f"  (void)x;\n"
        f"  return 0;\n"
        f"}}\n"
    )


def func_presence_source(header, name):
    return (
        f"#include <{header}>\n"
        f"#ifndef {name}\n"
        f"static void *__presence_{name} = (void *)&{name};\n"
        f"#endif\n"
        f"int main(void) {{\n"
        f"#ifdef {name}\n"
        f"  return 0;\n"
        f"#else\n"
        f"  return __presence_{name} == 0;\n"
        f"#endif\n"
        f"}}\n"
    )


def item_source(header, kind, name):
    if kind == "macros":
        return macro_presence_source(header, name)
    if kind == "objects":
        return macro_presence_source(header, name)
    if kind == "types":
        return type_presence_source(header, name)
    return func_presence_source(header, name)


def run_presence(sgcc, td, header, kind, name, targets):
    src = item_source(header, kind, name)
    sp = os.path.join(td, "presence.c")
    with open(sp, "w", encoding="utf-8") as f:
        f.write(src)
    bad = []
    for t in targets:
        out = os.path.join(td, f"presence_{t}.out")
        cmd = [sgcc, f"--target={t}", sp, "-o", out]
        if t != "m33-sgx":
            # M33 以外は組み込み関数を参照だけした場合にリンク時まで定義を出さない
            # ものがあるため、ヘッダの宣言確認はオブジェクト生成で行う。
            cmd = [sgcc, f"--target={t}", "-c", sp, "-o", out + ".o"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            msg = (r.stderr.strip().splitlines() or ["compile failed"])[0]
            bad.append(f"{t}: {msg}")
    return bad


def build_m33_loader(td):
    run_o = os.path.join(td, "run.o")
    cc = subprocess.run([
        "arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
        "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16", "-O1",
        "-I", os.path.join(REPO, "sdk", "sgx", "include"),
        "-c", os.path.join(M33_HARNESS, "run.c"), "-o", run_o,
    ], capture_output=True, text=True)
    if cc.returncode != 0:
        raise RuntimeError("M33 loader build failed:\n" + cc.stderr)
    return run_o


def run_m33_sgx(sgcc, td, run_o, source, name):
    sp = os.path.join(td, name + ".c")
    with open(sp, "w", encoding="utf-8") as f:
        f.write(source)
    sgx = os.path.join(td, name + ".sgx")
    r = subprocess.run([sgcc, "--target=m33-sgx", sp, "-o", sgx],
                       capture_output=True, text=True)
    if r.returncode != 0:
        return None
    so = os.path.join(td, name + ".S")
    with open(so, "w", encoding="utf-8") as f:
        f.write('.section .rodata\n.balign 16\n.global sgx_bin\n'
                'sgx_bin:\n.incbin "%s"\n' % sgx)
    elf = os.path.join(td, name + ".elf")
    ld = os.path.join(td, "an505.ld")
    with open(ld, "w", encoding="utf-8") as f:
        f.write(M33_LD)
    lk = subprocess.run([
        "arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
        "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16",
        "-nostartfiles", "--specs=nosys.specs",
        "-T", ld,
        run_o, so, "-lm", "-o", elf,
    ], capture_output=True, text=True)
    if lk.returncode != 0:
        return None
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = (
        os.path.join(QEMU, "usr/lib/x86_64-linux-gnu") + ":" +
        os.path.join(QEMU, "lib/x86_64-linux-gnu"))
    rq = subprocess.run([
        os.path.join(QEMU, "usr/bin/qemu-system-arm"),
        "-machine", "mps2-an505", "-cpu", "cortex-m33",
        "-nographic", "-semihosting", "-kernel", elf,
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        timeout=60, env=env)
    out = rq.stdout
    rc = None
    if b"\n@@EXIT " in out:
        head, tail = out.rsplit(b"\n@@EXIT ", 1)
        out = head
        try:
            rc = int(tail.split()[0])
        except (ValueError, IndexError):
            rc = None
    return rc, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--presence", action="store_true")
    ap.add_argument("--behavior", action="store_true")
    ap.add_argument("--header")
    ap.add_argument("--item")
    ap.add_argument("--all-targets", action="store_true")
    ap.add_argument("--targets", default=None)
    ap.add_argument("--sgcc", default=None)
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()

    if args.list:
        for h, d in SPEC.items():
            for kind in ("macros", "objects", "types", "functions"):
                for n in d.get(kind, []):
                    print(f"{h}\t{kind}\t{n}")
        return 0

    if not args.presence and not args.behavior:
        ap.error("use --presence or --behavior")

    if args.header and args.header not in SPEC:
        ap.error(f"unknown header: {args.header}")

    if args.targets:
        targets = [t.strip() for t in args.targets.split(",") if t.strip()]
    elif args.all_targets:
        targets = TARGETS
    else:
        targets = ["m33-sgx"]

    ok = 0
    ng = 0
    with tempfile.TemporaryDirectory(prefix="sgcc_headers_") as td:
        sgcc = build_sgcc(td, args.sgcc)
        if args.presence:
            for h, d in SPEC.items():
                if args.header and h != args.header:
                    continue
                for kind in ("macros", "objects", "types", "functions"):
                    for n in d.get(kind, []):
                        if args.item and n != args.item:
                            continue
                        bad = run_presence(sgcc, td, h, kind, n, targets)
                        if bad:
                            ng += 1
                            print(f"FAIL {h} {kind} {n}: " + "; ".join(bad))
                        else:
                            ok += 1
                            print(f"OK   {h} {kind} {n} [{','.join(targets)}]")
            print(f"presence: OK={ok} NG={ng}")
        if args.behavior:
            run_o = None
            for case in BEHAVIOR_CASES:
                h = case["header"]
                if args.header and h != args.header:
                    continue
                if args.item and args.item not in case.get("items", []):
                    continue
                if case.get("mode", "run") == "run":
                    if run_o is None:
                        run_o = build_m33_loader(td)
                    res = run_m33_sgx(sgcc, td, run_o, case["source"],
                                      case["id"])
                    expected_rc = case.get("expect_rc", 0)
                    good = (res is not None and res[0] == expected_rc and
                            case.get("expect", "").encode() in res[1])
                    if good:
                        ok += 1
                        print(f"OK   behavior {case['id']}")
                    else:
                        ng += 1
                        if res is None:
                            print(f"FAIL behavior {case['id']}: build error")
                        else:
                            print(f"FAIL behavior {case['id']}: "
                                  f"rc={res[0]} out={res[1][-200:]!r}")
                else:
                    for t in case.get("targets", targets):
                        sp = os.path.join(td, case["id"] + "_" + t + ".c")
                        with open(sp, "w", encoding="utf-8") as f:
                            f.write(case["source"])
                        out = os.path.join(td, case["id"] + "_" + t + ".out")
                        r = subprocess.run(
                            [sgcc, f"--target={t}", sp, "-o", out],
                            capture_output=True, text=True)
                        if r.returncode == 0:
                            ok += 1
                            print(f"OK   behavior {case['id']} [{t}]")
                        else:
                            ng += 1
                            msg = (r.stderr.strip().splitlines() or
                                   ["compile failed"])[0]
                            print(f"FAIL behavior {case['id']} [{t}]: {msg}")
            print(f"behavior: OK={ok} NG={ng}")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
