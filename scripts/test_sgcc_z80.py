#!/usr/bin/env python3
"""sgcc の Z80（CP/M-80 .COM）ホスト試験。

    python3 scripts/test_sgcc_z80.py

ホストで作った sgcc で .COM を作り、CP/M-80 の BDOS を模した
scripts/host_cpu/run_cpm80.c と apps/lib/cpu/cpu_z80.c で実行する。
"""
import importlib.util
import hostcc
import os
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
RUNNER_SRC = os.path.join(HERE, "host_cpu", "run_cpm80.c")


def load_core():
    spec = importlib.util.spec_from_file_location(
        "sgcc_6502_test", os.path.join(HERE, "test_sgcc_6502.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.CORE_SRC, mod.RUNTIME_SRC, mod.EXPECTED_RUNTIME


def verify_com(raw, label, check):
    check(len(raw) >= 0x23, f"{label}: has entry jump + work area")
    if len(raw) < 3:
        return
    check(raw[0] == 0xC3, f"{label}: first byte is JP (0xc3)")
    target = raw[1] | (raw[2] << 8)
    check(0x0100 <= target < 0x0100 + len(raw),
          f"{label}: entry jump target 0x{target:04x} is inside the image")
    check(target >= 0x0123, f"{label}: entry target is after work area")
    check(len(raw) <= 0xFD00, f"{label}: image fits in the TPA")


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

    core_src, runtime_src, expected_runtime = load_core()

    with tempfile.TemporaryDirectory(prefix="sgcc_z80_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST", f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}",
            *SGCC_SRCS, "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        runner = os.path.join(td, "run_cpm80")
        r = hostcc.run([
            "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", CPU_DIR, RUNNER_SRC,
            os.path.join(CPU_DIR, "cpu_z80.c"), "-o", runner,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("RUNNER COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        def compile_c(name, source, args=(), expect=0):
            src = os.path.join(td, name + ".c")
            out = os.path.join(td, name + ".com")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=z80", *args, "-o", out, src],
                                capture_output=True, text=True)
            if expect == 0:
                check(rr.returncode == 0, f"{name}: compile (stderr={rr.stderr.strip()})")
            else:
                check(rr.returncode == expect,
                      f"{name}: exit code {expect} (got {rr.returncode})")
            return src, out, rr

        def run_com(com):
            return subprocess.run([runner, com], capture_output=True, timeout=60)

        # 1. ターゲット一覧・既定の拡張子・別名
        r = subprocess.run([sgcc, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "z80" in r.stdout, "--list-targets shows z80")
        min_src = os.path.join(td, "min.c")
        with open(min_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        r = subprocess.run([sgcc, "--target=z80", min_src], cwd=td,
                           capture_output=True, text=True)
        check(r.returncode == 0 and os.path.exists(os.path.join(td, "a.com")),
              "default output extension is .com (a.com)")
        if os.path.exists(os.path.join(td, "a.com")):
            raw = open(os.path.join(td, "a.com"), "rb").read()
            verify_com(raw, "minimal", check)
        for alias in ("cpm80", "cpm-z80", "cpm80-z80"):
            r = subprocess.run([sgcc, f"--target={alias}", min_src,
                                "-o", os.path.join(td, alias + ".com")],
                               capture_output=True, text=True)
            check(r.returncode == 0, f"target alias {alias} works")

        # 2. マクロ
        macro_src = os.path.join(td, "macros.c")
        with open(macro_src, "w", encoding="utf-8") as f:
            f.write(
                "#ifdef __SGCC_Z80__\nint sgccz80 = 1;\n#endif\n"
                "#ifdef __Z80__\nint z80 = 1;\n#endif\n"
                "#ifdef __CPM80__\nint cpm80 = 1;\n#endif\n"
                "#ifdef __SGCC_CPM80__\nint sgcccpm80 = 1;\n#endif\n"
                "#ifdef __CHAR_UNSIGNED__\nint uchar = 1;\n#endif\n"
            )
        r = subprocess.run([sgcc, "--target=z80", "-E", macro_src],
                           capture_output=True, text=True)
        check(r.returncode == 0 and all(x in r.stdout for x in
              ("sgccz80", "z80", "cpm80", "sgcccpm80", "uchar")),
              "predefined macros for z80")

        # 3. ビット反転（16/32 ビット）と --cpu=z80
        extra_src = r"""
void putchar(int c);
int main(void) {
    int x = 0x1234;
    if ((~x & 0xFFFF) != 0xEDCB) return 1;
    long y = 0x12345678L;
    if ((~y & 0xFFFFFFFFL) != 0xEDCBA987L) return 2;
    putchar('B'); putchar('\n');
    return 0;
}
"""
        _, extra_com, _ = compile_c("extra", extra_src, ("--cpu=z80",))
        if os.path.exists(extra_com):
            rr = run_com(extra_com)
            check(rr.returncode == 0 and rr.stdout == b"B\n",
                  f"bitnot and --cpu=z80: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 4. 総合 C テスト
        _, core_com, _ = compile_c("core", core_src)
        if os.path.exists(core_com):
            raw = open(core_com, "rb").read()
            verify_com(raw, "core.com", check)
            rr = run_com(core_com)
            check(rr.returncode == 0 and rr.stdout == b"CORE_OK\r\n",
                  f"core runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5. ランタイム
        _, run_com_path, _ = compile_c("runtime", runtime_src)
        if os.path.exists(run_com_path):
            raw = open(run_com_path, "rb").read()
            verify_com(raw, "runtime.com", check)
            rr = run_com(run_com_path)
            check(rr.returncode == 0 and rr.stdout == expected_runtime,
                  f"runtime output: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5b. インラインアセンブラ (Z80)
        asm_src = r"""
int result;
int main(void) {
    asm("ld a, 0x41\n ld (result), a");
    __asm__ volatile("ld b, 3\nloop1: djnz loop1\n ld a, 0x39\n ld (result), a");
    asm("ld a, (result)\n cp 0x39\n jr nz, bad1\n ld a, 0x07\n ld (result), a\n jr done1\nbad1: xor a\n ld (result), a\ndone1:");
    asm("jr over1\n .byte 0x99\nover1: nop");
    asm("ld a, 0x31; ld b, 0x32");
    putint(result);
    putchar('\n');
    return 0;
}
"""
        _, asm_com, _ = compile_c("inline_asm", asm_src)
        if os.path.exists(asm_com):
            raw = open(asm_com, "rb").read()
            verify_com(raw, "inline_asm.com", check)
            rr = run_com(asm_com)
            check(rr.returncode == 0 and rr.stdout == b"7\n",
                  f"Z80 inline asm runs: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")

        # 5c. ELF オブジェクト出力（-c）
        def compile_obj(name, source, extra=()):
            src = os.path.join(td, name + ".c")
            obj = os.path.join(td, name + ".o")
            with open(src, "w", encoding="utf-8") as f:
                f.write(source)
            rr = subprocess.run([sgcc, "--target=z80", *extra, "-c", src, "-o", obj],
                                capture_output=True, text=True)
            check(rr.returncode == 0 and os.path.exists(obj),
                  f"{name}: -c rc={rr.returncode} err={rr.stderr.strip()}")
            return src, obj

        obj_lib_src = r"""
int add(int a, int b) { return a + b; }
int gdata = 7;
int gbss;
const char msg[] = "hi";
static int sdata = 3;
int first(void) { return "abc"[0]; }
int mix(int x) { return add(x, gdata) + gbss + sdata + msg[0]; }
"""
        _, obj_lib = compile_obj("obj_z80_lib", obj_lib_src)
        if os.path.exists(obj_lib):
            try:
                o = elfchk.load(obj_lib)
                check(o["endian"] == "little" and o["header"]["type"] == 1 and
                      o["header"]["machine"] == 220,
                      "z80 object: ELF32 little-endian ET_REL EM_Z80")
                check(all(k in o["section"] for k in
                          (".text", ".data", ".rodata", ".bss", ".rela.text",
                           ".symtab", ".strtab", ".shstrtab")) and
                      o["section"][".bss"]["type"] == 8,
                      "z80 object: .text/.data/.rodata/.bss/.rela.text/.symtab")
                dsec = o["section"][".data"]
                draw = o["raw"][dsec["off"]:dsec["off"] + dsec["size"]]
                check(len(draw) >= 8 and draw[:5] == b"\x03\x00hi\x00" and
                      draw[5] == 0 and draw[6] == 7,
                      "z80 object: .data alignment padding is zero-filled")
                syms = elfchk.symbols_by_name(o)
                check(len(syms) == len(o["symbols"]) - 1,
                      "z80 object: symbol names are unique")
                check(syms.get("add", {}).get("bind") == 1 and
                      syms.get("add", {}).get("type") == 2 and
                      syms.get("gdata", {}).get("sec") == ".data" and
                      syms.get("gbss", {}).get("sec") == ".bss" and
                      syms.get("sdata", {}).get("bind") == 0 and
                      syms.get("msg", {}).get("sec") == ".data",
                      "z80 object: symbols add/gdata/gbss/sdata/msg")
                check("__stack_top" not in syms and "main" not in syms and
                      "__start" not in syms,
                      "z80 library object has no startup/stack/main")
                rel = o["relas"].get(".text", [])
                text_sz = o["section"][".text"]["size"]
                check(len(rel) >= 3 and all(r["type"] == 2 for r in rel) and
                      all(0 <= r["offset"] < text_sz for r in rel),
                      f"z80 object: .text relocations are R_Z80_16 in range ({len(rel)})")
                # -O1 / -Os は、同じファイルの関数を引数をレジスタで渡す入り口（.zf*）へ呼ぶ
                check(any((r["sym_name"] == "add") or r["sym_name"].startswith(".zf")
                          for r in rel) and
                      any(r["sym_name"] == "gbss" for r in rel) and
                      any(r["sym_name"] == "sdata" for r in rel),
                      "z80 object: relocations reference add/gbss/sdata")
            except ValueError as e:
                check(False, f"z80 object: parse failed ({e})")

        _, obj_main = compile_obj(
            "obj_z80_main",
            "int add(int, int);\n"
            "int main(void) { return add(20, 22); }\n")
        if os.path.exists(obj_main):
            try:
                om = elfchk.load(obj_main)
                sm = elfchk.symbols_by_name(om)
                check(".text.startup" in om["section"] and
                      sm.get("main", {}).get("bind") == 1 and
                      sm.get("main", {}).get("type") == 2,
                      "z80 main object: .text.startup and GLOBAL FUNC main")
                st = om["relas"].get(".text.startup", [])
                check(any(r["sym_name"] == "main" and r["type"] == 2 for r in st),
                      "z80 main object: startup relocation to main is R_Z80_16")
                rel_m = om["relas"].get(".text", [])
                check(any(r["sym_name"] == "add" and r["type"] == 2 for r in rel_m) and
                      sm.get("add", {}).get("sec") == "UND" and
                      sm.get("add", {}).get("bind") == 1,
                      "z80 main object: extern add is undefined global relocation")
            except ValueError as e:
                check(False, f"z80 main object: parse failed ({e})")

        def_src = os.path.join(td, "obj_default_z80.c")
        with open(def_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        rr = subprocess.run([sgcc, "--target=z80", "-c", def_src], cwd=td,
                            capture_output=True, text=True)
        check(rr.returncode == 0 and
              os.path.exists(os.path.join(td, "obj_default_z80.o")),
              "-c default output is <input>.o on z80")
        rr = subprocess.run([sgcc, "--target=z80", "-c", os.path.join(td, "obj_z80_lib.c"),
                             os.path.join(td, "obj_z80_main.c"),
                             "-o", os.path.join(td, "multi.o")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "exactly one source file" in rr.stderr,
              "-c rejects multiple inputs")

        # 5d. Z80 の ELF オブジェクトリンク・-Map・-d・-T
        zlink_lib = compile_obj(
            "z80_link_lib",
            "int gbss;\nint gl = 3;\n"
            "int add(int a, int b) { return a + b + gbss; }\n")[1]
        zlink_main_src = (
            "extern int gbss;\nextern int gl;\nint add(int, int);\n"
            "void puts(const char *s);\nvoid putint(int v);\n"
            "int main(void) {\n"
            "    gbss = 4;\n"
            "    puts(\"LINKZ\");\n"
            "    putint(add(1, 2) + gl);\n"
            "    puts(\"\");\n"
            "    return 0;\n"
            "}\n")
        zlink_main = compile_obj("z80_link_main", zlink_main_src)[1]
        zlink_out = os.path.join(td, "z80_linked.com")
        zmap = os.path.join(td, "z80_linked.map")
        zdis = os.path.join(td, "z80_linked.dis")
        rr = subprocess.run([sgcc, "--target=z80", zlink_lib, zlink_main,
                             "-o", zlink_out, "-Map", zmap,
                             "--disasm-out", zdis],
                            capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(zlink_out),
              f"z80 object link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(zlink_out):
            raw = open(zlink_out, "rb").read()
            verify_com(raw, "z80_linked.com", check)
            rr2 = run_com(zlink_out)
            check(rr2.returncode == 0 and rr2.stdout == b"LINKZ\r\n10\r\n",
                  f"z80 object link runs: rc={rr2.returncode} out={rr2.stdout!r}")
        if os.path.exists(zmap):
            mt = open(zmap, encoding="utf-8", errors="replace").read()
            check("sgcc Z80 link map" in mt and "sections:" in mt and
                  "symbols:" in mt and "add" in mt and "main" in mt and
                  ".text" in mt and ".bss" in mt,
                  "z80 linked -Map has sections/symbols")
        else:
            check(False, "z80 linked -Map missing")
        if os.path.exists(zdis):
            dt = open(zdis, encoding="utf-8", errors="replace").read()
            check("; sgcc Z80 linked disassembly" in dt and "main:" in dt and
                  "add:" in dt and "CALL" in dt,
                  "z80 linked --disasm-out has labels/instructions")
        else:
            check(False, "z80 linked --disasm-out missing")
        rr = subprocess.run([sgcc, "-d", zlink_lib], capture_output=True, text=True)
        check(rr.returncode == 0 and
              "; sgcc Z80 object disassembly:" in rr.stdout and
              "Disassembly of section .text" in rr.stdout and
              "add:" in rr.stdout and "R_Z80_16" in rr.stdout,
              f"z80 -d object: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(zlink_out):
            rr = subprocess.run([sgcc, "-d", zlink_out], capture_output=True, text=True)
            check(rr.returncode == 0 and
                  "; sgcc Z80 linked .COM disassembly:" in rr.stdout and
                  "JP" in rr.stdout,
                  f"z80 -d linked: rc={rr.returncode} err={rr.stderr.strip()}")
        # 混在（.o + .c）と -T
        zmix_src = os.path.join(td, "z80_link_main.c")
        zmix = os.path.join(td, "z80_mix.com")
        rr = subprocess.run([sgcc, "--target=z80", zlink_lib, zmix_src,
                             "-o", zmix], capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(zmix),
              f"z80 mixed .o/.c link: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(zmix):
            rr2 = run_com(zmix)
            check(rr2.returncode == 0 and rr2.stdout == b"LINKZ\r\n10\r\n",
                  f"z80 mixed link runs: out={rr2.stdout!r}")
        zld = os.path.join(td, "obj_z80.ld")
        with open(zld, "w", encoding="utf-8") as f:
            f.write("""
MEMORY {
  low (rwx)  : ORIGIN = 0x012B, LENGTH = 0x3000
  high (rwx) : ORIGIN = 0x4000, LENGTH = 0x1000
}
SECTIONS {
  .text : { *(.text) } > low
  .rodata : { *(.rodata .rodata.*) } > low
  .data : { *(.data) } > low
  .bss : { *(.bss) } > low
  __link_magic = 0x4000;
}
""")
        zt = os.path.join(td, "z80_t.com")
        rr = subprocess.run([sgcc, "--target=z80", zlink_lib, zlink_main,
                             "-T", zld, "-o", zt], capture_output=True, text=True)
        check(rr.returncode == 0 and os.path.exists(zt),
              f"z80 object -T: rc={rr.returncode} err={rr.stderr.strip()}")
        if os.path.exists(zt):
            verify_com(open(zt, "rb").read(), "z80_t.com", check)
            rr2 = run_com(zt)
            check(rr2.returncode == 0 and rr2.stdout == b"LINKZ\r\n10\r\n",
                  f"z80 object -T runs: out={rr2.stdout!r}")
        # エラー: 重複・未定義・main なし
        dup1 = compile_obj("z80_dup1", "int dupz(void){return 1;}\n")[1]
        dup2 = compile_obj("z80_dup2", "int dupz(void){return 2;}\n")[1]
        rr = subprocess.run([sgcc, "--target=z80", zlink_main, dup1, dup2,
                             "-o", os.path.join(td, "dupz.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "duplicate symbol 'dupz'" in rr.stderr,
              f"z80 link duplicate rejected: {rr.stderr.strip()}")
        rr = subprocess.run([sgcc, "--target=z80", zlink_lib,
                             "-o", os.path.join(td, "nomz.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "main()" in rr.stderr,
              f"z80 link missing main rejected: {rr.stderr.strip()}")
        und = compile_obj(
            "z80_undef", "extern int nopez(void);\nint fz(void){return nopez();}\n")[1]
        rr = subprocess.run([sgcc, "--target=z80", zlink_main, zlink_lib, und,
                             "-o", os.path.join(td, "undz.com")],
                            capture_output=True, text=True)
        check(rr.returncode == 1 and "undefined reference to 'nopez'" in rr.stderr,
              f"z80 link undefined rejected: {rr.stderr.strip()}")

        # 6. CPU 指定の誤り・未対応機能のエラー
        err_src = os.path.join(td, "err.c")
        with open(err_src, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 0; }\n")
        out_err = os.path.join(td, "err.com")
        for cpu in ("z180", "hd64180"):
            r = subprocess.run([sgcc, "--target=z80", f"--cpu={cpu}",
                                "-o", out_err, err_src],
                               capture_output=True, text=True)
            check(r.returncode == 1 and "not supported yet" in r.stderr and
                  "future work" in r.stderr,
                  f"{cpu} is rejected as future work")
        r = subprocess.run([sgcc, "--target=z80", "--cpu=6502",
                            "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown CPU" in r.stderr,
              "unknown Z80 CPU is rejected")
        r = subprocess.run([sgcc, "--target=z80-cpm", "-o", out_err, err_src],
                           capture_output=True, text=True)
        check(r.returncode == 1 and "unknown target" in r.stderr,
              "--target=z80-cpm is not a silent alias")

        def expect_error(name, src, needle, args=("--target=z80",)):
            p = os.path.join(td, name + ".c")
            o = os.path.join(td, name + ".com")
            with open(p, "w", encoding="utf-8") as f:
                f.write(src)
            rr = subprocess.run([sgcc, *args, "-o", o, p],
                                capture_output=True, text=True)
            check(rr.returncode == 1 and needle in rr.stderr,
                  f"{name}: rejected with '{needle}' "
                  f"(rc={rr.returncode} stderr={rr.stderr.strip()})")

        expect_error("err_asm_unknown",
                     'int main(void) { asm("bogus"); return 0; }\n',
                     "Z80 inline asm")
        expect_error("err_asm_undef",
                     'int main(void) { asm("jp nosuch"); return 0; }\n',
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
            rr = run_com(struct_com)
            check(rr.returncode == 0 and rr.stdout == b"STRUCT_OK\r\n",
                  f"struct by-value arg/return: rc={rr.returncode} out={rr.stdout!r} "
                  f"err={rr.stderr.decode(errors='replace').strip()}")
        expect_error("err_nomain", "int f(void){return 1;}\n",
                     "main() is not defined")
        expect_error("err_undef", "int main(void){return missing();}\n",
                     "undefined reference")

    print(f"test_sgcc_z80: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
