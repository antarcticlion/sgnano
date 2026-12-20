#!/usr/bin/env python3
"""sgcc (自前 C99 コンパイラ Phase 1) のホスト単体テスト (ASan + UBSan + Thumb-2 逆アセンブル検証)。"""

import hostcc
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

import sgcc_elf_check as elfchk

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")

SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))


def verify_sgx_header_and_disasm(sgx_path, check, label):
    data = open(sgx_path, "rb").read()
    check(len(data) >= 84, f"{label}: size >= 84")
    magic, maj, mino, hdr_sz, link_base, img_sz, bss_sz, entry = struct.unpack_from("<IHHIIIII", data, 0)
    reloc_cnt, = struct.unpack_from("<I", data, 68)
    check(magic == 0x31584753, f"{label}: SGX magic")
    check(hdr_sz == 84, f"{label}: header_size == 84")
    check(link_base == 0, f"{label}: link_base == 0")
    check((entry & 1) == 1 and 84 <= (entry & ~1) < img_sz, f"{label}: valid Thumb entry 0x{entry:x}")
    check(len(data) == img_sz + reloc_cnt * 4, f"{label}: exact file size ({len(data)} == {img_sz}+{reloc_cnt}*4)")

    # 再配置オフセットが全て image 内かつ 4 バイト整列
    relocs_ok = True
    for i in range(reloc_cnt):
        off, = struct.unpack_from("<I", data, img_sz + i * 4)
        if (off & 3) != 0 or off + 4 > img_sz:
            relocs_ok = False
            break
    check(relocs_ok, f"{label}: all {reloc_cnt} relocations aligned & in-bounds")

    # arm-none-eabi-objdump があればコード領域の逆アセンブル確認
    code_start = entry & ~1
    r = subprocess.run(
        ["arm-none-eabi-objdump", "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb",
         f"--start-address={code_start}", f"--stop-address={min(img_sz, code_start + 512)}", sgx_path],
        capture_output=True, text=True,
    )
    if r.returncode == 0:
        # 生バイナリの逆アセンブルでは、ldr.w [pc, #...] の直後に埋め込んだ
        # リテラルプールの語も命令として読まれる。そこだけは除外して、
        # 実際の命令が UNDEFINED / UNPREDICTABLE でないことを確かめる。
        lines = r.stdout.splitlines()
        lit_ranges = []
        for line in lines:
            if "ldr" not in line or "[pc" not in line or "; 0x" not in line:
                continue
            m = re.search(r"; 0x([0-9a-fA-F]+)", line)
            if m:
                t = int(m.group(1), 16)
                lit_ranges.append((t, t + 4))
        clean = True
        for line in lines:
            if "UNDEFINED" not in line and "UNPREDICTABLE" not in line:
                continue
            m = re.match(r"\s*([0-9a-fA-F]+):", line)
            if not m:
                clean = False
                continue
            addr = int(m.group(1), 16)
            if not any(a <= addr < b for a, b in lit_ranges):
                clean = False
        check(clean, f"{label}: clean Thumb-2 disassembly")
        check("push\t{r4, lr}" in r.stdout, f"{label}: startup prologue present")


def main():
    ok = 0
    ng = 0

    def check(cond, name):
        nonlocal ok, ng
        if cond:
            ok += 1
        else:
            sys.stderr.write(f"FAIL: {name}\n")
            ng += 1

    with tempfile.TemporaryDirectory(prefix="sgcc_test_") as td:
        exe = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST",
            f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
            *SRCS, "-o", exe,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        # 1. --list-targets & --version
        r = subprocess.run([exe, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "m33-sgx" in r.stdout, "--list-targets shows m33-sgx")
        r = subprocess.run([exe, "--version"], capture_output=True, text=True)
        check(r.returncode == 0 and "sgcc" in r.stdout, "--version")

        # 2. 不明ターゲット拒否
        src_min = os.path.join(td, "min.c")
        with open(src_min, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        r = subprocess.run([exe, "--target=unknown-arch", src_min, "-o", os.path.join(td, "x.sgx")],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown target" in r.stderr, "rejects unknown target")

        # 3. プリプロセッサ (-E, #define, #ifdef, #include, 定義済みマクロ)
        hdr = os.path.join(td, "myhdr.h")
        with open(hdr, "w", encoding="utf-8") as f:
            f.write("#define MAGIC_VAL 42\n")
        src_pp = os.path.join(td, "pp.c")
        with open(src_pp, "w", encoding="utf-8") as f:
            f.write('#include "myhdr.h"\n'
                    '#ifdef __sgnano__\n'
                    'int x = MAGIC_VAL;\n'
                    '#else\n'
                    'int x = 0;\n'
                    '#endif\n')
        r = subprocess.run([exe, "-E", src_pp], capture_output=True, text=True)
        check(r.returncode == 0 and "int x = 42;" in r.stdout and "int x = 0;" not in r.stdout,
              "preprocessor #include/#define/#ifdef __sgnano__")

        # 4. 総合 C プログラムのコンパイル (再帰 fib + ループ + 配列 + ポインタ + 文字列 + puts/putint)
        src_full = os.path.join(td, "hello_fib.c")
        out_full = os.path.join(td, "hello_fib.sgx")
        with open(src_full, "w", encoding="utf-8") as f:
            f.write(r'''
#define N_FIB 10
int g_count = 3;
int g_arr[4];

int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}

int sum_args(int a, int b, int c, int d, int e) {
    return a + b + c + d + e;
}

int main(int argc, char **argv) {
    int i;
    int total = 0;
    for (int k = 0; k < 4; k++) {
        g_arr[k] = k * 10;
        total += g_arr[k];
    }
    int f = fib(N_FIB);
    int s = sum_args(1, 2, 3, 4, 5);
    puts("Hello from sgcc!");
    putint(f);
    putchar('\n');
    return (f == 55 && total == 60 && s == 15 && g_count == 3) ? 0 : 1;
}
''')
        r = subprocess.run([exe, src_full, "-o", out_full], capture_output=True, text=True)
        check(r.returncode == 0, f"compile hello_fib.c: {r.stderr}")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_full, check, "hello_fib.sgx")

        # 5. Phase 2 総合テスト (struct/union/enum/typedef/switch/goto/cast/func-ptr/init)
        src_p2 = os.path.join(td, "phase2.c")
        out_p2 = os.path.join(td, "phase2.sgx")
        with open(src_p2, "w", encoding="utf-8") as f:
            f.write(r'''
typedef int i32;
enum Kind { K_A = 1, K_B, K_C = 10 };
typedef struct Point { i32 x; i32 y; } Point;
union U { i32 i; unsigned char b[4]; };

i32 add2(i32 a, i32 b) { return a + b; }
i32 (*g_fp)(i32, i32) = add2;
Point g_pt = { 3, 4 };
int g_nums[] = { 10, 20, 30 };

int main(void) {
    Point p = { .x = 5, .y = 6 };
    Point *pp = &p;
    int r = pp->x + p.y + g_pt.x + g_nums[2];
    switch (K_B) {
    case K_A: r = 0; break;
    case K_B: r += (int)(unsigned char)257; break;
    default: r = -1; break;
    }
    i32 (*fp)(i32, i32) = g_fp;
    r += fp(1, 2);
    if (r > 0) goto done;
    return 1;
done:
    return (r == 48) ? 0 : 1;
}
''')
        r = subprocess.run([exe, src_p2, "-o", out_p2], capture_output=True, text=True)
        check(r.returncode == 0, f"compile phase2.c: {r.stderr}")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_p2, check, "phase2.sgx")

        # 6. Phase 3 総合テスト (関数マクロ/#/##/可変引数/#if/#elif/<stdio.h>/<stdlib.h>/<string.h>)
        src_p3 = os.path.join(td, "phase3.c")
        out_p3 = os.path.join(td, "phase3.sgx")
        with open(src_p3, "w", encoding="utf-8") as f:
            f.write(r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#define ADD(a, b) ((a) + (b))
#define STR(x) #x
#define CAT(a, b) a ## b
#define VER 3

#if VER == 2
int g_ver = 2;
#elif VER == 3 && defined(__sgnano__)
int g_ver = 3;
#else
int g_ver = 0;
#endif

int main(void) {
    int CAT(my_, val) = ADD(10, 32);
    const char *s = STR(hello_macro);
    printf("ver=%d val=%d s=%s len=%d\n", g_ver, my_val, s, (int)strlen(s));
    int *p = (int *)malloc(16);
    if (p) { p[0] = my_val; free(p); }
    return (g_ver == 3 && my_val == 42 && strcmp(s, "hello_macro") == 0) ? 0 : 1;
}
''')
        r = subprocess.run([exe, src_p3, "-o", out_p3], capture_output=True, text=True)
        check(r.returncode == 0, f"compile phase3.c: {r.stderr}")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_p3, check, "phase3.sgx")

        # 7. 未定義シンボルエラー検出
        src_err = os.path.join(td, "err.c")
        with open(src_err, "w", encoding="utf-8") as f:
            f.write("int main(void) { return no_such_func(); }\n")
        r = subprocess.run([exe, src_err, "-o", os.path.join(td, "err.sgx")], capture_output=True, text=True)
        check(r.returncode == 1 and "undefined reference" in r.stderr, "undefined reference error")

        # 8. Phase 4: float/double FPU + 複合リテラル + 指定初期化 + 匿名 struct/union + 文式 + sprintf/strncpy/fabs
        src_p4 = os.path.join(td, "phase4.c")
        out_p4 = os.path.join(td, "phase4.sgx")
        with open(src_p4, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdio.h>
#include <string.h>
#include <math.h>
#line 100 "virtual_p4.c"

struct AnonBox {
    int a;
    union { int b1; int b2; };
    struct { union { struct { int c; }; }; };
};
struct Pt { int x; int y; };
struct Pt g_pt = (struct Pt){ .y = 20, .x = 10 };
int g_arr[6] = { [4] = 40, [1] = 10, 20 };

void qual_arr(int x[const 5]) { x[0] = 1; }
int f_decl(int a), g_decl(int a);

double fcalc(double x, float y) {
    double z = (x + y) * 2.0 - x / 2.0;
    return -fabs(z);
}

/* 2026-12-14: double は倍精度の表（DCP）、float は FPv5-SP の命令のまま */
float ffcalc(float x, float y) {
    float z = (x + y) * 2.0f - x / 2.0f;
    if (z < 1.0f) z = -z;
    return z + (float)(int)z;
}

int main(void) {
    struct AnonBox bx;
    bx.a = 1; bx.b1 = 2; bx.c = 3;
    if (bx.b2 != 2 || bx.c != 3) return 1;
    if (g_pt.x != 10 || g_pt.y != 20) return 2;
    if (g_arr[1] != 10 || g_arr[2] != 20 || g_arr[4] != 40) return 3;
    int sv = ({ int t = 7; t * 6; });
    if (sv != 42) return 4;
    struct Pt lp = (struct Pt){ .x = 3, .y = 4 };
    if (lp.x + lp.y != 7) return 5;
    double d = fcalc(4.0, 1.5f);
    if (!(d < -8.0 && d > -10.0)) return 6;
    if ((int)d != -9) return 7;
    char buf[32];
    sprintf(buf, "ok=%d", sv);
    char dst[16];
    strncpy(dst, buf, 10);
    if (strcmp(dst, "ok=42") != 0) return 8;
    if ("\101"[0] != 'A') return 9;
    if (!__builtin_expect(sv == 42, 1)) return 10;
    return 0;
}
""")
        r = subprocess.run([exe, "-O0", src_p4, "-o", out_p4], capture_output=True, text=True)
        check(r.returncode == 0, f"compile phase4.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_p4, check, "phase4.sgx")
            with open(out_p4, "rb") as f:
                raw_p4 = f.read()
            hdr_sz, img_sz = struct.unpack_from("<II", raw_p4, 8), None
            # arm-none-eabi-objdump で FPU 命令エンコードを検証
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                img_size = struct.unpack_from("<I", raw_p4, 16)[0]
                code_bin = os.path.join(td, "p4_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw_p4[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                asm_txt = dr.stdout
                for mnem in ("vadd.f32", "vsub.f32", "vmul.f32", "vdiv.f32", "vneg.f32", "vcmp.f32", "vcvt.s32.f32", "vabs.f32"):
                    check(mnem in asm_txt, f"phase4.sgx disasm contains {mnem}")
                # double: 倍精度の表を BLX r12 で呼び、値は LDRD / STRD で 8 バイトずつ読み書き
                for mnem in ("blx\tip", "ldrd\t", "strd\t"):
                    check(mnem in asm_txt, f"phase4.sgx disasm contains {mnem.strip()} (double)")

        # 9. Phase 5: __attribute__ + _Generic + 関数ポインタ返却関数 + fopen/fread/fwrite/fprintf + strcat/strchr + sin/cos + マクロ再スキャン + 範囲/連鎖指定初期化
        src_p5 = os.path.join(td, "phase5.c")
        out_p5 = os.path.join(td, "phase5.sgx")
        with open(src_p5, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdio.h>
#include <string.h>
#include <math.h>

#define CAT2(a, b) a##b
#define CAT(a, b) CAT2(a, b)
#define AB(x) CAT(x, y)
#define Q(A, B) A##B+

typedef struct __attribute__((packed)) { int a; int b; } P5Pair;
struct Outer { P5Pair p; int tail; };

int sub_fn(int a, int b) { return a - b; }
int (*pick_fn(int k))(int, int) { return k ? sub_fn : (int (*)(int, int))0; }

int g_rng[4] = { [0 ... 2] = 7, [3] = 9 };
struct Outer g_out = { .p.b = 55 };

int main(void) {
    int xy = 42;
    if (CAT(A, B)(x) != 42) return 1;
    if (60 Q(+,) 3 != 63) return 2;
    if ((*pick_fn(1))(10, 10) != 0) return 3;
    int g = _Generic(xy, char: 1, int: 20, default: 99);
    if (g != 20) return 4;
    if (g_rng[0] != 7 || g_rng[2] != 7 || g_rng[3] != 9) return 5;
    if (g_out.p.b != 55) return 6;
    char s[32];
    strcpy(s, "sg");
    strcat(s, "nano");
    if (strncmp(s, "sgnano", 6) != 0) return 7;
    if (strchr(s, 'n') != s + 2 || strrchr(s, 'n') != s + 4) return 8;
    double sv = sin(1.57079633);
    if (!(sv > 0.99 && sv < 1.01)) return 9;
    fprintf(stdout, "P5_OK\n");
    return 0;
}
""")
        r = subprocess.run([exe, src_p5, "-o", out_p5], capture_output=True, text=True)
        check(r.returncode == 0, f"compile phase5.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_p5, check, "phase5.sgx")

        # 10. 標準ヘッダ 19 本総合テスト (errno/float/inttypes/time/signal/setjmp/iso646 + stdlib/string/math/stdio 拡充)
        src_hdr = os.path.join(td, "stdhdr.c")
        out_hdr = os.path.join(td, "stdhdr.sgx")
        with open(src_hdr, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <limits.h>
#include <ctype.h>
#include <assert.h>
#include <stdarg.h>
#include <math.h>
#include <wchar.h>
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <time.h>
#include <signal.h>
#include <setjmp.h>
#include <iso646.h>

static int g_sig_got = 0;
static void on_sig(int s) { g_sig_got = s; }
static int cmp_int(const void *a, const void *b) {
    return *(const int *)a - *(const int *)b;
}

static jmp_buf g_jb;
static void jump_back(int v) { longjmp(g_jb, v); }

int main(void) {
    errno = EINVAL;
    if (errno not_eq EINVAL or not (1 and 1)) return 1;
    if (FLT_RADIX != 2 || DBL_DIG < 6) return 2;
    char buf[64];
    int32_t v32 = 12345;
    snprintf(buf, sizeof(buf), "%" PRId32, v32);
    if (strcmp(buf, "12345") != 0) return 3;
    if (atoi("-42") != -42 || strtol("0x1a", NULL, 0) != 26) return 4;
    int arr[5] = { 50, 10, 40, 20, 30 };
    qsort(arr, 5, sizeof(int), cmp_int);
    if (arr[0] != 10 || arr[4] != 50) return 5;
    int key = 30;
    int *found = (int *)bsearch(&key, arr, 5, sizeof(int), cmp_int);
    if (!found || *found != 30) return 6;
    char *p = (char *)malloc(8);
    strcpy(p, "abc");
    p = (char *)realloc(p, 32);
    strcat(p, "def");
    if (strcmp(p, "abcdef") != 0) return 7;
    free(p);
    char mm[16];
    strcpy(mm, "abcdef");
    memmove(mm + 2, mm, 4);
    if (strncmp(mm, "ababcd", 6) != 0) return 8;
    if (!strstr(mm, "bcd") || !isxdigit('F') || !ispunct('!')) return 9;
    double sq = sqrt(25.0);
    if (fabs(sq - 5.0) > 0.001) return 10;
    if (floor(2.7) != 2.0 || ceil(2.1) != 3.0) return 11;
    if (fabs(pow(2.0, 3.0) - 8.0) > 0.05) return 12;
    signal(SIGINT, on_sig);
    raise(SIGINT);
    if (g_sig_got != SIGINT) return 13;
    int jr = setjmp(g_jb);
    if (jr == 0) jump_back(77);
    if (jr != 77) return 14;
    clock_t t0 = clock();
    (void)t0;
    assert(1);
    printf("STDHDR_PASS jr=%d sq=%d\n", jr, (int)sq);
    return 0;
}
""")
        r = subprocess.run([exe, "-O0", src_hdr, "-o", out_hdr], capture_output=True, text=True)
        check(r.returncode == 0, f"compile stdhdr.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_hdr, check, "stdhdr.sgx")
            with open(out_hdr, "rb") as f:
                raw_h = f.read()
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                img_size = struct.unpack_from("<I", raw_h, 16)[0]
                code_bin = os.path.join(td, "hdr_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw_h[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                check("vsqrt.f32" in dr.stdout, "stdhdr.sgx disasm contains vsqrt.f32")

        # 11. C99 標準ヘッダ全 24 本コンプリートテスト (locale/fenv/wctype/wchar UTF-8/complex/tgmath)
        src_c99 = os.path.join(td, "all24.c")
        out_c99 = os.path.join(td, "all24.sgx")
        with open(src_c99, "w", encoding="utf-8") as f:
            f.write(r"""
#include <assert.h>
#include <complex.h>
#include <ctype.h>
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <inttypes.h>
#include <iso646.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tgmath.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

int main(void) {
    char *loc = setlocale(LC_ALL, "C");
    if (!loc || loc[0] != 'C') return 1;
    struct lconv *lc = localeconv();
    if (!lc || lc->decimal_point[0] != '.') return 2;

    fenv_t fe;
    fegetenv(&fe);
    feclearexcept(FE_ALL_EXCEPT);
    feraiseexcept(FE_INEXACT);
    if (!fetestexcept(FE_INEXACT)) return 3;
    feclearexcept(FE_INEXACT);
    if (fesetround(FE_TOWARDZERO) != 0 || fegetround() != FE_TOWARDZERO) return 4;
    fesetenv(&fe);

    // UTF-8 "あ" (0xE3 0x81 0x82) <-> U+3042
    const char *u8 = "\xE3\x81\x82";
    wchar_t wc = 0;
    mbstate_t st = {0};
    if (mbrtowc(&wc, u8, 3, &st) != 3 || wc != 0x3042) return 5;
    char out[8];
    if (wcrtomb(out, wc, &st) != 3) return 6;
    if ((unsigned char)out[0] != 0xE3 || (unsigned char)out[1] != 0x81 || (unsigned char)out[2] != 0x82) return 7;
    if (!iswdigit('7') || towupper('a') != 'A') return 8;

    complex z = CMPLX(3.0, 4.0);
    double mag = cabs(z);
    if (fabs(mag - 5.0) > 0.001) return 9;
    complex zc = conj(z);
    if (fabs(cimag(zc) + 4.0) > 0.001) return 10;
    if (fabs(tg_sqrt(16.0) - 4.0) > 0.001) return 11;

    printf("ALL24_PASS wc=0x%x mag=%d\n", (unsigned)wc, (int)mag);
    return 0;
}
""")
        r = subprocess.run([exe, "-O0", src_c99, "-o", out_c99], capture_output=True, text=True)
        check(r.returncode == 0, f"compile all24.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_c99, check, "all24.sgx")
            with open(out_c99, "rb") as f:
                raw_24 = f.read()
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                img_size = struct.unpack_from("<I", raw_24, 16)[0]
                code_bin = os.path.join(td, "c99_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw_24[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                check("vmrs\tr0, fpscr" in dr.stdout, "all24.sgx disasm contains vmrs r0, fpscr")
                check("vmsr\tfpscr, r0" in dr.stdout, "all24.sgx disasm contains vmsr fpscr, r0")

        # 12. C99 Unicode (UTF-8) 識別子テスト（漢字・ひらがな・カタカナ・ハングル・ギリシャ文字）
        src_u8 = os.path.join(td, "unicode_id.c")
        out_u8 = os.path.join(td, "unicode_id.sgx")
        with open(src_u8, "w", encoding="utf-8") as f:
            f.write("""#include <stdio.h>
#define 最大値(가, 나) ((가) > (나) ? (가) : (나))
typedef int 整数;
struct 座標 { 整数 横; 整数 縦; };
static 整数 足し算(整数 甲, 整数 乙) { return 甲 + 乙; }
static 整数 더하기(整数 첫째, 整数 둘째) { return 첫째 + 둘째; }
int main(void) {
    struct 座標 点 = { .横 = 12, .縦 = 30 };
    整数 合計 = 足し算(点.横, 点.縦);
    整数 합계 = 더하기(10, 5);
    整数 大きい = 最大値(合計, 합계);
    double π = 3.14159;
    if (合計 != 42 || 합계 != 15 || 大きい != 42 || (int)π != 3) return 1;
    printf("UTF8_ID_PASS %d %d\\n", 合計, 합계);
    return 0;
}
""")
        r = subprocess.run([exe, src_u8, "-o", out_u8], capture_output=True, text=True)
        check(r.returncode == 0, f"compile unicode_id.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_u8, check, "unicode_id.sgx")
        # 全角空白 (U+3000) は識別子として拒否されること
        src_fw = os.path.join(td, "fwspace.c")
        with open(src_fw, "w", encoding="utf-8") as f:
            f.write("int\u3000x = 1;\nint main(void){return 0;}\n")
        r = subprocess.run([exe, src_fw, "-o", os.path.join(td, "fw.sgx")], capture_output=True, text=True)
        check(r.returncode == 1, "fullwidth space U+3000 rejected as non-identifier")

        # 13. 倍精度 DCP の表（<math.h>）と可変長引数（va_start / va_arg(double)）
        src_dcp = os.path.join(td, "dcp_math.c")
        out_dcp = os.path.join(td, "dcp_math.sgx")
        with open(src_dcp, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdio.h>
#include <stdarg.h>
#include <math.h>

static double vsum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    double s = 0.0;
    for (int i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}
int main(void) {
    double r = sin(0.5) + cos(0.5) + exp(1.0) + log(2.0) + pow(2.0, 3.0)
             + atan2(1.0, 2.0) + floor(-1.5) + ceil(1.2) + fmod(5.5, 2.0)
             + (double)sinf(0.5f) + hypot(3.0, 4.0) + cbrt(27.0) + log10(100.0)
             + log2(8.0) + tan(0.1) + asin(0.2) + acos(0.2) + atan(0.3)
             + trunc(2.9) + round(2.9) + ldexp(1.5, 2) + copysign(2.0, -1.0);
    double v = vsum(3, 1.5, 2.25, 4.0);
    printf("%g %g\n", r, v);
    return 0;
}
""")
        r = subprocess.run([exe, src_dcp, "-o", out_dcp], capture_output=True, text=True)
        check(r.returncode == 0, f"compile dcp_math.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_dcp, check, "dcp_math.sgx")
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                raw = open(out_dcp, "rb").read()
                img_size = struct.unpack_from("<I", raw, 16)[0]
                code_bin = os.path.join(td, "dcp_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                check("bx\tip" in dr.stdout, "dcp_math.sgx has math table tail-jump stub")
                check("addw\tr0, r7, #28" in dr.stdout, "va_start loads variadic pointer from r7")

        # 14. 64 ビット整数 long long（演算・シフト・除算・可変長引数）
        src_ll = os.path.join(td, "ll64.c")
        out_ll = os.path.join(td, "ll64.sgx")
        with open(src_ll, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdio.h>
#include <stdarg.h>
long long g_shift = 1LL << 40;
static long long add64(long long a, long long b) { return a + b; }
static long long mul64(long long a, long long b) { return a * b; }
static long long sdiv64(long long a, long long b) { return a / b; }
static unsigned long long udiv64(unsigned long long a, unsigned long long b) { return a / b; }
static long long shl64(long long a, int n) { return a << n; }
static long long sar64(long long a, int n) { return a >> n; }
static long long vsum64(int n, ...) {
    va_list ap;
    va_start(ap, n);
    long long s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, long long);
    va_end(ap);
    return s;
}
int main(void) {
    long long a = 123456789012345LL;
    long long b = 987654321098765LL;
    unsigned long long u = 0xFEDCBA9876543210ULL;
    long long r = add64(a, b) + mul64(a, 3) + sdiv64(b, 1000)
                + (long long)udiv64(u, 0x100000000ULL) + shl64(1, 40)
                + sar64(-100LL, 2) + vsum64(2, 10000000000LL, 5LL) + g_shift;
    printf("%lld %llx\n", r, u);
    return (int)(r & 1);
}
""")
        r = subprocess.run([exe, src_ll, "-o", out_ll], capture_output=True, text=True)
        check(r.returncode == 0, f"compile ll64.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_ll, check, "ll64.sgx")
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                raw = open(out_ll, "rb").read()
                img_size = struct.unpack_from("<I", raw, 16)[0]
                code_bin = os.path.join(td, "ll64_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                for mnem in ("umull\t", "mla\t", "adcs\t", "sbcs\t", "umull", "asrs.w"):
                    check(mnem in dr.stdout, f"ll64.sgx disasm contains {mnem.strip()}")

        # 15. 大きな関数でもシンボルの絶対アドレス読み込みが壊れない（リテラルプールの範囲）
        src_big = os.path.join(td, "bigfunc.c")
        out_big = os.path.join(td, "bigfunc.sgx")
        with open(src_big, "w", encoding="utf-8") as f:
            f.write('int use_lit(const char *s) { return s[0]; }\n')
            f.write('int main(void) {\n    const char *s = "BIG_FUNC_LITERAL_MARKER";\n    int x = 0;\n')
            for _ in range(700):
                f.write("    x += 1;\n")
            f.write("    return use_lit(s) + x - x;\n}\n")
        r = subprocess.run([exe, "-O0", src_big, "-o", out_big], capture_output=True, text=True)
        check(r.returncode == 0, f"compile bigfunc.c (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_big, check, "bigfunc.sgx")
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                raw = open(out_big, "rb").read()
                img_size = struct.unpack_from("<I", raw, 16)[0]
                check(img_size > 6000, f"bigfunc.sgx code is large enough ({img_size} bytes)")
                code_bin = os.path.join(td, "big_code.bin")
                with open(code_bin, "wb") as f:
                    f.write(raw[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", code_bin],
                    capture_output=True, text=True,
                )
                check("ldr.w\tr0, [pc, #4]" in dr.stdout,
                      "bigfunc.sgx loads symbol address with nearby inline literal")

        # 16. x86 .COM（8086/186/286、FPU の有無）
        r = subprocess.run([exe, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "x86" in r.stdout, "--list-targets shows x86")
        src_x86 = os.path.join(td, "x86_core.c")
        with open(src_x86, "w", encoding="utf-8") as f:
            f.write(r"""
struct P { int a; int b; };
int g = 3;
long gl = 0x12345678L;
static long f(long a, long b) { return a / b; }
int main(void) {
    struct P p = { 1, 2 };
    long q = f(gl, 1000L);
    return (int)(q + p.a + (gl >> 16));
}
""")
        for cpu in ("8086", "186", "286"):
            out_com = os.path.join(td, f"x86_{cpu}.com")
            r = subprocess.run([exe, "--target=x86", f"--cpu={cpu}", "--fpu=none",
                                "-o", out_com, src_x86], capture_output=True, text=True)
            check(r.returncode == 0, f"compile x86 {cpu} .COM (stderr={r.stderr.strip()})")
            if r.returncode == 0:
                raw = open(out_com, "rb").read()
                check(raw[:2] == b"\x8c\xc8", f"x86 {cpu} .COM starts with mov ax,cs")
        src_shift = os.path.join(td, "x86_shift.c")
        with open(src_shift, "w", encoding="utf-8") as f:
            f.write("int main(void) { int x = 3; return x << 3; }\n")
        outs = {}
        for cpu in ("8086", "186"):
            out_com = os.path.join(td, f"x86s_{cpu}.com")
            r = subprocess.run([exe, "--target=x86", f"--cpu={cpu}", "--fpu=none",
                                "-o", out_com, src_shift], capture_output=True, text=True)
            check(r.returncode == 0, f"compile x86 shift {cpu}")
            outs[cpu] = out_com
        objdump = shutil.which("objdump")
        if objdump:
            def x86_disasm(path):
                raw = open(path, "rb").read()
                p = os.path.join(td, "x86_code.bin")
                with open(p, "wb") as f:
                    f.write(raw)
                rr = subprocess.run([objdump, "-D", "-b", "binary", "-m", "i8086",
                                     "-M", "intel", p], capture_output=True, text=True)
                return rr.stdout
            d86 = x86_disasm(outs["8086"])
            d186 = x86_disasm(outs["186"])
            check("shl" in d86 and ",cl" in d86, "8086 shift uses CL")
            check("shl" in d186 and ",0x3" in d186, "186 shift uses immediate form")
        src_fp = os.path.join(td, "x86_fp.c")
        with open(src_fp, "w", encoding="utf-8") as f:
            f.write("double d = 1.5;\nint main(void) { double x = d * 2.0; return (int)x; }\n")
        out_fp = os.path.join(td, "x86_fp.com")
        r = subprocess.run([exe, "--target=x86", "--cpu=8086", "--fpu=none",
                            "-o", out_fp, src_fp], capture_output=True, text=True)
        check(r.returncode == 0,
              "x86 float without FPU compiles via software floating point")
        r = subprocess.run([exe, "--target=x86", "--cpu=286", "--fpu=287",
                            "-o", out_fp, src_fp], capture_output=True, text=True)
        check(r.returncode == 0, f"x86 double with 287 compiles (stderr={r.stderr.strip()})")
        r = subprocess.run([exe, "--target=x86", "--cpu=386", "-o", out_fp, src_x86],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown cpu" in r.stderr.lower(),
              "x86 rejects CPU newer than 286")
        r = subprocess.run([exe, "--target=x86", "--fpu=387", "-o", out_fp, src_x86],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown fpu" in r.stderr.lower(),
              "x86 rejects unknown FPU")

        # 16b. M33 の ELF オブジェクト出力（-c）
        def compile_m33_obj(name, source, opt="-O0"):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([exe, "--target=m33-sgx", opt, "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name}: -c rc={rr.returncode} err={rr.stderr.strip()}")
            return src, obj

        m33_obj_src = r"""
int gdata = 7;
int gbss;
int *gp = &gdata;
static int sdata = 3;
const char *title = "TITLE";
const char msg[] = "hi";
int add(int a, int b) { return a + b + gbss; }
int use(int x) { return add(x, gdata) + msg[0] + title[0]; }
int main(void) { return use(4) + *gp; }
"""
        _, obj_m33 = compile_m33_obj("obj_m33", m33_obj_src)
        if os.path.exists(obj_m33):
            try:
                o = elfchk.load(obj_m33)
                check(o["endian"] == "little" and o["header"]["type"] == 1 and
                      o["header"]["machine"] == 40 and
                      o["header"]["flags"] == 0x05000000,
                      "M33 object: ELF32 little-endian ET_REL EM_ARM EABI5")
                check(all(k in o["section"] for k in
                          (".text", ".data", ".rodata", ".bss", ".rela.text",
                           ".symtab", ".strtab", ".shstrtab")) and
                      o["section"][".bss"]["type"] == 8,
                      "M33 object: .text/.data/.rodata/.bss/.rela.text/.symtab")
                syms = elfchk.symbols_by_name(o)
                check(len(syms) == len(o["symbols"]) - 1,
                      "M33 object: symbol names are unique")
                check(syms.get("add", {}).get("bind") == 1 and
                      syms.get("add", {}).get("type") == 2 and
                      syms.get("add", {}).get("value", 0) & 1 and
                      syms.get("use", {}).get("type") == 2 and
                      syms.get("use", {}).get("value", 0) & 1,
                      "M33 object: function symbols have Thumb bit set")
                check(syms.get("main", {}).get("type") == 2 and
                      syms.get("main", {}).get("value", 0) & 1 and
                      syms.get("_sgcc_start", {}).get("bind") == 1 and
                      syms.get("_sgcc_start", {}).get("value", 0) & 1,
                      "M33 object: main and _sgcc_start are odd Thumb FUNC symbols")
                check(syms.get("gdata", {}).get("sec") == ".data" and
                      syms.get("gbss", {}).get("sec") == ".bss" and
                      syms.get("sdata", {}).get("bind") == 0 and
                      syms.get("gp", {}).get("sec") == ".data",
                      "M33 object: data/bss local and global symbols")
                check(syms.get("stdin", {}).get("bind") == 2 and
                      syms.get("stdin", {}).get("sec") == ".bss" and
                      syms.get("puts", {}).get("bind") == 2 and
                      syms.get("puts", {}).get("type") == 2 and
                      syms.get("puts", {}).get("sec") == ".text",
                      "M33 object: per-object runtime symbols are WEAK")
                rel_text = o["relas"].get(".text", [])
                text_sz = o["section"][".text"]["size"]
                check(len(rel_text) >= 4 and
                      all(r["type"] in (2, 10, 30, 51) for r in rel_text) and
                      all(0 <= r["offset"] < text_sz for r in rel_text),
                      f"M33 object: .text relocation types/offsets valid ({len(rel_text)})")
                check(any(r["sym_name"] == "main" and r["type"] == 10
                          for r in rel_text) and
                      any(r["sym_name"] == "add" and r["type"] == 10
                          for r in rel_text) and
                      any(r["sym_name"] == "gdata" and r["type"] == 2
                          for r in rel_text),
                      "M33 object: BL relocations to main/add, ABS32 to gdata")
                rel_data = o["relas"].get(".data", [])
                data_sz = o["section"][".data"]["size"]
                check(len(rel_data) >= 2 and
                      all(r["type"] == 2 and 0 <= r["offset"] < data_sz
                          for r in rel_data) and
                      any(r["sym_name"] == "gdata" for r in rel_data) and
                      any(r["sym_name"].startswith(".Lstr") for r in rel_data),
                      "M33 object: .data ABS32 relocations to gdata and .Lstr")
                all_names = {x["name"] for x in o["symbols"]}
                for r in rel_text + rel_data:
                    if r["sym_name"] not in all_names:
                        check(False, f"M33 object: relocation symbol {r['sym_name']} missing")
                        break
            except ValueError as e:
                check(False, f"M33 object: parse failed ({e})")

        _, obj_m33_lib = compile_m33_obj(
            "obj_m33_lib", "int mul(int a, int b) { return a * b; }\n")
        if os.path.exists(obj_m33_lib):
            try:
                ol = elfchk.load(obj_m33_lib)
                sl = elfchk.symbols_by_name(ol)
                check(".text" in ol["section"] and "main" not in sl and
                      "_sgcc_start" not in sl and
                      sl.get("mul", {}).get("type") == 2 and
                      (sl.get("mul", {}).get("value", 0) & 1),
                      "M33 library object has no main/startup and defines Thumb mul")
                check(not any(x["name"] == "main" for x in ol["symbols"]),
                      "M33 library object has no undefined main")
            except ValueError as e:
                check(False, f"M33 library object: parse failed ({e})")

        _, obj_m33_ext = compile_m33_obj(
            "obj_m33_ext",
            "extern int extf(int);\nint callit(int x) { return extf(x); }\n")
        if os.path.exists(obj_m33_ext):
            try:
                oe = elfchk.load(obj_m33_ext)
                se = elfchk.symbols_by_name(oe)
                re_text = oe["relas"].get(".text", [])
                check(se.get("extf", {}).get("sec") == "UND" and
                      se.get("extf", {}).get("bind") == 1 and
                      any(r["sym_name"] == "extf" and r["type"] == 10 for r in re_text),
                      "M33 object: external function call is R_ARM_THM_CALL to UND")
            except ValueError as e:
                check(False, f"M33 external object: parse failed ({e})")

        def_src_m33 = os.path.join(td, "obj_default_m33.c")
        with open(def_src_m33, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        rr = subprocess.run([exe, "--target=m33-sgx", "-c", def_src_m33], cwd=td,
                            capture_output=True, text=True)
        check(rr.returncode == 0 and
              os.path.exists(os.path.join(td, "obj_default_m33.o")),
              "-c default output is <input>.o on M33")

        # 16c. M33 の ELF オブジェクトリンク・-Map・-d・-T
        compile_m33_obj(
            "m33_lib_link",
            "int gbss;\nint gl = 3;\n"
            "int add(int a, int b) { return a + b + gbss; }\n")
        compile_m33_obj(
            "m33_main_link",
            "extern int gbss;\nextern int gl;\nint add(int, int);\n"
            "const char *title = \"M33LINK\";\n"
            "int main(void) { gbss = 4; return add(1, 2) + title[0]; }\n")
        lib_o = os.path.join(td, "m33_lib_link.o")
        main_o = os.path.join(td, "m33_main_link.o")
        linked_sgx = os.path.join(td, "m33_linked.sgx")
        lmap = os.path.join(td, "m33_linked.map")
        ldis = os.path.join(td, "m33_linked.dis")
        rr = subprocess.run([exe, "--target=m33-sgx", lib_o, main_o, "-o", linked_sgx,
                             "-Map", lmap, "--disasm-out", ldis],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(linked_sgx),
              f"M33 object link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(linked_sgx):
            raw = open(linked_sgx, "rb").read()
            if len(raw) >= 84:
                reloc_cnt = struct.unpack_from("<I", raw, 68)[0]
                magic, maj, mino, hsz, lb, image_sz, bss_sz, entry = \
                    struct.unpack_from("<IHHIIIII", raw, 0)
                check(magic == 0x31584753 and maj == 5 and hsz == 84 and
                      lb == 0 and entry >= 84 and entry < image_sz and
                      (entry & 1) == 1 and
                      len(raw) == image_sz + reloc_cnt * 4,
                      f"M33 linked: SGX header and file size (entry=0x{entry:x})")
                roffs = [struct.unpack_from("<I", raw, image_sz + i * 4)[0]
                         for i in range(reloc_cnt)]
                check(reloc_cnt > 0 and all((x & 3) == 0 and x + 4 <= image_sz
                                            for x in roffs) and
                      24 in roffs,
                      "M33 linked: SGX relocation sites aligned/in-bounds + header.entry")
            else:
                check(False, "M33 linked: file too short")
        if os.path.exists(lmap):
            mtxt = open(lmap, encoding="utf-8", errors="replace").read()
            check("sgcc M33 link map" in mtxt and "sections:" in mtxt and
                  "symbols:" in mtxt and "add" in mtxt and "main" in mtxt and
                  ".text" in mtxt and ".bss" in mtxt,
                  "M33 linked: -Map has sections and symbols")
        else:
            check(False, "M33 linked: -Map file missing")
        if os.path.exists(ldis):
            dtxt = open(ldis, encoding="utf-8", errors="replace").read()
            check("; sgcc M33 linked disassembly" in dtxt and "main:" in dtxt and
                  "add:" in dtxt and "bx" in dtxt.lower(),
                  "M33 linked: --disasm-out has labels and instructions")
        else:
            check(False, "M33 linked: --disasm-out file missing")

        # 混在（.c + .o）と -T リンカースクリプト
        mix_sgx = os.path.join(td, "m33_mix.sgx")
        rr = subprocess.run([exe, "--target=m33-sgx", os.path.join(td, "m33_main_link.c"),
                             lib_o, "-o", mix_sgx],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(mix_sgx) and
              open(mix_sgx, "rb").read()[:4] == b"SGX1",
              f"M33 mixed .c/.o link: rc={rr.returncode} err={rr.stderr.strip()}")
        m33_obj_ld = os.path.join(td, "m33_obj.ld")
        with open(m33_obj_ld, "w", encoding="utf-8") as f:
            f.write(r"""
ENTRY(_sgcc_start)
MEMORY { img (rxw) : ORIGIN = 0x00000054, LENGTH = 0x4000 }
SECTIONS {
  .text 0x0400 : { *(.text) } > img
  .rodata 0x2000 : { *(.rodata .rodata.*) } > img
  .data 0x2100 : { *(.data) } > img
  .bss 0x2200 (NOLOAD) : { *(.bss .bss.*) } > img
  __link_magic = 0x4000;
}
""")
        m33_t_sgx = os.path.join(td, "m33_t.sgx")
        rr = subprocess.run([exe, "--target=m33-sgx", main_o, lib_o,
                             "-T", m33_obj_ld, "-o", m33_t_sgx],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(m33_t_sgx),
              f"M33 object link -T: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(m33_t_sgx):
            raw = open(m33_t_sgx, "rb").read()
            magic, maj, mino, hsz, lb, image_sz, bss_sz, entry = \
                struct.unpack_from("<IHHIIIII", raw, 0)
            check(magic == 0x31584753 and entry == 0x401 and
                  image_sz == 0x2200 and bss_sz > 0,
                  f"M33 object link -T layout/entry (entry=0x{entry:x}, img=0x{image_sz:x})")
        # -d: オブジェクトとリンク済み SGX
        rr = subprocess.run([exe, "-d", lib_o], capture_output=True, text=True)
        check(rr.returncode == 0 and
              "; sgcc M33 object disassembly:" in rr.stdout and
              "Disassembly of section .text" in rr.stdout and
              "add:" in rr.stdout and "R_ARM_ABS32" in rr.stdout,
              f"M33 -d object: rc={rr.returncode} err={rr.stderr.strip()}")
        rr = subprocess.run([exe, "-d", linked_sgx], capture_output=True, text=True)
        check(rr.returncode == 0 and
              "; sgcc M33 linked .sgx disassembly:" in rr.stdout and
              "bx" in rr.stdout.lower(),
              f"M33 -d linked: rc={rr.returncode} err={rr.stderr.strip()}")
        # エラー: 重複・未定義・main なし
        compile_m33_obj("m33_dup1", "int dupm(void) { return 1; }\n")
        compile_m33_obj("m33_dup2", "int dupm(void) { return 2; }\n")
        rr = subprocess.run([exe, "--target=m33-sgx",
                             os.path.join(td, "m33_dup1.o"),
                             os.path.join(td, "m33_dup2.o"),
                             "-o", os.path.join(td, "dup.sgx")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "duplicate symbol 'dupm'" in rr.stderr,
              f"M33 link duplicate rejected: {rr.stderr.strip()}")
        rr = subprocess.run([exe, "--target=m33-sgx",
                             os.path.join(td, "m33_dup1.o"),
                             "-o", os.path.join(td, "nomain.sgx")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "main()" in rr.stderr,
              f"M33 link missing main rejected: {rr.stderr.strip()}")
        compile_m33_obj("m33_undef",
                        "extern int missing_fn(int);\nint f(void){return missing_fn(1);}\n")
        rr = subprocess.run([exe, "--target=m33-sgx", main_o, lib_o,
                             os.path.join(td, "m33_undef.o"),
                             "-o", os.path.join(td, "undef.sgx")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "undefined reference to 'missing_fn'" in rr.stderr,
              f"M33 link undefined rejected: {rr.stderr.strip()}")

        # 17. M33 インラインアセンブラ (asm / __asm__ volatile)
        src_asm = os.path.join(td, "m33_asm.c")
        out_asm = os.path.join(td, "m33_asm.sgx")
        with open(src_asm, "w", encoding="utf-8") as f:
            f.write(r"""
int gv = 7;
int helper(int x) { return x + 1; }
int main(void) {
    asm(".word 0x4d33a0a1");
    asm("ldr r0, =gv\n movs r1, #0x41\n str r1, [r0]");
    asm("movs r2, #3\n1: subs r2, #1\n bne 1b");
    asm("mrs r0, primask\n cpsid i\n msr primask, r0\n dsb\n isb\n nop\n svc #1\n wfi");
    asm("bl helper\n cbz r0, 2f\n movs r0, #1\n2: cbnz r1, 3f\n nop\n 3:");
    asm("add r0, r1, #0x100\n subs r4, r5, #1\n lsls r0, r1, #4\n sdiv r0, r1, r2\n rbit r2, r3\n sxtb r4, r5\n rev r0, r1\n umull r0, r1, r2, r3");
    asm("push {r4, r5, lr}\n pop {r4, r5, lr}");
    asm("ldrb r0, [r1, #4]!\n strb r0, [r1], #-1\n ldrh r2, [r1, r2, lsl #2]");
    asm("vmov s0, r0\n vadd.f32 s0, s0, s1\n vmov r1, s0");
    asm("ldr r0, =helper\n ldr r1, =gv\n .word helper\n .word gv");
    asm(".equ K, 5; .byte 0x41, 0x42\n .hword 0x1234\n .ascii \"Z\"\n .balign 2\n movs r3, #K");
    return gv;
}
""")
        r = subprocess.run([exe, "--target=m33-sgx", "-o", out_asm, src_asm],
                           capture_output=True, text=True)
        check(r.returncode == 0, f"compile M33 inline asm (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            verify_sgx_header_and_disasm(out_asm, check, "m33_asm.sgx")
            raw = open(out_asm, "rb").read()
            img_size = struct.unpack_from("<I", raw, 16)[0]
            check(bytes.fromhex("a1a0334d") in raw[84:img_size],
                  "M33 inline asm emits .word constant")
            objdump = shutil.which("arm-none-eabi-objdump")
            if objdump:
                asm_bin = os.path.join(td, "m33_asm_code.bin")
                with open(asm_bin, "wb") as f:
                    f.write(raw[84:img_size])
                dr = subprocess.run(
                    [objdump, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb", asm_bin],
                    capture_output=True, text=True,
                )
                dis = dr.stdout
                for needle in (
                    "movs\tr1, #65",
                    "mrs\tr0, PRIMASK",
                    "cpsid\ti",
                    "msr\tPRIMASK, r0",
                    "dsb\tsy",
                    "isb\tsy",
                    "svc\t1",
                    "wfi",
                    "bl\t",
                    "cbnz\tr0,",
                    "bne.w\t",
                    "add.w\tr0, r1, #256",
                    "subs.w\tr4, r5, #1",
                    "sdiv\tr0, r1, r2",
                    "rbit\tr2, r3",
                    "sxtb.w\tr4, r5",
                    "rev.w\tr0, r1",
                    "umull\tr0, r1, r2, r3",
                    "push\t{r4, r5, lr}",
                    "ldrb.w\tr0, [r1, #4]!",
                    "strb.w\tr0, [r1], #-1",
                    "ldrh.w\tr2, [r1, r2, lsl #2]",
                    "vmov\ts0, r0",
                    "vadd.f32\ts0, s0, s1",
                    "ldr.w\tr0, [pc, #4]",
                    "movs\tr3, #5",
                ):
                    check(needle in dis, f"M33 inline asm disasm contains {needle!r}")

        def m33_asm_error(name, source, needle):
            src = os.path.join(td, name + ".c")
            out = os.path.join(td, name + ".sgx")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([exe, "--target=m33-sgx", "-o", out, src],
                                capture_output=True, text=True)
            check(rr.returncode == 1 and needle in rr.stderr,
                  f"{name}: rejected with '{needle}' (rc={rr.returncode} stderr={rr.stderr.strip()})")

        m33_asm_error("m33_asm_bad_insn",
                      'int main(void) { asm("bogus r0"); return 0; }\n',
                      "M33 inline asm")
        m33_asm_error("m33_asm_bad_imm",
                      'int main(void) { asm("movs r0, #0x1234"); return 0; }\n',
                      "cannot be encoded")
        m33_asm_error("m33_asm_undef",
                      'int main(void) { asm("b nosuch"); return 0; }\n',
                      "undefined reference")
        m33_asm_error("m33_asm_dup_label",
                      'int main(void) { asm("dup: nop\\ndup: nop"); return 0; }\n',
                      "already defined")
        m33_asm_error("m33_asm_bad_local",
                      'int main(void) { asm("b 9f"); return 0; }\n',
                      "undefined local label")
        m33_asm_error("m33_asm_adr_ext",
                      'extern int ext; int main(void) { asm("adr r0, ext"); return 0; }\n',
                      "adr to external symbol")
        m33_asm_error("m33_asm_lower16",
                      'int main(void) { asm("movw r0, #:lower16:main"); return 0; }\n',
                      ":lower16:")
        m33_asm_error("m33_asm_operands",
                      'int main(void) { int x = 1; asm("nop" : : "r"(x)); return 0; }\n',
                      "operands (: ...) are not supported")

    print(f"test_sgcc: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
