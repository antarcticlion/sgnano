#!/usr/bin/env python3
"""sgcc の 68000（フラットイメージ、ベクタ表付き）ホスト試験（2026-12-15）。

    python3 scripts/test_sgcc_68000.py

ホストで作った sgcc で .bin を作り、scripts/host_cpu/run_m68k.c と
apps/lib/cpu/cpu68000.c で実行する。
"""
import hostcc
import os
import struct
import subprocess
import sys
import tempfile

import sgcc_elf_check as elfchk

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
CPU_DIR = os.path.join(REPO, "apps", "lib", "cpu")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c",
        "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))
RUNNER_SRC = os.path.join(HERE, "host_cpu", "run_m68k.c")
CPU_SRC = os.path.join(CPU_DIR, "cpu68000.c")


def verify_image(raw, label, check):
    check(len(raw) >= 0x100, f"{label}: has fixed vector table")
    if len(raw) < 0x100:
        return
    ssp, pc = struct.unpack_from(">II", raw, 0)
    trap = struct.unpack_from(">I", raw, 0xBC)[0]
    check(ssp == 0x000FF000, f"{label}: initial SSP is 0x000FF000 (got 0x{ssp:08x})")
    check(0x100 <= pc < len(raw), f"{label}: entry PC 0x{pc:08x} is inside the image")
    check(0x100 <= trap < len(raw), f"{label}: TRAP #15 vector 0x{trap:08x} is inside the image")
    check(pc % 2 == 0 and trap % 2 == 0, f"{label}: entry and trap addresses are even")


RUNTIME_SRC = r'''
#include <stdio.h>
#include <string.h>
void putint(int);

int main(void) {
    puts("hello");
    putchar('A'); putchar('\n');
    putint(-32768); putchar(' ');
    putint(32767); putchar(' ');
    putint(0); putchar('\n');
    putint(-2147483647 - 1); putchar(' ');
    putint(1234567890); putchar('\n');
    char buf[16];
    strcpy(buf, "abcdef");
    strncpy(buf + 2, "XY", 3);
    putint((int)strlen(buf)); putchar(' ');
    putint(strcmp(buf, "abXYef")); putchar(' ');
    putint(strcmp("abc", "abd") < 0); putchar('\n');
    char b2[8];
    memset(b2, 'm', 3); b2[3] = 0;
    putint(strcmp(b2, "mmm")); putchar(' ');
    putint(memcmp("abc", "abc", 3)); putchar(' ');
    putint(memcmp("abc", "abd", 3) < 0); putchar('\n');
    char b3[8];
    memcpy(b3, "12345", 6);
    puts(b3);
    putchar('\n');
    return 0;
}
'''

EXPECTED_RUNTIME = (
    b"hello\r\n"
    b"A\n"
    b"-32768 32767 0\n"
    b"-2147483648 1234567890\n"
    b"4 -101 1\n"
    b"0 0 1\n"
    b"12345\r\n"
    b"\n"
)

CORE_SRC = r'''

#include <stdio.h>
#include <string.h>
void putint(int);

struct P { int x; char y; long z; };
union U { int i; char b[4]; };
enum E { E0, E1 = 5, E2 };
struct Pair { int a; int b; };

int g = 3;
long gl = 0x12345678L;
int vals[4] = { 10, 20, 30, 40 };
char *names[2] = { "one", "two" };
char *ps = "hello" + 2;
int *pa = vals + 3;
int msg[] = { 7, 8, 9 };
char gstr[] = "global";
int f1(int x) { return x + 1; }
int f2(int x) { return x + 2; }
int (*ftab[2])(int) = { f1, f2 };
struct Pair pairs[2] = { { 1, 2 }, { 3, 4 } };

int gsum(int *a, int n) {
    int s = 0;
    while (n-- > 0) s += *a++;
    return s;
}
void setp(struct P *p, int x, char y, long z) {
    p->x = x; p->y = y; p->z = z;
}
int side;
int bump(int v) { side += v; return v; }
int swtest(int k) {
    int r = 0;
    switch (k) {
    case -2: r = 20; break;
    case 0: r = 1;
    case 1: r += 2; break;
    case 1000: r = 99; break;
    default: r = 77; break;
    }
    return r;
}
long lsw(long k) {
    switch (k) {
    case 0x100000000L + 0: return 10;
    case 0x12345678L: return 20;
    default: return 30;
    }
}
int fact(int n) { return n < 2 ? n : n * fact(n - 1); }
int apply(int (*fn)(int), int x) { return fn(x); }
int mix(int a, char b, long c, unsigned u) {
    return a + b + (int)c + (int)u;
}
int bigframe(int a, long b, char c) {
    char pad[300];
    int tail = 5;
    pad[0] = c;
    pad[299] = (char)a;
    return pad[0] + pad[299] + (int)b + tail;
}

int main(void) {
    int bad = 0;
#define CK(cond) do { if (!(cond)) { if (!bad) putint(__LINE__); bad++; } } while (0)
    int arr[3] = { 4, 5, 6 };
    CK(sizeof(char) == 1 && sizeof(int) == 4 && sizeof(long) == 4 && sizeof(void *) == 4 && sizeof(struct P) == 10);
    CK(E2 == 6);
    CK(g == 3 && vals[1] == 20 && msg[2] == 9 && gstr[5] == 'l');
    CK(names[0][0] == 'o' && names[0][2] == 'e' && names[1][0] == 't' && names[1][2] == 'o');
    CK(ps[0] == 'l' && ps[1] == 'l' && ps[2] == 'o' && *pa == 40);
    CK(ftab[0](10) == 11 && ftab[1](10) == 12);
    CK(pairs[0].a == 1 && pairs[1].b == 4);
    CK(gsum(arr, 3) == 15);

    struct P p = { .x = 11, .y = 'Q', .z = -123456L };
    CK(p.x == 11 && p.y == 'Q' && (int)(p.z / 1000L) == -123);
    setp(&p, 3, 'z', 99999L);
    CK(p.x == 3 && p.y == 'z' && (int)(p.z % 1000L) == 999);
    struct P pc = p;
    CK(pc.x == 3 && pc.y == 'z' && pc.z == 99999L);
    union U u;
    u.i = 0x4241;
    CK(u.b[0] == 0 && u.b[1] == 0 && u.b[2] == 'B' && u.b[3] == 'A');

    int a = 10;
    a += 5; a -= 3; a *= 4; a /= 3; a %= 7;
    CK(a == 2);
    a = 1;
    a <<= 9; a >>= 2; a |= 0x100; a &= 0x17F; a ^= 0x055;
    CK(a == 0x155);

    int i = 5;
    CK(i++ == 5 && i == 6);
    CK(++i == 7 && --i == 6 && i-- == 6 && i == 5);
    char c = 250; c++;
    CK(c == 251);
    char uc = 255; uc++;
    CK(uc == 0);
    signed char sc = -1;
    CK(sc < 0 && (int)sc == -1);
    long l = -30000L;
    l /= 7L; l *= -3L;
    CK(l == 12855L);
    CK(12345L * 6789L / 10000L == 8381L && 12345L * 6789L % 10000L == 205L);
    CK((unsigned long)0xFEDCBA98UL / 0x10000UL == 0xFEDCUL);
    CK((unsigned long)0xFEDCBA98UL % 0x10000UL == 0xBA98UL);
    CK((int)((unsigned long)0xFFFFFFFFUL >> 28) == 15);
    CK((long)-16L >> 2 == -4L);
    CK((-7) / 2 == -3 && (-7) % 2 == -1);
    CK((int)(gl >> 16) == 0x1234 && (short)((gl / 1000L) & 0xFFFFL) == -22261);

    int *ip = arr;
    CK(*ip++ == 4 && *ip == 5 && *++ip == 6 && *ip-- == 6 && *ip == 5 && *--ip == 4);
    CK(*(ip + 2) == 6 && ip[1] == 5);
    long *lp = &l;
    (*lp)--;
    CK(l == 12854L);
    struct P *pp = &p;
    pp->x++;
    CK(p.x == 4);

    CK(swtest(-2) == 20 && swtest(0) == 3 && swtest(1) == 2 && swtest(1000) == 99 && swtest(9) == 77);
    CK(lsw(0x12345678L) == 20 && lsw(0x12340000L) == 30);

    side = 0;
    CK((bump(1) == 1 || bump(2) == 2) && side == 1);
    side = 0;
    CK((bump(0) && bump(3)) == 0 && side == 0);
    CK((0 ? bump(1) : bump(2)) == 2 && side == 2);
    CK((1, 2, 3) == 3);
    int sv = ({ int t = 7; t * 6; });
    CK(sv == 42);

    CK(fact(6) == 720 && apply(f1, 41) == 42);
    CK(mix(7, 'K', -123456L, 50000u) == 7 + 'K' - 123456 + 50000);
    CK(bigframe(2, 12345L, 'A') == 'A' + 2 + 12345 + 5);

    char buf[8] = "abc";
    strncpy(buf, "xy", 5);
    CK(buf[0] == 'x' && buf[1] == 'y' && buf[2] == 0 && buf[3] == 0 && buf[4] == 0);
    char buf2[8];
    memset(buf2, 'Z', 4); buf2[4] = 0;
    CK(strcmp(buf2, "ZZZZ") == 0 && strcmp("abc", "abd") < 0);
    CK(memcmp("abc", "abd", 3) < 0 && memcmp("abc", "abc", 3) == 0);
    char cpy[8];
    memcpy(cpy, "hello", 6);
    CK(strcmp(cpy, "hello") == 0 && strlen("hello") == 5);
    strcpy(cpy, "wow");
    CK(strlen(cpy) == 3 && strcmp(cpy, "wow") == 0);

    struct P arrp[2] = { { 1, 'a', 2 }, { 3, 'b', 4 } };
    CK(arrp[1].x == 3 && arrp[1].y == 'b' && (int)arrp[1].z == 4 && arrp[1].x - arrp[0].x == 2);
    int matrix[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };
    CK(matrix[1][2] == 6 && matrix[0][1] == 2);

    int n = 10, sum = 0;
    while (n > 0) {
        if (n == 8) { n--; continue; }
        if (n == 4) break;
        sum += n;
        n--;
    }
    CK(sum == 10 + 9 + 7 + 6 + 5);
    int outer = 0;
    for (int x = 0; x < 4; x++) {
        switch (x) {
        case 1: continue;
        case 3: break;
        default: outer += x; break;
        }
        outer += 10;
    }
    CK(outer == 32);
    int k = 0;
    do { k += 2; } while (k < 8);
    CK(k == 8);
    int gi = 0;
again:
    gi++;
    if (gi < 4) goto again;
    CK(gi == 4);


    // 68000 向け追加: ビッグエンディアン・32 ビット演算の境界
    {
        unsigned char *gb = (unsigned char *)&gl;
        CK(gb[0] == 0x12 && gb[1] == 0x34 && gb[2] == 0x56 && gb[3] == 0x78);
        unsigned long big = 70000UL * 70000UL;
        CK(big == 605032704UL);
        CK(0xFFFFFFFFUL / 10UL == 429496729UL && 0xFFFFFFFFUL % 10UL == 5UL);
        CK(-2147483647 / 10 == -214748364 && -2147483647 % 10 == -7);
        int sh = 24;
        CK((0x12345678L >> sh) == 0x12);
        CK((-16L >> 2) == -4L);
        unsigned long bit = 1UL << 31;
        CK(bit == 0x80000000UL && (bit >> 31) == 1UL);
        unsigned short us = 65535;
        short ss = -2;
        CK((int)us == 65535 && (int)ss == -2);
        CK((int)(short)0xFFFE == -2);
        CK((int)(unsigned char)300 == 44);
        int shv = 3;
        CK((1 << shv) == 8 && ((unsigned)0x80000000UL >> 31) == 1);
    }

    if (bad == 0) {
        puts("CORE_OK");
        return 0;
    }
    putint(bad);
    putchar('\n');
    return 1;
#undef CK
}
'''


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

    with tempfile.TemporaryDirectory(prefix="sgcc_68000_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST",
            f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}", *SGCC_SRCS, "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        runner = os.path.join(td, "run_m68k")
        r = hostcc.run([
            "gcc", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", CPU_DIR, RUNNER_SRC, CPU_SRC, "-o", runner,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("RUNNER COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1
        comrun = os.path.join(td, "comrun_host")
        comrun_srcs = [
            os.path.join(REPO, "apps", "comrun", "comrun.c"),
            os.path.join(REPO, "apps", "comrun", "m68krun.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu6502.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu386.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu_z80.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu68000.c"),
            os.path.join(REPO, "src", "sgx", "cpu_guess.c"),
            os.path.join(HERE, "host_cpu", "comrun_host.c"),
        ]
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", INC_DIR, "-I", os.path.join(REPO, "src", "sgx"),
            "-I", CPU_DIR, *comrun_srcs, "-lm", "-o", comrun,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("COMRUN COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        def compile_c(name, source, args=(), expect=0):
            src = os.path.join(td, name + ".c")
            out = os.path.join(td, name + ".bin")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=68000", *args, "-o", out, src],
                                capture_output=True, text=True)
            if expect == 0:
                check(rr.returncode == 0, f"{name}: compile (stderr={rr.stderr.strip()})")
            else:
                check(rr.returncode == expect,
                      f"{name}: exit code {expect} (got {rr.returncode})")
            return src, out, rr

        def run_bin(bin_path):
            return subprocess.run([runner, bin_path], capture_output=True, timeout=120)

        def run_com(bin_path):
            return subprocess.run([comrun, bin_path], input=b"",
                                  capture_output=True, timeout=120)

        # 1. ターゲット一覧・既定の拡張子 (.bin)・別名
        r = subprocess.run([sgcc, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "68000" in r.stdout, "--list-targets shows 68000")
        min_src = os.path.join(td, "min.c")
        with open(min_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        r = subprocess.run([sgcc, "--target=68000", min_src], cwd=td,
                           capture_output=True, text=True)
        check(r.returncode == 0 and os.path.exists(os.path.join(td, "a.bin")),
              "default output extension is .bin (a.bin)")
        if os.path.exists(os.path.join(td, "a.bin")):
            raw = open(os.path.join(td, "a.bin"), "rb").read()
            verify_image(raw, "minimal", check)
        for alias in ("m68k", "mc68000", "68k", "m68000"):
            r = subprocess.run([sgcc, f"--target={alias}", min_src,
                                "-o", os.path.join(td, alias + ".bin")],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"target alias {alias} works")

        # 2. マクロ
        macro_src = os.path.join(td, "macros.c")
        with open(macro_src, "w", encoding="utf-8") as f:
            f.write(
                "#ifdef __SGCC_68000__\nint sgcc68k = 1;\n#endif\n"
                "#ifdef __m68k__\nint m68k = 1;\n#endif\n"
                "#ifdef __M68000__\nint m68000 = 1;\n#endif\n"
                "#ifdef __MC68000__\nint mc68000 = 1;\n#endif\n"
                "#ifdef __mc68000__\nint lc_mc68000 = 1;\n#endif\n"
                "#ifdef __BIG_ENDIAN__\nint be = 1;\n#endif\n"
                "#ifdef __CHAR_UNSIGNED__\nint uchar = 1;\n#endif\n"
                "#if __SIZEOF_INT__ == 4 && __SIZEOF_LONG__ == 4 && __SIZEOF_POINTER__ == 4 && __SIZEOF_SHORT__ == 2\n"
                "int sizes = 1;\n#endif\n"
            )
        r = subprocess.run([sgcc, "--target=68000", "-E", macro_src],
                           capture_output=True, text=True)
        check(r.returncode == 0 and all(x in r.stdout for x in
              ("sgcc68k", "m68k", "m68000", "mc68000", "lc_mc68000", "be", "uchar", "sizes")),
              "predefined macros for 68000")

        # 3. 終了コード・main の引数（argc/argv はコマンド行から）・--cpu=68000
        ex_src = r'''
int main(void) { return 42; }
'''
        _, ex_bin, _ = compile_c("exit42", ex_src, ("--cpu=68000",))
        if os.path.exists(ex_bin):
            rr = run_bin(ex_bin)
            check(rr.returncode == 42, f"exit status 42 is propagated (got {rr.returncode})")
        args_src = r'''
int main(int argc, char **argv) {
    int i;
    int sum;
    char *p;
    if (argv == 0 || argv[argc] != 0 || argv[0][0] != 0) return 99;
    sum = argc * 16;
    for (i = 1; i < argc; i++)
        for (p = argv[i]; *p; p++) sum += *p - '0';
    return sum;
}
'''
        _, args_bin, _ = compile_c("main_args", args_src, ("--cpu=68000",))
        if os.path.exists(args_bin):
            raw = open(args_bin, "rb").read()
            verify_image(raw, "main_args", check)
            rr = run_bin(args_bin)
            check(rr.returncode == 16,
                  f"main(argc,argv) without args: argc=1 (rc={rr.returncode})")
            rr = subprocess.run([runner, args_bin, "12", "3"],
                                capture_output=True, timeout=120)
            check(rr.returncode == 3 * 16 + 6,
                  f"main(argc,argv) gets the command line (rc={rr.returncode})")

        # 4. 総合 C テスト（型の大きさ・ビッグエンディアン・演算・制御文・関数）
        _, core_bin, _ = compile_c("core", CORE_SRC)
        if os.path.exists(core_bin):
            raw = open(core_bin, "rb").read()
            verify_image(raw, "core.bin", check)
            rr = run_bin(core_bin)
            check(rr.returncode == 0 and rr.stdout == b"CORE_OK\r\n",
                  f"core runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5. ランタイム（puts/putint/文字列関数）の出力を厳密に確認
        _, run_bin_path, _ = compile_c("runtime", RUNTIME_SRC)
        if os.path.exists(run_bin_path):
            raw = open(run_bin_path, "rb").read()
            verify_image(raw, "runtime.bin", check)
            rr = run_bin(run_bin_path)
            check(rr.returncode == 0 and rr.stdout == EXPECTED_RUNTIME,
                  f"runtime output: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5.4 インラインアセンブラ (68000)
        asm_src = r"""
int result;
int main(void) {
    asm("move.l #0x41, result");
    __asm__ volatile("moveq #3, d0\nloop1: subq.l #1, d0\n bne loop1\n move.l #0x39, result");
    asm("move.l result, d1\n cmp.l #0x39, d1\n bne bad1\n move.l #7, result\n bra done1\nbad1: move.l #0, result\ndone1:");
    asm("bra over1\n .byte 0x99, 0x42\nover1: nop");
    putint(result);
    putchar('\n');
    return 0;
}
"""
        _, asm_bin, _ = compile_c("inline_asm", asm_src)
        if os.path.exists(asm_bin):
            raw = open(asm_bin, "rb").read()
            verify_image(raw, "inline_asm.bin", check)
            rr = run_bin(asm_bin)
            check(rr.returncode == 0 and rr.stdout == b"7\n",
                  f"68000 inline asm runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        for tgt in ("68000-human", "68000-cpm"):
            _, fmt_bin, _ = compile_c("inline_asm_" + tgt.split("-")[1],
                                      asm_src, (f"--target={tgt}",))
            if os.path.exists(fmt_bin):
                rr = run_com(fmt_bin)
                check(rr.returncode == 0 and rr.stdout == b"7\n",
                      f"{tgt} inline asm runs: rc={rr.returncode} out={rr.stdout!r}")
        os9_asm_src = r"""
int main(void) {
    asm("nop\n bra lbl\n nop\nlbl: nop");
    return 0;
}
"""
        _, os9_asm_bin, _ = compile_c("inline_asm_os9", os9_asm_src,
                                      ("--target=68000-os9",))
        if os.path.exists(os9_asm_bin):
            rr = run_com(os9_asm_bin)
            check(rr.returncode == 0, f"68000-os9 relative inline asm runs: rc={rr.returncode} "
                                      f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5.5 68000 の OS-9 / Human68k / CP/M-68K 出力
        def os9_crc(data):
            crc = 0xFFFFFF
            for byte in data:
                crc ^= byte << 16
                for _ in range(8):
                    if crc & 0x800000:
                        crc = ((crc << 1) ^ 0x800063) & 0xFFFFFF
                    else:
                        crc = (crc << 1) & 0xFFFFFF
            return crc

        fmt_defs = [
            ("68000-human", "human68k", "a.x",
             ["__SGCC_68000_HUMAN__"], 0x4855),
            ("68000-cpm", "cpm68k", "a.68k", ["__SGCC_68000_CPM__"], 0x601A),
            ("68000-os9", "os9", "a.os9", ["__SGCC_68000_OS9__"], 0x4AFC),
        ]
        for tgt, alias, defname, macros, magic in fmt_defs:
            sub = os.path.join(td, "ext_" + tgt)
            os.makedirs(sub, exist_ok=True)
            r = subprocess.run([sgcc, f"--target={tgt}", min_src], cwd=sub,
                               capture_output=True, text=True)
            check(r.returncode == 0 and os.path.exists(os.path.join(sub, defname)),
                  f"{tgt}: default output extension is {defname}")
            r = subprocess.run([sgcc, f"--target={alias}", min_src,
                                "-o", os.path.join(td, alias + ".bin")],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"target alias {alias} works")
            msrc = os.path.join(td, f"macro_{tgt}.c")
            with open(msrc, "w", encoding="utf-8") as f:
                f.write("".join(f"#ifndef {m}\n#error {m}\n#endif\n" for m in macros) +
                        "int macro_ok = 1;\n")
            r = subprocess.run([sgcc, f"--target={tgt}", "-E", msrc],
                               capture_output=True, text=True)
            check(r.returncode == 0 and "macro_ok" in r.stdout,
                  f"{tgt}: platform macro is defined")

        # ヘッダと再配置表の検査（hello 相当）
        _, human_bin, _ = compile_c("fmt_human", RUNTIME_SRC, ("--target=68000-human",))
        raw = open(human_bin, "rb").read()
        check(len(raw) >= 0x40 and struct.unpack_from(">H", raw, 0)[0] == 0x4855,
              "Human68k .X magic 0x4855")
        if len(raw) >= 0x40:
            text_len, data_len, bss_len, reloc_len = struct.unpack_from(">IIII", raw, 0x0C)
            entry = struct.unpack_from(">I", raw, 8)[0]
            check(raw[3] <= 2 and struct.unpack_from(">I", raw, 0x3C)[0] == 0,
                  "Human68k .X load mode and not BIND-ed")
            check(text_len > 0 and text_len % 2 == 0 and entry < text_len + data_len,
                  "Human68k .X text size and entry point")
            check(reloc_len > 0 and 0x40 + text_len + data_len + bss_len > 0x40,
                  "Human68k .X has relocation table and bss")
            rr = run_com(human_bin)
            check(rr.returncode == 0 and rr.stdout == EXPECTED_RUNTIME,
                  f"Human68k .X runtime runs (rc={rr.returncode}, out={rr.stdout!r})")
        _, cpm_bin, _ = compile_c("fmt_cpm", RUNTIME_SRC, ("--target=68000-cpm",))
        raw = open(cpm_bin, "rb").read()
        check(len(raw) >= 28 and struct.unpack_from(">H", raw, 0)[0] == 0x601A,
              "CP/M-68K .68K magic 0x601A")
        if len(raw) >= 28:
            text_len, data_len, bss_len, sym_len = struct.unpack_from(">IIII", raw, 2)
            reloc_flag = struct.unpack_from(">H", raw, 26)[0]
            check(text_len > 0 and text_len % 2 == 0 and data_len == 0 and
                  sym_len == 0,
                  "CP/M-68K .68K header sizes")
            check(reloc_flag == 0 and
                  len(raw) >= 28 + text_len + text_len,
                  "CP/M-68K .68K relocation table size")
            rr = run_com(cpm_bin)
            check(rr.returncode == 0 and rr.stdout == EXPECTED_RUNTIME,
                  f"CP/M-68K .68K runtime runs (rc={rr.returncode}, out={rr.stdout!r})")
        _, os9_bin, _ = compile_c("fmt_os9", RUNTIME_SRC, ("--target=68000-os9",))
        raw = open(os9_bin, "rb").read()
        check(len(raw) >= 0x48 and struct.unpack_from(">H", raw, 0)[0] == 0x4AFC,
              "OS-9 module magic 0x4AFC")
        if len(raw) >= 0x48:
            msize = struct.unpack_from(">I", raw, 4)[0]
            mexec, midata, midref = struct.unpack_from(">I", raw, 0x30)[0], \
                struct.unpack_from(">I", raw, 0x40)[0], struct.unpack_from(">I", raw, 0x44)[0]
            px = 0
            for i in range(0, 0x30, 2):
                px ^= struct.unpack_from(">H", raw, i)[0]
            check(msize == len(raw) and raw[0x12] == 1 and raw[0x13] == 1,
                  "OS-9 module size and 68000 program type")
            check(px == 0xFFFF and os9_crc(raw) == 0x00800FE3,
                  "OS-9 module header parity and CRC")
            check(mexec < msize and mexec % 2 == 0 and midata > 0 and midata < msize,
                  "OS-9 M$Exec and M$IData offsets")
            check(midref == 0 or midref < msize, "OS-9 M$IRef offset")
            rr = run_com(os9_bin)
            check(rr.returncode == 0 and rr.stdout == EXPECTED_RUNTIME,
                  f"OS-9 module runtime runs (rc={rr.returncode}, out={rr.stdout!r})")

        # 総合 C テストを 3 形式でも実行
        for tgt in ("68000-human", "68000-cpm", "68000-os9"):
            out_core = os.path.join(td, f"core_{tgt}.bin")
            r = subprocess.run([sgcc, f"--target={tgt}", "-o", out_core,
                                os.path.join(td, "core.c")],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"core {tgt}: compile ({r.stderr.strip()})")
            if r.returncode == 0:
                rr = run_com(out_core)
                check(rr.returncode == 0 and rr.stdout == b"CORE_OK\r\n",
                      f"core {tgt}: runs (rc={rr.returncode}, out={rr.stdout!r})")
        # 終了コード: Human68k と OS-9 は main の戻り値が伝わる（CP/M-68K はBDOS 0 で 0）
        for tgt in ("68000-human", "68000-os9"):
            out_ex = os.path.join(td, f"exit42_{tgt}.bin")
            r = subprocess.run([sgcc, f"--target={tgt}", "-o", out_ex,
                                os.path.join(td, "exit42.c")],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"exit42 {tgt}: compile ({r.stderr.strip()})")
            if r.returncode == 0:
                rr = run_com(out_ex)
                check(rr.returncode == 42, f"exit42 {tgt}: status 42 (got {rr.returncode})")
        out_ex = os.path.join(td, "exit42_cpm.bin")
        r = subprocess.run([sgcc, "--target=68000-cpm", "-o", out_ex,
                            os.path.join(td, "exit42.c")],
                           capture_output=True, text=True)
        if r.returncode == 0:
            rr = run_com(out_ex)
            check(rr.returncode == 0, f"exit42 cpm: BDOS reset exits 0 (got {rr.returncode})")

        # リンカースクリプトはフラット専用（非フラットではエラー）
        ldsrc = os.path.join(td, "empty.ld")
        with open(ldsrc, "w", encoding="utf-8") as f:
            f.write("SECTIONS { .text 0x100 : { *(.text) } }\n")
        for tgt in ("68000-human", "68000-cpm", "68000-os9"):
            r = subprocess.run([sgcc, f"--target={tgt}", "-T", ldsrc,
                                "-o", os.path.join(td, "ld_err.bin"), min_src],
                               capture_output=True, text=True)
            check(r.returncode == 1 and "only available for flat" in r.stderr,
                  f"{tgt}: -T is rejected")

        # 5.6 ELF オブジェクト出力（-c）: 4 形式ともビッグエンディアン EM_68K
        def compile_obj(name, source, tgt="68000"):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, f"--target={tgt}", "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name}: -c rc={rr.returncode} err={rr.stderr.strip()}")
            return src, obj

        obj_src = r"""
extern int ext_fn(int);
extern char __bss_start[];
static int sdata = 5;
int gdata = 7;
int gbss;
int *gp = &gdata;
const char *title = "TITLE";
const char msg[] = "hi";
int bssaddr(void) { return (int)__bss_start; }
static int helper(int x) { return x + sdata + gdata + gbss; }
int add(int a, int b) { return a + b + helper(a); }
int main(void) { return ext_fn(add(1, 2)) + msg[0] + title[0]; }
"""
        for tgt in ("68000", "68000-human", "68000-cpm", "68000-os9"):
            _, obj = compile_obj("obj_m68k_" + tgt.replace("-", "_"), obj_src, tgt)
            if not os.path.exists(obj):
                continue
            try:
                o = elfchk.load(obj)
                fmt = {"68000": 0, "68000-human": 1, "68000-cpm": 2,
                       "68000-os9": 3}[tgt]
                check(o["endian"] == "big" and o["header"]["type"] == 1 and
                      o["header"]["machine"] == 4 and o["header"]["flags"] == fmt,
                      f"{tgt} object: ELF32 big-endian ET_REL EM_68K flags={fmt}")
                check(all(k in o["section"] for k in
                          (".text.startup", ".text", ".data", ".rodata", ".bss",
                           ".rela.text", ".symtab", ".strtab", ".shstrtab")) and
                      o["section"][".bss"]["type"] == 8,
                      f"{tgt} object: sections .text.startup/.text/.data/.rodata/.bss")
                syms = elfchk.symbols_by_name(o)
                check(len(syms) == len(o["symbols"]) - 1,
                      f"{tgt} object: symbol names are unique")
                check("__start" in syms and "__trap15" in syms,
                      f"{tgt} object: startup entry and runtime kept")
                check(syms.get("add", {}).get("bind") == 1 and
                      syms.get("add", {}).get("type") == 2 and
                      syms.get("helper", {}).get("bind") == 0 and
                      syms.get("gdata", {}).get("sec") == ".data" and
                      syms.get("gbss", {}).get("sec") == ".bss" and
                      syms.get("sdata", {}).get("bind") == 0 and
                      syms.get("msg", {}).get("sec") == ".data",
                      f"{tgt} object: symbols add/helper/gdata/gbss/sdata/msg")
                check(syms.get("ext_fn", {}).get("sec") == "UND" and
                      syms.get("ext_fn", {}).get("bind") == 1 and
                      syms.get("__bss_start", {}).get("sec") == "UND" and
                      "__bss_start" not in [x["name"] for x in o["symbols"]
                                            if x["shndx"] == 0xFFF1],
                      f"{tgt} object: extern and __bss_start are undefined (no ABS)")
                rel_text = o["relas"].get(".text", [])
                text_sz = o["section"][".text"]["size"]
                allowed = (1, 5, 0x80) if tgt == "68000-os9" else (1, 5)
                check(len(rel_text) >= 3 and
                      all(r["type"] in allowed for r in rel_text) and
                      all(0 <= r["offset"] < text_sz for r in rel_text),
                      f"{tgt} object: .text relocation types/offsets valid")
                if tgt == "68000-os9":
                    check(any(r["sym_name"] == "ext_fn" and r["type"] == 5
                              for r in rel_text) and
                          any(r["sym_name"] == "__bss_start" and r["type"] == 0x80
                              for r in rel_text),
                          f"{tgt} object: relocations to ext_fn/__bss_start")
                else:
                    check(any(r["sym_name"] == "ext_fn" and r["type"] == 1
                              for r in rel_text) and
                          any(r["sym_name"] == "__bss_start" and r["type"] == 1
                              for r in rel_text),
                          f"{tgt} object: relocations to ext_fn/__bss_start")
                rel_data = o["relas"].get(".data", [])
                data_sz = o["section"][".data"]["size"]
                check(len(rel_data) >= 2 and
                      all(r["type"] == 1 and 0 <= r["offset"] < data_sz
                          for r in rel_data) and
                      any(r["sym_name"] == "gdata" for r in rel_data) and
                      any(r["sym_name"].startswith(".Lstr") for r in rel_data),
                      f"{tgt} object: .data relocations to gdata and .Lstr")
                all_syms = {x["name"] for x in o["symbols"]}
                for r in rel_text + rel_data:
                    if r["sym_name"] not in all_syms:
                        check(False, f"{tgt} object: relocation symbol {r['sym_name']} missing")
                        break
            except ValueError as e:
                check(False, f"{tgt} object: parse failed ({e})")

        _, obj_lib = compile_obj("obj_m68k_lib", "int mul(int a, int b) { return a * b; }\n")
        if os.path.exists(obj_lib):
            try:
                ol = elfchk.load(obj_lib)
                sl = elfchk.symbols_by_name(ol)
                check(".text" in ol["section"] and "main" not in sl and
                      "__start" not in sl and sl.get("mul", {}).get("type") == 2,
                      "68000 library object has no main/startup and defines mul")
            except ValueError as e:
                check(False, f"68000 library object: parse failed ({e})")

        def_src = os.path.join(td, "obj_default_m68k.c")
        with open(def_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        rr = subprocess.run([sgcc, "--target=68000", "-c", def_src], cwd=td,
                            capture_output=True, text=True)
        check(rr.returncode == 0 and
              os.path.exists(os.path.join(td, "obj_default_m68k.o")),
              "-c default output is <input>.o on 68000")

        # 5.7 68000 の ELF オブジェクトリンク（4 形式）・-Map・-d・-T
        def compile_68_obj(name, source, tgt):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, f"--target={tgt}", "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name} ({tgt}) -c rc={rr.returncode} err={rr.stderr.strip()}")
            return obj

        lib68 = r"""
int gbss;
int gl = 7;
int *gp = &gl;
int add(int a, int b) { return a + b + gbss; }
"""
        main68 = r"""
extern int gbss;
extern int *gp;
int add(int a, int b);
void puts(const char *s);
void putint(int v);
int main(void) {
    gbss = 4;
    puts("OK68");
    putint(add(2, 3));
    puts("");
    putint(*gp);
    puts("");
    return add(1, 2);
}
"""
        for tgt, ext, exp_rc in (("68000", ".bin", 7),
                                 ("68000-human", ".x", 7),
                                 ("68000-cpm", ".68k", 0),
                                 ("68000-os9", ".os9", 7)):
            lo = compile_68_obj("link68_lib_" + tgt.replace("-", "_"), lib68, tgt)
            mo = compile_68_obj("link68_main_" + tgt.replace("-", "_"), main68, tgt)
            out = os.path.join(td, "link68_" + tgt.replace("-", "_") + ext)
            mp = os.path.join(td, "link68_" + tgt.replace("-", "_") + ".map")
            dp = os.path.join(td, "link68_" + tgt.replace("-", "_") + ".dis")
            rr = subprocess.run([sgcc, f"--target={tgt}", lo, mo, "-o", out,
                                 "-Map", mp, "--disasm-out", dp],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(out),
                  f"{tgt} object link: rc={rr.returncode} err={rr.stderr.strip()}")
            if rr.returncode == 0 and os.path.exists(out):
                rr2 = run_com(out)
                check(rr2.returncode == exp_rc and
                      rr2.stdout == b"OK68\r\n9\r\n7\r\n",
                      f"{tgt} object link runs (rc={rr2.returncode}, out={rr2.stdout!r})")
                mt = open(mp, encoding="utf-8", errors="replace").read()
                check("sections:" in mt and "symbols:" in mt and
                      "add" in mt and "main" in mt and ".text" in mt,
                      f"{tgt} object link -Map has sections/symbols")
                dt = open(dp, encoding="utf-8", errors="replace").read()
                check("; sgcc 68000" in dt and "linked disassembly" in dt and
                      "main:" in dt and "add:" in dt and "RTS" in dt,
                      f"{tgt} object link --disasm-out has labels/instructions")
            # -d on object and linked file
            rr = subprocess.run([sgcc, "-d", lo], capture_output=True, text=True)
            check(rr.returncode == 0 and
                  "; sgcc 68000 object disassembly:" in rr.stdout and
                  "Disassembly of section .text" in rr.stdout and
                  "add:" in rr.stdout and "R_68K_" in rr.stdout,
                  f"{tgt} -d object: rc={rr.returncode} err={rr.stderr.strip()}")
            if os.path.exists(out):
                rr = subprocess.run([sgcc, "-d", out], capture_output=True, text=True)
                check(rr.returncode == 0 and
                      "; sgcc 68000 linked" in rr.stdout and
                      "disassembly:" in rr.stdout and
                      ("RTS" in rr.stdout or "MOVE" in rr.stdout),
                      f"{tgt} -d linked: rc={rr.returncode} err={rr.stderr.strip()}")

        # 68000 フラットの -T（高領域の .text.hot とスクリプト記号）
        hot_lib = r"""
int hotval = 5;
int hot(int x) __attribute__((section(".text.hot")));
int hot(int x) { return x + hotval; }
"""
        hot_main = r"""
extern char __link_magic[];
int hot(int x);
void puts(const char *s);
void putint(int v);
int main(void) {
    puts("HOT68");
    putint(hot(3));
    puts("");
    putint((int)(unsigned)__link_magic);
    puts("");
    return 0;
}
"""
        hot_lo = compile_68_obj("hot68_lib", hot_lib, "68000")
        hot_mo = compile_68_obj("hot68_main", hot_main, "68000")
        ld68 = os.path.join(td, "obj68.ld")
        with open(ld68, "w", encoding="utf-8") as f:
            f.write(r"""
MEMORY {
  low (rwx)  : ORIGIN = 0x0100, LENGTH = 0x3000
  high (rwx) : ORIGIN = 0x8000, LENGTH = 0x2000
}
SECTIONS {
  .text : { *(.text) } > low
  .rodata : { *(.rodata .rodata.*) } > low
  .data : { *(.data) } > low
  .bss (NOLOAD) : { *(.bss) } > low
  .text.hot : { *(.text.hot) } > high
  __link_magic = 0x4000;
  __stack_top = 0x000FF000;
}
""")
        hot_out = os.path.join(td, "hot68.bin")
        rr = subprocess.run([sgcc, "--target=68000", hot_lo, hot_mo,
                             "-T", ld68, "-o", hot_out],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(hot_out),
              f"68000 object -T: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(hot_out):
            raw = open(hot_out, "rb").read()
            check(len(raw) >= 0x8000 and
                  struct.unpack_from(">I", raw, 0)[0] == 0x000FF000 and
                  struct.unpack_from(">I", raw, 4)[0] == 0x0100,
                  "68000 object -T vectors/layout")
            rr2 = run_com(hot_out)
            check(rr2.returncode == 0 and rr2.stdout == b"HOT68\r\n8\r\n16384\r\n",
                  f"68000 object -T runs (rc={rr2.returncode}, out={rr2.stdout!r})")
        # 非フラットでは -T を断る
        for tgt in ("68000-human", "68000-cpm", "68000-os9"):
            hlo = compile_68_obj("t68lib_" + tgt.replace("-", "_"), lib68, tgt)
            hmo = compile_68_obj("t68main_" + tgt.replace("-", "_"), main68, tgt)
            rr = subprocess.run([sgcc, f"--target={tgt}", hlo, hmo,
                                 "-T", ld68, "-o", os.path.join(td, "bad_t.out")],
                                capture_output=True, text=True)
            check(rr.returncode == 1 and "only available for flat images" in rr.stderr,
                  f"{tgt}: -T with objects is rejected")
        # 混在（.c + .o）・エラー
        mix_src = os.path.join(td, "link68_main_68000.c")
        mix_out = os.path.join(td, "mix68.bin")
        mix_lo = os.path.join(td, "link68_lib_68000.o")
        rr = subprocess.run([sgcc, "--target=68000", mix_lo, mix_src,
                             "-o", mix_out], capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(mix_out),
              f"68000 mixed .o/.c link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(mix_out):
            rr2 = run_com(mix_out)
            check(rr2.returncode == 7 and rr2.stdout == b"OK68\r\n9\r\n7\r\n",
                  f"68000 mixed link runs (rc={rr2.returncode}, out={rr2.stdout!r})")
        d1 = compile_68_obj("dup68a", "int dup68(void){return 1;}\n", "68000")
        d2 = compile_68_obj("dup68b", "int dup68(void){return 2;}\n", "68000")
        dm = compile_68_obj("dup68main", "int main(void){return 0;}\n", "68000")
        rr = subprocess.run([sgcc, "--target=68000", dm, d1, d2,
                             "-o", os.path.join(td, "dup68.bin")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "duplicate symbol 'dup68'" in rr.stderr,
              f"68000 link duplicate rejected: {rr.stderr.strip()}")
        rr = subprocess.run([sgcc, "--target=68000", hot_lo,
                             "-o", os.path.join(td, "nom68.bin")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "main()" in rr.stderr,
              f"68000 link missing main rejected: {rr.stderr.strip()}")
        un_o = compile_68_obj("undef68",
                              "int f68(void);\nextern int nope68(void);\n"
                              "int f68(void){return nope68();}\n",
                              "68000")
        un_m = compile_68_obj("undef68main",
                              "int f68(void);\nint main(void){return f68();}\n",
                              "68000")
        rr = subprocess.run([sgcc, "--target=68000", un_m, un_o,
                             "-o", os.path.join(td, "und68.bin")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "undefined reference to 'nope68'" in rr.stderr,
              f"68000 link undefined rejected: {rr.stderr.strip()}")
        # 形式の違うオブジェクトの混在は断る
        hmain = compile_68_obj("hmain68", main68, "68000-human")
        rr = subprocess.run([sgcc, "--target=68000", hot_lo, hmain,
                             "-o", os.path.join(td, "mixfmt.bin")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and
              ("flags mismatch" in rr.stderr or "wrong machine/format" in rr.stderr),
              f"68000 mixed formats rejected: {rr.stderr.strip()}")

        # 6. CPU 指定の誤り・未対応機能のエラー
        err_src = os.path.join(td, "err.c")
        with open(err_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        out_err = os.path.join(td, "err.bin")
        for cpu in ("68010", "68020", "68040", "68060"):
            r = subprocess.run([sgcc, "--target=68000", f"--cpu={cpu}",
                                "-o", out_err, err_src],
                               capture_output=True, text=True)
            check(r.returncode == 1 and "not supported yet" in r.stderr and
                  "future work" in r.stderr,
                  f"{cpu} is rejected as future work")
        r = subprocess.run([sgcc, "--target=68000", "--cpu=6502",
                            "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown CPU" in r.stderr,
              "unknown 68000 CPU is rejected")
        r = subprocess.run([sgcc, "--target=68000-os2", "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown target" in r.stderr,
              "unknown 68000 target is rejected")

        def expect_error(name, src, needle, args=("--target=68000",)):
            p = os.path.join(td, name + ".c")
            o = os.path.join(td, name + ".bin")
            with open(p, "w", encoding="utf-8") as f:
                f.write(src)
            rr = subprocess.run([sgcc, *args, "-o", o, p],
                                capture_output=True, text=True)
            check(rr.returncode == 1 and needle in rr.stderr,
                  f"{name}: rejected with '{needle}' "
                  f"(rc={rr.returncode} stderr={rr.stderr.strip()})")

        expect_error("err_asm_unknown",
                     'int main(void) { asm("bogus"); return 0; }\n',
                     "68000 inline asm")
        expect_error("err_asm_undef",
                     'int main(void) { asm("jmp nosuch"); return 0; }\n',
                     "undefined reference")
        expect_error("err_asm_os9_abs",
                     'int result; int main(void) { asm("move.l #1, result"); return 0; }\n',
                     "OS-9 PIC mode",
                     args=("--target=68000-os9",))
        compile_c("ok_float_global", "double d;\nint main(void){return 0;}\n")
        compile_c("ok_float_local",
                  "int main(void){double d = 1.0; return (int)d;}\n")
        compile_c("ok_ll", "long long x;\nint main(void){return 0;}\n")
        _, struct_bin, _ = compile_c(
            "struct_byval",
            '#include <stdio.h>\n'
            'struct S { int a; int b; char c; };\n'
            'struct S make_s(int a, int b, char c) { struct S s; s.a = a; s.b = b; s.c = c; return s; }\n'
            'int sum_s(struct S s) { return s.a + s.b + s.c; }\n'
            'int main(void) {\n'
            '    struct S s = make_s(10, 20, 30);\n'
            '    if (s.a != 10 || s.b != 20 || s.c != 30) return 1;\n'
            '    if (sum_s(s) != 60) return 2;\n'
            '    if (sum_s(make_s(2, 4, 6)) != 12) return 3;\n'
            '    puts("STRUCT_OK");\n'
            '    return 0;\n'
            '}\n')
        if os.path.exists(struct_bin):
            rr = run_com(struct_bin)
            check(rr.returncode == 0 and rr.stdout == b"STRUCT_OK\r\n",
                  f"struct by-value arg/return: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        expect_error("err_nomain", "int f(void){return 1;}\n", "main() is not defined")
        expect_error("err_undef", "int main(void){return missing();}\n", "undefined reference")

    print(f"test_sgcc_68000: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
