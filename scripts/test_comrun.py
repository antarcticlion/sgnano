#!/usr/bin/env python3
"""comrun（.COM・68000 の CPU エミュレーションハーネス）のホスト試験。

    python3 scripts/test_comrun.py

ホストの sgcc/sgas で 6502/65C02/x86/Z80 の .COM と 68000 の各形式を作り、
comrun.c をホストの SGX API の代わり（scripts/host_cpu/comrun_host.c）で
動かして、cpu_guess の振り分け・実行・標準入出力を確かめる。
"""
import hostcc
import os
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
SHIM = os.path.join(REPO, "scripts", "host_cpu", "comrun_host.c")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c",
        "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))
SGAS_DIR = os.path.join(REPO, "apps", "sgas")
SGAS_SRCS = [
    os.path.join(SGAS_DIR, f) for f in (
        "sgas.c", "x86asm.c", "m6502asm.c", "z80asm.c", "m68kasm.c", "sgas_pp.c", "sgas_obj.c",
    )
]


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


def make_os9(code, name=b"TEST\0", mdata=32, mstack=0x1000, idata=None,
             irefs=None):
    """OS-9/68K のプログラムモジュール（4AFC、ヘッダのパリティ、CRC 付き）。"""
    buf = bytearray(0x48) + name
    if len(buf) & 1:
        buf.append(0)
    code_off = len(buf)
    buf += code
    if len(buf) & 1:
        buf.append(0)
    midata = 0
    if idata is not None:
        doff, dbytes = idata
        midata = len(buf)
        buf += struct.pack(">II", doff, len(dbytes)) + dbytes
        if len(buf) & 1:
            buf.append(0)
    midref = 0
    if irefs is not None:
        midref = len(buf)
        for table in irefs:
            for hi, lows in table:
                buf += struct.pack(">HH", hi, len(lows))
                for lo in lows:
                    buf += struct.pack(">H", lo)
            buf += b"\0\0\0\0"
        if len(buf) & 1:
            buf.append(0)
    buf += b"\0\0\0\0"
    struct.pack_into(">H", buf, 0, 0x4AFC)
    struct.pack_into(">H", buf, 2, 1)
    struct.pack_into(">I", buf, 4, len(buf))
    struct.pack_into(">I", buf, 8, 0)
    struct.pack_into(">I", buf, 12, 0x48)
    struct.pack_into(">H", buf, 0x10, 0x0555)
    buf[0x12] = 1
    buf[0x13] = 1
    buf[0x14] = 0x80
    buf[0x15] = 1
    struct.pack_into(">I", buf, 0x30, code_off)
    struct.pack_into(">I", buf, 0x34, 0)
    struct.pack_into(">I", buf, 0x38, mdata)
    struct.pack_into(">I", buf, 0x3C, mstack)
    struct.pack_into(">I", buf, 0x40, midata)
    struct.pack_into(">I", buf, 0x44, midref)
    x = 0
    for i in range(0, 0x30, 2):
        x ^= struct.unpack_from(">H", buf, i)[0]
    struct.pack_into(">H", buf, 0x2E, (~x) & 0xFFFF)
    crc = os9_crc(bytes(buf[:-3]))
    comp = (~crc) & 0xFFFFFF
    buf[-3:] = bytes([(comp >> 16) & 0xFF, (comp >> 8) & 0xFF, comp & 0xFF])
    return bytes(buf)


def make_cpm68k(code, start=0x500, reloc=None):
    """CP/M-68K の .68K（601A）。reloc は (語番号, 再配置語) の列。"""
    if len(code) & 1:
        code += b"\0"
    rel = 0xFFFF if reloc is None else 0
    hdr = struct.pack(">HLLLLLLH", 0x601A, len(code), 0, 0, 0, 0, start, rel)
    out = hdr + code
    if reloc is not None:
        words = [0] * (len(code) // 2)
        for idx, val in reloc:
            words[idx] = val
        out += b"".join(struct.pack(">H", w) for w in words)
    return out


def make_human68k(code, reloc=None):
    """Human68k の .X。reloc は再配置表のバイト列。"""
    if len(code) & 1:
        code += b"\0"
    reloc = reloc or b""
    hdr = bytearray(0x40)
    struct.pack_into(">H", hdr, 0, 0x4855)
    hdr[3] = 0
    struct.pack_into(">IIIIII", hdr, 4, 0, 0, len(code), 0, 0, len(reloc))
    return bytes(hdr) + code + reloc


def make_echo6502():
    """CP/M-65 の .COM: BDOS 1 で読み、BDOS 2 で出す。0x1A（EOF）で終わる。"""
    code = bytes([
        0xA9, 0x01, 0xA2, 0x00, 0xA0, 0x01, 0x20, 0x04, 0x00,  # LDA#1/LDX#0/LDY#1/JSR 4
        0xC9, 0x1A, 0xF0, 0x0A,                                # CMP #1A; BEQ done
        0xA2, 0x00, 0xA0, 0x02, 0x20, 0x04, 0x00,              # LDX#0/LDY#2/JSR 4
        0x4C, 0x07, 0x00,                                      # JMP start
        0xA2, 0x00, 0xA0, 0x00, 0x20, 0x04, 0x00,              # done: LDX#0/LDY#0/JSR 4
        0x60,                                                  # RTS
    ])
    hdr = bytearray(7)
    hdr[0] = 0
    hdr[1] = 1
    rel = 7 + len(code)
    hdr[2] = rel & 0xFF
    hdr[3] = rel >> 8
    hdr[4] = 0x4C
    sites = [15, 26, 29, 36]  # JSR/JMP の上位バイト（再配置の位置）
    nib = []
    prev = 0
    for s in sites:
        d = s - prev
        while d >= 14:
            nib.append(0xE)
            d -= 14
        nib.append(d)
        prev = s
    nib.append(0xF)
    mem = bytearray()
    for i in range(0, len(nib), 2):
        hi = nib[i]
        lo = nib[i + 1] if i + 1 < len(nib) else 0
        mem.append((hi << 4) | lo)
    return bytes(hdr) + code + b"\xF0" + bytes(mem)


def make_echox86(exit_code=0):
    """DOS .COM: INT 21h AH=1 で読み AH=2 で出す。0x1A で終わる。"""
    return bytes([
        0xB4, 0x01, 0xCD, 0x21, 0x3C, 0x1A, 0x74, 0x08,
        0x88, 0xC2, 0xB4, 0x02, 0xCD, 0x21, 0xEB, 0xF0,
        0xB8, exit_code & 0xFF, 0x4C, 0xCD, 0x21,
    ])


SRC_PRINT = r"""
#include <stdio.h>
void putint(int);
int main(void) {
    int x = 6;
    putint(x * 7);
    putchar(' ');
    puts("DEV6502");
    return 0;
}
"""

SRC_FPU = r"""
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
    if (0) bad |= 16;
    printf("FPU_%s %d\n", bad == 0 ? "OK" : "FAIL", bad);
    return bad;
}
"""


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

    with tempfile.TemporaryDirectory(prefix="comrun_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST", f"-I{os.path.join(REPO, 'sdk', 'sgx', 'include')}",
            f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}", *SGCC_SRCS, "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stderr)
            return 1

        sgas = os.path.join(td, "sgas_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-DSGAS_HOST_TEST", f"-I{os.path.join(REPO, 'sdk', 'sgx', 'include')}",
            *SGAS_SRCS, "-o", sgas,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGAS COMPILE FAILED:\n" + r.stderr)
            return 1

        comrun = os.path.join(td, "comrun_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-I", os.path.join(REPO, "sdk", "sgx", "include"),
            "-I", os.path.join(REPO, "src", "sgx"),
            "-I", os.path.join(REPO, "apps", "lib", "cpu"),
            os.path.join(REPO, "apps", "comrun", "comrun.c"),
            os.path.join(REPO, "apps", "comrun", "m68krun.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu6502.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu386.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu_z80.c"),
            os.path.join(REPO, "apps", "lib", "cpu", "cpu68000.c"),
            os.path.join(REPO, "src", "sgx", "cpu_guess.c"),
            SHIM, "-lm", "-o", comrun,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("COMRUN COMPILE FAILED:\n" + r.stderr)
            return 1

        src_print = os.path.join(td, "print.c")
        with open(src_print, "w", encoding="utf-8") as f:
            f.write(SRC_PRINT)

        def compile_sgcc(name, args):
            out = os.path.join(td, name)
            rr = subprocess.run([sgcc, *args, "-o", out, src_print],
                                capture_output=True, text=True)
            check(rr.returncode == 0, f"{name}: sgcc build ({rr.stderr.strip()})")
            return out

        c6502 = compile_sgcc("p6502.com", ["--target=6502", "--cpu=6502"])
        c65c02 = compile_sgcc("p65c02.com", ["--target=6502", "--cpu=65c02"])
        cx86 = compile_sgcc("px86.com", ["--target=x86", "--cpu=8086", "--fpu=none"])
        cz80 = compile_sgcc("pz80.com", ["--target=z80", "--cpu=z80"])

        def run_com(args, inp=b"", timeout=20):
            return subprocess.run([comrun, *args], input=inp, capture_output=True,
                                  timeout=timeout)

        for label, path in (("6502", c6502), ("65c02", c65c02),
                            ("x86", cx86), ("z80", cz80)):
            rr = run_com([path])
            check(rr.returncode == 0 and rr.stdout == b"42 DEV6502\r\n",
                  f"{label} COM runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")

        # 書式が %s と %d だけの printf（実行時の種類の印が 0）と、<math.h> の宣言つきの sqrt。
        # 1 回で組む道と、.o にしてからリンクする道の両方（2026-12-19）
        rt_srcs = {
            "str": ('#include <stdio.h>\nint main(void) {\n'
                    '    printf("hello %s\\n", "world");\n    return 0;\n}\n', b"hello world"),
            "sqrt": ('#include <stdio.h>\n#include <math.h>\nint main(void) {\n'
                     '    double d = sqrt(16.0);\n    printf("%d %.3f\\n", (int)d, d);\n'
                     '    return 0;\n}\n', b"4 4.000"),
        }
        for tname, targs in (("6502", ["--target=6502"]),
                             ("65c02", ["--target=6502", "--cpu=65c02"]),
                             ("x86", ["--target=x86"]), ("z80", ["--target=z80"]),
                             ("68000", ["--target=68000"])):
            for sname, (text, want) in rt_srcs.items():
                csrc = os.path.join(td, f"rt_{sname}.c")
                with open(csrc, "w", encoding="utf-8") as f:
                    f.write(text)
                base = os.path.join(td, f"rt_{sname}_{tname}")
                r1 = subprocess.run([sgcc, *targs, "-o", base + ".com", csrc],
                                    capture_output=True, text=True)
                r2 = subprocess.run([sgcc, *targs, "-c", "-o", base + ".o", csrc],
                                    capture_output=True, text=True)
                r3 = subprocess.run([sgcc, *targs, "-o", base + "_l.com", base + ".o"],
                                    capture_output=True, text=True)
                check(r1.returncode == 0 and r2.returncode == 0 and r3.returncode == 0,
                      f"{tname} {sname}: builds ({r1.stderr}{r2.stderr}{r3.stderr})")
                for out in (base + ".com", base + "_l.com"):
                    rr = run_com([out])
                    check(rr.returncode == 0 and rr.stdout.strip() == want,
                          f"{tname} {sname}: {os.path.basename(out)} -> {rr.stdout!r}")

        # main(int argc, char **argv) にコマンド行が届く（全形式）。
        # argv[0] は空文字列（CP/M・DOS はプログラム名を渡さない）、argv[argc] は NULL。
        src_args = os.path.join(td, "args.c")
        with open(src_args, "w", encoding="utf-8") as f:
            f.write(
                "int putchar(int c);\n"
                "int main(int argc, char **argv) {\n"
                "    int i;\n"
                "    char *p;\n"
                "    putchar('0' + argc);\n"
                "    for (i = 1; i < argc; i++) {\n"
                "        putchar('[');\n"
                "        for (p = argv[i]; *p; p++) putchar(*p);\n"
                "        putchar(']');\n"
                "    }\n"
                "    putchar(argv[argc] == 0 ? '.' : '!');\n"
                "    putchar(argv[0][0] == 0 ? '.' : '!');\n"
                "    putchar('\\n');\n"
                "    return 0;\n"
                "}\n")
        for tgt, name in (("6502", "a6502.com"), ("x86", "ax86.com"),
                          ("z80", "az80.com"), ("68000", "a68k.bin"),
                          ("68000-human", "a68k.x"),
                          ("68000-cpm", "a68k.68k"),
                          ("68000-os9", "a68k.os9")):
            out = os.path.join(td, name)
            rr = subprocess.run([sgcc, f"--target={tgt}", "-o", out, src_args],
                                capture_output=True, text=True)
            check(rr.returncode == 0, f"{tgt} argv: sgcc build ({rr.stderr.strip()})")
            if rr.returncode != 0:
                continue
            rr = run_com([out, "FOO", "BAR12"])
            check(rr.returncode == 0 and rr.stdout.startswith(b"3[FOO][BAR12].."),
                  f"{tgt} argv with args (rc={rr.returncode}, out={rr.stdout!r})")
            rr = run_com([out])
            check(rr.returncode == 0 and rr.stdout.startswith(b"1.."),
                  f"{tgt} argv without args (rc={rr.returncode}, out={rr.stdout!r})")

        # 標準入力（パイプ）からの読み取り（6502 と x86）
        e6502 = os.path.join(td, "echo6502.com")
        ex86 = os.path.join(td, "echox86.com")
        ez80 = os.path.join(td, "echoz80.com")
        open(e6502, "wb").write(make_echo6502())
        open(ex86, "wb").write(make_echox86(0))
        # CP/M-80: JP start; LD C,1; CALL 5; CP 1Ah; RET Z; LD E,A; LD C,2;
        #            CALL 5; JR loop; RET
        open(ez80, "wb").write(
            b"\xC3\x03\x01\x0E\x01\xCD\x05\x00\xFE\x1A\xC8"
            b"\x5F\x0E\x02\xCD\x05\x00\x18\xF0\xC9")
        for label, path in (("6502", e6502), ("x86", ex86), ("z80", ez80)):
            rr = run_com([path], b"hello! 123")
            check(rr.returncode == 0 and rr.stdout == b"hello! 123",
                  f"{label} echo stdin (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
        rr = run_com(["--cpu=z80", ez80], b"Z80!")
        check(rr.returncode == 0 and rr.stdout == b"Z80!",
              f"z80 explicit --cpu=z80 echo (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")

        # 終了コードの引き継ぎ（DOS AH=4Ch AL）
        ex7 = os.path.join(td, "exit7.com")
        open(ex7, "wb").write(b"\xB8\x07\x4C\xCD\x21")  # MOV AX,4C07h; INT 21h
        rr = run_com([ex7])
        check(rr.returncode == 7, f"x86 exit code 7 (got {rr.returncode})")
        # RET で PSP:0 の INT 20h に戻る DOS の終わり方
        retcom = os.path.join(td, "ret.com")
        open(retcom, "wb").write(b"\xC3\x90")
        rr = run_com([retcom])
        check(rr.returncode == 0, f"x86 RET -> PSP INT 20h exits 0 (got {rr.returncode})")

        # x87（286/287）の .COM
        src_fpu = os.path.join(td, "fpu.c")
        with open(src_fpu, "w", encoding="utf-8") as f:
            f.write(SRC_FPU)
        cfpu = os.path.join(td, "fpu.com")
        rr = subprocess.run([sgcc, "--target=x86", "--cpu=286", "--fpu=287",
                             "-o", cfpu, src_fpu], capture_output=True, text=True)
        check(rr.returncode == 0, f"fpu.com build ({rr.stderr.strip()})")
        if rr.returncode == 0:
            rr = run_com([cfpu])
            check(rr.returncode == 0 and b"FPU_OK" in rr.stdout,
                  f"x86 x87 COM runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")


        # ================= 68000 =================
        c68 = compile_sgcc("p68000.bin", ["--target=68000", "--cpu=68000"])
        rr = run_com([c68])
        check(rr.returncode == 0 and rr.stdout == b"42 DEV6502\r\n",
              f"68000 sgcc flat image runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
        src_ret7 = os.path.join(td, "ret7.c")
        with open(src_ret7, "w", encoding="utf-8") as f:
            f.write("int main(void) { return 7; }\n")
        c68_7 = os.path.join(td, "ret7.bin")
        rr = subprocess.run([sgcc, "--target=68000", "-o", c68_7, src_ret7],
                            capture_output=True, text=True)
        check(rr.returncode == 0, f"68000 ret7 build ({rr.stderr.strip()})")
        if rr.returncode == 0:
            rr = run_com([c68_7])
            check(rr.returncode == 7, f"68000 exit code 7 (got {rr.returncode})")

        def asm68(name, text):
            src = os.path.join(td, name + ".s")
            out = os.path.join(td, name + ".bin")
            with open(src, "w", encoding="utf-8") as f:
                f.write(text)
            r2 = subprocess.run([sgas, "--target=68000", src, "-o", out],
                                capture_output=True, text=True)
            check(r2.returncode == 0, f"{name}: sgas build ({r2.stderr.strip()})")
            return out, open(out, "rb").read() if r2.returncode == 0 else b""

        # OS-9/68K: I$Write/I$Writeln/I$ReadLn/F$Exit
        _, code = asm68("os9_echo", r"""
.org 0
start:
  moveq #1,d0
  move.l #8,d1
  lea msg(pc),a0
  trap #0
  dc.w 0x008A
  moveq #1,d0
  move.l #5,d1
  lea msg2(pc),a0
  trap #0
  dc.w 0x008C
  moveq #0,d0
  move.l #32,d1
  lea -32(a7),a0
  trap #0
  dc.w 0x008B
  moveq #1,d0
  trap #0
  dc.w 0x008C
  move.w #5,d1
  trap #0
  dc.w 0x0006
msg: dc.b 'OS9_OK',13,10
msg2: dc.b 'LINE',13
""")
        os9_mod = make_os9(code, mdata=32)
        pos9 = os.path.join(td, "os9_echo.mod")
        open(pos9, "wb").write(os9_mod)
        rr = run_com([pos9], b"hello os9\n")
        check(rr.returncode == 5 and
              rr.stdout == b"OS9_OK\r\nLINE\r\nhello os9\r\n",
              f"OS-9 module runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
        bad = bytearray(os9_mod)
        bad[-1] ^= 1
        pbad = os.path.join(td, "os9_badcrc.mod")
        open(pbad, "wb").write(bad)
        rr = run_com([pbad])
        check(rr.returncode == 2 and b"CRC" in rr.stderr,
              f"OS-9 bad CRC rejected (rc={rr.returncode}, err={rr.stderr!r})")
        bad = bytearray(os9_mod)
        bad[0x2E] ^= 1
        pbad = os.path.join(td, "os9_badpar.mod")
        open(pbad, "wb").write(bad)
        rr = run_com(["--cpu=68000", pbad])
        check(rr.returncode == 2 and b"parity" in rr.stderr,
              f"OS-9 bad parity rejected (rc={rr.returncode}, err={rr.stderr!r})")

        # OS-9 のデータ領域（初期化データと A6 の 0x8000 下駄）
        _, code = asm68("os9_data", r"""
.org 0
start:
  move.l -0x7FF0(a6),d1
  trap #0
  dc.w 0x0006
""")
        pd = os.path.join(td, "os9_data.mod")
        open(pd, "wb").write(make_os9(code, mdata=32,
                                      idata=(0x10, struct.pack(">I", 7))))
        rr = run_com([pd])
        check(rr.returncode == 7,
              f"OS-9 initialized data (rc={rr.returncode}, err={rr.stderr!r})")

        # OS-9 のポインタ参照表（データ先頭のポインタへデータ領域の番地を足す）
        _, code = asm68("os9_ref", r"""
.org 0
start:
  move.l -0x8000(a6),d0
  move.l a6,d1
  subi.l #0x8000,d1
  cmp.l d1,d0
  beq ok
  move.w #12,d1
  trap #0
  dc.w 0x0006
ok:
  move.w #11,d1
  trap #0
  dc.w 0x0006
""")
        pr = os.path.join(td, "os9_ref.mod")
        open(pr, "wb").write(make_os9(code, mdata=32, idata=(0, b"\0\0\0\0"),
                                      irefs=([], [(0, [0])])))
        rr = run_com([pr])
        check(rr.returncode == 11,
              f"OS-9 pointer reference (rc={rr.returncode}, err={rr.stderr!r})")

        # CP/M-68K: BDOS 9（文字列）・2（文字）・1（入力）・コマンド行・RTS 終了
        _, code = asm68("cpm_echo", r"""
.org 0x500
start:
  move.w #9,d0
  move.l #msg,d1
  trap #2
  move.w #2,d0
  move.b 0x480.l,d1
  add.b #'0',d1
  trap #2
loop:
  move.w #1,d0
  trap #2
  cmp.b #0x1A,d0
  beq done
  move.w d0,d1
  move.w #2,d0
  trap #2
  bra loop
done:
  rts
msg: dc.b 'CPM68K OK',13,10,'$'
""")
        pcpm = os.path.join(td, "cpm_echo.68k")
        open(pcpm, "wb").write(make_cpm68k(code))
        rr = run_com([pcpm, "AB"], b"CPM68K!")
        check(rr.returncode == 0 and
              rr.stdout == b"CPM68K OK\r\n2CPM68K!",
              f"CP/M-68K runs and echoes (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")

        # CP/M-68K: BDOS 0（システムリセット）
        _, code = asm68("cpm_exit", r"""
.org 0x500
  move.w #0,d0
  trap #2
""")
        pexit = os.path.join(td, "cpm_exit.68k")
        open(pexit, "wb").write(make_cpm68k(code))
        rr = run_com([pexit])
        check(rr.returncode == 0, f"CP/M-68K BDOS 0 exits 0 (rc={rr.returncode})")

        # CP/M-68K: 再配置（テキスト基準の長語への加算）
        _, code = asm68("cpm_reloc", r"""
.org 0
start:
  lea ptr(pc),a1
  move.w #9,d0
  move.l (a1),d1
  trap #2
  rts
ptr: .long msg
msg: dc.b 'RELOC OK',13,10,'$'
""")
        if len(code) & 1:
            code += b"\0"
        ptr_off = code.find(struct.pack(">I", 18))
        check(ptr_off >= 0 and ptr_off % 2 == 0,
              f"CP/M-68K reloc test pointer found (off={ptr_off})")
        preloc = os.path.join(td, "cpm_reloc.68k")
        if ptr_off >= 0:
            open(preloc, "wb").write(make_cpm68k(
                code, start=0, reloc=[(ptr_off // 2, 5),
                                      (ptr_off // 2 + 1, 2)]))
            rr = run_com([preloc])
            check(rr.returncode == 0 and rr.stdout == b"RELOC OK\r\n",
                  f"CP/M-68K relocation runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")

        # Human68k .X: 再配置（絶対長語）・DOS _PRINT/_GETCHAR/_PUTCHAR/_EXIT2・IOCS _B_PUTC
        _, code = asm68("human_echo", r"""
.org 0
start:
  pea msg
  dc.w 0xFF09
  addq.l #4,sp
loop:
  dc.w 0xFF01
  cmp.b #0x1A,d0
  beq done
  move.w d0,-(sp)
  dc.w 0xFF02
  addq.l #2,sp
  bra loop
done:
  moveq #0x20,d0
  move.w #'!',d1
  trap #15
  move.w #6,-(sp)
  dc.w 0xFF4C
msg: dc.b 'H68K',13,10,0
""")
        check(code[:2] == b"\x48\x79", "Human68k relocation test starts with PEA abs.l")
        phum = os.path.join(td, "human_echo.x")
        open(phum, "wb").write(make_human68k(code,
                                             reloc=struct.pack(">H", 2)))
        rr = run_com([phum], b"abc")
        check(rr.returncode == 6 and rr.stdout == b"H68K\r\nabc!",
              f"Human68k .X runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
        rr = run_com(["--cpu=68000", phum], b"abc")
        check(rr.returncode == 6 and rr.stdout == b"H68K\r\nabc!",
              f"Human68k .X explicit --cpu=68000 (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")

        # sgcc の Z80・6502 の libc（2026-12-18、E-1）: malloc・free・calloc・realloc と、
        # stdio の fopen・fgets・fputs・fclose・rename・remove が comrun の BDOS で動く
        libc_src = '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\nvoid putint(int);\nstatic char guard[64];\nint main(void) {\n    int bad = 0;\n    int i;\n    char *a, *b, *c;\n    for (i = 0; i < 64; i++) guard[i] = (char)i;\n    a = (char *)malloc(100);\n    b = (char *)malloc(200);\n    if (!a || !b) bad |= 1;\n    if (a && b && (b < a + 100)) bad |= 2;\n    memset(a, \'A\', 100); memset(b, \'B\', 200);\n    free(a);\n    c = (char *)malloc(50);\n    if (c != a) bad |= 4;\n    c = (char *)realloc(c, 400);\n    if (!c || c[0] != \'A\') bad |= 8;\n    int *z = (int *)calloc(10, sizeof(int));\n    for (i = 0; i < 10; i++) if (z[i]) bad |= 16;\n    for (i = 0; i < 64; i++) if (guard[i] != (char)i) bad |= 32;\n    if (b[199] != \'B\') bad |= 64;\n    /* 大きく取れること */\n    char *big = (char *)malloc(8000);\n    if (!big) bad |= 128;\n    FILE *f = fopen("OUT.TXT", "w");\n    if (!f) bad |= 256;\n    else { fputs("line 42\\n", f); fputs("second\\n", f); fclose(f); }\n    f = fopen("OUT.TXT", "r");\n    char buf[40];\n    if (!f) bad |= 512;\n    else {\n        if (!fgets(buf, sizeof buf, f) || strcmp(buf, "line 42\\n") != 0) bad |= 1024;\n        if (!fgets(buf, sizeof buf, f) || strcmp(buf, "second\\n") != 0) bad |= 2048;\n        if (fgets(buf, sizeof buf, f)) bad |= 4096;\n        fclose(f);\n    }\n    if (rename("OUT.TXT", "REN.TXT") != 0) bad |= 8192;\n    if (remove("GONE.TXT") == 0) bad |= 16384;\n    puts(bad ? "LIBC NG" : "LIBC OK"); putint(bad); putchar(10);\n    return bad ? 1 : 0;\n}\n'
        # -c: main の無いオブジェクトから呼ぶ malloc・ファイル（2026-12-19）。リンクのときに
        # 1 回だけ足す。.bss の大きいオブジェクトを後ろに置いて、ヒープと重ならないことも見る
        sep = {
            "lib.c": """#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int work(void) {
    char buf[20];
    char *p = (char *)malloc(300);
    FILE *f;
    if (p == NULL) return 1;
    memset(p, 0x55, 300);
    f = fopen("SEP.TXT", "w");
    if (f == NULL) return 2;
    fputs("sep 1\\n", f);
    if (fclose(f) != 0) return 3;
    f = fopen("SEP.TXT", "r");
    if ((f == NULL) || (fgets(buf, sizeof buf, f) == NULL)) return 4;
    fclose(f);
    if (strcmp(buf, "sep 1\\n") != 0) return 5;
    if (remove("SEP.TXT") != 0) return 6;
    free(p);
    return 0;
}
""",
            "big.c": """unsigned char big[3000];
int zeros(void) { int i; for (i = 0; i < 3000; i++) if (big[i]) return 0; return 1; }
""",
            "m1.c": """#include <stdio.h>
int work(void); int zeros(void);
int main(void) { int r = work(); printf("SEP %d %d\\n", r, zeros()); return 0; }
""",
            "m2.c": """#include <stdlib.h>
#include <string.h>
int puts(const char *s); int work(void); int zeros(void);
int main(void) {
    char *a = (char *)malloc(2000);
    if (a == 0) { puts("NOMEM"); return 1; }
    memset(a, 1, 2000);
    if (work() != 0) { puts("WORK"); return 1; }
    puts((zeros() && (a[1999] == 1)) ? "SEP 0 1" : "OVERLAP");
    return 0;
}
""",
            # 自分の malloc を持つと、足さない
            "own.c": """static char pool[16];
void *malloc(unsigned n) { return (n == 7u) ? pool : (void *)0; }
void free(void *p) { }
char *pooladdr(void) { return pool; }
""",
            "m3.c": """#include <stdlib.h>
int puts(const char *s); char *pooladdr(void);
int main(void) {
    char *p = (char *)malloc(7u);
    puts(((p == pooladdr()) && (malloc(8u) == 0)) ? "SEP 0 1" : "NOTOWN");
    free(p);
    return 0;
}
""",
        }
        for tgt in ("z80", "6502", "x86", "68000", "68000-human", "68000-cpm", "68000-os9"):
            wd = os.path.join(td, "sep_" + tgt)
            os.makedirs(wd, exist_ok=True)
            bad = []
            for nm, text in sep.items():
                with open(os.path.join(wd, nm), "w", encoding="utf-8") as f:
                    f.write(text)
                r1 = subprocess.run([sgcc, f"--target={tgt}", "-c", nm], cwd=wd,
                                    capture_output=True, text=True)
                if r1.returncode != 0:
                    bad.append(f"{nm}: {r1.stderr.strip()[:200]}")
            out = "S." + {"68000": "BIN", "68000-human": "X", "68000-cpm": "68K",
                          "68000-os9": "OS9"}.get(tgt, "COM")
            for objs in (["m1.o", "lib.o", "big.o"], ["m2.o", "lib.o", "big.o"],
                         ["m3.o", "own.o"]):
                r1 = subprocess.run([sgcc, f"--target={tgt}", *objs, "-o", out], cwd=wd,
                                    capture_output=True, text=True)
                if r1.returncode != 0:
                    bad.append(f"{objs[0]} link: {r1.stderr.strip()[:200]}")
                    continue
                rr = subprocess.run([comrun, out], cwd=wd, capture_output=True, timeout=60,
                                    input=b"")
                if rr.stdout.replace(b"\r", b"") != b"SEP 0 1\n":
                    bad.append(f"{objs[0]}: rc={rr.returncode} {rr.stdout!r} {rr.stderr!r}")
            check(not bad, f"{tgt} libc from separate objects: {bad}")

        # sgas -c: asm と C を別々のオブジェクトにして sgcc でつなぐ（2026-12-19）。C から asm、
        # asm から C、互いの変数、表に置いた番地からの飛び先、短い分岐が長くなる所を通す
        obj_c = """#include <stdio.h>
extern int asmf(void);
extern int tab[];
int cval = 7;
int cfun(void) { return 30; }
int main(void) {
    int a = asmf();
    printf("%d %d %d\\n", a, tab[1], asmf() + 1);
    return 0;
}
"""
        m68_body = (".global asmf, tab\nK = 2\nasmf:\n    jsr cfun\n    add.l cval,%d0\n"
                    "    add.l tab+K*2-4,%d0\n    move.l ptr,%a0\n    jmp (%a0)\n    .long 0\n"
                    "done: bra.w far\nfar: rts\n    .align 4\n"
                    "tab: .long 5, 9, far-asmf\nptr: .long done\n")
        obj_asm = {
            "z80": ".global asmf, tab\nRES equ 0x0109\nasmf:\n    call cfun\n    ld hl,(RES)\n"
                   "    ld de,(cval)\n    add hl,de\n    ld de,(tab)\n    add hl,de\n"
                   "    ld (RES),hl\n    ld hl,(ptr)\n    jp (hl)\n    .word 0\ndone: jr $+3\n"
                   "    nop\n    jp far\nfar: ret\ntab: .word 5, 9, far-asmf\nptr: .word done\n",
            "6502": ".global asmf, tab\nasmf:\n    jsr cfun\n    clc\n    lda __zp_res\n"
                    "    adc cval\n    adc tab\n    sta __zp_res\n    lda #<done\n"
                    "    sta __zp_ptr\n    lda #>done\n    sta __zp_ptr+1\n    jmp (ptr)\n"
                    "    .word 0\ndone: ldy #0\n    lda (__zp_ptr),y\n    sta save\n"
                    "    lda #0\n    beq far\n    .space 200\nfar: rts\n"
                    "tab: .word 5, 9\nptr: .word done\n    .bss save, 2\n",
            "x86": ".global asmf, tab\nasmf:\n    call cfun\n    add ax, [cval]\n"
                   "    add ax, [tab]\n    mov bx, offset ptr\n    jmp word ptr [bx]\n    nop\n"
                   "done: jmp 1f\n    .space 200\n1:  cmp ax, 0\n    je cfun\n    ret\n"
                   "    .align 2\ntab: .word 5, 9\nptr: .word done\nlen = $ - tab\n    .byte len\n",
            "68000": m68_body, "68000-human": m68_body, "68000-cpm": m68_body,
        }
        obj_ext = {"68000": "BIN", "68000-human": "X", "68000-cpm": "68K"}
        for tgt, body in obj_asm.items():
            wd = os.path.join(td, "obj_" + tgt)
            os.makedirs(wd, exist_ok=True)
            for nm, text in (("m.c", obj_c), ("a.s", body)):
                with open(os.path.join(wd, nm), "w", encoding="utf-8") as f:
                    f.write(text)
            out = "M." + obj_ext.get(tgt, "COM")
            r1 = subprocess.run([sgas, f"--target={tgt}", "-c", "a.s"], cwd=wd,
                                capture_output=True, text=True)
            r2 = subprocess.run([sgcc, f"--target={tgt}", "m.c", "a.o", "-o", out], cwd=wd,
                                capture_output=True, text=True)
            check(r1.returncode == 0 and r2.returncode == 0,
                  f"{tgt} sgas -c: build ({r1.stderr.strip()[:300]} {r2.stderr.strip()[:300]})")
            if r1.returncode or r2.returncode:
                continue
            rr = subprocess.run([comrun, out], cwd=wd, capture_output=True, timeout=60, input=b"")
            check(rr.stdout.replace(b"\r", b"") == b"42 9 43\n",
                  f"{tgt} sgas -c: runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
        for tgt, text, want in (
                ("z80", ".org 0x200\n", ".org cannot be used with -c"),
                ("z80", "a: .byte a\n", "does not fit in 8 bits"),
                ("6502", ".zp p, 2\n", "__zp_tmp"),
                ("x86", "jmp 0x100\n", "absolute address"),
                ("68000", "a: move.w #a,%d0\n", "32-bit field"),
                ("6502", "lda #foo\n", "needs < or >"),
                ("m33-sgx", "adr r0, foo\n", "must be defined in this file")):
            p = os.path.join(td, "objerr.s")
            with open(p, "w", encoding="utf-8") as f:
                f.write(text)
            r1 = subprocess.run([sgas, f"--target={tgt}", "-c", p, "-o", p + ".o"],
                                capture_output=True, text=True)
            check(r1.returncode != 0 and want in r1.stderr,
                  f"{tgt} sgas -c error '{want}' ({r1.stderr.strip()})")

        # x86・68000 の 4 形式も同じプログラムで（2026-12-19）。4KB を越えるファイルは、以前は
        # fopen が先頭だけを黙って読んでいた（"a" で閉じると残りを失った）
        big_src = """#include <stdio.h>
#include <stdlib.h>
void putint(int);
int main(void) {
    int bad = 0;
    int i, n = 0, c;
    FILE *f = fopen("BIG.TXT", "w");
    if (!f) bad |= 1;
    else {
        for (i = 0; i < 9000; i++) if (fputc('a' + i % 26, f) == EOF) bad |= 2;
        if (fclose(f)) bad |= 4;
    }
    f = fopen("BIG.TXT", "a");
    if (!f) bad |= 8;
    else { fputs("end", f); if (fclose(f)) bad |= 16; }
    f = fopen("BIG.TXT", "r");
    if (!f) bad |= 32;
    else {
        while ((c = fgetc(f)) != EOF) {
            if (n < 9000 ? c != 'a' + n % 26 : c != "end"[n - 9000]) bad |= 64;
            n++;
        }
        if (n != 9003) bad |= 128;
        if (fseek(f, 8999L, SEEK_SET) || fgetc(f) != 'a' + 8999 % 26) bad |= 256;
        fclose(f);
    }
    if (malloc(0xF800u) && sizeof(int) == 2) bad |= 512;
    puts(bad ? "BIG NG" : "BIG OK"); putint(bad); putchar(10);
    return bad ? 1 : 0;
}
"""
        ext = {"68000": "BIN", "68000-human": "X", "68000-cpm": "68K", "68000-os9": "OS9"}
        for tgt in ("z80", "6502", "x86", *ext):
            wd = os.path.join(td, "big_" + tgt)
            os.makedirs(wd, exist_ok=True)
            with open(os.path.join(wd, "b.c"), "w", encoding="utf-8") as f:
                f.write(big_src)
            out = "B." + ext.get(tgt, "COM")
            r2 = subprocess.run([sgcc, f"--target={tgt}", "b.c", "-o", out], cwd=wd,
                                capture_output=True, text=True)
            check(r2.returncode == 0, f"{tgt} big file: sgcc build ({r2.stderr.strip()})")
            if r2.returncode != 0:
                continue
            rr = subprocess.run([comrun, out], cwd=wd, capture_output=True, timeout=60,
                                input=b"")
            check(rr.stdout == b"BIG OK\r\n0\n",
                  f"{tgt} big file (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
            n = os.path.getsize(os.path.join(wd, "BIG.TXT"))
            # CP/M のファイルの大きさは 128 バイト単位
            check(n == (9088 if tgt in ("z80", "6502", "68000-cpm") else 9003),
                  f"{tgt} big file size ({n})")
        for tgt in ("z80", "6502", "x86", *ext):
            wd = os.path.join(td, "libc_" + tgt)
            os.makedirs(wd, exist_ok=True)
            src = os.path.join(wd, "m.c")
            with open(src, "w", encoding="utf-8") as f:
                f.write(libc_src)
            r2 = subprocess.run([sgcc, f"--target={tgt}", src, "-o",
                                 os.path.join(wd, "M." + ext.get(tgt, "COM"))],
                                capture_output=True, text=True)
            check(r2.returncode == 0, f"{tgt} libc: sgcc build ({r2.stderr.strip()})")
            if r2.returncode != 0:
                continue
            rr = subprocess.run([comrun, "M." + ext.get(tgt, "COM")], cwd=wd, capture_output=True,
                                timeout=60, input=b"")
            check(rr.stdout == b"LIBC OK\r\n0\n",
                  f"{tgt} libc runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
            have = sorted(x for x in os.listdir(wd) if x.endswith(".TXT"))
            check(have == ["REN.TXT"], f"{tgt} libc: files ({have})")

        # ファイルの入出力（2026-12-18、E-4）: CP/M の BDOS（Z80・CP/M-65）と DOS の INT 21h で
        # T.TXT を作って書き、開き直して読んで出し、U.TXT へ名前を変え、D.TXT を消す。
        # DOS は位置の移動（42h）と、無いファイルを開いて CF と AX=2 が返ることも見る
        fio_src = {
            "z80": ("FZ80.COM", "start:\n    ld c,26\n    ld de,buf\n    call 5\n    ld c,22\n    ld de,fcb\n    call 5\n    cp 0ffh\n    jp z,fail\n    ld c,21\n    ld de,fcb\n    call 5\n    ld c,16\n    ld de,fcb\n    call 5\n    ld c,26\n    ld de,buf2\n    call 5\n    ld c,15\n    ld de,fcb\n    call 5\n    cp 0ffh\n    jp z,fail\n    ld c,20\n    ld de,fcb\n    call 5\n    or a\n    jp nz,fail\n    ld c,9\n    ld de,buf2\n    call 5\n    ld c,16\n    ld de,fcb\n    call 5\n    ld c,23\n    ld de,rnm\n    call 5\n    or a\n    jp nz,fail\n    ld c,19\n    ld de,del\n    call 5\n    or a\n    jp nz,fail\n    ld c,0\n    call 5\nfail:\n    ld c,9\n    ld de,ng\n    call 5\n    ld c,0\n    call 5\nng: db 'NG$'\nfcb: db 0,'T       TXT',0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\nrnm: db 0,'T       TXT',0,0,0,0,0,'U       TXT',0,0,0,0,0,0,0,0\ndel: db 0,'D       TXT',0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\nbuf: db 'HELLO CPM$'\nbuf2:\n", b"HELLO CPM"),
            "x86": ("FX86.COM", '.intel_syntax noprefix\n.code16\n    mov ah, 0x3c\n    xor cx, cx\n    mov dx, offset fn1\n    int 0x21\n    jc fail\n    mov bx, ax\n    mov ah, 0x40\n    mov cx, 9\n    mov dx, offset msg\n    int 0x21\n    mov ah, 0x3e\n    int 0x21\n    mov ax, 0x3d00\n    mov dx, offset fn1\n    int 0x21\n    jc fail\n    mov bx, ax\n    mov ah, 0x3f\n    mov cx, 64\n    mov dx, offset buf\n    int 0x21\n    mov cx, ax\n    push bx\n    mov bx, 1\n    mov ah, 0x40\n    mov dx, offset buf\n    int 0x21\n    pop bx\n    mov ax, 0x4200\n    xor cx, cx\n    mov dx, 6\n    int 0x21\n    mov ah, 0x3f\n    mov cx, 3\n    mov dx, offset buf\n    int 0x21\n    mov cx, ax\n    push bx\n    mov bx, 1\n    mov ah, 0x40\n    mov dx, offset buf\n    int 0x21\n    pop bx\n    mov ax, 0x4202\n    xor cx, cx\n    xor dx, dx\n    int 0x21\n    cmp ax, 9\n    jne fail\n    mov ah, 0x3e\n    int 0x21\n    mov ah, 0x56\n    mov dx, offset fn1\n    mov di, offset fn2\n    int 0x21\n    jc fail\n    mov ah, 0x41\n    mov dx, offset fn3\n    int 0x21\n    jc fail\n    mov ax, 0x3d00\n    mov dx, offset fn3\n    int 0x21\n    jnc fail\n    cmp ax, 2\n    jne fail\n    mov ax, 0x4c00\n    int 0x21\nfail:\n    mov ax, 0x4c07\n    int 0x21\nmsg: .ascii "HELLO DOS"\nfn1: .asciz "T.TXT"\nfn2: .asciz "U.TXT"\nfn3: .asciz "D.TXT"\nbuf:\n', b"HELLO DOSDOS"),
            "6502": ("F65.COM", 'start:\n    lda #<buf\n    ldx #>buf\n    ldy #26\n    jsr __bdos\n    lda #<fcb\n    ldx #>fcb\n    ldy #22\n    jsr __bdos\n    bcs fail\n    lda #<fcb\n    ldx #>fcb\n    ldy #21\n    jsr __bdos\n    bcs fail\n    lda #<fcb\n    ldx #>fcb\n    ldy #16\n    jsr __bdos\n    lda #<buf2\n    ldx #>buf2\n    ldy #26\n    jsr __bdos\n    lda #<fcb\n    ldx #>fcb\n    ldy #15\n    jsr __bdos\n    bcs fail\n    lda #<fcb\n    ldx #>fcb\n    ldy #20\n    jsr __bdos\n    bcs fail\n    lda #<buf2\n    ldx #>buf2\n    ldy #9\n    jsr __bdos\n    lda #<fcb\n    ldx #>fcb\n    ldy #16\n    jsr __bdos\n    lda #<rnm\n    ldx #>rnm\n    ldy #23\n    jsr __bdos\n    bcs fail\n    lda #<del\n    ldx #>del\n    ldy #19\n    jsr __bdos\n    bcs fail\n    ldy #0\n    jmp __bdos\nfail:\n    lda #<ng\n    ldx #>ng\n    ldy #9\n    jsr __bdos\n    ldy #0\n    jmp __bdos\nng: .byte "NG$"\nfcb: .byte 0,"T       TXT",0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\nrnm: .byte 0,"T       TXT",0,0,0,0,0,"U       TXT",0,0,0,0,0,0,0,0\ndel: .byte 0,"D       TXT",0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\nbuf: .byte "HELLO C65$"\n    .space 118\nbuf2: .space 128\n', b"HELLO C65"),
        }
        for tgt, (name, text, want) in fio_src.items():
            wd = os.path.join(td, "fio_" + tgt)
            os.makedirs(wd, exist_ok=True)
            src = os.path.join(wd, "t.s")
            with open(src, "w", encoding="utf-8") as f:
                f.write(text)
            r2 = subprocess.run([sgas, f"--target={tgt}", src, "-o",
                                 os.path.join(wd, name)],
                                capture_output=True, text=True)
            check(r2.returncode == 0, f"{tgt} file I/O: sgas build ({r2.stderr.strip()})")
            if r2.returncode != 0:
                continue
            with open(os.path.join(wd, "D.TXT"), "wb") as f:
                f.write(b"xx")
            rr = subprocess.run([comrun, name], cwd=wd, capture_output=True,
                                timeout=20, input=b"")
            check(rr.returncode == 0 and rr.stdout == want,
                  f"{tgt} file I/O runs (rc={rr.returncode}, out={rr.stdout!r}, err={rr.stderr!r})")
            have = sorted(x for x in os.listdir(wd) if x.endswith(".TXT"))
            check(have == ["U.TXT"], f"{tgt} file I/O: rename and delete ({have})")
            body = open(os.path.join(wd, "U.TXT"), "rb").read() if "U.TXT" in have else b""
            check(body.startswith(want[:9]), f"{tgt} file I/O: written body ({body[:16]!r})")

        # 判別できないファイル・存在しないファイル
        unk = os.path.join(td, "unknown.com")
        open(unk, "wb").write(b"\x0f\x0f")
        rr = run_com([unk])
        check(rr.returncode == 2 and b"unknown CPU" in rr.stderr,
              f"unknown COM rejected (rc={rr.returncode}, err={rr.stderr!r})")
        rr = run_com([os.path.join(td, "missing.com")])
        check(rr.returncode == 2 and b"cannot open" in rr.stderr,
              f"missing file rejected (rc={rr.returncode}, err={rr.stderr!r})")

    print(f"test_comrun: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
