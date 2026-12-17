#!/usr/bin/env python3
"""fdisasm（M33 Thumb-2 / x86 16-bit / 6502・65C02 / Z80 / 68000 逆アセンブラ）のホスト試験。

    python3 scripts/test_disasm.py

バイト列をデコードして、長さ・ニーモニック・オペランド・逆方向の命令境界・
CPU の自動判別を確かめる（ASan + UBSan + -Wall -Wextra -Werror）。
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src", "filer", "fdisasm.c")

HARNESS = r'''
#include "filer/fdisasm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse_hex(const char *s, uint8_t *out) {
    if (strcmp(s, "-") == 0) return 0;
    int n = (int)(strlen(s) / 2);
    for (int i = 0; i < n; i++) {
        char b[3] = { s[i * 2], s[i * 2 + 1], 0 };
        out[i] = (uint8_t)strtoul(b, NULL, 16);
    }
    return n;
}
static int cpu_of(const char *s) {
    if (strcmp(s, "m33") == 0) return FDIS_M33;
    if (strcmp(s, "x86") == 0) return FDIS_X86;
    if (strcmp(s, "z80") == 0) return FDIS_Z80;
    if (strcmp(s, "68000") == 0) return FDIS_68000;
    return FDIS_6502;
}
int main(void) {
    static uint8_t b[65536];
    char cmd[32];
    while (scanf("%31s", cmd) == 1) {
        if (strcmp(cmd, "decode") == 0) {
            char cpu[16], hex[4096];
            unsigned long addr;
            if (scanf("%15s %4095s %lu", cpu, hex, &addr) != 3) return 2;
            int n = parse_hex(hex, b);
            fdis_insn_t in;
            fdis_decode((fdis_cpu_t)cpu_of(cpu), b, (uint32_t)n,
                        (uint32_t)addr, &in);
            printf("%u\t%s\n", (unsigned)in.len, in.text);
        } else if (strcmp(cmd, "prev") == 0) {
            char cpu[16], hex[4096];
            unsigned loaded, start, off;
            if (scanf("%15s %4095s %u %u %u", cpu, hex, &loaded, &start,
                      &off) != 5)
                return 2;
            parse_hex(hex, b);
            uint32_t p = 0;
            bool ok = fdis_prev((fdis_cpu_t)cpu_of(cpu), b, loaded, start, off,
                                &p);
            if (ok) printf("%u\n", (unsigned)p);
            else printf("-\n");
        } else if (strcmp(cmd, "prevlist") == 0) {
            char cpu[16], hex[4096];
            unsigned loaded, start, off, max;
            if (scanf("%15s %4095s %u %u %u %u", cpu, hex, &loaded, &start,
                      &off, &max) != 6)
                return 2;
            parse_hex(hex, b);
            uint32_t arr[64];
            uint32_t n = fdis_prev_list((fdis_cpu_t)cpu_of(cpu), b, loaded,
                                        start, off, arr, max);
            printf("%u", (unsigned)n);
            for (uint32_t i = 0; i < n; i++) printf(" %u", (unsigned)arr[i]);
            printf("\n");
        } else if (strcmp(cmd, "detect") == 0) {
            char name[256], hex[4096];
            if (scanf("%255s %4095s", name, hex) != 2) return 2;
            int n = parse_hex(hex, b);
            printf("%s\n", fdis_cpu_label(fdis_cpu_detect(name, b, (uint32_t)n)));
        } else if (strcmp(cmd, "entry") == 0) {
            char cpu[16], hex[4096];
            if (scanf("%15s %4095s", cpu, hex) != 2) return 2;
            int n = parse_hex(hex, b);
            printf("%u\n", (unsigned)fdis_entry_off((fdis_cpu_t)cpu_of(cpu), b,
                                                    (uint32_t)n));
        } else if (strcmp(cmd, "base") == 0) {
            char cpu[16], name[256];
            if (scanf("%15s %255s", cpu, name) != 2) return 2;
            printf("%u\n", (unsigned)fdis_addr_base((fdis_cpu_t)cpu_of(cpu), name));
        } else if (strcmp(cmd, "next") == 0) {
            char cpu[16];
            if (scanf("%15s", cpu) != 1) return 2;
            fdis_cpu_t a = (fdis_cpu_t)cpu_of(cpu);
            fdis_cpu_t b2 = fdis_cpu_next(a);
            printf("%s %s\n", fdis_cpu_label(a), fdis_cpu_label(b2));
        } else {
            return 2;
        }
    }
    return 0;
}
'''

# 6502 の公式 151 命令 + 65C02 27 命令（Opcode, ニーモニック, モード）
M6502 = [
 ("ADC", [("imm",0x69),("zp",0x65),("zpx",0x75),("abs",0x6D),("absx",0x7D),("absy",0x79),("indx",0x61),("indy",0x71),("zpind",0x72,1)]),
 ("AND", [("imm",0x29),("zp",0x25),("zpx",0x35),("abs",0x2D),("absx",0x3D),("absy",0x39),("indx",0x21),("indy",0x31),("zpind",0x32,1)]),
 ("ASL", [("acc",0x0A),("zp",0x06),("zpx",0x16),("abs",0x0E),("absx",0x1E)]),
 ("BCC", [("rel",0x90)]), ("BCS", [("rel",0xB0)]), ("BEQ", [("rel",0xF0)]),
 ("BMI", [("rel",0x30)]), ("BNE", [("rel",0xD0)]), ("BPL", [("rel",0x10)]),
 ("BVC", [("rel",0x50)]), ("BVS", [("rel",0x70)]),
 ("BIT", [("zp",0x24),("abs",0x2C),("imm",0x89,1),("zpx",0x34,1),("absx",0x3C,1)]),
 ("BRK", [("imp",0x00)]),
 ("CLC", [("imp",0x18)]), ("CLD", [("imp",0xD8)]), ("CLI", [("imp",0x58)]),
 ("CLV", [("imp",0xB8)]),
 ("CMP", [("imm",0xC9),("zp",0xC5),("zpx",0xD5),("abs",0xCD),("absx",0xDD),("absy",0xD9),("indx",0xC1),("indy",0xD1),("zpind",0xD2,1)]),
 ("CPX", [("imm",0xE0),("zp",0xE4),("abs",0xEC)]),
 ("CPY", [("imm",0xC0),("zp",0xC4),("abs",0xCC)]),
 ("DEC", [("zp",0xC6),("zpx",0xD6),("abs",0xCE),("absx",0xDE),("acc",0x3A,1)]),
 ("DEX", [("imp",0xCA)]), ("DEY", [("imp",0x88)]),
 ("EOR", [("imm",0x49),("zp",0x45),("zpx",0x55),("abs",0x4D),("absx",0x5D),("absy",0x59),("indx",0x41),("indy",0x51),("zpind",0x52,1)]),
 ("INC", [("zp",0xE6),("zpx",0xF6),("abs",0xEE),("absx",0xFE),("acc",0x1A,1)]),
 ("INX", [("imp",0xE8)]), ("INY", [("imp",0xC8)]),
 ("JMP", [("abs",0x4C),("ind",0x6C),("absindx",0x7C,1)]),
 ("JSR", [("abs",0x20)]),
 ("LDA", [("imm",0xA9),("zp",0xA5),("zpx",0xB5),("abs",0xAD),("absx",0xBD),("absy",0xB9),("indx",0xA1),("indy",0xB1),("zpind",0xB2,1)]),
 ("LDX", [("imm",0xA2),("zp",0xA6),("zpy",0xB6),("abs",0xAE),("absy",0xBE)]),
 ("LDY", [("imm",0xA0),("zp",0xA4),("zpx",0xB4),("abs",0xAC),("absx",0xBC)]),
 ("LSR", [("acc",0x4A),("zp",0x46),("zpx",0x56),("abs",0x4E),("absx",0x5E)]),
 ("NOP", [("imp",0xEA)]),
 ("ORA", [("imm",0x09),("zp",0x05),("zpx",0x15),("abs",0x0D),("absx",0x1D),("absy",0x19),("indx",0x01),("indy",0x11),("zpind",0x12,1)]),
 ("PHA", [("imp",0x48)]), ("PHP", [("imp",0x08)]), ("PLA", [("imp",0x68)]), ("PLP", [("imp",0x28)]),
 ("ROL", [("acc",0x2A),("zp",0x26),("zpx",0x36),("abs",0x2E),("absx",0x3E)]),
 ("ROR", [("acc",0x6A),("zp",0x66),("zpx",0x76),("abs",0x6E),("absx",0x7E)]),
 ("RTI", [("imp",0x40)]), ("RTS", [("imp",0x60)]),
 ("SBC", [("imm",0xE9),("zp",0xE5),("zpx",0xF5),("abs",0xED),("absx",0xFD),("absy",0xF9),("indx",0xE1),("indy",0xF1),("zpind",0xF2,1)]),
 ("SEC", [("imp",0x38)]), ("SED", [("imp",0xF8)]), ("SEI", [("imp",0x78)]),
 ("STA", [("zp",0x85),("zpx",0x95),("abs",0x8D),("absx",0x9D),("absy",0x99),("indx",0x81),("indy",0x91),("zpind",0x92,1)]),
 ("STX", [("zp",0x86),("zpy",0x96),("abs",0x8E)]),
 ("STY", [("zp",0x84),("zpx",0x94),("abs",0x8C)]),
 ("TAX", [("imp",0xAA)]), ("TAY", [("imp",0xA8)]), ("TSX", [("imp",0xBA)]),
 ("TXA", [("imp",0x8A)]), ("TXS", [("imp",0x9A)]), ("TYA", [("imp",0x98)]),
 ("TSB", [("zp",0x04,1),("abs",0x0C,1)]),
 ("TRB", [("zp",0x14,1),("abs",0x1C,1)]),
 ("PHX", [("imp",0xDA,1)]), ("PLX", [("imp",0xFA,1)]),
 ("PHY", [("imp",0x5A,1)]), ("PLY", [("imp",0x7A,1)]),
 ("STZ", [("zp",0x64,1),("zpx",0x74,1),("abs",0x9C,1),("absx",0x9E,1)]),
 ("BRA", [("rel",0x80,1)]),
]


def m6502_expected(mn, mode):
    if mode == "imp":
        return mn
    if mode == "acc":
        return mn + " a"
    if mode == "imm":
        return f"{mn} #$00"
    if mode == "zp":
        return f"{mn} $00"
    if mode == "zpx":
        return f"{mn} $00,x"
    if mode == "zpy":
        return f"{mn} $00,y"
    if mode == "abs":
        return f"{mn} $0000"
    if mode == "absx":
        return f"{mn} $0000,x"
    if mode == "absy":
        return f"{mn} $0000,y"
    if mode == "ind":
        return f"{mn} ($0000)"
    if mode == "indx":
        return f"{mn} ($00,x)"
    if mode == "indy":
        return f"{mn} ($00),y"
    if mode == "zpind":
        return f"{mn} ($00)"
    if mode == "absindx":
        return f"{mn} ($0000,x)"
    if mode == "rel":
        return f"{mn} $0002"
    raise ValueError(mode)


def m6502_len(mode):
    return {"imp":1,"acc":1,"imm":2,"zp":2,"zpx":2,"zpy":2,"abs":3,
            "absx":3,"absy":3,"ind":3,"indx":2,"indy":2,"zpind":2,
            "absindx":3,"rel":2}[mode]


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

    with tempfile.TemporaryDirectory(prefix="disasm_test_") as td:
        harness_c = os.path.join(td, "h.c")
        exe = os.path.join(td, "h")
        with open(harness_c, "w", encoding="utf-8") as f:
            f.write(HARNESS)
        r = subprocess.run([
            "gcc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-I", os.path.join(ROOT, "src"),
            SRC, harness_c, "-o", exe,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stderr, file=sys.stderr)
            return 1
        check(True, "host build with ASan+UBSan+-Werror")

        cmds = []
        expected = []

        def dec(cpu, hexbytes, addr=0, want_len=None, want_text=None):
            hx = hexbytes.replace(" ", "")
            cmds.append(f"decode {cpu} {hx if hx else '-'} {addr}")
            expected.append(("decode", want_len, want_text))

        # ---- 6502: 公式 151 + 65C02 27 の全オペコード ----
        seen = {}
        for mn, modes in M6502:
            for row in modes:
                mode, op = row[0], row[1]
                if op in seen:
                    check(False, f"duplicate 6502 opcode {op:02x}")
                seen[op] = (mn, mode)
                b1 = 0
                ln = m6502_len(mode)
                dec("6502", f"{op:02x}{b1:02x}00"[:ln*2], 0, ln,
                    m6502_expected(mn, mode))
        check(len(seen) == 178, f"6502/65C02 table has 178 opcodes (got {len(seen)})")
        dec("6502", "02 00", 0, 1, ".byte $02")  # NMOS 非公開命令は .byte
        dec("6502", "ad 34", 0, 1, ".byte $AD")  # 途切れた命令
        dec("6502", "d0 fd", 0x100, 2, "BNE $00FF")
        dec("6502", "f0 02", 0x100, 2, "BEQ $0104")
        dec("6502", "12 34", 0, 2, "ORA ($34)")  # 65C02 (zp)
        dec("6502", "7c 34 12", 0, 3, "JMP ($1234,x)")

        # ---- x86 ----
        x86_cases = [
            ("b83412", 3, "mov ax, 1234h"),
            ("b400", 2, "mov ah, 00h"),
            ("88d8", 2, "mov al, bl"),
            ("89d8", 2, "mov ax, bx"),
            ("8b4602", 3, "mov ax, word ptr [bp+2h]"),
            ("a13412", 3, "mov ax, word ptr [1234h]"),
            ("a33412", 3, "mov word ptr [1234h], ax"),
            ("c60302", 3, "mov byte ptr [bp+di], 02h"),
            ("c70634127856", 6, "mov word ptr [1234h], 5678h"),
            ("83c001", 3, "add ax, 01h"),
            ("05ff00", 3, "add ax, 00FFh"),
            ("0100", 2, "add word ptr [bx+si], ax"),
            ("2e8b07", 3, "mov ax, word ptr cs:[bx]"),
            ("f3a4", 2, "rep movsb"),
            ("f2ae", 2, "repne scasb"),
            ("90", 1, "nop"),
            ("91", 1, "xchg ax, cx"),
            ("50", 1, "push ax"),
            ("58", 1, "pop ax"),
            ("60", 1, "pusha"),
            ("61", 1, "popa"),
            ("68 3412", 3, "push 1234h"),
            ("6a05", 2, "push 05h"),
            ("9c", 1, "pushf"),
            ("9d", 1, "popf"),
            ("cd21", 2, "int 21h"),
            ("cc", 1, "int3"),
            ("c3", 1, "ret"),
            ("c20400", 3, "ret 0004h"),
            ("cb", 1, "retf"),
            ("cf", 1, "iret"),
            ("e80000", 3, "call 0103h"),
            ("e90000", 3, "jmp 0103h"),
            ("eb02", 2, "jmp 0104h"),
            ("7402", 2, "je 0104h"),
            ("0f84fdff", 4, "je 0101h"),
            ("e2fe", 2, "loop 0100h"),
            ("9a 3412 7856", 5, "call 5678h:1234h"),
            ("ea 3412 7856", 5, "jmp 5678h:1234h"),
            ("06", 1, "push es"),
            ("1f", 1, "pop ds"),
            ("f4", 1, "hlt"),
            ("fa", 1, "cli"),
            ("9e", 1, "sahf"),
            ("9f", 1, "lahf"),
            ("d50a", 2, "aad"),
            ("d4ff", 2, "aam FFh"),
            ("d7", 1, "xlatb"),
            ("e460", 2, "in al, 60h"),
            ("e560", 2, "in ax, 60h"),
            ("e660", 2, "out 60h, al"),
            ("e760", 2, "out 60h, ax"),
            ("ec", 1, "in al, dx"),
            ("ed", 1, "in ax, dx"),
            ("ee", 1, "out dx, al"),
            ("ef", 1, "out dx, ax"),
            ("8d4602", 3, "lea ax, word ptr [bp+2h]"),
            ("c5 4602", 3, "lds ax, dword ptr [bp+2h]"),
            ("8e d8", 2, "mov ds, ax"),
            ("8c d8", 2, "mov ax, ds"),
            ("c0e005", 3, "shl al, 05h"),
            ("d1e0", 2, "shl ax, 1"),
            ("d3e2", 2, "shl dx, cl"),
            ("f618", 2, "neg byte ptr [bx+si]"),
            ("f7e1", 2, "mul cx"),
            ("fe04", 2, "inc byte ptr [si]"),
            ("ff16 3412", 4, "call word ptr [1234h]"),
            ("a9 3412", 3, "test ax, 1234h"),
            ("f8", 1, "clc"),
            ("fd", 1, "std"),
            ("98", 1, "cbw"),
            ("99", 1, "cwd"),
            ("0e", 1, "push cs"),
            ("d9c1", 2, "fld st(1)"),
            ("d9d1", 2, "fpu $D9,$D1"),
            ("ddd0", 2, "fst st(0)"),
            ("ddd6", 2, "fst st(6)"),
            ("ddd8", 2, "fstp st(0)"),
            ("ddc1", 2, "ffree st(1)"),
            ("dde1", 2, "fucom st(1)"),
            ("dde9", 2, "fucomp st(1)"),
            ("dcc1", 2, "fadd st(1), st(0)"),
            ("dec1", 2, "faddp st(1), st(0)"),
            ("dee1", 2, "fsubrp st(1), st(0)"),
            ("dee9", 2, "fsubp st(1), st(0)"),
            ("dee9", 2, "fsubp st(1), st(0)"),
            ("ded9", 2, "fcompp"),
            ("dfe0", 2, "fnstsw ax"),
            ("d9e8", 2, "fld1"),
            ("d9fa", 2, "fsqrt"),
            ("db e3", 2, "fninit"),
            ("db 3f", 2, "fstp tbyte ptr [bx]"),
            ("dc 06 7856", 4, "fadd qword ptr [5678h]"),
            ("d8 46 02", 3, "fadd dword ptr [bp+2h]"),
            ("dd5e02", 3, "fstp qword ptr [bp+2h]"),
            ("df 4602", 3, "fild word ptr [bp+2h]"),
            ("db 4602", 3, "fild dword ptr [bp+2h]"),
            ("0f00c0", 3, "sldt ax"),
            ("0f01 16 3412", 5, "lgdt word ptr [1234h]"),
            ("0f06", 2, "clts"),
            ("c8 0400 00", 4, "enter 0004h, 00h"),
            ("c9", 1, "leave"),
            ("d6", 1, ".byte $D6"),
            ("0f17", 1, ".byte $0F"),
            ("0f0030", 1, ".byte $0F"),
            ("c6df8d", 1, ".byte $C6"),
            ("8f2434", 1, ".byte $8F"),
            ("f6c801", 1, ".byte $F6"),
            ("f7c80100", 1, ".byte $F7"),
            ("d1f0", 1, ".byte $D1"),
            ("c1f001", 1, ".byte $C1"),
            ("8ce0", 1, ".byte $8C"),
            ("8ee0", 1, ".byte $8E"),
            ("ff1e3412", 4, "call far dword ptr [1234h]"),
            ("dd3e0000", 4, "fnstsw word ptr [0000h]"),
            ("8b86d5fd", 4, "mov ax, word ptr [bp-22Bh]"),
            ("ded1", 2, "fpu $DE,$D1"),
        ]
        for hx, ln, txt in x86_cases:
            dec("x86", hx, 0x100, ln, txt)
        # すべての 1 バイトオペコードで暴走・範囲外読みがないこと
        for op in range(256):
            cmds.append(f"decode x86 {op:02x}00 0")
            expected.append(("decode", None, None))
        # 端で切れたバイト列
        for hx in ("26", "0f", "b8", "b800", "cd", "8b", "8b00", "d8", "d9c1ff"):
            dec("x86", hx, 0, None, None)

        # ---- M33 (Thumb / Thumb-2) ----
        m33_cases = [
            ("00bf", 2, "nop"),
            ("08bf", 2, "it eq"),
            ("14bf", 2, "ite ne"),
            ("44bf", 2, "itt mi"),
            ("26bf", 2, "itte cs"),
            ("61bf", 2, "itttt vs"),
            ("08bf", 2, "it eq"),
            ("10bf", 2, "yield"),
            ("20bf", 2, "wfe"),
            ("30bf", 2, "wfi"),
            ("40bf", 2, "sev"),
            ("01be", 2, "bkpt #1"),
            ("02df", 2, "svc #2"),
            ("03de", 2, "udf #3"),
            ("4ffa81f0", 4, "sxtb r0, r1"),
            ("4ffa91f0", 4, "sxtb r0, r1, ror #8"),
            ("0ffa81f0", 4, "sxth r0, r1"),
            ("5ffa81f0", 4, "uxtb r0, r1"),
            ("1ffa81f0", 4, "uxth r0, r1"),
            ("91fa81f0", 4, "rev r0, r1"),
            ("91fa91f0", 4, "rev16 r0, r1"),
            ("91fab1f0", 4, "revsh r0, r1"),
            ("91faa1f0", 4, "rbit r0, r1"),
            ("b1fa81f0", 4, "clz r0, r1"),
            ("01fa02f0", 4, "lsl r0, r1, r2"),
            ("21fa02f0", 4, "lsr r0, r1, r2"),
            ("41fa02f0", 4, "asr r0, r1, r2"),
            ("61fa02f0", 4, "ror r0, r1, r2"),
            ("00b1", 2, "cbz r0, 0x4"),
            ("d1bb", 2, "cbnz r1, 0x78"),
            ("72b6", 2, "cpsid i"),
            ("61b6", 2, "cpsie f"),
            ("58b6", 2, "setend be"),
            ("1ab2", 2, "sxth r2, r3"),
            ("5ab2", 2, "sxtb r2, r3"),
            ("9ab2", 2, "uxth r2, r3"),
            ("dab2", 2, "uxtb r2, r3"),
            ("1aba", 2, "rev r2, r3"),
            ("5aba", 2, "rev16 r2, r3"),
            ("daba", 2, "revsh r2, r3"),
            ("30b530", 2, "push {r4-r5, lr}"),
            ("30bd", 2, "pop {r4-r5, pc}"),
            ("06c8", 2, "ldmia r0!, {r1-r2}"),
            ("06c0", 2, "stmia r0!, {r1-r2}"),
            ("8856", 2, "ldrsb r0, [r1, r2]"),
            ("885e", 2, "ldrsh r0, [r1, r2]"),
            ("8880", 2, "strh r0, [r1, #0x4]"),
            ("4868", 2, "ldr r0, [r1, #0x4]"),
            ("0879", 2, "ldrb r0, [r1, #0x4]"),
            ("0298", 2, "ldr r0, [sp, #0x8]"),
            ("0290", 2, "str r0, [sp, #0x8]"),
            ("02a8", 2, "add r0, sp, #0x8"),
            ("02b0", 2, "add sp, #0x8"),
            ("82b0", 2, "sub sp, #0x8"),
            ("0120", 2, "movs r0, #1"),
            ("1010", 2, "asrs r0, r2, #32"),
            ("00e0", 2, "b 0x4"),
            ("00d0", 2, "beq 0x4"),
            ("0648", 2, "ldr r0, [pc, #0x18] ; 0x1C"),
            ("4142", 2, "rsbs r1, r0, #0"),
            ("b0e8 0e00", 4, "ldmia r0!, {r1-r3}"),
            ("30e9 0e00", 4, "ldmdb r0!, {r1-r3}"),
            ("a0e8 0e00", 4, "stmia r0!, {r1-r3}"),
            ("2de9 f04f", 4, "push {r4-r11, lr}"),
            ("bde8 f08f", 4, "pop {r4-r11, pc}"),
            ("d2e9 0201", 4, "ldrd r0, r1, [r2, #0x8]"),
            ("d1f8 0400", 4, "ldr r0, [r1, #0x4]"),
            ("51f8 040c", 4, "ldr r0, [r1, #-0x4]"),
            ("51f8 0200", 4, "ldr r0, [r1, r2]"),
            ("51f8 2200", 4, "ldr r0, [r1, r2, lsl #2]"),
            ("51f8 040b", 4, "ldr r0, [r1], #0x4"),
            ("51f8 040f", 4, "ldr r0, [r1, #0x4]!"),
            ("dff8 0800", 4, "ldr r0, [pc, #0x8]"),
            ("91f8 0400", 4, "ldrb r0, [r1, #0x4]"),
            ("91f9 0400", 4, "ldrsb r0, [r1, #0x4]"),
            ("b1f9 0200", 4, "ldrsh r0, [r1, #0x2]"),
            ("21f8 1200", 4, "strh r0, [r1, r2, lsl #1]"),
            ("01f5 9070", 4, "add r0, r1, #0x120"),
            ("11f5 9070", 4, "adds r0, r1, #0x120"),
            ("01eb 0200", 4, "add r0, r1, r2"),
            ("41ea d200", 4, "orr r0, r1, r2, lsr #3"),
            ("4fea 4110", 4, "mov r0, r1, lsl #5"),
            ("01f2 2310", 4, "addw r0, r1, #0x123"),
            ("a1f2 2310", 4, "subw r0, r1, #0x123"),
            ("41f2 3420", 4, "movw r0, #0x1234"),
            ("c5f2 7860", 4, "movt r0, #0x5678"),
            ("4ff4 9070", 4, "mov r0, #0x120"),
            ("5ff0 1200", 4, "movs r0, #0x12"),
            ("10f0 ff00", 4, "ands r0, r0, #0xFF"),
            ("11f0 0040", 4, "ands r0, r1, #0x80000000"),
            ("10f0 800f", 4, "tst r0, #0x80"),
            ("10f1 050f", 4, "cmn r0, #0x5"),
            ("b0eb 810f", 4, "cmp r0, r1, lsl #2"),
            ("90ea 010f", 4, "teq r0, r1"),
            ("01fb 02f0", 4, "mul r0, r1, r2"),
            ("01fb 0230", 4, "mla r0, r1, r2, r3"),
            ("01fb 1230", 4, "mls r0, r1, r2, r3"),
            ("91fb f2f0", 4, "sdiv r0, r1, r2"),
            ("b1fb f2f0", 4, "udiv r0, r1, r2"),
            ("82fb 0301", 4, "smull r0, r1, r2, r3"),
            ("a2fb 0301", 4, "umull r0, r1, r2, r3"),
            ("61f3 0b10", 4, "bfi r0, r1, #4, #8"),
            ("6ff3 0b10", 4, "bfc r0, #4, #8"),
            ("c1f3 0710", 4, "ubfx r0, r1, #4, #8"),
            ("41f3 0710", 4, "sbfx r0, r1, #4, #8"),
            ("00f0 06b8", 4, "b.w 0x10"),
            ("00f0 0480", 4, "beq.w 0xC"),
            ("40f0 0280", 4, "bne.w 0x8"),
            ("00f0 00f8", 4, "bl 0x4"),
            ("eff3 1080", 4, "mrs r0, primask"),
            ("80f3 1088", 4, "msr primask, r0"),
            ("eff3 0881", 4, "mrs r1, msp"),
            ("81f3 0888", 4, "msr msp, r1"),
            ("bff3 4f8f", 4, "dsb sy"),
            ("bff3 5f8f", 4, "dmb sy"),
            ("bff3 6f8f", 4, "isb sy"),
            ("bff3 2f8f", 4, "clrex"),
            ("aff3 0080", 4, "nop.w"),
            ("51e8 010f", 4, "ldrex r0, [r1, #0x4]"),
            ("41e8 0102", 4, "strex r2, r0, [r1, #0x4]"),
            ("00bf 00bf", 2, "nop"),
            ("ffffffff", 4, ".word 0xFFFFFFFF"),
            ("7046", 2, "mov r0, lr"),
            ("6946", 2, "mov r1, sp"),
            ("8746", 2, "mov pc, r0"),
            ("7047", 2, "bx lr"),
            ("7044", 2, "add r0, lr"),
            ("38e80000", 4, ".word 0xE8380000"),
            ("50e80000", 4, ".word 0xE8500000"),
            ("d0e800f0", 4, "tbb [r0, r0]"),
            ("68b6", 2, ".short $B668"),
        ]
        for hx, ln, txt in m33_cases:
            dec("m33", hx, 0, ln, txt)
        # M33 の残り: 端で切れた命令、負の分岐先
        dec("m33", "00", 0, 1, ".byte $00")
        dec("m33", "4ff4", 0, 2, ".short $F44F")
        # 前方/後方分岐の負のオフセット（実機の probe の beq.w 0 など）
        dec("m33", "3ff4c6af", 0, 4, "beq.w 0xFFFFFF90")
        dec("m33", "fff7caff", 0x68, 4, "bl 0x0")
        dec("m33", "00d0", 0x10, 2, "beq 0x14")

        # ---- Z80 ----
        z80_cases = [
            ("00", 1, "NOP"), ("76", 1, "HALT"), ("08", 1, "EX AF,AF'"),
            ("3e12", 2, "LD A,$12"), ("013412", 3, "LD BC,$1234"),
            ("223412", 3, "LD ($1234),HL"), ("2a3412", 3, "LD HL,($1234)"),
            ("0a", 1, "LD A,(BC)"), ("12", 1, "LD (DE),A"),
            ("365a", 2, "LD (HL),$5A"), ("7e", 1, "LD A,(HL)"),
            ("77", 1, "LD (HL),A"), ("80", 1, "ADD A,B"),
            ("c605", 2, "ADD A,$05"), ("d605", 2, "SUB $05"),
            ("fe05", 2, "CP $05"), ("c33412", 3, "JP $1234"),
            ("ca3412", 3, "JP Z,$1234"), ("cd3412", 3, "CALL $1234"),
            ("c9", 1, "RET"), ("c8", 1, "RET Z"),
            ("20 02", 2, "JR NZ,$0104"), ("18fe", 2, "JR $0100"),
            ("10fd", 2, "DJNZ $00FF"), ("c7", 1, "RST $00"),
            ("ff", 1, "RST $38"), ("f3", 1, "DI"), ("fb", 1, "EI"),
            ("d9", 1, "EXX"), ("eb", 1, "EX DE,HL"),
            ("e3", 1, "EX (SP),HL"), ("e9", 1, "JP (HL)"),
            ("f9", 1, "LD SP,HL"), ("09", 1, "ADD HL,BC"),
            ("19", 1, "ADD HL,DE"), ("29", 1, "ADD HL,HL"),
            ("39", 1, "ADD HL,SP"), ("23", 1, "INC HL"),
            ("2b", 1, "DEC HL"), ("03", 1, "INC BC"), ("04", 1, "INC B"),
            ("05", 1, "DEC B"), ("07", 1, "RLCA"), ("0f", 1, "RRCA"),
            ("17", 1, "RLA"), ("1f", 1, "RRA"), ("27", 1, "DAA"),
            ("2f", 1, "CPL"), ("37", 1, "SCF"), ("3f", 1, "CCF"),
            ("c5", 1, "PUSH BC"), ("f5", 1, "PUSH AF"),
            ("c1", 1, "POP BC"), ("f1", 1, "POP AF"),
            ("d310", 2, "OUT ($10),A"), ("db10", 2, "IN A,($10)"),
            ("40", 1, "LD B,B"), ("47", 1, "LD B,A"), ("78", 1, "LD A,B"),
            ("70", 1, "LD (HL),B"), ("46", 1, "LD B,(HL)"),
            ("cb00", 2, "RLC B"), ("cb06", 2, "RLC (HL)"),
            ("cb37", 2, "SLL A"), ("cb40", 2, "BIT 0,B"),
            ("cb7e", 2, "BIT 7,(HL)"), ("cb86", 2, "RES 0,(HL)"),
            ("cbc7", 2, "SET 0,A"),
            ("ed40", 2, "IN B,(C)"), ("ed70", 2, "IN (C)"),
            ("ed41", 2, "OUT (C),B"), ("ed71", 2, "OUT (C),0"),
            ("ed42", 2, "SBC HL,BC"), ("ed5a", 2, "ADC HL,DE"),
            ("ed433412", 4, "LD ($1234),BC"), ("ed5b3412", 4, "LD DE,($1234)"),
            ("ed44", 2, "NEG"), ("ed45", 2, "RETN"),
            ("ed4d", 2, "RETI"), ("ed46", 2, "IM 0"), ("ed56", 2, "IM 1"),
            ("ed5e", 2, "IM 2"), ("ed47", 2, "LD I,A"), ("ed4f", 2, "LD R,A"),
            ("ed57", 2, "LD A,I"), ("ed5f", 2, "LD A,R"),
            ("ed67", 2, "RRD"), ("ed6f", 2, "RLD"),
            ("eda0", 2, "LDI"), ("edb0", 2, "LDIR"),
            ("eda1", 2, "CPI"), ("edb9", 2, "CPDR"),
            ("eda2", 2, "INI"), ("edab", 2, "OUTD"),
            ("edb3", 2, "OTIR"), ("ed00", 2, "DB $ED,$00"),
            ("dd213412", 4, "LD IX,$1234"),
            ("dd223412", 4, "LD ($1234),IX"),
            ("dd2a3412", 4, "LD IX,($1234)"),
            ("dd23", 2, "INC IX"), ("dd2b", 2, "DEC IX"),
            ("dd09", 2, "ADD IX,BC"), ("dd19", 2, "ADD IX,DE"),
            ("dd29", 2, "ADD IX,IX"), ("dd39", 2, "ADD IX,SP"),
            ("dd07", 1, ".byte $DD"),
            ("dd7e05", 3, "LD A,(IX+$05)"),
            ("dd7efb", 3, "LD A,(IX-$05)"),
            ("dd360234", 4, "LD (IX+$02),$34"),
            ("dd3401", 3, "INC (IX+$01)"),
            ("dd35ff", 3, "DEC (IX-$01)"),
            ("dd7003", 3, "LD (IX+$03),B"),
            ("dd4604", 3, "LD B,(IX+$04)"),
            ("dd8600", 3, "ADD A,(IX+$00)"),
            ("dd84", 2, "ADD A,IXH"), ("dd85", 2, "ADD A,IXL"),
            ("dd44", 2, "LD B,IXH"), ("dd60", 2, "LD IXH,B"),
            ("dd64", 2, "LD IXH,IXH"), ("dd7c", 2, "LD A,IXH"),
            ("dd24", 2, "INC IXH"), ("dd25", 2, "DEC IXH"),
            ("dd2612", 3, "LD IXH,$12"), ("dd2c", 2, "INC IXL"),
            ("dd2e34", 3, "LD IXL,$34"),
            ("dde1", 2, "POP IX"), ("dde5", 2, "PUSH IX"),
            ("dde3", 2, "EX (SP),IX"), ("dde9", 2, "JP (IX)"),
            ("ddf9", 2, "LD SP,IX"), ("dd76", 2, "HALT"),
            ("ddcb0506", 4, "RLC (IX+$05)"),
            ("ddcb0500", 4, "RLC (IX+$05),B"),
            ("ddcb0546", 4, "BIT 0,(IX+$05)"),
            ("ddcb0540", 4, "BIT 0,(IX+$05),B"),
            ("ddcbfe86", 4, "RES 0,(IX-$02)"),
            ("ddcb01c7", 4, "SET 0,(IX+$01),A"),
            ("ddcb0536", 4, "SLL (IX+$05)"),
            ("fd213412", 4, "LD IY,$1234"),
            ("fd7e05", 3, "LD A,(IY+$05)"),
            ("fdcb0036", 4, "SLL (IY+$00)"),
            ("dd", 1, ".byte $DD"), ("dd7e", 1, ".byte $DD"),
            ("ed", 1, ".byte $ED"), ("cb", 1, ".byte $CB"),
        ]
        for hx, ln, txt in z80_cases:
            dec("z80", hx, 0x100, ln, txt)
        # all base/CB/ED opcodes decode safely
        for op in range(256):
            cmds.append(f"decode z80 {op:02x}0000 0")
            expected.append(("decode", None, None))
            cmds.append(f"decode z80 cb{op:02x} 0")
            expected.append(("decode", None, None))
            cmds.append(f"decode z80 ed{op:02x}0000 0")
            expected.append(("decode", None, None))

        # ---- 68000 ----
        m68k_cases = [
            ("7001", 2, "MOVEQ #$01,D0"),
            ("70ff", 2, "MOVEQ #$FF,D0"),
            ("103c0012", 4, "MOVE.B #$12,D0"),
            ("103cffff", 4, "MOVE.B #$FF,D0"),
            ("323c1234", 4, "MOVE.W #$1234,D1"),
            ("243c12345678", 6, "MOVE.L #$12345678,D2"),
            ("1200", 2, "MOVE.B D0,D1"),
            ("3208", 2, "MOVE.W A0,D1"),
            ("2248", 2, "MOVEA.L A0,A1"),
            ("2240", 2, "MOVEA.L D0,A1"),
            ("1010", 2, "MOVE.B (A0),D0"),
            ("3218", 2, "MOVE.W (A0)+,D1"),
            ("2420", 2, "MOVE.L -(A0),D2"),
            ("30280004", 4, "MOVE.W ($0004,A0),D0"),
            ("2028fffc", 4, "MOVE.L ($FFFC,A0),D0"),
            ("20301004", 4, "MOVE.L ($04,A0,D1.W),D0"),
            ("3030a804", 4, "MOVE.W ($04,A0,A2.L),D0"),
            ("20381234", 4, "MOVE.L ($1234).W,D0"),
            ("203912345678", 6, "MOVE.L ($12345678).L,D0"),
            ("3080", 2, "MOVE.W D0,(A0)"),
            ("22c1", 2, "MOVE.L D1,(A1)+"),
            ("3500", 2, "MOVE.W D0,-(A2)"),
            ("11400004", 4, "MOVE.B D0,($0004,A0)"),
            ("31801004", 4, "MOVE.W D0,($04,A0,D1.W)"),
            ("21c01234", 4, "MOVE.L D0,($1234).W"),
            ("33c012345678", 6, "MOVE.W D0,($12345678).L"),
            ("48a7f080", 4, "MOVEM.W D0-D3/A0,-(A7)"),
            ("48e7f080", 4, "MOVEM.L D0-D3/A0,-(A7)"),
            ("4c9f010f", 4, "MOVEM.W (A7)+,D0-D3/A0"),
            ("4cdf010f", 4, "MOVEM.L (A7)+,D0-D3/A0"),
            ("48e802010004", 6, "MOVEM.L D0/A1,($0004,A0)"),
            ("4ce802010004", 6, "MOVEM.L ($0004,A0),D0/A1"),
            ("4cf000071004", 6, "MOVEM.L ($04,A0,D1.W),D0-D2"),
            ("01880004", 4, "MOVEP.W D0,($0004,A0)"),
            ("01c80004", 4, "MOVEP.L D0,($0004,A0)"),
            ("01080004", 4, "MOVEP.W ($0004,A0),D0"),
            ("074afffe", 4, "MOVEP.L ($FFFE,A2),D3"),
            ("43d0", 2, "LEA (A0),A1"),
            ("43e80004", 4, "LEA ($0004,A0),A1"),
            ("43f01004", 4, "LEA ($04,A0,D1.W),A1"),
            ("41f81234", 4, "LEA ($1234).W,A0"),
            ("41f912345678", 6, "LEA ($12345678).L,A0"),
            ("4850", 2, "PEA (A0)"),
            ("48680004", 4, "PEA ($0004,A0)"),
            ("48701004", 4, "PEA ($04,A0,D1.W)"),
            ("4840", 2, "SWAP D0"),
            ("4881", 2, "EXT.W D1"),
            ("48c2", 2, "EXT.L D2"),
            ("c141", 2, "EXG D0,D1"),
            ("c149", 2, "EXG A0,A1"),
            ("c189", 2, "EXG D0,A1"),
            ("4e56fffc", 4, "LINK A6,#$FFFC"),
            ("4e5e", 2, "UNLK A6"),
            ("40c0", 2, "MOVE SR,D0"),
            ("40d0", 2, "MOVE SR,(A0)"),
            ("46c0", 2, "MOVE D0,SR"),
            ("46fc2700", 4, "MOVE #$2700,SR"),
            ("44c0", 2, "MOVE D0,CCR"),
            ("44fc001f", 4, "MOVE #$001F,CCR"),
            ("4e60", 2, "MOVE A0,USP"),
            ("4e68", 2, "MOVE USP,A0"),
            ("4e61", 2, "MOVE A1,USP"),
            ("4e6a", 2, "MOVE USP,A2"),
            ("d200", 2, "ADD.B D0,D1"),
            ("d248", 2, "ADD.W A0,D1"),
            ("d290", 2, "ADD.L (A0),D1"),
            ("d150", 2, "ADD.W D0,(A0)"),
            ("d1a80004", 4, "ADD.L D0,($0004,A0)"),
            ("d2c0", 2, "ADDA.W D0,A1"),
            ("d3c8", 2, "ADDA.L A0,A1"),
            ("d2fc1234", 4, "ADDA.W #$1234,A1"),
            ("06401234", 4, "ADDI.W #$1234,D0"),
            ("068112345678", 6, "ADDI.L #$12345678,D1"),
            ("5200", 2, "ADDQ.B #1,D0"),
            ("5080", 2, "ADDQ.L #8,D0"),
            ("5248", 2, "ADDQ.W #1,A0"),
            ("5210", 2, "ADDQ.B #1,(A0)"),
            ("9200", 2, "SUB.B D0,D1"),
            ("9248", 2, "SUB.W A0,D1"),
            ("9150", 2, "SUB.W D0,(A0)"),
            ("92c0", 2, "SUBA.W D0,A1"),
            ("93c0", 2, "SUBA.L D0,A1"),
            ("04000001", 4, "SUBI.B #$01,D0"),
            ("04501234", 4, "SUBI.W #$1234,(A0)"),
            ("048012345678", 6, "SUBI.L #$12345678,D0"),
            ("5300", 2, "SUBQ.B #1,D0"),
            ("5140", 2, "SUBQ.W #8,D0"),
            ("5388", 2, "SUBQ.L #1,A0"),
            ("5350", 2, "SUBQ.W #1,(A0)"),
            ("d380", 2, "ADDX.L D0,D1"),
            ("d308", 2, "ADDX.B -(A0),-(A1)"),
            ("9300", 2, "SUBX.B D0,D1"),
            ("9348", 2, "SUBX.W -(A0),-(A1)"),
            ("b200", 2, "CMP.B D0,D1"),
            ("b290", 2, "CMP.L (A0),D1"),
            ("b2c0", 2, "CMPA.W D0,A1"),
            ("b3c8", 2, "CMPA.L A0,A1"),
            ("0c000012", 4, "CMPI.B #$12,D0"),
            ("0c501234", 4, "CMPI.W #$1234,(A0)"),
            ("0c8112345678", 6, "CMPI.L #$12345678,D1"),
            ("b308", 2, "CMPM.B (A0)+,(A1)+"),
            ("b348", 2, "CMPM.W (A0)+,(A1)+"),
            ("b388", 2, "CMPM.L (A0)+,(A1)+"),
            ("c200", 2, "AND.B D0,D1"),
            ("c290", 2, "AND.L (A0),D1"),
            ("c150", 2, "AND.W D0,(A0)"),
            ("02000012", 4, "ANDI.B #$12,D0"),
            ("029012345678", 6, "ANDI.L #$12345678,(A0)"),
            ("023c001f", 4, "ANDI #$1F,CCR"),
            ("027c2700", 4, "ANDI #$2700,SR"),
            ("8200", 2, "OR.B D0,D1"),
            ("8150", 2, "OR.W D0,(A0)"),
            ("00000012", 4, "ORI.B #$12,D0"),
            ("008012345678", 6, "ORI.L #$12345678,D0"),
            ("003c001f", 4, "ORI #$1F,CCR"),
            ("007c2700", 4, "ORI #$2700,SR"),
            ("b101", 2, "EOR.B D0,D1"),
            ("b3a80004", 4, "EOR.L D1,($0004,A0)"),
            ("0a000012", 4, "EORI.B #$12,D0"),
            ("0a3c001f", 4, "EORI #$1F,CCR"),
            ("4400", 2, "NEG.B D0"),
            ("44a80004", 4, "NEG.L ($0004,A0)"),
            ("4000", 2, "NEGX.B D0"),
            ("4200", 2, "CLR.B D0"),
            ("4600", 2, "NOT.B D0"),
            ("4a00", 2, "TST.B D0"),
            ("4aa80004", 4, "TST.L ($0004,A0)"),
            ("4ad0", 2, "TAS (A0)"),
            ("4ac0", 2, "TAS D0"),
            ("4800", 2, "NBCD D0"),
            ("4810", 2, "NBCD (A0)"),
            ("c300", 2, "ABCD D0,D1"),
            ("c308", 2, "ABCD -(A0),-(A1)"),
            ("8300", 2, "SBCD D0,D1"),
            ("8308", 2, "SBCD -(A0),-(A1)"),
            ("c2c0", 2, "MULU.W D0,D1"),
            ("c2d0", 2, "MULU.W (A0),D1"),
            ("c5fc1234", 4, "MULS.W #$1234,D2"),
            ("82c0", 2, "DIVU.W D0,D1"),
            ("83d0", 2, "DIVS.W (A0),D1"),
            ("4380", 2, "CHK.W D0,D1"),
            ("4590", 2, "CHK.W (A0),D2"),
            ("e300", 2, "ASL.B #1,D0"),
            ("e141", 2, "ASL.W #8,D1"),
            ("e200", 2, "ASR.B #1,D0"),
            ("e310", 2, "ROXL.B #1,D0"),
            ("e720", 2, "ASL.B D3,D0"),
            ("e661", 2, "ASR.W D3,D1"),
            ("e7b2", 2, "ROXL.L D3,D2"),
            ("e1d0", 2, "ASL.W (A0)"),
            ("e4d0", 2, "ROXR.W (A0)"),
            ("e1e80004", 4, "ASL.W ($0004,A0)"),
            ("e7f01004", 4, "ROL.W ($04,A0,D1.W)"),
            ("08000000", 4, "BTST #0,D0"),
            ("0807001f", 4, "BTST #31,D7"),
            ("08100007", 4, "BTST #7,(A0)"),
            ("08400003", 4, "BCHG #3,D0"),
            ("08900007", 4, "BCLR #7,(A0)"),
            ("08d00007", 4, "BSET #7,(A0)"),
            ("0101", 2, "BTST D0,D1"),
            ("0110", 2, "BTST D0,(A0)"),
            ("0141", 2, "BCHG D0,D1"),
            ("0190", 2, "BCLR D0,(A0)"),
            ("01d0", 2, "BSET D0,(A0)"),
            ("50c0", 2, "ST D0"),
            ("51d0", 2, "SF (A0)"),
            ("57d0", 2, "SEQ (A0)"),
            ("5fc0", 2, "SLE D0"),
            ("4ed0", 2, "JMP (A0)"),
            ("4ee80004", 4, "JMP ($0004,A0)"),
            ("4ef81234", 4, "JMP ($1234).W"),
            ("4ef912345678", 6, "JMP ($12345678).L"),
            ("4e90", 2, "JSR (A0)"),
            ("4eb81234", 4, "JSR ($1234).W"),
            ("4e75", 2, "RTS"),
            ("4e77", 2, "RTR"),
            ("4e73", 2, "RTE"),
            ("4e76", 2, "TRAPV"),
            ("4e70", 2, "RESET"),
            ("4e71", 2, "NOP"),
            ("4afc", 2, "ILLEGAL"),
            ("4e40", 2, "TRAP #0"),
            ("4e4f", 2, "TRAP #15"),
            ("4e722700", 4, "STOP #$2700"),
            ("4e", 1, ".byte $4E"),
            ("4e56", 2, ".word $4E56"),
            ("103c", 2, ".word $103C"),
            ("4e74", 2, ".word $4E74"),
            ("a000", 2, ".word $A000"),
            ("f000", 2, ".word $F000"),
            ("e8c0", 2, ".word $E8C0"),
        ]
        for hx, ln, txt in m68k_cases:
            dec("68000", hx, 0, ln, txt)
        dec("68000", "60fe", 0x1000, 2, "BRA.S $00001000")
        dec("68000", "6002", 0x1000, 2, "BRA.S $00001004")
        dec("68000", "6700fffc", 0x1000, 4, "BEQ.W $00000FFE")
        dec("68000", "61000004", 0x1000, 4, "BSR.W $00001006")
        dec("68000", "51c8fffc", 0x1000, 4, "DBRA D0,$00000FFE")
        dec("68000", "52c80004", 0x1000, 4, "DBHI D0,$00001006")
        dec("68000", "50c8fffc", 0x1000, 4, "DBT D0,$00000FFE")
        # 全 16 ビットの命令語を安全にデコードできること
        for op in range(65536):
            cmds.append(f"decode 68000 {op:04x}0000000000000000 0")
            expected.append(("decode", None, None))

        # ---- prev / prevlist / detect / entry / base ----
        cmds.append("prev 6502 ad3412ea 4 0 4")
        expected.append(("raw", "3", None))
        cmds.append("prev 6502 ad3412ea 4 0 3")
        expected.append(("raw", "0", None))
        cmds.append("prev 6502 ad3412ea 4 0 1")
        expected.append(("raw", "-", None))
        cmds.append("prev 6502 ad3412ea 4 2 4")
        expected.append(("raw", "2", None))
        cmds.append("prev 6502 ad3412ea 4 3 4")
        expected.append(("raw", "3", None))
        cmds.append("prev 6502 ad3412ea 4 4 4")
        expected.append(("raw", "-", None))
        cmds.append("prev x86 b8341290 4 0 4")
        expected.append(("raw", "3", None))
        cmds.append("prev x86 b8341290 4 0 3")
        expected.append(("raw", "0", None))
        cmds.append("prev x86 b8341290 4 1 4")
        expected.append(("raw", "3", None))
        cmds.append("prev m33 00bf4ff49070 6 0 6")
        expected.append(("raw", "2", None))
        cmds.append("prev m33 00bf4ff49070 6 0 2")
        expected.append(("raw", "0", None))
        cmds.append("prev m33 00bf 2 0 0")
        expected.append(("raw", "-", None))
        cmds.append("prevlist 6502 ad3412ea 4 0 4 32")
        expected.append(("raw", "2 0 3", None))
        cmds.append("prevlist 6502 010208004c0000a901ea 10 7 10 32")
        expected.append(("raw", "2 7 9", None))
        cmds.append("prevlist x86 b834129090 5 0 5 32")
        expected.append(("raw", "3 0 3 4", None))
        cmds.append("prevlist x86 b834129090 5 0 5 2")
        expected.append(("raw", "2 3 4", None))
        cmds.append("prevlist x86 b834129090 5 0 5 1")
        expected.append(("raw", "1 4", None))
        cmds.append("prevlist m33 00bf4ff4907000bf 8 0 8 32")
        expected.append(("raw", "3 0 2 6", None))
        cmds.append("prevlist m33 00bf4ff4907000bf 8 0 8 2")
        expected.append(("raw", "2 2 6", None))
        cmds.append("prevlist m33 00bf4ff49070 6 2 6 32")
        expected.append(("raw", "1 2", None))
        cmds.append("prevlist 6502 ad3412ea 4 3 4 32")
        expected.append(("raw", "1 3", None))
        cmds.append("prev z80 3e123e34 4 0 4")
        expected.append(("raw", "2", None))
        cmds.append("prevlist z80 3e123e34 4 0 4 32")
        expected.append(("raw", "2 0 2", None))
        cmds.append("prev z80 dd7e05 3 0 3")
        expected.append(("raw", "0", None))
        cmds.append("prevlist z80 dd7e05cb00 5 0 5 32")
        expected.append(("raw", "2 0 3", None))
        cmds.append("prev z80 ed523e12 4 0 4")
        expected.append(("raw", "2", None))
        cmds.append("prev 68000 4e7170014e75 6 0 6")
        expected.append(("raw", "4", None))
        cmds.append("prevlist 68000 4e7170014e75 6 0 6 32")
        expected.append(("raw", "3 0 2 4", None))
        cmds.append("prevlist 68000 103c0012323c12344e75 10 0 10 32")
        expected.append(("raw", "3 0 4 8", None))
        cmds.append("prev 68000 103c00124e75 6 0 6")
        expected.append(("raw", "4", None))

        sgx_head = "5347583105002b0054000000" + "00" * 73
        cmds.append("detect app.sgx -"); expected.append(("raw", "M33", None))
        cmds.append("detect foo.bin 53475831"); expected.append(("raw", "M33", None))
        cmds.append("detect grep.com a911aa2000"); expected.append(("raw", "x86", None))
        cmds.append("detect dev.com 010208004c0000a900"); expected.append(("raw", "6502", None))
        z80_head = "c32301" + "00" * 32 + "ed52c9"
        cmds.append(f"detect z80.com {z80_head}"); expected.append(("raw", "Z80", None))
        cmds.append("detect c3.com c390"); expected.append(("raw", "x86", None))
        cmds.append("detect raw.bin 00bf"); expected.append(("raw", "M33", None))
        cmds.append("detect app.68k -"); expected.append(("raw", "68000", None))
        cmds.append("detect raw68.bin 4e71"); expected.append(("raw", "M33", None))
        cmds.append("detect foo.m68k 7001"); expected.append(("raw", "68000", None))
        cmds.append("detect bar.68000 4e71"); expected.append(("raw", "68000", None))
        m68k_vec = "000ff00000000100" + "00" * 260
        cmds.append(f"entry 68000 {m68k_vec}"); expected.append(("raw", "256", None))
        cmds.append("base 68000 a.68k"); expected.append(("raw", "0", None))
        cmds.append(f"entry m33 {sgx_head}"); expected.append(("raw", "84", None))
        cmds.append("entry 6502 010208004c0000a900"); expected.append(("raw", "7", None))
        cmds.append("entry x86 b83412"); expected.append(("raw", "0", None))
        cmds.append("base x86 a.com"); expected.append(("raw", "256", None))
        cmds.append("base m33 a.sgx"); expected.append(("raw", "0", None))
        cmds.append("base 6502 a.com"); expected.append(("raw", "0", None))
        cmds.append("base z80 a.com"); expected.append(("raw", "256", None))
        cmds.append("base z80 a.bin"); expected.append(("raw", "0", None))
        cmds.append("entry z80 " + z80_head); expected.append(("raw", "0", None))
        cmds.append("next m33"); expected.append(("raw", "M33 x86", None))
        cmds.append("next x86"); expected.append(("raw", "x86 6502", None))
        cmds.append("next 6502"); expected.append(("raw", "6502 Z80", None))
        cmds.append("next z80"); expected.append(("raw", "Z80 68000", None))
        cmds.append("next 68000"); expected.append(("raw", "68000 M33", None))

        inp = "\n".join(cmds) + "\n"
        r = subprocess.run([exe], input=inp, capture_output=True, text=True,
                           timeout=60)
        if r.returncode != 0:
            print("HARNESS FAILED:", r.stderr, file=sys.stderr)
            return 1
        lines = r.stdout.splitlines()
        check(len(lines) == len(expected),
              f"decode output count ({len(lines)} vs {len(expected)})")
        for i, ((kind, wl, wt), got) in enumerate(zip(expected, lines)):
            if kind == "raw":
                check(got == wl, f"case {i} ({cmds[i]}): got {got!r}, want {wl!r}")
            else:
                parts = got.split("\t", 1)
                good = len(parts) == 2 and parts[1] != ""
                if wl is not None:
                    good = good and int(parts[0]) == wl
                if wt is not None:
                    good = good and parts[1] == wt
                check(good, f"decode {cmds[i]}: got {got!r}, want len={wl} {wt!r}")

    print(f"test_disasm: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
