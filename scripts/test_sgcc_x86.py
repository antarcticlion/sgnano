#!/usr/bin/env python3
"""sgcc の x86（8086/186/286、DOS .COM）ホスト＋pcemu（FreeDOS）結合テスト。

    python3 scripts/test_sgcc_x86.py

ホストで作った sgcc で .COM を作り、FreeDOS の起動フロッピーに入れて
pcemu のホスト診断ランナーで実行し、画面の出力を確かめる。
"""
import hostcc
import os
import shutil
import subprocess
import sys
import tempfile

import sgcc_elf_check as elfchk

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
DOS_IMG = os.path.join(REPO, "build_tools", "dos", "freedos14_boot.img")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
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

    if not os.path.exists(DOS_IMG):
        print("test_sgcc_x86: build_tools/dos/freedos14_boot.img is missing; skip")
        return 0

    with tempfile.TemporaryDirectory(prefix="sgcc_x86_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST", f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
            *SGCC_SRCS, "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stderr)
            return 1

        host_fat = os.path.join(td, "host_fat")
        r = hostcc.run([
            "gcc", "-O1", "-Wall", "-Wextra", "-Werror",
            "-I", os.path.join(REPO, "scripts", "host_fat"),
            "-I", os.path.join(REPO, "src"),
            "-o", host_fat, os.path.join(REPO, "scripts", "host_fat", "main.c"),
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("HOST_FAT COMPILE FAILED:\n" + r.stderr)
            return 1

        # pcemu のホスト診断ランナーを 486DX（FPU あり）で動くようにした写し
        run_src = open(os.path.join(REPO, "scripts", "host_cpu", "run_pcemu.c"),
                       encoding="utf-8").read()
        run_src = run_src.replace(
            "    pc_attach_drive(pc, 0x00u",
            "    pc_set_cpu_model(pc, CPU386_MODEL_486DX);\n    pc_attach_drive(pc, 0x00u",
        )
        run_c = os.path.join(td, "run_pcemu_dx.c")
        with open(run_c, "w", encoding="utf-8") as f:
            f.write(run_src)
        runner = os.path.join(td, "run_pcemu_dx")
        r = hostcc.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", os.path.join(REPO, "apps", "pcemu"),
            "-I", os.path.join(REPO, "apps", "lib", "cpu"),
            "-o", runner, run_c,
            os.path.join(REPO, "apps", "pcemu", "pc.c"),
            os.path.join(REPO, "apps", "pcemu", "bios.c"),
            os.path.join(REPO, "apps", "pcemu", "vga.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu386.c"),
            "-lm",
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("PCEMU RUNNER COMPILE FAILED:\n" + r.stderr)
            return 1

        # ELF オブジェクト出力（-c）
        def compile_obj(name, source, args=("--cpu=8086", "--fpu=none")):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=x86", *args, "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name}: -c rc={rr.returncode} err={rr.stderr.strip()}")
            return src, obj

        obj_src = r"""
int gdata = 7;
int gbss;
int *gp = &gdata;
static int sdata = 3;
const char *title = "TITLE";
const char msg[] = "hi";
static int helper(int x) { return x + sdata + gbss; }
int add(int a, int b) { return a + b + helper(a); }
int use(int x) { return add(x, gdata) + msg[0] + title[0]; }
int main(void) { return use(4) + *gp; }
"""
        _, obj_x86 = compile_obj("obj_x86", obj_src)
        if os.path.exists(obj_x86):
            try:
                o = elfchk.load(obj_x86)
                check(o["endian"] == "little" and o["header"]["type"] == 1 and
                      o["header"]["machine"] == 3 and o["header"]["flags"] == 0,
                      "x86 object: ELF32 little-endian ET_REL EM_386 (flags 0)")
                check(all(k in o["section"] for k in
                          (".text", ".data", ".rodata", ".bss", ".rela.text",
                           ".symtab", ".strtab", ".shstrtab")) and
                      o["section"][".bss"]["type"] == 8,
                      "x86 object: .text/.data/.rodata/.bss/.rela.text/.symtab")
                syms = elfchk.symbols_by_name(o)
                check(len(syms) == len(o["symbols"]) - 1,
                      "x86 object: symbol names are unique")
                check(syms.get("add", {}).get("bind") == 1 and
                      syms.get("add", {}).get("type") == 2 and
                      syms.get("helper", {}).get("bind") == 0 and
                      syms.get("gdata", {}).get("sec") == ".data" and
                      syms.get("gbss", {}).get("sec") == ".bss" and
                      syms.get("sdata", {}).get("bind") == 0 and
                      syms.get("gp", {}).get("sec") == ".data",
                      "x86 object: symbols add/helper/gdata/gbss/sdata/gp")
                check(syms.get("stdin", {}).get("bind") == 0 and
                      syms.get("stdin", {}).get("sec") == ".bss" and
                      syms.get("puts", {}).get("bind") == 0 and
                      syms.get("puts", {}).get("type") == 2 and
                      syms.get("puts", {}).get("sec") == ".text",
                      "x86 object: per-object runtime symbols are LOCAL")
                rel_text = o["relas"].get(".text", [])
                text_sec = o["section"][".text"]
                text_raw = o["raw"][text_sec["off"]:text_sec["off"] + text_sec["size"]]
                check(len(rel_text) >= 3 and
                      all(r["type"] in (20, 21) for r in rel_text) and
                      all(0 <= r["offset"] < text_sec["size"] for r in rel_text),
                      f"x86 object: .text relocation types/offsets valid ({len(rel_text)})")
                rel16 = [r for r in rel_text if r["type"] == 21]
                check(len(rel16) >= 3 and
                      all(r["addend"] == -2 for r in rel16) and
                      all(r["offset"] >= 1 and
                          text_raw[r["offset"] - 1] in (0xE8, 0xE9) and
                          text_raw[r["offset"]:r["offset"] + 2] == b"\x00\x00"
                          for r in rel16),
                      "x86 object: R_386_PC16 at rel16 field after E8/E9, addend -2")
                check(any(r["sym_name"] == "add" for r in rel16) and
                      any(r["sym_name"] == "use" for r in rel16),
                      "x86 object: PC16 relocations reference add and use")
                rel_data = o["relas"].get(".data", [])
                data_sec = o["section"][".data"]
                check(len(rel_data) >= 1 and
                      all(r["type"] == 20 and
                          0 <= r["offset"] < data_sec["size"]
                          for r in rel_data) and
                      any(r["sym_name"] == "gdata" and r["addend"] == 0
                          for r in rel_data),
                      "x86 object: .data R_386_16 relocation to gdata")
                all_names = {x["name"] for x in o["symbols"]}
                for r in rel_text + rel_data:
                    if r["sym_name"] not in all_names:
                        check(False, f"x86 object: relocation symbol {r['sym_name']} missing")
                        break
            except ValueError as e:
                check(False, f"x86 object: parse failed ({e})")

        fp_obj_src = r"""
double d = 1.5;
int main(void) { double x = d * 2.0; return (int)x; }
"""
        _, obj_fp = compile_obj("obj_x86_fp", fp_obj_src, ("--cpu=286", "--fpu=287"))
        if os.path.exists(obj_fp):
            try:
                of = elfchk.load(obj_fp)
                sf = elfchk.symbols_by_name(of)
                rf = of["relas"].get(".text", [])
                check(of["endian"] == "little" and of["header"]["machine"] == 3 and
                      of["header"]["flags"] == (2 | (2 << 8)) and
                      sf.get("d", {}).get("sec") == ".data" and
                      any(r["sym_name"].startswith("__sgcc_f64_") and
                          r["type"] == 21 and r["addend"] == -2 for r in rf),
                      "x86 286/287 object: flags 0x0202 and soft runtime refs are UND")
            except ValueError as e:
                check(False, f"x86 FP object: parse failed ({e})")

        _, obj_lib = compile_obj("obj_x86_lib", "int mul(int a, int b) { return a * b; }\n")
        if os.path.exists(obj_lib):
            try:
                ol = elfchk.load(obj_lib)
                sl = elfchk.symbols_by_name(ol)
                check(".text" in ol["section"] and "main" not in sl and
                      sl.get("mul", {}).get("type") == 2 and
                      sl.get("mul", {}).get("bind") == 1,
                      "x86 library object has no main and defines mul")
            except ValueError as e:
                check(False, f"x86 library object: parse failed ({e})")

        def_src = os.path.join(td, "obj_default_x86.c")
        with open(def_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        rr = subprocess.run([sgcc, "--target=x86", "-c", def_src], cwd=td,
                            capture_output=True, text=True)
        check(rr.returncode == 0 and
              os.path.exists(os.path.join(td, "obj_default_x86.o")),
              "-c default output is <input>.o on x86")

        autoexec = os.path.join(td, "FDAUTO.BAT")
        with open(autoexec, "wb") as f:
            f.write(b"TEST.COM\r\n")

        def run_com_file(name, com, need):
            img = os.path.join(td, name + ".img")
            shutil.copyfile(DOS_IMG, img)
            subprocess.run([host_fat, img, "W", "TEST.COM", com],
                           capture_output=True, text=True, check=True)
            subprocess.run([host_fat, img, "W", "FDAUTO.BAT", autoexec],
                           capture_output=True, text=True, check=True)
            r = subprocess.run([runner, img, "500000000"], capture_output=True,
                               text=True, timeout=120)
            check(need in r.stdout, f"{name}: screen contains {need}")

        def run_com(name, source, args, need):
            src = os.path.join(td, name + ".c")
            com = os.path.join(td, name + ".com")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            r = subprocess.run([sgcc, "--target=x86", *args, "-o", com, src],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"{name}: compile (stderr={r.stderr.strip()})")
            if r.returncode != 0:
                return
            run_com_file(name, com, need)

        int_src = r"""
#include <stdio.h>
#include <string.h>
struct P { int a; int b; };
long gl = 0x12345678L;
static long f3(long a, long b, long c) { return a + b * 10 + c * 100; }
int main(void) {
    int bad = 0;
    long q = 123456L / 1000L;
    long r = 123456L % 1000L;
    if (q != 123L || r != 456L) bad |= 1;
    if ((0xFEDCBA98UL / 0x10000UL) != 0xFEDCUL) bad |= 2;
    if ((0xFEDCBA98UL % 0x10000UL) != 0xBA98UL) bad |= 4;
    if ((0xFEDCBA98UL >> 16) != 0xFEDCUL) bad |= 8;
    if ((gl >> 16) != 0x1234L) bad |= 16;
    if (f3(1L, 2L, 3L) != 321L) bad |= 32;
    struct P p = { 7, 9 };
    if (p.a + p.b != 16) bad |= 64;
    char buf[8];
    strcpy(buf, "ok");
    if (strcmp(buf, "ok") != 0 || strlen(buf) != 2) bad |= 128;
    printf("X86_%s %d\n", bad == 0 ? "OK" : "FAIL", bad);
    return bad;
}
"""
        run_com("int86", int_src, ["--cpu=8086", "--fpu=none"], "X86_OK")

        fp_src = r"""
#include <stdio.h>
int main(void) {
    int bad = 0;
    float f = 1.5f;
    double d = 2.25;
    if ((int)(f * 2.0f) != 3) bad |= 1;
    if ((int)(d * 4.0) != 9) bad |= 2;
    double q = 10.0 / 4.0;
    if ((int)(q * 4.0) != 10) bad |= 4;
    if (!(1.5 < 2.5) || (1.5 == 2.0)) bad |= 8;
    double z = 0.0;
    if (z) bad |= 16;
    long l = -100000L;
    if ((long)((double)l / 2.0) != -50000L) bad |= 32;
    printf("FPU_%s %d\n", bad == 0 ? "OK" : "FAIL", bad);
    return bad;
}
"""
        run_com("fp287", fp_src, ["--cpu=286", "--fpu=287"], "FPU_OK")

        link_src = r"""
#include <stdio.h>
extern char __link_magic[];
int hotval __attribute__((section(".data.hot"))) = 7;
int coldval;
int hotfn(int x) __attribute__((section(".text.hot")));
int coldfn(int x) __attribute__((section(".text.cold")));
int hotfn(int x) { return x + hotval; }
int coldfn(int x) { return x * 2 + coldval; }
int main(void) {
    coldval = 5;
    printf("LINKX86_OK %d %d\n", hotfn(coldfn(3)), (int)__link_magic);
    return 0;
}
"""
        link_ld = os.path.join(td, "x86_link.ld")
        with open(link_ld, "w", encoding="utf-8") as f:
            f.write(r"""
MEMORY {
  code (rx) : ORIGIN = 0x0100, LENGTH = 0x2000
  data (rw) : ORIGIN = 0x2100, LENGTH = 0x1000
  high (rx) : ORIGIN = 0x3000, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > code
  .data 0x2100 : { *(.data) } > data
  .data.hot 0x2200 : { *(.data.hot) } > data
  .bss (NOLOAD) : { *(.bss .bss.*) } > data
  .text.hot : { *(.text.hot) } > high
  .text.cold : { *(.text.cold) } > high
  .rodata : { *(.rodata .rodata.*) } > high
  __link_magic = 0x2345;
}
""")
        run_com("link86", link_src,
                ["--cpu=8086", "--fpu=none", "-T", link_ld],
                "LINKX86_OK 18 9029")

        # インラインアセンブラ (8086)
        ia_src = r"""
#include <stdio.h>
int result;
int other;
int main(void) {
    asm("mov ax, 0x41\n mov [result], ax");
    __asm__ volatile("mov cx, 3\nloop1: dec cx\n jnz loop1\n mov ax, 3\n sub ax, cx\n mov [other], ax");
    asm("mov ax, 0x1234\n cmp ax, 0x1234\n jne bad1\n mov ax, 0x42\n mov [result], ax\n jmp done1\nbad1: mov ax, 0\n mov [result], ax\ndone1:");
    asm("jmp after_data\n .byte 0x99\n .word 0x1234\nafter_data: inc word [other]");
    printf("X86IA_%d_%d\n", result, other);
    return 0;
}
"""
        run_com("inline86", ia_src, ["--cpu=8086", "--fpu=none"], "X86IA_66_4")

        # ELF オブジェクトリンク・-Map・-d・-T
        xl_o = compile_obj(
            "x86_link_lib",
            "int gbss;\nint gl = 3;\n"
            "int add(int a, int b) { return a + b + gbss; }\n")[1]
        xm_src_path, xm_o = compile_obj(
            "x86_link_main",
            "#include <stdio.h>\n"
            "extern int gbss;\nextern int gl;\n"
            "int add(int a, int b);\n"
            "int main(void) {\n"
            "    gbss = 4;\n"
            "    printf(\"X86LINK %d %d\\n\", add(1, 2), gl);\n"
            "    return 0;\n"
            "}\n")
        xout = os.path.join(td, "x86_linked.com")
        xmap = os.path.join(td, "x86_linked.map")
        xdis = os.path.join(td, "x86_linked.dis")
        rr = subprocess.run([sgcc, "--target=x86", xl_o, xm_o, "-o", xout,
                             "-Map", xmap, "--disasm-out", xdis],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(xout),
              f"x86 object link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(xout):
            raw = open(xout, "rb").read()
            check(raw[:2] == b"\x8c\xc8", "x86 object linked .COM starts with startup")
            run_com_file("x86_linked", xout, "X86LINK 7 3")
        if os.path.exists(xmap):
            mt = open(xmap, encoding="utf-8", errors="replace").read()
            check("sgcc x86 link map" in mt and "sections:" in mt and
                  "symbols:" in mt and "add" in mt and "main" in mt and
                  ".text" in mt and ".bss" in mt,
                  "x86 linked -Map has sections/symbols")
        else:
            check(False, "x86 linked -Map missing")
        if os.path.exists(xdis):
            dt = open(xdis, encoding="utf-8", errors="replace").read()
            check("; sgcc x86 linked disassembly" in dt and "main:" in dt and
                  "add:" in dt and "call" in dt.lower(),
                  "x86 linked --disasm-out has labels/instructions")
        else:
            check(False, "x86 linked --disasm-out missing")
        rr = subprocess.run([sgcc, "-d", xm_o], capture_output=True, text=True)
        check(rr.returncode == 0 and
              "; sgcc x86 object disassembly:" in rr.stdout and
              "Disassembly of section .text" in rr.stdout and
              "main:" in rr.stdout and "R_386_PC16" in rr.stdout and
              "R_386_16" in rr.stdout,
              f"x86 -d object: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(xout):
            rr = subprocess.run([sgcc, "-d", xout], capture_output=True, text=True)
            check(rr.returncode == 0 and
                  "; sgcc x86 linked .COM disassembly:" in rr.stdout and
                  "mov ax, cs" in rr.stdout,
                  f"x86 -d linked: rc={rr.returncode} err={rr.stderr.strip()}")
        # 混在（.o + .c）と -T
        mixx = os.path.join(td, "x86_mix.com")
        rr = subprocess.run([sgcc, "--target=x86", xl_o, xm_src_path,
                             "-o", mixx], capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(mixx),
              f"x86 mixed .o/.c link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(mixx):
            run_com_file("x86_mix", mixx, "X86LINK 7 3")
        xld = os.path.join(td, "obj_x86.ld")
        with open(xld, "w", encoding="utf-8") as f:
            f.write("""
MEMORY {
  code (rx) : ORIGIN = 0x0100, LENGTH = 0x2000
  data (rw) : ORIGIN = 0x2100, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > code
  .rodata 0x2300 : { *(.rodata .rodata.*) } > data
  .data 0x2100 : { *(.data) } > data
  .bss (NOLOAD) : { *(.bss .bss.*) } > data
}
""")
        xt = os.path.join(td, "x86_t.com")
        rr = subprocess.run([sgcc, "--target=x86", xl_o, xm_o,
                             "-T", xld, "-o", xt], capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(xt),
              f"x86 object -T: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(xt):
            raw = open(xt, "rb").read()
            check(raw[:2] == b"\x8c\xc8", "x86 object -T starts at 0x100")
            run_com_file("x86_t", xt, "X86LINK 7 3")
        # エラー: 重複・未定義・main なし
        xd1 = compile_obj("x86_dup1", "int dupx(void){return 1;}\n")[1]
        xd2 = compile_obj("x86_dup2", "int dupx(void){return 2;}\n")[1]
        rr = subprocess.run([sgcc, "--target=x86", xm_o, xd1, xd2,
                             "-o", os.path.join(td, "dupx.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "duplicate symbol 'dupx'" in rr.stderr,
              f"x86 link duplicate rejected: {rr.stderr.strip()}")
        rr = subprocess.run([sgcc, "--target=x86", xl_o,
                             "-o", os.path.join(td, "nomx.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "main()" in rr.stderr,
              f"x86 link missing main rejected: {rr.stderr.strip()}")
        xu = compile_obj(
            "x86_undef", "extern int nopex(void);\nint fx(void){return nopex();}\n")[1]
        rr = subprocess.run([sgcc, "--target=x86", xm_o, xl_o, xu,
                             "-o", os.path.join(td, "undx.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "undefined reference to 'nopex'" in rr.stderr,
              f"x86 link undefined rejected: {rr.stderr.strip()}")
        # 別アーキテクチャのオブジェクトの混在
        mx = os.path.join(td, "m33_other.o")
        m33_src = os.path.join(td, "m33_other.c")
        with open(m33_src, "w", encoding="utf-8") as f:
            f.write("int main(void){return 0;}\n")
        subprocess.run([sgcc, "--target=m33-sgx", "-c", m33_src, "-o", mx],
                       capture_output=True, text=True)
        rr = subprocess.run([sgcc, "--target=x86", xl_o, mx,
                             "-o", os.path.join(td, "badmix.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "different ELF machines" in rr.stderr,
              f"x86 mixed-arch objects rejected: {rr.stderr.strip()}")

        def x86_asm_error(name, source, needle, cpu="8086", expect=1):
            src = os.path.join(td, name + ".c")
            out = os.path.join(td, name + ".com")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=x86", f"--cpu={cpu}", "--fpu=none",
                                 "-o", out, src], capture_output=True, text=True)
            check(rr.returncode == expect and (needle in rr.stderr or expect == 0),
                  f"{name}: rc={rr.returncode} needle='{needle}' stderr={rr.stderr.strip()}")

        x86_asm_error("ia86_bad", 'int main(void) { asm("bogus"); return 0; }\n',
                      "x86 inline asm")
        x86_asm_error("ia86_undef", 'int main(void) { asm("jmp nosuch"); return 0; }\n',
                      "undefined reference")
        x86_asm_error("ia86_shift_8086", 'int main(void) { asm("shl ax, 3"); return 0; }\n',
                      "requires --cpu=186 or 286")
        x86_asm_error("ia86_shift_186", 'int main(void) { asm("shl ax, 3"); return 0; }\n',
                      "", cpu="186", expect=0)

    print(f"test_sgcc_x86: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
