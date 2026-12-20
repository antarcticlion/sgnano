#!/usr/bin/env python3
# test_sgas.py — sgas ホスト単体テスト（ASan + UBSan + -Wall -Wextra -Werror + arm-none-eabi-as ビット一致検証）
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGAS_SRC = os.path.join(ROOT, "apps", "sgas", "sgas.c")
SGAS_X86_SRC = os.path.join(ROOT, "apps", "sgas", "x86asm.c")
SGAS_6502_SRC = os.path.join(ROOT, "apps", "sgas", "m6502asm.c")
SGAS_Z80_SRC = os.path.join(ROOT, "apps", "sgas", "z80asm.c")
SGAS_M68K_SRC = os.path.join(ROOT, "apps", "sgas", "m68kasm.c")
SGAS_PP_SRC = os.path.join(ROOT, "apps", "sgas", "sgas_pp.c")
SGAS_OBJ_SRC = os.path.join(ROOT, "apps", "sgas", "sgas_obj.c")
INC_SGX = os.path.join(ROOT, "sdk", "sgx", "include")

SGX_MAGIC = 0x31584753  # "SGX1"

# 6502/65C02 の命令表（(ニーモニック, モード, オペコード)。試験の基準として独立に持つ）
M6502_MODE_OPERAND = {
    "IMP": "", "ACC": "a", "IMM": "#$12", "ZP": "$44", "ZPX": "$44,x",
    "ZPY": "$44,y", "ABS": "$1234", "ABSX": "$1234,x", "ABSY": "$1234,y",
    "IND": "($1234)", "INDX": "($44,x)", "INDY": "($44),y",
    "ZPIND": "($44)", "ABSINDX": "($1234,x)",
}
M6502_NMOS = [
    ("ADC","INDX",0x61),("ADC","ZP",0x65),("ADC","IMM",0x69),("ADC","ABS",0x6D),
    ("ADC","INDY",0x71),("ADC","ZPX",0x75),("ADC","ABSY",0x79),("ADC","ABSX",0x7D),
    ("AND","INDX",0x21),("AND","ZP",0x25),("AND","IMM",0x29),("AND","ABS",0x2D),
    ("AND","INDY",0x31),("AND","ZPX",0x35),("AND","ABSY",0x39),("AND","ABSX",0x3D),
    ("ASL","ACC",0x0A),("ASL","ZP",0x06),("ASL","ZPX",0x16),("ASL","ABS",0x0E),
    ("ASL","ABSX",0x1E),
    ("BCC","REL",0x90),("BCS","REL",0xB0),("BEQ","REL",0xF0),("BMI","REL",0x30),
    ("BNE","REL",0xD0),("BPL","REL",0x10),("BVC","REL",0x50),("BVS","REL",0x70),
    ("BIT","ZP",0x24),("BIT","ABS",0x2C),("BRK","IMP",0x00),
    ("CLC","IMP",0x18),("CLD","IMP",0xD8),("CLI","IMP",0x58),("CLV","IMP",0xB8),
    ("CMP","INDX",0xC1),("CMP","ZP",0xC5),("CMP","IMM",0xC9),("CMP","ABS",0xCD),
    ("CMP","INDY",0xD1),("CMP","ZPX",0xD5),("CMP","ABSY",0xD9),("CMP","ABSX",0xDD),
    ("CPX","IMM",0xE0),("CPX","ZP",0xE4),("CPX","ABS",0xEC),
    ("CPY","IMM",0xC0),("CPY","ZP",0xC4),("CPY","ABS",0xCC),
    ("DEC","ZP",0xC6),("DEC","ZPX",0xD6),("DEC","ABS",0xCE),("DEC","ABSX",0xDE),
    ("DEX","IMP",0xCA),("DEY","IMP",0x88),
    ("EOR","INDX",0x41),("EOR","ZP",0x45),("EOR","IMM",0x49),("EOR","ABS",0x4D),
    ("EOR","INDY",0x51),("EOR","ZPX",0x55),("EOR","ABSY",0x59),("EOR","ABSX",0x5D),
    ("INC","ZP",0xE6),("INC","ZPX",0xF6),("INC","ABS",0xEE),("INC","ABSX",0xFE),
    ("INX","IMP",0xE8),("INY","IMP",0xC8),
    ("JMP","ABS",0x4C),("JMP","IND",0x6C),("JSR","ABS",0x20),
    ("LDA","INDX",0xA1),("LDA","ZP",0xA5),("LDA","IMM",0xA9),("LDA","ABS",0xAD),
    ("LDA","INDY",0xB1),("LDA","ZPX",0xB5),("LDA","ABSY",0xB9),("LDA","ABSX",0xBD),
    ("LDX","IMM",0xA2),("LDX","ZP",0xA6),("LDX","ZPY",0xB6),("LDX","ABS",0xAE),
    ("LDX","ABSY",0xBE),
    ("LDY","IMM",0xA0),("LDY","ZP",0xA4),("LDY","ZPX",0xB4),("LDY","ABS",0xAC),
    ("LDY","ABSX",0xBC),
    ("LSR","ACC",0x4A),("LSR","ZP",0x46),("LSR","ZPX",0x56),("LSR","ABS",0x4E),
    ("LSR","ABSX",0x5E),
    ("NOP","IMP",0xEA),
    ("ORA","INDX",0x01),("ORA","ZP",0x05),("ORA","IMM",0x09),("ORA","ABS",0x0D),
    ("ORA","INDY",0x11),("ORA","ZPX",0x15),("ORA","ABSY",0x19),("ORA","ABSX",0x1D),
    ("PHA","IMP",0x48),("PHP","IMP",0x08),("PLA","IMP",0x68),("PLP","IMP",0x28),
    ("ROL","ACC",0x2A),("ROL","ZP",0x26),("ROL","ZPX",0x36),("ROL","ABS",0x2E),
    ("ROL","ABSX",0x3E),
    ("ROR","ACC",0x6A),("ROR","ZP",0x66),("ROR","ZPX",0x76),("ROR","ABS",0x6E),
    ("ROR","ABSX",0x7E),
    ("RTI","IMP",0x40),("RTS","IMP",0x60),
    ("SBC","INDX",0xE1),("SBC","ZP",0xE5),("SBC","IMM",0xE9),("SBC","ABS",0xED),
    ("SBC","INDY",0xF1),("SBC","ZPX",0xF5),("SBC","ABSY",0xF9),("SBC","ABSX",0xFD),
    ("SEC","IMP",0x38),("SED","IMP",0xF8),("SEI","IMP",0x78),
    ("STA","INDX",0x81),("STA","ZP",0x85),("STA","ABS",0x8D),("STA","INDY",0x91),
    ("STA","ZPX",0x95),("STA","ABSY",0x99),("STA","ABSX",0x9D),
    ("STX","ZP",0x86),("STX","ZPY",0x96),("STX","ABS",0x8E),
    ("STY","ZP",0x84),("STY","ZPX",0x94),("STY","ABS",0x8C),
    ("TAX","IMP",0xAA),("TAY","IMP",0xA8),("TSX","IMP",0xBA),("TXA","IMP",0x8A),
    ("TXS","IMP",0x9A),("TYA","IMP",0x98),
]
M6502_CMOS = [
    ("ADC","ZPIND",0x72),("AND","ZPIND",0x32),("CMP","ZPIND",0xD2),
    ("EOR","ZPIND",0x52),("LDA","ZPIND",0xB2),("ORA","ZPIND",0x12),
    ("SBC","ZPIND",0xF2),("STA","ZPIND",0x92),
    ("TSB","ZP",0x04),("TSB","ABS",0x0C),("TRB","ZP",0x14),("TRB","ABS",0x1C),
    ("INC","ACC",0x1A),("DEC","ACC",0x3A),
    ("BIT","IMM",0x89),("BIT","ZPX",0x34),("BIT","ABSX",0x3C),
    ("PHY","IMP",0x5A),("PLY","IMP",0x7A),("PHX","IMP",0xDA),("PLX","IMP",0xFA),
    ("STZ","ZP",0x64),("STZ","ZPX",0x74),("STZ","ABS",0x9C),("STZ","ABSX",0x9E),
    ("BRA","REL",0x80),("JMP","ABSINDX",0x7C),
]


def main():
    ok = 0
    ng = 0

    def check(cond, msg):
        nonlocal ok, ng
        if cond:
            ok += 1
        else:
            ng += 1
            print(f"FAIL: {msg}", file=sys.stderr)

    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "sgas")
        cc = [
            "gcc", "-O1", "-g", "-std=c11",
            "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DSGAS_HOST_TEST",
            f"-I{INC_SGX}",
            SGAS_SRC, SGAS_X86_SRC, SGAS_6502_SRC, SGAS_Z80_SRC, SGAS_M68K_SRC,
            SGAS_PP_SRC, SGAS_OBJ_SRC, "-o", exe,
        ]
        r = subprocess.run(cc, capture_output=True, text=True)
        if r.returncode != 0:
            print("SGAS COMPILE FAILED:\n" + r.stderr, file=sys.stderr)
            return 1
        check(True, "host build with ASan+UBSan+-Werror")

        # 1. --version / --help / --list-dcp
        r = subprocess.run([exe, "--version"], capture_output=True, text=True)
        check(r.returncode == 0 and "sgas" in r.stdout, "--version")
        r = subprocess.run([exe, "--list-dcp"], capture_output=True, text=True)
        check(r.returncode == 0 and "dcp_dadd" in r.stdout and "WXUP" in r.stdout, "--list-dcp")

        # 2. DCP マクロ (--raw) を arm-none-eabi-as の出力とビット単位で完全一致検証
        dcp_s = os.path.join(td, "dcp_raw.s")
        dcp_bin = os.path.join(td, "dcp_raw.bin")
        with open(dcp_s, "w", encoding="utf-8") as f:
            f.write("""
    INIT
    dcp_int2double r0, r1, r4
    dcp_int2double r2, r3, r5
    dcp_dadd r0, r1, r0, r1, r2, r3
    dcp_dsub r0, r1, r0, r1, r2, r3
    dcp_double2int r0, r0, r1
    dcp_fadd r0, r1, r2
    dcp_fmul r0, r1, r2, r4, r5
    PDDA r0, r1
    PXVD r2
""")
        r = subprocess.run([exe, "--raw", dcp_s, "-o", dcp_bin], capture_output=True, text=True)
        check(r.returncode == 0, f"assemble dcp_raw.s (stderr={r.stderr.strip()})")
        sgas_bytes = open(dcp_bin, "rb").read() if r.returncode == 0 else b""
        check(len(sgas_bytes) > 0 and len(sgas_bytes) % 4 == 0, f"dcp_raw.bin size={len(sgas_bytes)}")

        arm_as = shutil.which("arm-none-eabi-as")
        arm_oc = shutil.which("arm-none-eabi-objcopy")
        if arm_as and arm_oc and sgas_bytes:
            ref_s = os.path.join(td, "ref_dcp.s")
            ref_o = os.path.join(td, "ref_dcp.o")
            ref_bin = os.path.join(td, "ref_dcp.bin")
            with open(ref_s, "w", encoding="utf-8") as f:
                f.write("""
.syntax unified
.thumb
.arch armv8-m.main
    cdp p4, #0, c0, c0, c0, #0
    mcrr p4, #7, r4, r4, c0
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #1
    cdp p4, #8, c0, c0, c0, #1
    mrrc p4, #3, r0, r1, c0
    mcrr p4, #7, r5, r5, c0
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #1
    cdp p4, #8, c0, c0, c0, #1
    mrrc p4, #3, r2, r3, c0
    mcrr p4, #1, r0, r1, c0
    mcrr p4, #1, r2, r3, c1
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #0
    cdp p4, #8, c0, c0, c0, #1
    mrrc p4, #1, r0, r1, c0
    mcrr p4, #1, r0, r1, c0
    mcrr p4, #1, r2, r3, c1
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #1
    cdp p4, #8, c0, c0, c0, #1
    mrrc p4, #3, r0, r1, c0
    mcrr p4, #8, r0, r1, c0
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #0
    cdp p4, #8, c0, c0, c0, #2
    mrc p4, #0, r0, c0, c3, #0
    mcrr p4, #1, r1, r2, c2
    cdp p4, #0, c0, c0, c1, #0
    cdp p4, #1, c0, c0, c1, #0
    cdp p4, #8, c0, c0, c2, #1
    mrc p4, #0, r0, c0, c2, #0
    mcrr p4, #1, r1, r2, c2
    mrrc p4, #1, r4, r5, c1
    umull r4, r5, r4, r5
    mcrr p4, #10, r4, r5, c0
    cdp p4, #8, c0, c0, c2, #1
    mrc p4, #0, r0, c0, c2, #2
    mrrc2 p4, #1, r0, r1, c0
    mrc2 p4, #0, r2, c0, c0, #0
""")
            subprocess.run([arm_as, "-mcpu=cortex-m33", "-mfpu=fpv5-sp-d16", ref_s, "-o", ref_o], check=True)
            subprocess.run([arm_oc, "-O", "binary", ref_o, ref_bin], check=True)
            ref_bytes = open(ref_bin, "rb").read()
            check(sgas_bytes == ref_bytes,
                  f"DCP binary bit-exact match with GNU as (sgas={len(sgas_bytes)}B, ref={len(ref_bytes)}B)")

        # 3. ユーザー .macro + 分岐 + ローカルラベル + リテラルプール + DCP -> .sgx 生成テスト
        app_s = os.path.join(td, "dcp_demo.s")
        app_sgx = os.path.join(td, "dcp_demo.sgx")
        with open(app_s, "w", encoding="utf-8") as f:
            f.write("""
.syntax unified
.thumb

.equ VAL_A, 15
.equ VAL_B, 27

.macro LOAD_PAIR r1, r2, imm1, imm2
    mov \\r1, #\\imm1
    mov \\r2, #\\imm2
.endm

.text
.global main
main:
    push {r4, r5, lr}
    LOAD_PAIR r4, r5, VAL_A, VAL_B
    dcp_int2double r0, r1, r4
    dcp_int2double r2, r3, r5
    dcp_dadd r0, r1, r0, r1, r2, r3
    dcp_double2int r4, r0, r1
    cmp r4, #42
    beq 1f
    mov r0, #1
    pop {r4, r5, pc}
1:
    ldr r0, =msg_fmt
    mov r1, r4
    bl printf
    mov r0, #0
    pop {r4, r5, pc}

.rodata
msg_fmt:
    .asciz "DCP_PASS sum=%d\\n"
""")
        r = subprocess.run([exe, app_s, "-o", app_sgx], capture_output=True, text=True)
        check(r.returncode == 0, f"assemble dcp_demo.s -> .sgx (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            raw = open(app_sgx, "rb").read()
            check(len(raw) >= 84, "dcp_demo.sgx >= 84B")
            magic, maj, minr, hsz, lbase, isz, bsz, entry, stksz, flags = struct.unpack_from("<IHHIIIIIII", raw, 0)
            reloc_cnt = struct.unpack_from("<I", raw, 68)[0]
            check(magic == SGX_MAGIC, f"SGX magic ok (0x{magic:08x})")
            check(hsz == 84, f"header_size == 84 ({hsz})")
            check((entry & 1) == 1, "entry has Thumb bit")
            check(len(raw) == isz + reloc_cnt * 4, "file size == image_size + reloc_count * 4")
            relocs = [struct.unpack_from("<I", raw, isz + i * 4)[0] for i in range(reloc_cnt)]
            check(24 in relocs, "hdr.entry (offset 24) in reloc table")

        # 4. 未定義シンボルエラー検出
        err_s = os.path.join(td, "err.s")
        with open(err_s, "w", encoding="utf-8") as f:
            f.write("main:\n bl no_such_symbol\n bx lr\n")
        r = subprocess.run([exe, err_s, "-o", os.path.join(td, "err.sgx")], capture_output=True, text=True)
        check(r.returncode == 1 and "undefined symbol" in r.stderr, "undefined symbol error")

        # 5. x86 ターゲット: CLI と一覧
        r = subprocess.run([exe, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "m33-sgx" in r.stdout and "x86" in r.stdout
              and "6502" in r.stdout,
              "--list-targets shows m33-sgx, x86 and 6502")

        def write_file(name, text):
            path = os.path.join(td, name)
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            return path

        def asm_x86(name, text, *opts):
            src = write_file(name + ".s", text)
            out = os.path.join(td, name + ".bin")
            r = subprocess.run([exe, "--target=x86", *opts, "--raw", src, "-o", out],
                               capture_output=True, text=True)
            return r, out

        def gas_ref(name, text, arch="i286"):
            gas = shutil.which("as")
            oc = shutil.which("objcopy")
            if not gas or not oc:
                return None
            src = write_file(name + "_gas.s",
                             ".intel_syntax noprefix\n.code16\n.arch " + arch + "\n" + text)
            obj = os.path.join(td, name + "_gas.o")
            out = os.path.join(td, name + "_gas.bin")
            r = subprocess.run([gas, "--32", "-o", obj, src], capture_output=True, text=True)
            if r.returncode != 0:
                print("gas ref failed:", r.stderr, file=sys.stderr)
                return None
            r = subprocess.run([oc, "-O", "binary", "-j", ".text", obj, out],
                               capture_output=True, text=True)
            if r.returncode != 0:
                return None
            return open(out, "rb").read()

        # 5.1 x86_runtime.s を組み、target_x86_rt.inc のバイト列と一致すること
        rt_src = os.path.join(ROOT, "apps", "sgcc", "x86_runtime.s")
        rt_out = os.path.join(td, "rt.bin")
        r = subprocess.run([exe, "--target=x86", "--cpu=8086", "--fpu=none", "--raw",
                            rt_src, "-o", rt_out], capture_output=True, text=True)
        check(r.returncode == 0, f"assemble x86_runtime.s (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            inc_txt = open(os.path.join(ROOT, "apps", "sgcc", "target_x86_rt.inc"),
                           encoding="utf-8").read()
            inc_body = inc_txt.split("{", 1)[1].split("}", 1)[0]
            expected = bytes(int(h, 16) for h in re.findall(r"0x([0-9A-Fa-f]+)u", inc_body))
            got = open(rt_out, "rb").read()
            check(got == expected, f"x86_runtime.s matches target_x86_rt.inc ({len(got)}B)")

        # 5.2 286 の整数命令を GNU as（.arch i286）とバイト単位で比較
        int_src = r"""
  mov al, bl
  mov byte ptr [bx], 5
  mov word ptr [bx+si+4], 0x1234
  mov ax, es
  mov es, ax
  mov [bx], ds
  mov ds, [bx]
  mov al, [0x1234]
  mov [0x1234], ax
  mov bx, [0x1234]
  mov [0x1234], bx
  mov ax, [bp+si-4]
  xchg al, bl
  xchg ax, bx
  xchg [bx], ax
  xchg ax, [bx]
  lea si, [bx+di+4]
  lds ax, dword ptr [bx]
  les dx, dword ptr [bp-4]
  add ax, 1
  add ax, 0x1234
  add al, 1
  add bx, 1
  add bx, 0x1234
  adc ax, bx
  sbb byte ptr [bx], 3
  and word ptr [bp+2], 0x1234
  sub [si], al
  xor dl, dl
  cmp ax, 5
  cmp al, bl
  or ax, word ptr [bx]
  test al, bl
  test ax, bx
  test al, 5
  test ax, 0x1234
  test bx, 7
  inc ax
  dec ax
  inc byte ptr [bx]
  dec word ptr [bx]
  not ax
  neg bx
  mul cx
  imul dx
  div bx
  idiv word ptr [si]
  imul ax, bx, 5
  imul ax, bx, 0x1234
  rol ax, 1
  ror byte ptr [bx], 1
  rcl word ptr [bp-8], 1
  rcr ax, cl
  shl bx, 3
  sal al, 2
  shr dx, 1
  sar word ptr [bx], 4
  push ax
  push es
  push word ptr [bp+10]
  push 1
  push 0x1234
  pop ax
  pop ds
  pop word ptr [bx]
  pusha
  popa
  pushf
  popf
  lahf
  sahf
  in al, 0x60
  in ax, dx
  out 0x60, al
  out dx, ax
  ret
  ret 4
  retf
  retf 2
  iret
  int 0x21
  int3
  into
  enter 8, 0
  leave
  bound ax, dword ptr [bx]
  aam
  aad
  aam 10
  aad 16
  daa
  das
  aaa
  aas
  nop
  hlt
  cli
  sti
  cld
  std
  clc
  stc
  cmc
  cbw
  cwd
  xlat
  wait
  movsb
  movsw
  cmpsb
  cmpsw
  stosb
  stosw
  lodsb
  lodsw
  scasb
  scasw
  rep movsb
  repne scasb
  insb
  insw
  outsb
  outsw
  clts
  sgdt [bx]
  sidt [bp+2]
  lgdt [bx]
  lidt [si]
  sldt ax
  str bx
  lldt cx
  ltr dx
  verr [bx]
  verw ax
  smsw bx
  lmsw [bp+4]
  lar ax, bx
  lsl dx, [si]
  arpl bx, ax
loop1:
  loop loop1
  loope loop1
  loopne loop1
  jcxz loop1
  jo loop1
  jno loop1
  jb loop1
  jae loop1
  je loop1
  jne loop1
  jbe loop1
  ja loop1
  js loop1
  jns loop1
  jp loop1
  jnp loop1
  jl loop1
  jge loop1
  jle loop1
  jg loop1
  call near_target
  jmp near_target
  jmp short near_target
near_target:
  call ax
  call word ptr [bx]
  jmp ax
  jmp word ptr [bx]
"""
        r, out = asm_x86("x86_int286", ".intel_syntax noprefix\n.code16\n.text\n" + int_src,
                         "--cpu=286", "--fpu=none")
        check(r.returncode == 0, f"assemble x86 integer 286 source (stderr={r.stderr.strip()})")
        ref = gas_ref("x86_int286", ".text\n" + int_src, "i286")
        if r.returncode == 0 and ref is not None:
            got = open(out, "rb").read()
            check(got == ref, f"x86 integer 286 matches GNU as ({len(got)}B vs {len(ref)}B)")

        # 5.3 287 の x87 命令を GNU as（.arch i686）とバイト単位で比較
        fpu_src = r"""
  fadd st(0), st(1)
  fadd st(1), st(0)
  fadd st(2), st(0)
  fsub st(0), st(1)
  fsubr st(2), st(0)
  fdiv st(0), st(1)
  fdivr st(2), st(0)
  faddp
  fmulp
  fsubp st(2), st(0)
  fsubrp st(2), st(0)
  fdivp
  fdivrp
  fcom
  fcomp st(2)
  fcompp
  fld dword ptr [bx]
  fld qword ptr [bx]
  fld tbyte ptr [bx]
  fld st(1)
  fst dword ptr [bx]
  fstp qword ptr [bx]
  fstp tbyte ptr [bx]
  fstp st(2)
  fild word ptr [bx]
  fild dword ptr [bx]
  fild qword ptr [bx]
  fist word ptr [bx]
  fistp dword ptr [bx]
  fistp qword ptr [bx]
  fxch
  fxch st(2)
  ffree st(3)
  fadd dword ptr [bx]
  fsubr qword ptr [bx]
  fcom dword ptr [bx]
  fldcw word ptr [bx]
  fnstcw word ptr [bx]
  fstcw word ptr [bx]
  fnstsw ax
  fstsw ax
  fnstsw word ptr [bx]
  fstsw word ptr [bx]
  fldenv [bx]
  fnstenv [bx]
  fstenv [bx]
  frstor [bx]
  fnsave [bx]
  fsave [bx]
  fclex
  fnclex
  finit
  fninit
  fld1
  fldz
  fabs
  fchs
  fsqrt
  ftst
  fxam
  fnop
  fprem
  fyl2x
  fptan
  fpatan
  fxtract
  fscale
  fyl2xp1
  f2xm1
  frndint
  fincstp
  fdecstp
  fwait
"""
        r, out = asm_x86("x86_fpu287", ".intel_syntax noprefix\n.code16\n.text\n" + fpu_src,
                         "--cpu=286", "--fpu=287")
        check(r.returncode == 0, f"assemble x86 x87 source (stderr={r.stderr.strip()})")
        ref = gas_ref("x86_fpu287", ".text\n" + fpu_src, "i686")
        if r.returncode == 0 and ref is not None:
            got = open(out, "rb").read()
            check(got == ref, f"x86 x87 matches GNU as ({len(got)}B vs {len(ref)}B)")

        # fsetpm（287）は 8087 では拒否
        r, out = asm_x86("fset87", "fsetpm\n", "--cpu=186", "--fpu=8087")
        check(r.returncode == 1 and "fsetpm" in r.stderr, "fsetpm rejected with --fpu=8087")
        r, out = asm_x86("fset87_286", "fsetpm\n", "--cpu=286", "--fpu=8087")
        check(r.returncode == 1 and "fsetpm" in r.stderr, "fsetpm rejected with --cpu=286 --fpu=8087")
        r, out = asm_x86("fset287", "fsetpm\n", "--cpu=286", "--fpu=287")
        check(r.returncode == 0 and open(out, "rb").read() == b"\xdb\xe4",
              "fsetpm accepted with --fpu=287")

        # 5.4 CPU/FPU の制限
        r, out = asm_x86("shl3_86", "shl ax, 3\n", "--cpu=8086", "--fpu=none")
        check(r.returncode == 1 and "186" in r.stderr, "8086 rejects immediate shift count 3")
        r, out = asm_x86("shl3_186", "shl ax, 3\n", "--cpu=186", "--fpu=none")
        check(r.returncode == 0 and open(out, "rb").read() == b"\xc1\xe0\x03",
              "186 accepts immediate shift (C1 E0 03)")
        r, out = asm_x86("lgdt186", "lgdt [bx]\n", "--cpu=186", "--fpu=none")
        check(r.returncode == 1 and "286" in r.stderr, "186 rejects lgdt")
        r, out = asm_x86("lgdt286", "lgdt [bx]\n", "--cpu=286", "--fpu=none")
        check(r.returncode == 0 and open(out, "rb").read() == b"\x0f\x01\x17",
              "286 accepts lgdt [bx] (0F 01 17)")
        r, out = asm_x86("fadd_none", "fadd dword ptr [bx]\n", "--cpu=8086", "--fpu=none")
        check(r.returncode == 1 and "fpu" in r.stderr.lower(), "FPU none rejects fadd")
        r, out = asm_x86("fadd_87", "fadd dword ptr [bx]\n", "--cpu=186", "--fpu=8087")
        check(r.returncode == 0 and open(out, "rb").read() == b"\xd8\x07",
              "8087 accepts fadd dword ptr [bx] (D8 07)")
        r, out = asm_x86("fsin287", "fsin\n", "--cpu=286", "--fpu=287")
        check(r.returncode == 1 and "387" in r.stderr, "fsin (387+) rejected with --fpu=287")
        r, out = asm_x86("eax", "mov eax, 1\n", "--cpu=286", "--fpu=none")
        check(r.returncode == 1 and "32-bit register" in r.stderr, "32-bit register rejected")
        for opt, needle in (("--cpu=386", "unknown CPU"), ("--fpu=387", "unknown FPU")):
            src = write_file("badopt.s", "nop\n")
            r = subprocess.run([exe, "--target=x86", opt, src, "-o", os.path.join(td, "bad.bin")],
                               capture_output=True, text=True)
            check(r.returncode == 1 and needle in r.stderr, f"x86 rejects {opt}")

        # 5.5 出力の起点・.org・データ・ローカルラベル・ジャンプ自動拡張
        com_src = ".intel_syntax noprefix\n.code16\n mov dx, offset msg\n nop\nmsg: .asciz \"hi\"\n"
        src = write_file("com_origin.s", com_src)
        com_out = os.path.join(td, "com_origin.com")
        r = subprocess.run([exe, "--target=x86", src, "-o", com_out], capture_output=True, text=True)
        check(r.returncode == 0 and open(com_out, "rb").read() == bytes.fromhex("ba040190686900"),
              ".COM default origin 0x100")
        r, out = asm_x86("raw_origin", com_src)
        check(r.returncode == 0 and open(out, "rb").read() == bytes.fromhex("ba040090686900"),
              "--raw origin 0")
        r, out = asm_x86("org7c00", ".org 0x7c00\n mov ax, offset msg\nmsg: .ascii \"Z\"\n")
        check(r.returncode == 0 and open(out, "rb").read() == bytes.fromhex("b8037c5a"),
              ".org 0x7c00 sets label address without padding")

        relax_src = r"""
1:
  jz 2f
  nop
2:
  jnz 1b
  jmp 3f
  .space 200, 0x90
3:
  jz 1b
  jmp 2b
"""
        r, out = asm_x86("relax", ".text\n" + relax_src, "--cpu=286")
        check(r.returncode == 0, "assemble long-branch relaxation source")
        ref = gas_ref("relax", ".text\n" + relax_src, "i286")
        if r.returncode == 0 and ref is not None:
            check(open(out, "rb").read() == ref, "long conditional jump matches GNU as expansion")

        # エラー検査
        r, out = asm_x86("undef", "jmp no_such\n")
        check(r.returncode == 1 and "undefined symbol" in r.stderr, "x86 undefined symbol error")
        r, out = asm_x86("undef_local", "jmp 1f\n")
        check(r.returncode == 1 and "undefined local label" in r.stderr, "x86 undefined local label error")
        r, out = asm_x86("short_far", "jmp short far1\n.space 200, 0x90\nfar1: nop\n")
        check(r.returncode == 1 and "short branch target" in r.stderr, "x86 short branch out of range error")


        # ================= 6502 / 65C02 ターゲット =================
        def asm6502(name, text, *opts):
            src2 = write_file(name + ".s", text)
            out2 = os.path.join(td, name + (".bin" if "--raw" in opts else ".com"))
            r2 = subprocess.run([exe, "--target=6502", *opts, src2, "-o", out2],
                                capture_output=True, text=True)
            return r2, out2

        def gen6502_ops(ops):
            lines = []
            exp = bytearray()
            for i, (mn, mode, op) in enumerate(ops):
                m = mn.lower()
                if mode == "REL":
                    lines.append(f"L{i}: {m} L{i}")
                    exp += bytes([op, 0xFE])
                else:
                    operand = M6502_MODE_OPERAND[mode]
                    lines.append(f"{m} {operand}".rstrip())
                    if mode in ("IMP", "ACC"):
                        exp.append(op)
                    elif mode == "IMM":
                        exp += bytes([op, 0x12])
                    elif mode in ("ZP", "ZPX", "ZPY", "INDX", "INDY", "ZPIND"):
                        exp += bytes([op, 0x44])
                    else:
                        exp += bytes([op, 0x34, 0x12])
            return "\n".join(lines) + "\n", bytes(exp)

        check(len(M6502_NMOS) == 151, f"6502 official opcode count is 151 ({len(M6502_NMOS)})")
        check(len(M6502_CMOS) == 27, f"65C02 addition count is 27 ({len(M6502_CMOS)})")

        src_ops, exp_ops = gen6502_ops(M6502_NMOS)
        r, out = asm6502("ops6502", src_ops, "--cpu=6502", "--raw")
        check(r.returncode == 0, f"assemble all 6502 official instructions (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            got = open(out, "rb").read()
            check(got == exp_ops, f"6502 official opcode bytes match table ({len(got)}B vs {len(exp_ops)}B)")

        src_ops65, exp_ops65 = gen6502_ops(M6502_NMOS + M6502_CMOS)
        r, out = asm6502("ops65c02", src_ops65, "--cpu=65c02", "--raw")
        check(r.returncode == 0, f"assemble all 65C02 instructions (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            got = open(out, "rb").read()
            check(got == exp_ops65, f"65C02 opcode bytes match table ({len(got)}B vs {len(exp_ops65)}B)")

        # 65C02 追加命令は --cpu=6502 で拒否
        r, out = asm6502("stz6502", "stz $12\n", "--cpu=6502", "--raw")
        check(r.returncode == 1 and "65c02" in r.stderr, "6502 rejects STZ")
        r, out = asm6502("bra6502", "bra done\ndone: rts\n", "--cpu=6502", "--raw")
        check(r.returncode == 1 and "65c02" in r.stderr, "6502 rejects BRA")
        r, out = asm6502("zpi6502", "lda ($12)\n", "--cpu=6502", "--raw")
        check(r.returncode == 1 and "65c02" in r.stderr, "6502 rejects (zp) indirect LDA")
        r, out = asm6502("jmpix6502", "jmp ($1234,x)\n", "--cpu=6502", "--raw")
        check(r.returncode == 1 and "65c02" in r.stderr, "6502 rejects JMP (abs,X)")

        # ゼロページ選択・前方参照・*.zp/.bss・ラベル・データ・式
        zp_src = r"""
.zp z1, 1
    lda fz
    lda z1
    lda z1+1
    lda $44
    lda $0100
    lda target
    ldx z1,y
    stx z1,y
    lda (z1),y
    lda (z1,x)
    jsr sub
    bne target
    .byte "A\n", 0, 'Z', -1, 1+2*3
    .byte %10101010, 7 % 4, 1 << 4 | 3, <$1234, >$1234
    .word $1234, -1, z1
    .ascii "hi"
    .asciz "!"
    .fill 2, $55
    .align 8
    .byte 7
target:
    nop
sub:
    rts
.zp fz, 1
.bss bssv, 4
    .word bssv
"""
        r, out = asm6502("zpsel", zp_src, "--raw")
        check(r.returncode == 0, f"assemble .zp/.bss/data source (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            b = open(out, "rb").read()
            # 先頭: lda fz (fz は 2 番目の .zp なので 1), lda z1, lda z1+1,
            # lda $44, lda $0100。テキストラベル target は絶対 (ad lo hi)。
            check(b[:14] == bytes.fromhex("a501a500a501a544ad0001ad3900"),
                  "zero-page symbol, forward .zp, constant sizing and absolute label")
            # data の並び
            data_exp = bytes.fromhex("410a005aff07aa031334123412ffff0000686921005555")
            check(data_exp in b, "byte/word/ascii/asciz/fill data sequence")
            # .byte 7, nop, rts, .word bssv
            check(b[-5:-2] == bytes([0x07, 0xEA, 0x60]),
                  "aligned byte, target nop and subroutine rts at end")
            bss_expected = len(b)
            check(b[-2:] == bytes([bss_expected & 0xFF, bss_expected >> 8]),
                  f"raw .bss address equals text end ({bss_expected})")

        # 式・文字列・コメント・数値表記
        expr_src = r"""
.equ VAL, 5
FOO = VAL + 3
BAR=0x10
    .byte FOO, BAR, ';', 0b1010, 0o17, $ff ; comment
    .byte "a;b\n\t\x41\""
    .byte %0, 1 + 2 * 3 - 4 / 2 % 3, ~7
    .word *+2
"""
        r, out = asm6502("expr6502", expr_src, "--raw")
        check(r.returncode == 0, f"assemble expressions and strings (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            b = open(out, "rb").read()
            exp = bytes([8, 0x10, ord(';'), 0x0A, 0x0F, 0xFF,
                         ord('a'), ord(';'), ord('b'), 0x0A, 0x09, 0x41, ord('"'),
                         0, 1 + 2 * 3 - (4 // 2) % 3, 0xF8])
            check(b[:len(exp)] == exp, "constants, char/string escapes and operators")
            # .word *+2 はこの語の先頭 + 2
            word_off = len(exp)
            check(b[word_off:word_off+2] == bytes([(word_off+2) & 0xFF, (word_off+2) >> 8]),
                  "* current location in expression")

        # 分岐の自動拡張 (.expand) と BRA
        relax_src = r"""
    bne far
    .fill 200, $EA
far:
    nop
"""
        r, out = asm6502("relax6502", relax_src, "--raw")
        check(r.returncode == 0, f"assemble long branch relaxation (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            b = open(out, "rb").read()
            check(b[:5] == bytes([0xF0, 0x03, 0x4C, 205, 0]),
                  "long BNE becomes inverted branch + 3 + JMP target")
            check(len(b) == 206 and b[5:] == bytes([0xEA]) * 201,
                  "long branch target address and fill bytes")

        r, out = asm6502("expand0", ".expand 0\n bne target\n nop\ntarget: rts\n", "--raw")
        check(r.returncode == 0 and open(out, "rb").read() == bytes([0xD0, 0x01, 0xEA, 0x60]),
              ".expand 0 keeps short branch")
        r, out = asm6502("expand0far", ".expand 0\n bne far\n .fill 200, 0\nfar: nop\n", "--raw")
        check(r.returncode == 1 and "out of range" in r.stderr,
              ".expand 0 rejects out-of-range branch")

        bra_src = " bra target\n nop\ntarget: rts\n"
        r, out = asm6502("bra_short", bra_src, "--cpu=65c02", "--raw")
        check(r.returncode == 0 and open(out, "rb").read() == bytes([0x80, 0x01, 0xEA, 0x60]),
              "65C02 BRA short encoding")
        bra_far = " bra far\n .fill 200, $EA\nfar: nop\n"
        r, out = asm6502("bra_far", bra_far, "--cpu=65c02", "--raw")
        if r.returncode == 0:
            b = open(out, "rb").read()
            check(b[:3] == bytes([0x4C, 203, 0]) and len(b) == 204,
                  "far BRA relaxes to JMP abs (3 bytes)")
        else:
            check(False, f"far BRA assemble (stderr={r.stderr.strip()})")

        # .org / 起点
        r, out = asm6502("raworg", ".org $0200\nstart:\n .word start\n lda #<msg\n lda #>msg\nmsg: .byte \"Z\"\n",
                         "--raw")
        check(r.returncode == 0 and open(out, "rb").read() == bytes([0x00, 0x02, 0xA9, 0x06, 0xA9, 0x02, 0x5A]),
              "raw first .org sets origin without leading padding")
        r, out = asm6502("raworg2", "nop\n.org 4\nnop\n", "--raw")
        check(r.returncode == 0 and open(out, "rb").read() == bytes([0xEA, 0, 0, 0, 0xEA]),
              "raw later .org zero-pads")
        r, out = asm6502("cpmorg", ".org $0210\nnop\n")
        if r.returncode == 0:
            b = open(out, "rb").read()
            check(b[7:16] == bytes(9) and b[16] == 0xEA,
                  "CP/M-65 .org maps runtime address 0x0210 to offset 0x10")
        else:
            check(False, f"CP/M .org assemble (stderr={r.stderr.strip()})")

        # CP/M-65 再配置 .COM の実行（BDOS 2/9 で画面出力）
        cpm_src = r"""
.zp ch, 1
.zp ptr, 2
.bss bvar, 1
start:
    lda #'A'
    sta ch
    lda ch
    sta bvar
    lda bvar
    ldy #2
    ldx #0
    jsr __bdos
    lda #1
    cmp #0
    bne far
    .fill 200, $EA
far:
    ldy #9
    lda #<msg2
    ldx #>msg2
    jsr __bdos
    ldy #0
    ldx #0
    jsr __bdos
    rts
msg2:
    .asciiz "SM6502 OK$"
"""
        r, out = asm6502("cpmrun", cpm_src)
        check(r.returncode == 0, f"assemble CP/M-65 program (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            raw = open(out, "rb").read()
            check(len(raw) >= 8 and raw[0] == 3, "CP/M header ZP usage = 3")
            rel = struct.unpack_from("<H", raw, 2)[0]
            check(raw[4:7] == b"\x4c\x00\x00", "CP/M header bytes 4..6 are JMP 0000")
            need_end = max(len(raw), rel + 165 + 1)
            pages = (need_end + 255) // 256
            check(raw[1] == pages, f"CP/M TPA pages include pblock and BSS ({raw[1]} vs {pages})")

            def parse_stream(data, pos):
                sites = []
                off = 0
                while True:
                    if pos >= len(data):
                        return None, pos
                    byte = data[pos]
                    pos += 1
                    for nib in (byte >> 4, byte & 15):
                        if nib == 0x0F:
                            return sites, pos
                        off += nib
                        if nib != 0x0E:
                            sites.append(off)

            zp_sites, pos = parse_stream(raw, rel)
            mem_sites, pos2 = parse_stream(raw, pos)
            check(zp_sites is not None and mem_sites is not None and pos2 == len(raw),
                  "CP/M relocation streams terminate at EOF")
            if zp_sites is not None and mem_sites is not None:
                check(zp_sites == sorted(set(zp_sites)) and mem_sites == sorted(set(mem_sites)),
                      "relocation sites are sorted and unique")
                check(all(x < rel for x in zp_sites) and all(x < rel for x in mem_sites),
                      "relocation sites are inside loaded image")
                check(3 in mem_sites, "header relocation pointer high byte (3) is relocated")
                check(len(zp_sites) >= 2 and len(mem_sites) >= 4,
                      "ZP and text references produced relocation entries")

            # ホストの CP/M-65 ランナーで実行
            runner = os.path.join(td, "run_cpm65")
            r2 = subprocess.run([
                "gcc", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
                os.path.join(ROOT, "scripts", "host_cpu", "run_cpm65.c"),
                os.path.join(ROOT, "apps", "lib", "cpu", "cpu6502.c"),
                "-o", runner,
            ], capture_output=True, text=True)
            check(r2.returncode == 0, "build host CP/M-65 runner for 6502 assembler test")
            if r2.returncode == 0:
                for args in ([], ["--page=8", "--zp=64"]):
                    rr = subprocess.run([runner, *args, out], capture_output=True, text=True)
                    check(rr.returncode == 0 and rr.stdout == "ASM6502 OK",
                          f"assembled .COM runs with relocations args={args} (out={rr.stdout!r})")

        # BSS は pblock (165 B) の後ろに置き、TPA ページ数に含める
        bss_src = ".bss bvar, 4\n .word bvar\n"
        r, out = asm6502("bssalign", bss_src)
        if r.returncode == 0:
            b = open(out, "rb").read()
            rel = struct.unpack_from("<H", b, 2)[0]
            addr_before = b[7] | (b[8] << 8)
            check(rel == 9 and addr_before == rel + 165,
                  f"BSS starts after pblock (rel={rel}, bss={addr_before})")
        else:
            check(False, f"assemble BSS placement source (stderr={r.stderr.strip()})")
        r, out = asm6502("bsspages", ".fill 81, 0\n.bss b, 4\n")
        if r.returncode == 0:
            b = open(out, "rb").read()
            rel = struct.unpack_from("<H", b, 2)[0]
            need = max(len(b), rel + 165 + 4)
            check(rel == 88 and b[1] == (need + 255) // 256 == 2,
                  "TPA pages count pblock + BSS across a page boundary")
        else:
            check(False, f"assemble BSS page count source (stderr={r.stderr.strip()})")

        # エラー検査と CPU 指定
        cases6502 = [
            ("undef6502", "lda missing\n", "undefined symbol"),
            ("dup6502", ".zp x, 1\nx: nop\n", "already defined"),
            ("badbranch6502", ".zp x, 1\nbne x\n", "branch target"),
            ("badaddr6502", "sta #$12\n", "invalid addressing mode"),
            ("immaddr6502", "msg: nop\nlda #msg\n", "needs < or >"),
            ("shortfar6502", ".expand 0\nbne far\n.fill 200, 0\nfar: nop\n", "out of range"),
            ("zpover6502", ".zp a, 200\n.zp b, 100\n", "zero-page usage"),
            ("baddir6502", ".unknown 1\n", "unknown directive"),
            ("badstr6502", '.byte "abc\n', "unterminated"),
            ("badins6502", "foo bar\n", "unknown instruction"),
        ]
        for nm, txt, needle in cases6502:
            r, out = asm6502(nm, txt, "--raw")
            check(r.returncode == 1 and needle in r.stderr, f"6502 error: {needle}")
        r, out = asm6502("zpout65", "msg: nop\nlda (msg)\n", "--cpu=65c02", "--raw")
        check(r.returncode == 1 and "zero-page" in r.stderr,
              "65C02 (zp) rejects a text label as zero-page address")

        r, out = asm6502("cpu65816", "nop\n", "--cpu=65816")
        check(r.returncode == 1 and "65816" in r.stderr, "6502 rejects --cpu=65816")
        r, out = asm6502("cpubad", "nop\n", "--cpu=68000")
        check(r.returncode == 1 and "unknown CPU" in r.stderr, "6502 rejects unknown --cpu")
        r, out = asm6502("fpubad", "nop\n", "--fpu=8087")
        check(r.returncode == 1 and "--fpu" in r.stderr, "6502 rejects --fpu")


        # ================= Z80 ターゲット =================
        def asm_z80(name, text, *opts):
            src2 = write_file(name + ".s", text)
            out2 = os.path.join(td, name + (".bin" if "--raw" in opts else ".com"))
            r2 = subprocess.run([exe, "--target=z80", *opts, src2, "-o", out2],
                                capture_output=True, text=True)
            return r2, out2

        z80_cases = [
            ("ld a,12h","3E12"),("ld b,a","47"),("ld (hl),a","77"),("ld a,(hl)","7E"),("ld (hl),34h","3634"),
            ("ld a,(bc)","0A"),("ld a,(de)","1A"),("ld (bc),a","02"),("ld (de),a","12"),
            ("ld a,(1234h)","3A3412"),("ld (1234h),a","323412"),
            ("ld bc,1234h","013412"),("ld de,1234h","113412"),("ld hl,1234h","213412"),("ld sp,1234h","313412"),
            ("ld ix,1234h","DD213412"),("ld iy,1234h","FD213412"),
            ("ld (1234h),hl","223412"),("ld hl,(1234h)","2A3412"),("ld (1234h),ix","DD223412"),("ld iy,(1234h)","FD2A3412"),
            ("ld (1234h),bc","ED433412"),("ld de,(1234h)","ED5B3412"),("ld (1234h),sp","ED733412"),("ld sp,(1234h)","ED7B3412"),
            ("ld sp,hl","F9"),("ld sp,ix","DDF9"),("ld sp,iy","FDF9"),
            ("ld a,i","ED57"),("ld a,r","ED5F"),("ld i,a","ED47"),("ld r,a","ED4F"),
            ("ld a,(ix+5)","DD7E05"),("ld (ix-2),b","DD70FE"),("ld (iy+127),55h","FD367F55"),
            ("ld ixh,12h","DD2612"),("ld iyl,34h","FD2E34"),("ld a,(iy)","FD7E00"),
            ("inc (ix+1)","DD3401"),("dec (iy-1)","FD35FF"),("add a,(ix+2)","DD8602"),("sub (ix-1)","DD96FF"),
            ("push bc","C5"),("push de","D5"),("push hl","E5"),("push af","F5"),("push ix","DDE5"),("push iy","FDE5"),
            ("pop bc","C1"),("pop de","D1"),("pop hl","E1"),("pop af","F1"),("pop ix","DDE1"),("pop iy","FDE1"),
            ("ex af,af'","08"),("ex de,hl","EB"),("exx","D9"),("ex (sp),hl","E3"),("ex (sp),ix","DDE3"),("ex (sp),iy","FDE3"),
            ("inc a","3C"),("inc b","04"),("inc c","0C"),("inc d","14"),("inc e","1C"),("inc h","24"),("inc l","2C"),("inc (hl)","34"),
            ("inc bc","03"),("inc de","13"),("inc hl","23"),("inc sp","33"),("inc ix","DD23"),("inc iy","FD23"),
            ("dec a","3D"),("dec (hl)","35"),("dec de","1B"),("dec iy","FD2B"),
            ("add a,b","80"),("add a,c","81"),("add a,(hl)","86"),("add a,12h","C612"),("adc a,d","8A"),("sub a,e","93"),("sub 5h","D605"),
            ("sbc a,a","9F"),("and b","A0"),("xor c","A9"),("or d","B2"),("cp e","BB"),("cp 7","FE07"),
            ("add hl,bc","09"),("add hl,de","19"),("add hl,hl","29"),("add hl,sp","39"),
            ("adc hl,bc","ED4A"),("sbc hl,de","ED52"),("add ix,bc","DD09"),("add ix,sp","DD39"),("add iy,iy","FD29"),
            ("rlca","07"),("rrca","0F"),("rla","17"),("rra","1F"),
            ("rlc b","CB00"),("rrc c","CB09"),("rl d","CB12"),("rr e","CB1B"),("sla h","CB24"),("sra l","CB2D"),("sll (hl)","CB36"),("srl a","CB3F"),
            ("rlc (ix+1)","DDCB0106"),("bit 3,(hl)","CB5E"),("bit 7,a","CB7F"),("res 0,b","CB80"),("set 7,(iy+2)","FDCB02FE"),
            ("bit 4,(ix-1)","DDCBFF66"),("res 2,(hl)","CB96"),("set 5,a","CBEF"),
            ("rld","ED6F"),("rrd","ED67"),("neg","ED44"),("retn","ED45"),("reti","ED4D"),
            ("daa","27"),("cpl","2F"),("scf","37"),("ccf","3F"),("nop","00"),("halt","76"),("di","F3"),("ei","FB"),
            ("im 0","ED46"),("im 1","ED56"),("im 2","ED5E"),
            ("jp 1234h","C33412"),("jp nz,1234h","C23412"),("jp z,1234h","CA3412"),("jp nc,1234h","D23412"),
            ("jp c,1234h","DA3412"),("jp po,1234h","E23412"),("jp pe,1234h","EA3412"),("jp p,1234h","F23412"),("jp m,1234h","FA3412"),
            ("jp (hl)","E9"),("jp (ix)","DDE9"),("jp (iy)","FDE9"),
            ("call 1234h","CD3412"),("call nz,1234h","C43412"),("call z,1234h","CC3412"),("call nc,1234h","D43412"),
            ("call c,1234h","DC3412"),("call po,1234h","E43412"),("call pe,1234h","EC3412"),("call p,1234h","F43412"),("call m,1234h","FC3412"),
            ("ret nz","C0"),("ret z","C8"),("ret nc","D0"),("ret c","D8"),("ret po","E0"),("ret pe","E8"),("ret p","F0"),("ret m","F8"),
            ("rst 0","C7"),("rst 8","CF"),("rst 10h","D7"),("rst 18h","DF"),("rst 20h","E7"),("rst 28h","EF"),("rst 30h","F7"),("rst 38h","FF"),
            ("in a,(10h)","DB10"),("out (10h),a","D310"),
            ("in b,(c)","ED40"),("in c,(c)","ED48"),("in d,(c)","ED50"),("in e,(c)","ED58"),("in h,(c)","ED60"),("in l,(c)","ED68"),("in a,(c)","ED78"),
            ("in (c)","ED70"),("in f,(c)","ED70"),
            ("out (c),b","ED41"),("out (c),c","ED49"),("out (c),d","ED51"),("out (c),e","ED59"),("out (c),h","ED61"),("out (c),l","ED69"),("out (c),a","ED79"),("out (c),0","ED71"),
            ("ldi","EDA0"),("ldd","EDA8"),("ldir","EDB0"),("lddr","EDB8"),("cpi","EDA1"),("cpd","EDA9"),("cpir","EDB1"),("cpdr","EDB9"),
            ("ini","EDA2"),("ind","EDAA"),("inir","EDB2"),("indr","EDBA"),("outi","EDA3"),("outd","EDAB"),("otir","EDB3"),("otdr","EDBB"),
        ]
        src_z = "\n".join(x[0] for x in z80_cases) + "\n"
        exp_z = b"".join(bytes.fromhex(x[1]) for x in z80_cases)
        r, out = asm_z80("z80_ops", src_z, "--raw")
        check(r.returncode == 0, f"assemble Z80 instruction table (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            got = open(out, "rb").read()
            if got != exp_z:
                off = 0
                msg = ""
                for txt, hx in z80_cases:
                    n = len(hx) // 2
                    if got[off:off+n] != bytes.fromhex(hx):
                        msg = f"{txt}: got {got[off:off+n].hex()} want {hx}"
                        break
                    off += n
                check(False, "Z80 opcode bytes: " + msg)
            else:
                check(True, "Z80 opcode bytes match table")

        z80_prog = """
valor equ 3
        org 100h
start:  ld hl, msg
        ld de, 0200h
        ld bc, msgend-msg
        ldir
        jr done
msg:    db "Hi;!", 0
msgend:
done:   call sub
        jr $
val2 = valor*2+1
        db val2, (1<<3)|2, ~0 & 0ffh, 'A'
        dw start
        ascii "xy"
        asciz "z"
        align 4
pad:    db 0aah
sub:    ret
"""
        r, out = asm_z80("z80_prog", z80_prog)
        if r.returncode == 0:
            b = open(out, "rb").read()
            check(b[:3] == bytes.fromhex("210d01"), "Z80 program starts with LD HL,msg")
            check(b[3:13] == bytes.fromhex("110002010500edb01805"),
                  "Z80 LD/relative branch encoding")
            check(b[13:18] == b"Hi;!\x00", "Z80 db string preserves semicolon")
            check(b[18:23] == bytes.fromhex("cd250118fe"), "Z80 CALL/JR $")
            check(b[23:] == bytes.fromhex("07 0a ff 41 0001 7879 7a 00000000 aac9"),
                  "Z80 expressions/equ/ascii/asciz/align/dw")
        else:
            check(False, f"assemble Z80 program (stderr={r.stderr.strip()})")

        run_src = """
        org 100h
start:  ld a, 12h
        ld b, 3
loop:   add a, b
        dec b
        jr nz, loop
        ld c, a
        ld a, 'O'
        out (1), a
        ld a, c
        out (1), a
        ret
"""
        r, out = asm_z80("z80_run", run_src)
        if r.returncode == 0:
            runner_c = os.path.join(td, "run_z80.c")
            runner = os.path.join(td, "run_z80")
            open(runner_c, "w").write(r"""
#include "cpu_z80.h"
#include <stdio.h>
#include <stdint.h>
static unsigned char ram[65536];
static unsigned char rd(void *x, uint16_t a){(void)x;return ram[a];}
static void wr(void *x, uint16_t a, uint8_t v){(void)x;ram[a]=v;}
static void iow(void *x, uint16_t p, uint8_t v){(void)x;if((p&0xff)==1)fputc(v,stdout);}
int main(int argc,char**argv){
 if(argc<2)return 2;
 FILE*f=fopen(argv[1],"rb");
 if(!f)return 2;
 size_t n=fread(ram+0x100,1,sizeof(ram)-0x100,f);
 fclose(f); (void)n;
 cpu_z80_t c;
 cpu_z80_init(&c,rd,wr,0);
 cpu_z80_set_io(&c,0,iow);
 c.pc=0x100; c.sp=0xFFFE;
 ram[0xFFFE]=0; ram[0xFFFF]=0;
 for(long i=0;i<100000 && c.pc!=0;i++) cpu_z80_step(&c);
 return c.pc==0?0:1;
}
""")
            rr = subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror",
                                 "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
                                 os.path.join(ROOT, "apps", "lib", "cpu", "cpu_z80.c"),
                                 runner_c, "-o", runner], capture_output=True, text=True)
            check(rr.returncode == 0, "build host Z80 runner")
            if rr.returncode == 0:
                rr = subprocess.run([runner, out], capture_output=True)
                check(rr.returncode == 0 and rr.stdout == b"O\x18",
                      f"assembled Z80 program runs on cpu_z80 (out={rr.stdout!r})")
        else:
            check(False, f"assemble Z80 run source (stderr={r.stderr.strip()})")

        cases_z80 = [
            ("undefz80", "ld hl, missing\n", "undefined symbol"),
            ("badopz80", "ld a, (hl\n", "unbalanced"),
            ("badldz80", "ld (hl),(hl)\n", "bad operands for LD"),
            ("badbitz80", "bit 8, a\n", "bit number"),
            ("badimz80", "im 3\n", "IM mode"),
            ("badrstz80", "rst 7\n", "multiple of 8"),
            ("dupz80", "x: nop\nx: nop\n", "already defined"),
            ("baddirz80", ".unknown 1\n", "unknown directive"),
            ("badinsz80", "bogus a\n", "unknown instruction"),
            ("orglowz80", "org 80h\nnop\n", "CP/M-80"),
        ]
        for nm, txt, needle in cases_z80:
            r, out = asm_z80(nm, txt)
            check(r.returncode == 1 and needle in r.stderr, f"Z80 error: {needle}")
        r, out = asm_z80("farz80", "jr far\n.fill 200, 0\nfar: nop\n", "--raw")
        check(r.returncode == 1 and "relative jump target is out of range" in r.stderr,
              "Z80 relative branch out of range error")
        r, out = asm_z80("rawz80", ".org 4000h\nnop\n", "--raw")
        if r.returncode == 0:
            check(open(out, "rb").read() == b"\x00", "Z80 raw first .org sets origin without padding")
        else:
            check(False, f"assemble Z80 raw org (stderr={r.stderr.strip()})")
        r = subprocess.run([exe, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "z80" in r.stdout, "sgas lists Z80 target")

        # ================= 68000 ターゲット =================
        def asm_m68k(name, text, *opts):
            src = os.path.join(td, name + ".s")
            out = os.path.join(td, name + ".bin")
            with open(src, "w", encoding="utf-8") as f:
                f.write(text)
            r2 = subprocess.run([exe, "--target=68000", *opts, src, "-o", out],
                                capture_output=True, text=True)
            return r2, out

        # 公式 68000 命令のバイト列（GNU as -m68000 の出力を基準として独立に持つ）
        m68k_cases = [
            ('moveq #1,%d0', '7001'),
            ('moveq #-1,%d0', '70ff'),
            ('moveq #0x7f,%d7', '7e7f'),
            ('move.b #0x12,%d0', '103c0012'),
            ('move.b #-1,%d0', '103cffff'),
            ('move.w #0x1234,%d1', '323c1234'),
            ('move.l #0x12345678,%d2', '243c12345678'),
            ('move.b %d0,%d1', '1200'),
            ('move.w %a0,%d1', '3208'),
            ('move.l %a0,%a1', '2248'),
            ('move.w %d1,%d2', '3401'),
            ('move.l %d0,%a1', '2240'),
            ('move.b (%a0),%d0', '1010'),
            ('move.w (%a0)+,%d1', '3218'),
            ('move.l -(%a0),%d2', '2420'),
            ('move.w 4(%a0),%d0', '30280004'),
            ('move.l -4(%a0),%d0', '2028fffc'),
            ('move.w 0x1234(%a0),%d0', '30281234'),
            ('move.l 4(%a0,%d1.w),%d0', '20301004'),
            ('move.w 4(%a0,%a2.l),%d0', '3030a804'),
            ('move.w (%a0,%d1.w),%d0', '30301000'),
            ('move.l (0x1234).w,%d0', '20381234'),
            ('move.l (0x12345678).l,%d0', '203912345678'),
            ('move.l 0x1234.w,%d0', '20381234'),
            ('move.w %d0,(%a0)', '3080'),
            ('move.l %d1,(%a1)+', '22c1'),
            ('move.w %d0,-(%a2)', '3500'),
            ('move.b %d0,4(%a0)', '11400004'),
            ('move.w %d0,4(%a0,%d1.w)', '31801004'),
            ('move.l %d0,0x1234.w', '21c01234'),
            ('move.w %d0,0x12345678.l', '33c012345678'),
            ('movem.w %d0-%d3/%a0,-(%sp)', '48a7f080'),
            ('movem.l %d0-%d3/%a0,-(%sp)', '48e7f080'),
            ('movem.w (%sp)+,%d0-%d3/%a0', '4c9f010f'),
            ('movem.l (%sp)+,%d0-%d3/%a0', '4cdf010f'),
            ('movem.l %d0/%a1,4(%a0)', '48e802010004'),
            ('movem.l 4(%a0),%d0/%a1', '4ce802010004'),
            ('movem.l 4(%a0,%d1.w),%d0-%d2', '4cf000071004'),
            ('movep.w %d0,4(%a0)', '01880004'),
            ('movep.l %d0,4(%a0)', '01c80004'),
            ('movep.w 4(%a0),%d0', '01080004'),
            ('movep.l -2(%a2),%d3', '074afffe'),
            ('lea (%a0),%a1', '43d0'),
            ('lea 4(%a0),%a1', '43e80004'),
            ('lea 4(%a0,%d1.w),%a1', '43f01004'),
            ('lea (0x1234).w,%a0', '41f81234'),
            ('lea (0x12345678).l,%a0', '41f912345678'),
            ('pea (%a0)', '4850'),
            ('pea 4(%a0)', '48680004'),
            ('pea 4(%a0,%d1.w)', '48701004'),
            ('swap %d0', '4840'),
            ('ext.w %d1', '4881'),
            ('ext.l %d2', '48c2'),
            ('exg %d0,%d1', 'c141'),
            ('exg %a0,%a1', 'c149'),
            ('exg %d0,%a1', 'c189'),
            ('link %a6,#-4', '4e56fffc'),
            ('unlk %a6', '4e5e'),
            ('move.w %sr,%d0', '40c0'),
            ('move.w %sr,(%a0)', '40d0'),
            ('move.w %d0,%sr', '46c0'),
            ('move.w #0x2700,%sr', '46fc2700'),
            ('move.w %d0,%ccr', '44c0'),
            ('move.w #0x1f,%ccr', '44fc001f'),
            ('move %a0,%usp', '4e60'),
            ('move %usp,%a0', '4e68'),
            ('move.l %a1,%usp', '4e61'),
            ('move.l %usp,%a2', '4e6a'),
            ('add.b %d0,%d1', 'd200'),
            ('add.w %d0,%d1', 'd240'),
            ('add.l %d0,%d1', 'd280'),
            ('add.w %a0,%d1', 'd248'),
            ('add.l %a0,%d1', 'd288'),
            ('add.l (%a0),%d1', 'd290'),
            ('add.w #0x1234,%d0', '06401234'),
            ('add.l #0x12345678,%d1', '068112345678'),
            ('add.w %d0,(%a0)', 'd150'),
            ('add.l %d0,4(%a0)', 'd1a80004'),
            ('add.w %d0,%d1', 'd240'),
            ('adda.w %d0,%a1', 'd2c0'),
            ('adda.l %d0,%a1', 'd3c0'),
            ('adda.l %a0,%a1', 'd3c8'),
            ('adda.w #0x1234,%a1', 'd2fc1234'),
            ('addi.b #0x12,%d0', '06000012'),
            ('addi.w #0x1234,%d0', '06401234'),
            ('addi.l #0x12345678,%d0', '068012345678'),
            ('addi.b #1,(%a0)', '06100001'),
            ('addq.b #1,%d0', '5200'),
            ('addq.w #1,%d0', '5240'),
            ('addq.l #8,%d0', '5080'),
            ('addq.w #1,%a0', '5248'),
            ('addq.l #8,%a0', '5088'),
            ('addq.b #1,(%a0)', '5210'),
            ('sub.b %d0,%d1', '9200'),
            ('sub.w %d0,%d1', '9240'),
            ('sub.l %d0,%d1', '9280'),
            ('sub.w %a0,%d1', '9248'),
            ('sub.w %d0,%d1', '9240'),
            ('sub.w %d0,(%a0)', '9150'),
            ('sub.l %d0,4(%a0)', '91a80004'),
            ('suba.w %d0,%a1', '92c0'),
            ('suba.l %d0,%a1', '93c0'),
            ('subi.b #1,%d0', '04000001'),
            ('subi.w #0x1234,(%a0)', '04501234'),
            ('subi.l #0x12345678,%d0', '048012345678'),
            ('subq.b #1,%d0', '5300'),
            ('subq.w #8,%d0', '5140'),
            ('subq.l #1,%a0', '5388'),
            ('subq.w #1,(%a0)', '5350'),
            ('addx.b %d0,%d1', 'd300'),
            ('addx.w %d0,%d1', 'd340'),
            ('addx.l %d0,%d1', 'd380'),
            ('addx.b -(%a0),-(%a1)', 'd308'),
            ('addx.w -(%a0),-(%a1)', 'd348'),
            ('addx.l -(%a0),-(%a1)', 'd388'),
            ('subx.b %d0,%d1', '9300'),
            ('subx.w %d0,%d1', '9340'),
            ('subx.l %d0,%d1', '9380'),
            ('subx.w -(%a0),-(%a1)', '9348'),
            ('cmp.b %d0,%d1', 'b200'),
            ('cmp.w %d0,%d1', 'b240'),
            ('cmp.l %d0,%d1', 'b280'),
            ('cmp.w #0x1234,%d0', '0c401234'),
            ('cmp.l (%a0),%d1', 'b290'),
            ('cmpa.w %d0,%a1', 'b2c0'),
            ('cmpa.l %d0,%a1', 'b3c0'),
            ('cmpa.l %a0,%a1', 'b3c8'),
            ('cmpi.b #0x12,%d0', '0c000012'),
            ('cmpi.w #0x1234,(%a0)', '0c501234'),
            ('cmpi.l #0x12345678,%d1', '0c8112345678'),
            ('cmpm.b (%a0)+,(%a1)+', 'b308'),
            ('cmpm.w (%a0)+,(%a1)+', 'b348'),
            ('cmpm.l (%a0)+,(%a1)+', 'b388'),
            ('and.b %d0,%d1', 'c200'),
            ('and.l (%a0),%d1', 'c290'),
            ('and.w %d0,(%a0)', 'c150'),
            ('andi.b #0x12,%d0', '02000012'),
            ('andi.w #0x1234,%d0', '02401234'),
            ('andi.l #0x12345678,(%a0)', '029012345678'),
            ('andi.b #0x1f,%ccr', '023c001f'),
            ('andi.w #0x2700,%sr', '027c2700'),
            ('or.b %d0,%d1', '8200'),
            ('or.l (%a0),%d1', '8290'),
            ('or.w %d0,(%a0)', '8150'),
            ('ori.b #0x12,%d0', '00000012'),
            ('ori.w #0x1234,%d0', '00401234'),
            ('ori.l #0x12345678,%d0', '008012345678'),
            ('ori.b #0x1f,%ccr', '003c001f'),
            ('ori.w #0x2700,%sr', '007c2700'),
            ('eor.b %d0,%d1', 'b101'),
            ('eor.w %d0,(%a0)', 'b150'),
            ('eor.l %d1,4(%a0)', 'b3a80004'),
            ('eori.b #0x12,%d0', '0a000012'),
            ('eori.w #0x1234,(%a0)', '0a501234'),
            ('eori.b #0x1f,%ccr', '0a3c001f'),
            ('neg.b %d0', '4400'),
            ('neg.w (%a0)', '4450'),
            ('neg.l 4(%a0)', '44a80004'),
            ('negx.b %d0', '4000'),
            ('negx.w (%a0)', '4050'),
            ('clr.b %d0', '4200'),
            ('clr.w (%a0)', '4250'),
            ('clr.l 4(%a0)', '42a80004'),
            ('not.b %d0', '4600'),
            ('not.w (%a0)', '4650'),
            ('not.l 4(%a0)', '46a80004'),
            ('tst.b %d0', '4a00'),
            ('tst.w (%a0)', '4a50'),
            ('tst.l 4(%a0)', '4aa80004'),
            ('tas (%a0)', '4ad0'),
            ('tas %d0', '4ac0'),
            ('nbcd %d0', '4800'),
            ('nbcd (%a0)', '4810'),
            ('abcd %d0,%d1', 'c300'),
            ('abcd -(%a0),-(%a1)', 'c308'),
            ('sbcd %d0,%d1', '8300'),
            ('sbcd -(%a0),-(%a1)', '8308'),
            ('mulu.w %d0,%d1', 'c2c0'),
            ('mulu.w (%a0),%d1', 'c2d0'),
            ('muls.w #0x1234,%d2', 'c5fc1234'),
            ('divu.w %d0,%d1', '82c0'),
            ('divs.w (%a0),%d1', '83d0'),
            ('chk.w %d0,%d1', '4380'),
            ('chk.w (%a0),%d2', '4590'),
            ('asl.b #1,%d0', 'e300'),
            ('asl.w #8,%d1', 'e141'),
            ('asl.l #3,%d2', 'e782'),
            ('asr.b #1,%d0', 'e200'),
            ('asr.w #8,%d1', 'e041'),
            ('asr.l #3,%d2', 'e682'),
            ('lsl.b #1,%d0', 'e308'),
            ('lsl.w #8,%d1', 'e149'),
            ('lsl.l #3,%d2', 'e78a'),
            ('lsr.b #1,%d0', 'e208'),
            ('lsr.w #8,%d1', 'e049'),
            ('lsr.l #3,%d2', 'e68a'),
            ('rol.b #1,%d0', 'e318'),
            ('rol.w #8,%d1', 'e159'),
            ('rol.l #3,%d2', 'e79a'),
            ('ror.b #1,%d0', 'e218'),
            ('ror.w #8,%d1', 'e059'),
            ('ror.l #3,%d2', 'e69a'),
            ('roxl.b #1,%d0', 'e310'),
            ('roxl.w #8,%d1', 'e151'),
            ('roxl.l #3,%d2', 'e792'),
            ('roxr.b #1,%d0', 'e210'),
            ('roxr.w #8,%d1', 'e051'),
            ('roxr.l #3,%d2', 'e692'),
            ('asl.b %d3,%d0', 'e720'),
            ('asl.w %d3,%d1', 'e761'),
            ('asl.l %d3,%d2', 'e7a2'),
            ('asr.w %d3,%d1', 'e661'),
            ('lsl.l %d3,%d2', 'e7aa'),
            ('lsr.w %d3,%d1', 'e669'),
            ('rol.l %d3,%d2', 'e7ba'),
            ('ror.w %d3,%d1', 'e679'),
            ('roxl.l %d3,%d2', 'e7b2'),
            ('roxr.w %d3,%d1', 'e671'),
            ('asl.w (%a0)', 'e1d0'),
            ('asr.w (%a0)', 'e0d0'),
            ('lsl.w (%a0)', 'e3d0'),
            ('lsr.w (%a0)', 'e2d0'),
            ('rol.w (%a0)', 'e7d0'),
            ('ror.w (%a0)', 'e6d0'),
            ('roxl.w (%a0)', 'e5d0'),
            ('roxr.w (%a0)', 'e4d0'),
            ('asl.w 4(%a0)', 'e1e80004'),
            ('rol.w 4(%a0,%d1.w)', 'e7f01004'),
            ('btst #0,%d0', '08000000'),
            ('btst #31,%d7', '0807001f'),
            ('btst #7,(%a0)', '08100007'),
            ('bchg #3,%d0', '08400003'),
            ('bchg #3,(%a0)', '08500003'),
            ('bclr #31,%d0', '0880001f'),
            ('bclr #7,(%a0)', '08900007'),
            ('bset #3,%d0', '08c00003'),
            ('bset #7,(%a0)', '08d00007'),
            ('btst %d0,%d1', '0101'),
            ('btst %d0,(%a0)', '0110'),
            ('bchg %d0,%d1', '0141'),
            ('bchg %d0,(%a0)', '0150'),
            ('bclr %d0,%d1', '0181'),
            ('bclr %d0,(%a0)', '0190'),
            ('bset %d0,%d1', '01c1'),
            ('bset %d0,(%a0)', '01d0'),
            ('st %d0', '50c0'),
            ('sf (%a0)', '51d0'),
            ('shi %d0', '52c0'),
            ('sls (%a0)', '53d0'),
            ('scc %d0', '54c0'),
            ('scs %d0', '55c0'),
            ('sne %d0', '56c0'),
            ('seq (%a0)', '57d0'),
            ('svc %d0', '58c0'),
            ('svs %d0', '59c0'),
            ('spl %d0', '5ac0'),
            ('smi %d0', '5bc0'),
            ('sge %d0', '5cc0'),
            ('slt %d0', '5dc0'),
            ('sgt %d0', '5ec0'),
            ('sle %d0', '5fc0'),
            ('jmp (%a0)', '4ed0'),
            ('jmp 4(%a0)', '4ee80004'),
            ('jmp 4(%a0,%d1.w)', '4ef01004'),
            ('jmp (0x1234).w', '4ef81234'),
            ('jmp (0x12345678).l', '4ef912345678'),
            ('jsr (%a0)', '4e90'),
            ('jsr 4(%a0)', '4ea80004'),
            ('jsr (0x1234).w', '4eb81234'),
            ('rts', '4e75'),
            ('rtr', '4e77'),
            ('rte', '4e73'),
            ('trapv', '4e76'),
            ('reset', '4e70'),
            ('nop', '4e71'),
            ('illegal', '4afc'),
            ('trap #0', '4e40'),
            ('trap #5', '4e45'),
            ('trap #15', '4e4f'),
            ('stop #0x2700', '4e722700'),
            ('stop #0x2000', '4e722000'),
        ]
        src68 = ".text\n" + "\n".join(x[0] for x in m68k_cases) + "\n"
        exp68 = b"".join(bytes.fromhex(x[1]) for x in m68k_cases)
        r, out = asm_m68k("m68k_ops", src68)
        check(r.returncode == 0, f"assemble 68000 instruction table (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            got = open(out, "rb").read()
            if got != exp68:
                off = 0
                msg = ""
                for txt, hx in m68k_cases:
                    nb = len(hx) // 2
                    if got[off:off+nb] != bytes.fromhex(hx):
                        msg = f"{txt}: got {got[off:off+nb].hex()} want {hx}"
                        break
                    off += nb
                check(False, "68000 opcode bytes: " + msg)
            else:
                check(True, "68000 opcode bytes match GNU as table")

        m68k_prog = r"""
        .org 0x1000
VAL = 5
OTHER equ 3
* Motorola style full-line comment
start:  moveq #VAL,d1
        moveq #7,d0
        moveq #OTHER,d2
loop:   add.l d1,d0
        subq.l #1,d1
        bne.s loop
        bsr.w addthree
        move.w #0x1234,d3
        lea table(pc),a0
        move.l (a0)+,d4
        move.l (a0),d5
        stop #0x2700
addthree:
        addq.l #3,d0
        rts
table:  .long 0x11223344
        .long target
target: .byte 1,2,'A',"xy",0
        .word 0x1234,-1,start,target
        .long 0x12345678,-2,start,target
        .ascii "Hi;!"
        .asciz "Z"
        .byte 0x99
        .align 8
        .fill 2,0xaa
"""
        r, out = asm_m68k("m68k_prog", m68k_prog)
        check(r.returncode == 0, f"assemble 68000 program (stderr={r.stderr.strip()})")
        if r.returncode == 0:
            b = open(out, "rb").read()
            tail = bytes.fromhex(
                "010241787900"
                "1234ffff1000102c"
                "12345678fffffffe000010000000102c"
                "48693b21" "5a00" "99" + "00" * 7 + "aaaa")
            check(len(b) == 0x5a, f"68000 program size 0x5a (got 0x{len(b):x})")
            check(b[0x2c:] == tail,
                  "68000 data directives/expressions/align/fill bytes")
            runner_c = os.path.join(td, "run_68000.c")
            runner = os.path.join(td, "run_68000")
            open(runner_c, "w", encoding="utf-8").write(r"""
#include "cpu68000.h"
#include <stdio.h>
#include <stdint.h>
static unsigned char mem[65536];
static uint8_t rd(void *x, uint32_t a){(void)x;return mem[a & 0xffffu];}
static void wr(void *x, uint32_t a, uint8_t v){(void)x;mem[a & 0xffffu]=v;}
int main(int argc, char **argv) {
    (void)argc;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    size_t n = fread(mem + 0x1000, 1, sizeof(mem) - 0x1000, f);
    fclose(f); (void)n;
    mem[0]=0; mem[1]=0; mem[2]=0x20; mem[3]=0;
    mem[4]=0; mem[5]=0; mem[6]=0x10; mem[7]=0;
    cpu68000_t c;
    cpu68000_init(&c, rd, wr, NULL);
    cpu68000_reset(&c);
    for (int i = 0; i < 1000 && !c.stopped && !c.halted; i++)
        cpu68000_step(&c);
    printf("d0=%u d2=%u d4=%08x d5=%x stopped=%d\n",
           c.d[0], c.d[2], c.d[4], c.d[5], c.stopped);
    return (c.stopped && c.d[0] == 25 && c.d[2] == 3 &&
            c.d[4] == 0x11223344u && c.d[5] == 0x102cu) ? 0 : 1;
}
""")
            rr = subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror",
                                 "-I", os.path.join(ROOT, "apps", "lib", "cpu"),
                                 os.path.join(ROOT, "apps", "lib", "cpu", "cpu68000.c"),
                                 runner_c, "-o", runner], capture_output=True, text=True)
            check(rr.returncode == 0, "build host 68000 runner")
            if rr.returncode == 0:
                rr = subprocess.run([runner, out], capture_output=True, text=True)
                check(rr.returncode == 0,
                      f"assembled 68000 program runs on cpu68000 ({rr.stdout.strip()})")

        cases_m68k = [
            ("undef68", "move.l missing,d0\n", "undefined symbol"),
            ("dup68", "L: nop\nL: nop\n", "already defined"),
            ("badins68", "bogus d0\n", "unknown instruction"),
            ("baddir68", ".bogus 1\n", "unknown directive"),
            ("badop68", "add.w #1,d0,d1\n", "too many operands"),
            ("badmove68", "move.b d0,a0\n", "byte"),
            ("badimm68", "moveq #200,d0\n", "out of range"),
            ("badtrap68", "trap #16\n", "out of range"),
            ("badbit68", "btst #32,d0\n", "bit number"),
            ("badshort0", "bra.s next\nnext: nop\n", "displacement 0"),
            ("badshortunbalanced", "move.w (a0,d1\n", "unbalanced"),
        ]
        for nm, txt, needle in cases_m68k:
            r, out = asm_m68k(nm, txt)
            check(r.returncode == 1 and needle in r.stderr,
                  f"68000 error: {needle} ({r.stderr.strip()})")
        r, out = asm_m68k("far68", "bra.s far\n.fill 200,0\nfar: nop\n")
        check(r.returncode == 1 and "out of range" in r.stderr,
              "68000 short branch out of range error")
        r, out = asm_m68k("raw68", ".org 0x4000\nnop\n")
        if r.returncode == 0:
            check(open(out, "rb").read() == b"\x4e\x71",
                  "68000 first .org sets origin without padding")
        else:
            check(False, f"assemble 68000 org (stderr={r.stderr.strip()})")
        r, out = asm_m68k("cpu68", "moveq #1,d0\n", "--cpu=68000")
        check(r.returncode == 0, "68000 accepts --cpu=68000")
        r, out = asm_m68k("badcpu68", "moveq #1,d0\n", "--cpu=68020")
        check(r.returncode == 1 and "unknown CPU" in r.stderr,
              "68000 rejects --cpu=68020")
        r = subprocess.run([exe, "--list-targets"], capture_output=True, text=True)
        check(r.returncode == 0 and "68000" in r.stdout, "sgas lists 68000 target")

        # 共通の前処理（2026-12-18、E-2）: .include と .macro。マクロを使った版と手で展開した版が
        # 同じバイト列になること（4 CPU）、M33 は .include だけ（.macro は前から sgas.c が扱う）
        pp_dir = os.path.join(td, "pp")
        os.makedirs(os.path.join(pp_dir, "inc"), exist_ok=True)

        def pp_asm(name, text, target, ext):
            src = os.path.join(pp_dir, name + ".s")
            with open(src, "w", encoding="utf-8") as f:
                f.write(text)
            out = os.path.join(pp_dir, name + ext)
            args = [exe, src, "-o", out]
            if target:
                args.insert(1, f"--target={target}")
            r = subprocess.run(args, capture_output=True, text=True)
            data = open(out, "rb").read() if r.returncode == 0 and os.path.exists(out) else None
            return r, data

        with open(os.path.join(pp_dir, "inc", "z80.inc"), "w", encoding="utf-8") as f:
            f.write("; BDOS\n.macro bdos fn, arg=0\n    ld c,\\fn\n    ld de,\\arg\n"
                    "    call 5\n.endm\n")
        pp_cases = [
            ("z80", ".com",
             '.include "inc/z80.inc"\n.macro twice ch\n    ld e,\\ch\n    ld e,\\ch\n.endm\n'
             ".macro lp n\n    ld b,\\n\nl\\@: djnz l\\@\n.endm\n"
             ".macro early\n    nop\n    .exitm\n    halt\n.endm\n"
             "start: twice 'A'\nhere: lp 3\n    lp 2\n    early\n    bdos 9, msg\n    bdos 0\n"
             "msg: db 'OK$'\n",
             "start:\n    ld e,'A'\n    ld e,'A'\nhere:\n    ld b,3\nl0: djnz l0\n    ld b,2\n"
             "l1: djnz l1\n    nop\n    ld c,9\n    ld de,msg\n    call 5\n    ld c,0\n"
             "    ld de,0\n    call 5\nmsg: db 'OK$'\n"),
            ("x86", ".com",
             ".intel_syntax noprefix\n.code16\n.macro putc ch\n    mov dl, \\ch\n    mov ah, 2\n"
             "    int 0x21\n.endm\n    putc 'A'\n    putc 'B'\n    ret\n",
             ".intel_syntax noprefix\n.code16\n    mov dl, 'A'\n    mov ah, 2\n    int 0x21\n"
             "    mov dl, 'B'\n    mov ah, 2\n    int 0x21\n    ret\n"),
            ("6502", ".com",
             ".macro putc ch\n    lda #\\ch\n    ldy #2\n    jsr __bdos\n.endm\n"
             "    putc 'A'\n    putc 'B'\n    rts\n",
             "    lda #'A'\n    ldy #2\n    jsr __bdos\n    lda #'B'\n    ldy #2\n"
             "    jsr __bdos\n    rts\n"),
            ("68000", ".bin",
             ".macro putc ch\n    moveq #1,%d0\n    move.l #\\ch,%d1\n    trap #15\n.endm\n"
             "    putc 65\n    putc 66\n    rts\n",
             "    moveq #1,%d0\n    move.l #65,%d1\n    trap #15\n    moveq #1,%d0\n"
             "    move.l #66,%d1\n    trap #15\n    rts\n"),
        ]
        for tgt, ext, with_mac, expanded in pp_cases:
            r1, d1 = pp_asm("pp_" + tgt + "_m", with_mac, tgt, ext)
            r2, d2 = pp_asm("pp_" + tgt + "_e", expanded, tgt, ext)
            check(d1 is not None and d1 == d2,
                  f"{tgt}: .macro/.include expand to the same bytes ({r1.stderr.strip()} {r2.stderr.strip()})")
        with open(os.path.join(pp_dir, "inc", "m33.inc"), "w", encoding="utf-8") as f:
            f.write('.macro hello\n    ldr r0, =msg\n    bl puts\n.endm\n.data\nmsg: .asciz "HI33"\n.text\n')
        r1, d1 = pp_asm("pp_m33_i", '.global main\n.include "inc/m33.inc"\nmain:\n    hello\n'
                        "    movs r0, #0\n    bx lr\n", None, ".sgx")
        r2, d2 = pp_asm("pp_m33_e", ".global main\n.macro hello\n    ldr r0, =msg\n    bl puts\n"
                        '.endm\n.data\nmsg: .asciz "HI33"\n.text\nmain:\n    hello\n'
                        "    movs r0, #0\n    bx lr\n", None, ".sgx")
        check(d1 is not None and d1 == d2, f"m33: .include matches inline ({r1.stderr.strip()})")
        pp_errs = [
            ("z80", ".macro a x\n nop\n.endm\n a 1,2\n", "takes 1 argument"),
            ("z80", ".macro a x\n nop\n", ".macro without .endm"),
            ("6502", '.include "nope.inc"\n', "cannot open include file"),
            ("x86", ".macro r\n r\n.endm\n r\n", "nested too deeply"),
            ("z80", ".endm\n", ".endm without .macro"),
            ("68000", ".macro a\n.macro b\n.endm\n", "inside .macro"),
        ]
        for i, (tgt, text, want) in enumerate(pp_errs):
            r, _ = pp_asm(f"pp_err{i}", text, tgt, ".bin")
            check(r.returncode != 0 and want in r.stderr, f"{tgt}: pp error '{want}' ({r.stderr.strip()})")
        with open(os.path.join(pp_dir, "self.s"), "w", encoding="utf-8") as f:
            f.write('.include "self.s"\n')
        r = subprocess.run([exe, "--target=z80", os.path.join(pp_dir, "self.s"), "-o",
                            os.path.join(pp_dir, "self.com")], capture_output=True, text=True)
        check(r.returncode != 0 and "nested too deeply" in r.stderr, "recursive .include is refused")

    print(f"test_sgas: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
