#!/usr/bin/env python3
"""sgcc のリンカースクリプト対応のホスト試験（2026-12-15）。

    python3 scripts/test_sgcc_link.py

- sgcc_link.c の配置エンジン単体試験
- M33（SGX）・Z80（CP/M-80）・6502（CP/M-65）・x86（DOS .COM）の
  -T スクリプトと __attribute__((section("..."))) の結合試験
- スクリプト／配置エラーの検査
"""
import hostcc
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
CPU_DIR = os.path.join(REPO, "apps", "lib", "cpu")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c",
        "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))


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

    with tempfile.TemporaryDirectory(prefix="sgcc_link_test_") as td:
        # 1. 配置エンジン単体試験
        unit_exe = os.path.join(td, "test_link_unit")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_PLAIN_ALLOC",
            f"-I{SGCC_DIR}", f"-I{INC_DIR}",
            f"-I{os.path.join(REPO, 'src')}",
            os.path.join(SGCC_DIR, "sgcc_link.c"),
            os.path.join(SGCC_DIR, "sgcc_pp.c"),
            os.path.join(REPO, "src", "filer", "fdisasm.c"),
            os.path.join(HERE, "host_sgcc", "test_link_unit.c"),
            "-o", unit_exe,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "build linker engine unit test")
        if r.returncode == 0:
            rr = subprocess.run([unit_exe], capture_output=True, text=True)
            check(rr.returncode == 0 and " 0 NG" in rr.stdout,
                  f"linker engine unit tests ({rr.stdout.strip()})")
        else:
            sys.stderr.write(r.stderr)

        # 2. ホストの sgcc（ASan + UBSan + -Werror）
        exe = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST",
            f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
            *SGCC_SRCS, "-o", exe,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stderr + "\n")
            print(f"test_sgcc_link: {ok} OK, {ng} NG")
            return 1
        check(True, "host build sgcc with ASan+UBSan+-Werror")

        # CP/M のホストランナー
        run80 = os.path.join(td, "run_cpm80")
        r = hostcc.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", CPU_DIR,
            os.path.join(HERE, "host_cpu", "run_cpm80.c"),
            os.path.join(CPU_DIR, "cpu_z80.c"), "-o", run80,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "build host CP/M-80 runner")
        run65 = os.path.join(td, "run_cpm65")
        r = hostcc.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", CPU_DIR,
            os.path.join(HERE, "host_cpu", "run_cpm65.c"),
            os.path.join(CPU_DIR, "cpu6502.c"), "-o", run65,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "build host CP/M-65 runner")
        run68 = os.path.join(td, "run_m68k")
        r = hostcc.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", CPU_DIR,
            os.path.join(HERE, "host_cpu", "run_m68k.c"),
            os.path.join(CPU_DIR, "cpu68000.c"), "-o", run68,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "build host 68000 runner")

        def compile_target(name, target, source, script, out_ext,
                           extra_args=(), expect=0, out_name=None):
            src = os.path.join(td, name + ".c")
            ld = os.path.join(td, name + ".ld")
            out = os.path.join(td, out_name or (name + out_ext))
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            with open(ld, "w", encoding="utf-8") as f:
                f.write(script)
            args = [exe, f"--target={target}", *extra_args, "-T", ld, "-o", out, src]
            rr = subprocess.run(args, capture_output=True, text=True)
            if expect == 0:
                check(rr.returncode == 0,
                      f"{name}: compile with linker script (stderr={rr.stderr.strip()})")
            else:
                check(rr.returncode == expect,
                      f"{name}: exit code {expect} (got {rr.returncode}, stderr={rr.stderr.strip()})")
            return out, rr

        # 3. M33 (SGX): セクション属性・ENTRY・スクリプト記号・再配置表
        m33_src = r'''
extern char __link_magic[];
int hotval __attribute__((section(".data.hot"))) = 7;
int coldval;
int hotfn(int x) __attribute__((section(".text.hot")));
int coldfn(int x) __attribute__((section(".text.cold")));
int hotfn(int x) { return x + hotval; }
int coldfn(int x) { return x * 2 + coldval; }
void *hotptr = (void *)hotfn;
void *magicptr = (void *)__link_magic;
int main(void) {
    coldval = 5;
    return hotfn(coldfn(3)) + (magicptr == (void *)0x4000 ? 0 : 2);
}
'''
        m33_ld = r'''
ENTRY(_sgcc_start)
MEMORY {
  img (rxw) : ORIGIN = 0x00000054, LENGTH = 0x4000
}
SECTIONS {
  .text.hot 0x0100 : { *(.text.hot) } > img
  .text 0x0400 : { *(.text) } > img
  .text.cold 0x1800 : { *(.text.cold) } > img
  .rodata 0x2000 : { *(.rodata .rodata.*) } > img
  .data 0x2100 : { *(.data) } > img
  .data.hot 0x2200 : { *(.data.hot) } > img
  .bss (NOLOAD) : { *(.bss .bss.*) } > img
  __link_magic = 0x4000;
}
'''
        out_m33, rr = compile_target("m33_link", "m33-sgx", m33_src, m33_ld, ".sgx",
                                     ("-O0",)) # 番地と大きさを見るので形を決める
        if rr.returncode == 0:
            d = open(out_m33, "rb").read()
            magic, maj, mino, hsz, link_base, img_sz, bss_sz, entry = \
                struct.unpack_from("<IHHIIIII", d, 0)
            reloc_cnt, = struct.unpack_from("<I", d, 68)
            check(magic == 0x31584753 and maj == 5 and hsz == 84 and link_base == 0,
                  "M33: SGX header fields")
            check(len(d) == img_sz + reloc_cnt * 4,
                  "M33: file size == image_size + reloc_count*4")
            check(entry == 0x401, f"M33: ENTRY(_sgcc_start) at 0x401 (got 0x{entry:x})")
            check(img_sz == 0x2204 and bss_sz == 0x5c,
                  f"M33: image_size=0x2204 bss_size=0x5c (got 0x{img_sz:x}, 0x{bss_sz:x})")
            vals = sorted((struct.unpack_from("<I", d, 0x2100)[0],
                           struct.unpack_from("<I", d, 0x2104)[0]))
            check(vals == [0x101, 0x4000],
                  f"M33: data relocations point to hotfn and script symbol ({vals})")
            check(struct.unpack_from("<I", d, 0x2200)[0] == 7,
                  "M33: .data.hot variable placed at 0x2200")
            relocs_ok = True
            for i in range(reloc_cnt):
                off, = struct.unpack_from("<I", d, img_sz + i * 4)
                if (off & 3) != 0 or off + 4 > img_sz:
                    relocs_ok = False
                    break
            check(relocs_ok, "M33: all relocation offsets aligned and in bounds")
            # 0x100 に hotfn の Thumb 命令、0x400 に起動コードが入っている
            check(d[0x100:0x102] == b"\xf8\xb5", "M33: .text.hot starts at 0x0100")
            check(d[0x400:0x402] != b"\x00\x00", "M33: .text starts at 0x0400")

        # 4. Z80 (CP/M-80): 高低 2 つの MEMORY とスクリプト記号
        z80_src = r'''
void puts(const char *s);
void putint(int v);
extern char __link_magic[];
int hotval __attribute__((section(".data.hot"))) = 7;
int coldval;
int hotfn(int x) __attribute__((section(".text.hot")));
int coldfn(int x) __attribute__((section(".text.cold")));
int hotfn(int x) { return x + hotval; }
int coldfn(int x) { return x * 2 + coldval; }
int main(void) {
    coldval = 5;
    puts("LINKZ_OK");
    putint(hotfn(coldfn(3)));
    puts(" ");
    putint((int)(unsigned)__link_magic);
    puts("");
    return 0;
}
'''
        z80_ld = r'''
MEMORY {
  low (rwx)  : ORIGIN = 0x012B, LENGTH = 0x3000
  high (rwx) : ORIGIN = 0x4000, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > low
  .rodata : { *(.rodata .rodata.*) } > low
  .data : { *(.data) } > low
  .data.hot : { *(.data.hot) } > low
  .bss : { *(.bss) } > low
  .text.hot : { *(.text.hot) } > high
  .text.cold : { *(.text.cold) } > high
  __link_magic = 0x4000;
}
'''
        out_z80, rr = compile_target("z80_link", "z80", z80_src, z80_ld, ".com")
        if rr.returncode == 0:
            rr2 = subprocess.run([run80, out_z80], capture_output=True, timeout=60)
            check(rr2.returncode == 0 and rr2.stdout == b"LINKZ_OK\r\n18 \r\n16384\r\n",
                  f"Z80: linked CP/M-80 program runs (out={rr2.stdout!r})")

        # 5. 6502 (CP/M-65): 再配置表を保ったまま高低 2 領域へ配置
        m65_ld = r'''
MEMORY {
  low (rwx)  : ORIGIN = 0x0100, LENGTH = 0x1800
  high (rwx) : ORIGIN = 0x2000, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > low
  .data : { *(.data) } > low
  .data.hot : { *(.data.hot) } > low
  .bss : { *(.bss) } > low
  .rodata : { *(.rodata .rodata.*) } > high
  .text.hot : { *(.text.hot) } > high
  .text.cold : { *(.text.cold) } > high
  __link_magic = 0x1234;
}
'''
        m65_src = z80_src.replace("LINKZ_OK", "LINK65_OK")
        out_65, rr = compile_target("m65_link", "6502", m65_src, m65_ld, ".com")
        if rr.returncode == 0:
            rr2 = subprocess.run([run65, out_65], capture_output=True, timeout=60)
            # CP/M-65 は絶対番地へ load base 0x0200 を足すので、0x1234 -> 0x1434 (5172)
            check(rr2.returncode == 0 and rr2.stdout == b"LINK65_OK\r\n18 \r\n5172\r\n",
                  f"6502: linked CP/M-65 program runs (out={rr2.stdout!r})")

        # 6. x86 (DOS .COM): バイト配置と起動コードの bss クリア即値を確認
        x86_src = r'''
extern char __link_magic[];
int hotval __attribute__((section(".data.hot"))) = 7;
int coldval;
int hotfn(int x) __attribute__((section(".text.hot")));
int coldfn(int x) __attribute__((section(".text.cold")));
int *hotptr = &hotval;
void *magicptr = (void *)__link_magic;
int hotfn(int x) { return x + hotval; }
int coldfn(int x) { return x * 2 + coldval; }
int main(void) {
    coldval = 5;
    return hotfn(coldfn(3)) + (magicptr == (void *)0x2345 ? 0 : 100);
}
'''
        x86_ld = r'''
MEMORY {
  code (rx) : ORIGIN = 0x0100, LENGTH = 0x2000
  data (rw) : ORIGIN = 0x2100, LENGTH = 0x0f00
  high (rx) : ORIGIN = 0x3000, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > code
  .rodata : { *(.rodata .rodata.*) } > data
  .data 0x2100 : { *(.data) } > data
  .data.hot 0x2200 : { *(.data.hot) } > data
  .bss (NOLOAD) : { *(.bss .bss.*) } > data
  .text.hot : { *(.text.hot) } > high
  .text.cold : { *(.text.cold) } > high
  __link_magic = 0x2345;
}
'''
        out_x86, rr = compile_target("x86_link", "x86", x86_src, x86_ld, ".com")
        if rr.returncode == 0:
            raw = open(out_x86, "rb").read()
            check(raw[:2] == b"\x8c\xc8", "x86: .COM starts at 0x0100 with startup code")
            check(struct.unpack_from("<H", raw, 0x2100 - 0x100)[0] in (0x2200, 0x2345),
                  "x86: .data pointers relocated at 0x2100")
            p0 = struct.unpack_from("<H", raw, 0x2100 - 0x100)[0]
            p1 = struct.unpack_from("<H", raw, 0x2102 - 0x100)[0]
            check(sorted((p0, p1)) == [0x2200, 0x2345],
                  f"x86: data pointer values are hotval and script symbol ({p0:x},{p1:x})")
            check(struct.unpack_from("<H", raw, 0x2200 - 0x100)[0] == 7,
                  "x86: .data.hot variable placed at 0x2200")
            check(struct.unpack_from("<H", raw, 10)[0] == 0x2202 and
                  struct.unpack_from("<H", raw, 13)[0] == 21,
                  "x86: startup bss clear immediate patched (0x2202, 21 words)")

        # 6b. 68000: 固定ベクタ表の後ろに置き、高低 2 領域へ配置して実行
        m68k_ld = r'''
MEMORY {
  low (rwx)  : ORIGIN = 0x0100, LENGTH = 0x3000
  high (rwx) : ORIGIN = 0x8000, LENGTH = 0x2000
}
SECTIONS {
  .text : { *(.text) } > low
  .rodata : { *(.rodata .rodata.*) } > low
  .data : { *(.data) } > low
  .data.hot : { *(.data.hot) } > low
  .bss (NOLOAD) : { *(.bss) } > low
  .text.hot : { *(.text.hot) } > high
  .text.cold : { *(.text.cold) } > high
  __link_magic = 0x4000;
  __stack_top = 0x000FF000;
}
'''
        m68k_src = z80_src.replace("LINKZ_OK", "LINK68_OK")
        out_68, rr = compile_target("m68k_link", "68000", m68k_src, m68k_ld, ".bin")
        if rr.returncode == 0:
            raw = open(out_68, "rb").read()
            check(len(raw) >= 0x8000, "68000: linked image covers the high region")
            check(raw[0xBC:0xC0] != b"\x00\x00\x00\x00",
                  "68000: TRAP #15 vector is filled in")
            rr2 = subprocess.run([run68, out_68], capture_output=True, timeout=120)
            check(rr2.returncode == 0 and rr2.stdout == b"LINK68_OK\r\n18 \r\n16384\r\n",
                  f"68000: linked image runs (out={rr2.stdout!r} err={rr2.stderr.decode(errors='replace').strip()})")

        # 7. エラー検査
        minimal = "int main(void) { return 0; }\n"
        base_ld = r'''
MEMORY { img (rxw) : ORIGIN = 0x00000054, LENGTH = 0x4000 }
SECTIONS {
  .text : { *(.text) } > img
  .rodata : { *(.rodata .rodata.*) } > img
  .data : { *(.data .data.*) } > img
  .bss (NOLOAD) : { *(.bss .bss.*) } > img
}
'''
        weird = "int weird __attribute__((section(\".weird\"))) = 1;\n" + minimal
        out, rr = compile_target("err_unplaced", "m33-sgx", weird, base_ld, ".sgx", expect=1)
        check("is not placed" in rr.stderr and ".weird" in rr.stderr,
              "unplaced input section is reported")
        out, rr = compile_target("err_overflow", "m33-sgx", minimal,
                                 "MEMORY { img : ORIGIN = 0x54, LENGTH = 0x100 }\n"
                                 "SECTIONS { .text : { *(.text) } > img }\n",
                                 ".sgx", ("-O0",), expect=1)
        check("overflows MEMORY" in rr.stderr, "MEMORY overflow is reported")
        out, rr = compile_target("err_entry", "m33-sgx", minimal,
                                 "ENTRY(no_such_symbol)\n" + base_ld, ".sgx", expect=1)
        check("ENTRY symbol" in rr.stderr, "undefined ENTRY is reported")
        out, rr = compile_target("err_bss_order", "m33-sgx", minimal,
                                 "MEMORY { img : ORIGIN = 0x54, LENGTH = 0x4000 }\n"
                                 "SECTIONS { .bss 0x54 : { *(.bss) } > img "
                                 ".text 0x400 : { *(.text) } > img }\n",
                                 ".sgx", expect=1)
        check(".bss" in rr.stderr, "SGX .bss must follow loaded image")
        out, rr = compile_target("err_lma", "m33-sgx",
                                 "int g = 3;\nint main(void) { return g; }\n",
                                 "MEMORY { rom : ORIGIN = 0x54, LENGTH = 0x4000\n"
                                 "         ram : ORIGIN = 0x3000, LENGTH = 0x1000 }\n"
                                 "SECTIONS { .text : { *(.text) } > rom "
                                 ".data : { *(.data) } > ram AT> rom "
                                 ".bss : { *(.bss) } > ram }\n",
                                 ".sgx", expect=1)
        check("VMA == LMA" in rr.stderr, "SGX rejects VMA != LMA")
        z80_base = ("MEMORY { low : ORIGIN = 0x0100, LENGTH = 0x3000 }\n"
                    "SECTIONS { .text : { *(.text) } > low"
                    " .rodata : { *(.rodata .rodata.*) } > low"
                    " .data : { *(.data) } > low"
                    " .bss : { *(.bss) } > low }\n")
        out, rr = compile_target("err_z80hdr", "z80", minimal, z80_base, ".com", expect=1)
        check("CP/M header" in rr.stderr, "Z80 rejects .text overlapping 0x0100 header")
        x86_bad = r'''
MEMORY { code : ORIGIN = 0x0200, LENGTH = 0x2000
         data : ORIGIN = 0x2100, LENGTH = 0x0f00 }
SECTIONS {
  .text 0x0200 : { *(.text) } > code
  .data : { *(.data) } > data
  .bss : { *(.bss) } > data
}
'''
        out, rr = compile_target("err_x86start", "x86", minimal, x86_bad, ".com", expect=1)
        check("startup code must be placed at 0x0100" in rr.stderr,
              "x86 rejects startup not at 0x0100")
        m68k_bad = r'''
MEMORY { low : ORIGIN = 0x0000, LENGTH = 0x4000 }
SECTIONS { .text : { *(.text) } > low
           .rodata : { *(.rodata .rodata.*) } > low
           .data : { *(.data) } > low
           .bss : { *(.bss) } > low }
'''
        out, rr = compile_target("err_m68k_hdr", "68000", minimal, m68k_bad, ".bin", expect=1)
        check("vector table" in rr.stderr, "68000 rejects sections overlapping the vector table")
        m68k_noload = r'''
MEMORY { low : ORIGIN = 0x0100, LENGTH = 0x4000 }
SECTIONS { .text (NOLOAD) : { *(.text) } > low
           .bss (NOLOAD) : { *(.bss) } > low }
'''
        out, rr = compile_target("err_m68k_noload", "68000", minimal, m68k_noload, ".bin", expect=1)
        check("cannot be NOLOAD" in rr.stderr, "68000 rejects NOLOAD code")
        m68k_lma = r'''
MEMORY { low : ORIGIN = 0x0100, LENGTH = 0x2000 }
SECTIONS { .text : { *(.text) } > low
           .data : AT(0x4000) { *(.data) } > low
           .bss : { *(.bss) } > low }
'''
        out, rr = compile_target("err_m68k_lma", "68000",
                                 "int g = 3;\nint main(void) { return g; }\n",
                                 m68k_lma, ".bin", expect=1)
        check("VMA == LMA" in rr.stderr, "68000 rejects VMA != LMA")
        out, rr = compile_target("err_m68k_entry", "68000", minimal,
                                 "ENTRY(no_such_symbol)\n" + m68k_ld, ".bin", expect=1)
        check("ENTRY symbol" in rr.stderr, "68000 reports undefined ENTRY")
        out, rr = compile_target("err_syntax", "m33-sgx", minimal,
                                 "MEMORY { img : ORIGIN = 0x54, LENGTH = 0x100 }\n"
                                 "SECTIONS { .text : { *(.text) } ]\n",
                                 ".sgx", expect=1)
        check(rr.returncode == 1 and "expected" in rr.stderr,
              "linker script syntax error is reported")
        src = os.path.join(td, "missing_script.c")
        open(src, "w").write(minimal)
        rr = subprocess.run([exe, "-T", os.path.join(td, "no_such.ld"), src,
                             "-o", os.path.join(td, "x.sgx")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "cannot open linker script" in rr.stderr,
              "missing linker script is reported")
        dense = os.path.join(td, "dense.ld")
        open(dense, "w").write("SECTIONS { .text 0x100 : { *(.text) } .odd 0x100 : { *(.odd) } }\n")
        rr = subprocess.run([exe, "-T", dense, src, "-o", os.path.join(td, "x.sgx")],
                            capture_output=True, text=True)
        check(rr.returncode == 1, "overlapping sections fail")

    print(f"test_sgcc_link: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
