#!/usr/bin/env python3
"""sgcc の 6502/65C02（CP/M-65 再配置可能 .COM）ホスト試験。

    python3 scripts/test_sgcc_6502.py

ホストで作った sgcc で .COM を作り、CP/M-65 のローダーと同じ手順で
再配置して 6502 エミュレータ（apps/lib/cpu/cpu6502.c）で実行し、
画面出力とヘッダ・再配置表を確かめる。65C02 の出力は、試験用に
STZ を足した写しの 6502 コアで実行する。
"""
import os
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
CPU_DIR = os.path.join(REPO, "apps", "lib", "cpu")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))
RUNNER_SRC = os.path.join(REPO, "scripts", "host_cpu", "run_cpm65.c")
CPU_SRC = os.path.join(CPU_DIR, "cpu6502.c")


def parse_reloc_stream(raw, pos):
    """4 ビット列を読み、(位置の並び, 次のバイト位置) を返す。"""
    sites = []
    off = 0
    done = False
    while not done:
        if pos >= len(raw):
            return None, pos
        b = raw[pos]
        pos += 1
        for nib in ((b >> 4), (b & 15)):
            if nib == 0x0F:
                done = True
                break
            off += nib
            if nib != 0x0E:
                sites.append(off)
    return sites, pos


def verify_com(raw, label, check):
    check(len(raw) >= 8, f"{label}: has header + code")
    if len(raw) < 8:
        return
    check(raw[0] == 40, f"{label}: ZP usage is 40 (got {raw[0]})")
    rel = struct.unpack_from("<H", raw, 2)[0]
    check(rel < len(raw), f"{label}: relocation offset 0x{rel:x} inside file")
    check(raw[4] == 0x4C and raw[5] == 0 and raw[6] == 0,
          f"{label}: header bytes 4..6 are 4c 00 00")
    check(raw[7] == 0xD8, f"{label}: entry code starts with CLD (0xd8)")
    need_end = max(len(raw), rel + 165)
    pages = (need_end + 255) // 256
    check(raw[1] == pages, f"{label}: TPA pages == {pages} (got {raw[1]})")
    if rel >= len(raw):
        return
    zp_sites, pos = parse_reloc_stream(raw, rel)
    check(zp_sites is not None, f"{label}: ZP relocation stream terminates")
    if zp_sites is None:
        return
    mem_sites, pos2 = parse_reloc_stream(raw, pos)
    check(mem_sites is not None, f"{label}: memory relocation stream terminates")
    if mem_sites is None:
        return
    check(pos2 == len(raw), f"{label}: relocation tables end exactly at EOF")
    check(zp_sites == sorted(set(zp_sites)), f"{label}: ZP sites sorted and unique")
    check(mem_sites == sorted(set(mem_sites)), f"{label}: memory sites sorted and unique")
    check(len(zp_sites) > 0 and all(s < rel for s in zp_sites),
          f"{label}: ZP sites are inside the loaded image")
    check(all(s < rel for s in mem_sites), f"{label}: memory sites are inside the loaded image")
    check(3 in mem_sites, f"{label}: header pointer high byte (site 3) is relocated")
    check(all(s < len(raw) and raw[s] < 32 for s in zp_sites),
          f"{label}: every ZP site points at a zero-page slot (< 32)")


CORE_SRC = r'''
#include <stdio.h>
#include <string.h>
void putint(int);

struct P { int x; char y; long z; };
union U { int i; char b[2]; };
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
    CK(sizeof(char) == 1 && sizeof(int) == 2 && sizeof(long) == 4 && sizeof(void *) == 2 && sizeof(struct P) == 8);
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
    CK(u.b[0] == 'A' && u.b[1] == 'B');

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
    CK((int)(gl >> 16) == 0x1234 && (int)((gl / 1000L) & 0xFFFFL) == -22261);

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
    CK(mix(7, 'K', -123456L, 50000u) == 7 + 'K' + 7616 + (-15536));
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
    b"4 -101 1\n"
    b"0 0 1\n"
    b"12345\r\n"
    b"\n"
)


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

    with tempfile.TemporaryDirectory(prefix="sgcc_6502_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DSGCC_HOST_TEST", f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
            *SGCC_SRCS, "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        runner = os.path.join(td, "run_cpm65")
        r = subprocess.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", CPU_DIR, RUNNER_SRC, CPU_SRC, "-o", runner,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("RUNNER COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        # 65C02 の STZ を足した試験用の 6502 コア（0x64 を NOP から STZ zp に）
        cpu_src = open(CPU_SRC, encoding="utf-8").read()
        old_nop = (
            "        case 0x04:\n"
            "        case 0x44:\n"
            "        case 0x64:\n"
            "            (void)zp(c);\n"
            "            c->cycles += 3;\n"
            "            break;\n"
        )
        new_stz = (
            "        case 0x04:\n"
            "        case 0x44:\n"
            "            (void)zp(c);\n"
            "            c->cycles += 3;\n"
            "            break;\n"
            "        case 0x64: {\n"
            "            const uint16_t a = zp(c);\n"
            "            WR(a, 0);\n"
            "            nz(c, 0);\n"
            "            c->cycles += 3;\n"
            "        } break;\n"
        )
        if old_nop not in cpu_src:
            sys.stderr.write("cpu6502.c: STZ を足す場所が見つかりません\n")
            return 1
        cpu65 = os.path.join(td, "cpu6502_stz.c")
        with open(cpu65, "w", encoding="utf-8") as f:
            f.write(cpu_src.replace(old_nop, new_stz, 1))
        runner65 = os.path.join(td, "run_cpm65_65c02")
        r = subprocess.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", CPU_DIR, RUNNER_SRC, cpu65, "-o", runner65,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("65C02 RUNNER COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        def compile_c(name, source, args=(), expect=0):
            src = os.path.join(td, name + ".c")
            out = os.path.join(td, name + ".com")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=6502", *args, "-o", out, src],
                                capture_output=True, text=True)
            if expect == 0:
                check(rr.returncode == 0, f"{name}: compile (stderr={rr.stderr.strip()})")
            else:
                check(rr.returncode == expect, f"{name}: exit code {expect} (got {rr.returncode})")
            return src, out, rr

        def run_com(runner_path, com, extra=()):
            return subprocess.run([runner_path, *extra, com], capture_output=True,
                                  timeout=60)

        # 1. ターゲット一覧・既定の拡張子 (.com)・別名
        r = subprocess.run([sgcc, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "6502" in r.stdout, "--list-targets shows 6502")
        min_src = os.path.join(td, "min.c")
        with open(min_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        r = subprocess.run([sgcc, "--target=6502", min_src], cwd=td, capture_output=True, text=True)
        check(r.returncode == 0 and os.path.exists(os.path.join(td, "a.com")),
              "default output extension is .com (a.com)")
        if os.path.exists(os.path.join(td, "a.com")):
            raw = open(os.path.join(td, "a.com"), "rb").read()
            verify_com(raw, "minimal", check)
        r = subprocess.run([sgcc, "--target=cpm65", min_src,
                            "-o", os.path.join(td, "alias.com")], capture_output=True, text=True)
        check(r.returncode == 0, "target alias cpm65 works")

        # 2. マクロ (6502 / 65C02)
        macro_src = os.path.join(td, "macros.c")
        with open(macro_src, "w", encoding="utf-8") as f:
            f.write(
                "#ifdef __SGCC_CPU_6502__\nint cpu6502 = 1;\n#endif\n"
                "#ifdef __SGCC_CPU_65C02__\nint cpu65c02 = 1;\n#endif\n"
                "#ifdef __SGCC_6502__\nint family = 1;\n#endif\n"
                "#ifdef __6502__\nint m6502 = 1;\n#endif\n"
                "#ifdef __CPM65__\nint cpm65 = 1;\n#endif\n"
                "#ifdef __65C02__\nint m65c02 = 1;\n#endif\n"
            )
        for cpu, yes, no in (
            ("6502", ("cpu6502", "family", "m6502", "cpm65"), ("cpu65c02", "m65c02")),
            ("65c02", ("cpu65c02", "family", "m6502", "cpm65", "m65c02"), ("cpu6502",)),
        ):
            r = subprocess.run([sgcc, "--target=6502", f"--cpu={cpu}", "-E", macro_src],
                               capture_output=True, text=True)
            check(r.returncode == 0 and all(x in r.stdout for x in yes) and
                  all(x not in r.stdout for x in no),
                  f"predefined macros for --cpu={cpu}")

        # 3. 総合 C テスト（6502 と 65C02）: 実行・ヘッダ・再配置
        core_com = {}
        for cpu, runner_path in (("6502", runner), ("65c02", runner65)):
            _, out, _ = compile_c("core_" + cpu, CORE_SRC, (f"--cpu={cpu}",))
            if not os.path.exists(out):
                continue
            core_com[cpu] = out
            raw = open(out, "rb").read()
            verify_com(raw, f"core_{cpu}.com", check)
            for extra in ((), ("--page=8", "--zp=64")):
                rr = run_com(runner_path, out, extra)
                check(rr.returncode == 0 and rr.stdout == b"CORE_OK\r\n",
                      f"core {cpu} runs with {'reloc' if extra else 'default'}: rc={rr.returncode} out={rr.stdout!r} err={rr.stderr.decode(errors='replace').strip()}")
        if "6502" in core_com and "65c02" in core_com:
            raw65 = open(core_com["65c02"], "rb").read()
            raw02 = open(core_com["6502"], "rb").read()
            check(b"\x64\x02\x64\x03" in raw65,
                  "65c02 output contains STZ zero-page ($64) for startup FP clear")
            check(b"\x64\x02\x64\x03" not in raw02,
                  "6502 output does not use STZ")
            check(raw65 != raw02, "6502 and 65c02 outputs differ")

        # 4. ランタイム（putint/puts/文字列関数）の出力を厳密に確認
        _, run_com_path, _ = compile_c("runtime", RUNTIME_SRC)
        if os.path.exists(run_com_path):
            raw = open(run_com_path, "rb").read()
            verify_com(raw, "runtime.com", check)
            for extra in ((), ("--page=30", "--zp=72")):
                rr = run_com(runner, run_com_path, extra)
                check(rr.returncode == 0 and rr.stdout == EXPECTED_RUNTIME,
                      f"runtime output ({'reloc' if extra else 'default'}): rc={rr.returncode} out={rr.stdout!r} err={rr.stderr.decode(errors='replace').strip()}")

        # 4b. インラインアセンブラ (6502 / 65C02)
        asm_src = r"""
int result;
int main(void) {
    asm("lda #$41\n sta result");
    __asm__ volatile("ldx #3\nloop1: dex\n bne loop1\n lda #$20\n clc\n adc result\n sta result");
    asm("lda result; cmp #$61; bne bad1\n lda #$07\n sta result\n jmp done1\nbad1: lda #$00\n sta result\ndone1:");
    asm("jmp over1\n .byte $99\nover1: nop");
    putint(result);
    putchar('\n');
    return 0;
}
"""
        _, asm_com, _ = compile_c("inline_asm", asm_src)
        if os.path.exists(asm_com):
            raw = open(asm_com, "rb").read()
            verify_com(raw, "inline_asm.com", check)
            rr = run_com(runner, asm_com)
            check(rr.returncode == 0 and rr.stdout == b"7\n",
                  f"6502 inline asm runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        asm65_src = r"""
int main(void) {
    *(volatile unsigned char *)0x10 = 1;
    asm("stz 0x10");
    putint(*(volatile unsigned char *)0x10);
    putchar('\n');
    return 0;
}
"""
        _, asm65_com, _ = compile_c("inline_asm_65c02", asm65_src, ("--cpu=65c02",))
        if os.path.exists(asm65_com):
            raw = open(asm65_com, "rb").read()
            verify_com(raw, "inline_asm_65c02.com", check)
            rr = run_com(runner65, asm65_com)
            check(rr.returncode == 0 and rr.stdout == b"0\n",
                  f"65c02 inline asm STZ runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 4c. ソフト実行時のバイトコード IR → ネイティブ展開
        vm_src = r"""
#include <stdio.h>
int main(void) {
    double x = 1.5;
    x = x * 2.0;
    double y = 1.0 / 4.0;
    long long a = 1LL << 40;
    long long b = a + a;
    long long q = b / 0x100000000LL;
    long long m = b % 1000LL;
    printf("%g %.2f %d %d %d\n", x, y, (int)q, (int)(b >> 40), (int)m);
    return 0;
}
"""
        _, vm_com, _ = compile_c("soft_vm", vm_src)
        if os.path.exists(vm_com):
            raw = open(vm_com, "rb").read()
            verify_com(raw, "soft_vm.com", check)
            check(len(raw) <= 0xFD00, f"soft_vm.com fits CP/M-65 TPA ({len(raw)} bytes)")
            for extra in ((), ("--page=8", "--zp=64")):
                rr = run_com(runner, vm_com, extra)
                check(rr.returncode == 0 and rr.stdout == b"3 0.25 512 2 552\n",
                      f"soft_vm runs ({'reloc' if extra else 'default'}): rc={rr.returncode} "
                      f"out={rr.stdout!r} err={rr.stderr.decode(errors='replace').strip()}")
        cx_src = r"""
#include <stdio.h>
#include <complex.h>
int main(void) {
    double complex z = 1.0 + 2.0 * I;
    double complex w = z * z;
    double complex q = w / z;
    putint((int)creal(w)); putchar(' '); putint((int)cimag(w)); putchar('\n');
    putint((int)creal(q)); putchar(' '); putint((int)cimag(q)); putchar('\n');
    putint((int)cabs(3.0 + 4.0 * I)); putchar(' ');
    putint(z == 1.0 + 2.0 * I); putchar('\n');
    return 0;
}
"""
        _, cx_com, _ = compile_c("soft_vm_complex", cx_src, ("--cpu=65c02",))
        if os.path.exists(cx_com):
            raw = open(cx_com, "rb").read()
            verify_com(raw, "soft_vm_complex.com", check)
            rr = run_com(runner65, cx_com)
            check(rr.returncode == 0 and rr.stdout == b"-3 4\n1 2\n5 1\n",
                  f"65c02 complex soft runtime runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 4d. 1 ファイル→1 ELF オブジェクト→複数オブジェクトリンク＋逆アセンブリ・マップ
        def compile_obj(name, source, extra=()):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=6502", *extra, "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name}: compile to ELF object (rc={rr.returncode} err={rr.stderr.strip()})")
            if os.path.exists(obj):
                raw = open(obj, "rb").read()
                check(len(raw) >= 52 and raw[:4] == b"\x7fELF" and raw[4] == 1 and
                      raw[5] == 1 and struct.unpack_from("<H", raw, 16)[0] == 1 and
                      struct.unpack_from("<H", raw, 18)[0] == 0x6502,
                      f"{name}: ELF32 little-endian ET_REL 6502 object")
            return obj

        def_src = os.path.join(td, "obj_default.c")
        with open(def_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        r = subprocess.run([sgcc, "--target=6502", "-c", def_src], cwd=td,
                           capture_output=True, text=True)
        check(r.returncode == 0 and os.path.exists(os.path.join(td, "obj_default.o")),
              f"-c default output is <input>.o (rc={r.returncode} err={r.stderr.strip()})")
        o_lib = compile_obj("obj_lib", "int add(int a, int b) { return a + b; }\n")
        o_main = compile_obj(
            "obj_main",
            "#include <stdio.h>\n"
            "int add(int, int);\n"
            "int main(void) { printf(\"OBJ_%d\\n\", add(20, 22)); return 0; }\n")
        o_asm = compile_obj(
            "obj_c02", "int puts(const char *);\n"
            "int main(void) { puts(\"C02_OBJ\"); return 0; }\n",
            ("--cpu=65c02",))
        o_und = compile_obj("obj_und",
                            "int nope(int);\nint main(void) { return nope(1); }\n")
        o_dup1 = compile_obj("obj_dup1", "int dupfn(void) { return 1; }\n")
        o_dup2 = compile_obj("obj_dup2", "int dupfn(void) { return 2; }\n")
        o_dupm = compile_obj(
            "obj_dupm", "int dupfn(void);\nint main(void) { return dupfn(); }\n")
        o_nomain = compile_obj("obj_nomain", "int helper(int x) { return x + 1; }\n")

        linked = os.path.join(td, "objs_linked.com")
        lmap = os.path.join(td, "objs_linked.map")
        ldis = os.path.join(td, "objs_linked.dis")
        r = subprocess.run([sgcc, o_lib, o_main, "-o", linked, "-Map", lmap,
                            "--disasm-out", ldis], capture_output=True, text=True)
        check(r.returncode == 0 and os.path.exists(linked),
              f"multi-object link: rc={r.returncode} err={r.stderr.strip()}")
        if os.path.exists(linked):
            raw = open(linked, "rb").read()
            verify_com(raw, "objs_linked.com", check)
            check(len(raw) <= 0xFD00, f"objs_linked.com fits TPA ({len(raw)} bytes)")
            for extra in ((), ("--page=8", "--zp=64")):
                rr = run_com(runner, linked, extra)
                check(rr.returncode == 0 and rr.stdout == b"OBJ_42\n",
                      f"multi-object linked .COM runs ({'reloc' if extra else 'default'}): "
                      f"rc={rr.returncode} out={rr.stdout!r} "
                      f"err={rr.stderr.decode(errors='replace').strip()}")
            m = open(lmap, encoding="utf-8").read() if os.path.exists(lmap) else ""
            check(".text.startup" in m and "add" in m and "main" in m and
                  "sections:" in m and "symbols:" in m, "link map has sections and symbols")
            d = open(ldis, encoding="utf-8").read() if os.path.exists(ldis) else ""
            check("sgcc 6502 linked disassembly" in d and "main:" in d and "JSR" in d,
                  "whole-program disassembly at link time")
        # 65C02 のオブジェクトもリンク・実行できる
        linked65 = os.path.join(td, "obj_c02.com")
        r = subprocess.run([sgcc, o_asm, "-o", linked65], capture_output=True, text=True)
        if r.returncode == 0 and os.path.exists(linked65):
            verify_com(open(linked65, "rb").read(), "obj_c02.com", check)
            rr = run_com(runner65, linked65)
            check(rr.returncode == 0 and rr.stdout == b"C02_OBJ\r\n",
                  f"65c02 object link runs: rc={rr.returncode} out={rr.stdout!r}")
        else:
            check(False, f"65c02 object link: rc={r.returncode} err={r.stderr.strip()}")
        # 個別（オブジェクト）と全体（.COM）の逆アセンブリ
        r = subprocess.run([sgcc, "-d", o_lib], capture_output=True, text=True)
        check(r.returncode == 0 and "Disassembly of section .text" in r.stdout and
              "add:" in r.stdout and "ABS16" in r.stdout,
              f"object disassembly: rc={r.returncode} err={r.stderr.strip()}")
        r = subprocess.run([sgcc, "--disasm", linked], capture_output=True, text=True)
        check(r.returncode == 0 and "sgcc 6502 linked .COM disassembly" in r.stdout and
              " JSR " in r.stdout,
              f"linked .COM disassembly: rc={r.returncode} err={r.stderr.strip()}")
        r = subprocess.run([sgcc, o_lib, o_und, "-o", os.path.join(td, "bad.com")],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "undefined reference to 'nope'" in r.stderr,
              f"object link reports undefined reference: {r.stderr.strip()}")
        r = subprocess.run([sgcc, o_dup1, o_dup2, o_dupm, "-o", os.path.join(td, "bad.com")],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "duplicate symbol 'dupfn'" in r.stderr,
              f"object link rejects duplicate symbol: {r.stderr.strip()}")
        r = subprocess.run([sgcc, o_nomain, "-o", os.path.join(td, "bad.com")],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "main()/startup" in r.stderr,
              f"object link without main is rejected: {r.stderr.strip()}")
        # long long の実行時もリンク時に 1 回だけ入り、オブジェクト間で動く
        o_ll = compile_obj(
            "obj_ll",
            "int putint(int);\nint putchar(int);\n"
            "long long mk(long long a) { return a * 3 + 7; }\n"
            "int main(void) {\n"
            "    long long v = mk(1LL << 33);\n"
            "    putint((int)(v >> 33)); putchar('\\n');\n"
            "    return 0;\n"
            "}\n")
        ll_com = os.path.join(td, "obj_ll.com")
        r = subprocess.run([sgcc, o_ll, "-o", ll_com], capture_output=True, text=True)
        if r.returncode == 0 and os.path.exists(ll_com):
            verify_com(open(ll_com, "rb").read(), "obj_ll.com", check)
            rr = run_com(runner, ll_com)
            check(rr.returncode == 0 and rr.stdout == b"3\n",
                  f"long long object link runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        else:
            check(False, f"long long object link: rc={r.returncode} err={r.stderr.strip()}")
        # 通常の 1 ファイルコンパイルでも整数だけの printf が動く
        _, pint_com, _ = compile_c(
            "printf_int", '#include <stdio.h>\nint main(void) { printf("%d\\n", 42); return 0; }\n')
        if os.path.exists(pint_com):
            verify_com(open(pint_com, "rb").read(), "printf_int.com", check)
            rr = run_com(runner, pint_com)
            check(rr.returncode == 0 and rr.stdout == b"42\n",
                  f"printf int single file runs: rc={rr.returncode} out={rr.stdout!r}")

        # 5. CPU の指定の誤り・未対応機能のエラー
        err_src = os.path.join(td, "err.c")
        with open(err_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        out_err = os.path.join(td, "err.com")
        for cpu in ("65816", "65c816"):
            r = subprocess.run([sgcc, "--target=6502", f"--cpu={cpu}", "-o", out_err, err_src],
                               capture_output=True, text=True)
            check(r.returncode == 1 and "not supported yet" in r.stderr and "future work" in r.stderr,
                  f"{cpu} is rejected as future work")
        r = subprocess.run([sgcc, "--target=6502", "--cpu=68000", "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown CPU" in r.stderr, "unknown 6502 CPU is rejected")
        r = subprocess.run([sgcc, "--target=65c02", "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown target" in r.stderr,
              "--target=65c02 is not a silent alias (use --cpu=65c02)")

        def expect_error(name, src, needle, args=("--target=6502",)):
            p = os.path.join(td, name + ".c")
            o = os.path.join(td, name + ".com")
            with open(p, "w", encoding="utf-8") as f:
                f.write(src)
            rr = subprocess.run([sgcc, *args, "-o", o, p], capture_output=True, text=True)
            check(rr.returncode == 1 and needle in rr.stderr,
                  f"{name}: rejected with '{needle}' (rc={rr.returncode} stderr={rr.stderr.strip()})")

        expect_error("err_asm_unknown",
                     'int main(void) { asm("bogus"); return 0; }\n',
                     "6502 inline asm")
        expect_error("err_asm_stz_6502",
                     'int main(void) { asm("stz $10"); return 0; }\n',
                     "requires --cpu=65c02",
                     args=("--target=6502", "--cpu=6502"))
        expect_error("err_asm_undef",
                     'int main(void) { asm("jmp nosuch"); return 0; }\n',
                     "undefined reference")
        compile_c("ok_float_global", "double d;\nint main(void){return 0;}\n")
        compile_c("ok_float_local",
                  "int main(void){double d = 1.0; return (int)d;}\n")
        compile_c("ok_ll", "long long x;\nint main(void){return 0;}\n")
        _, struct_com, _ = compile_c(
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
        if os.path.exists(struct_com):
            rr = run_com(runner, struct_com)
            check(rr.returncode == 0 and rr.stdout == b"STRUCT_OK\r\n",
                  f"struct by-value arg/return: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        expect_error("err_nomain", "int f(void){return 1;}\n", "main() is not defined")
        expect_error("err_undef", "int main(void){return missing();}\n", "undefined reference")

    print(f"test_sgcc_6502: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
