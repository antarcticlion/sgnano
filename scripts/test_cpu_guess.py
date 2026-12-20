#!/usr/bin/env python3
"""cpu_guess_binary（src/sgx/cpu_guess.c、SGX ABI 5.45 の cpu_guess）のホスト試験。

    python3 scripts/test_cpu_guess.py

x86 の DOS .COM、6502 の CP/M-65 .COM（7 バイトの頭 + 再配置表）、
Z80 の CP/M-80 .COM、68000（sgcc フラット・OS-9/68K・CP/M-68K・Human68k .X）
を判別できること、および素の 6502/Z80 コードの拾い方を確かめる。
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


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
        exe = os.path.join(td, "cg")
        harness = os.path.join(td, "harness.c")
        with open(harness, "w", encoding="utf-8") as f:
            f.write(r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu_guess.h"

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    size_t n = strlen(argv[1]) / 2;
    uint8_t *d = (uint8_t *)malloc(n ? n : 1);
    if (!d) return 2;
    for (size_t i = 0; i < n; i++) {
        char b[3] = { argv[1][i * 2], argv[1][i * 2 + 1], 0 };
        d[i] = (uint8_t)strtoul(b, NULL, 16);
    }
    int r = cpu_guess_binary(d, (uint32_t)n);
    const char *f = cpu_guess_format(d, (uint32_t)n);
    printf("%d\n%s\n", r, f ? f : "-");
    free(d);
    return 0;
}
""")
        cc = [
            "gcc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-I", os.path.join(ROOT, "src", "sgx"),
            os.path.join(ROOT, "src", "sgx", "cpu_guess.c"),
            harness, "-o", exe,
        ]
        r = subprocess.run(cc, capture_output=True, text=True)
        check(r.returncode == 0, "host build with ASan+UBSan+-Werror")
        if r.returncode != 0:
            print(r.stderr, file=sys.stderr)
            print(f"test_cpu_guess: {ok} OK, {ng} NG")
            return 1

        # ABI の見出しが 5.46 で、cpu_guess を持つこと
        api_h = os.path.join(ROOT, "sdk", "sgx", "include", "sgx_api.h")
        api_txt = open(api_h, encoding="utf-8").read()
        check("SGX_ABI_MINOR" in api_txt and "cpu_guess" in api_txt and
              "SGX_CPU_6502" in api_txt and "SGX_CPU_Z80" in api_txt and
              "SGX_CPU_68000" in api_txt,
              "sgx_api.h has SGX_CPU_* (including 68000) and cpu_guess")
        m = re.search(r"SGX_ABI_MINOR\s*\\?\s*(\d+)", api_txt)
        check((m is not None) and (int(m.group(1)) >= 47),
              "sgx_api.h is ABI 5.47 or later")

        fmt = [""]

        def run_hex(hex_text):
            r = subprocess.run([exe, hex_text], capture_output=True, text=True)
            if r.returncode != 0:
                return None
            num, fmt[0] = r.stdout.split("\n")[:2]
            return int(num)

        # CP/M-65 .COM を作る: 7 バイトの頭 + 6502 コード + 再配置表（0x0F 終端）
        def cpm65(code_hex, zp=0, reloc_hex="f0f0", pages=None):
            code = bytes.fromhex(code_hex)
            rel = 7 + len(code)
            if pages is None:
                total = rel + len(bytes.fromhex(reloc_hex))
                pages = max(1, (total + 255) // 256)
            head = bytes([zp, pages, rel & 0xFF, (rel >> 8) & 0xFF,
                          0x4C, 0x00, 0x00])
            return (head + code + bytes.fromhex(reloc_hex)).hex()


        # 68000 の形式を作る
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

        def make_os9(code):
            import struct
            buf = bytearray(0x48) + b"TEST\0"
            if len(buf) & 1:
                buf.append(0)
            code_off = len(buf)
            buf += code
            if len(buf) & 1:
                buf.append(0)
            buf += b"\0\0\0\0"
            struct.pack_into(">H", buf, 0, 0x4AFC)
            struct.pack_into(">H", buf, 2, 1)
            struct.pack_into(">I", buf, 4, len(buf))
            struct.pack_into(">I", buf, 12, 0x48)
            struct.pack_into(">H", buf, 0x10, 0x0555)
            buf[0x12] = 1
            buf[0x13] = 1
            buf[0x14] = 0x80
            buf[0x15] = 1
            struct.pack_into(">I", buf, 0x30, code_off)
            struct.pack_into(">I", buf, 0x38, 16)
            struct.pack_into(">I", buf, 0x3C, 0x1000)
            x = 0
            for i in range(0, 0x30, 2):
                x ^= struct.unpack_from(">H", buf, i)[0]
            struct.pack_into(">H", buf, 0x2E, (~x) & 0xFFFF)
            crc = os9_crc(bytes(buf[:-3]))
            comp = (~crc) & 0xFFFFFF
            buf[-3:] = bytes([(comp >> 16) & 0xFF, (comp >> 8) & 0xFF,
                              comp & 0xFF])
            return bytes(buf)

        def make_cpm68k():
            import struct
            code = b"\x4e\x75"  # rts
            return struct.pack(">HLLLLLLH", 0x601A, len(code), 0, 0, 0, 0,
                               0x500, 0xFFFF) + code

        def make_human68k():
            import struct
            code = b"\x4e\x71"  # nop
            hdr = bytearray(0x40)
            struct.pack_into(">H", hdr, 0, 0x4855)
            hdr[3] = 0
            struct.pack_into(">IIIIII", hdr, 4, 0, 0, len(code), 0, 0, 0)
            return bytes(hdr) + code

        def make_sgcc68k():
            import struct
            img = bytearray(0x104)
            struct.pack_into(">I", img, 0, 0x000FF000)
            struct.pack_into(">I", img, 4, 0x100)
            struct.pack_into(">I", img, 0xBC, 0x102)
            img[0x100:0x102] = b"\x4e\x71"
            img[0x102:0x104] = b"\x4e\x73"
            return bytes(img)

        cases = [
            # x86 (DOS COM)
            ("x86 hello", "ba0e01b409cd21b8004ccd2124686924", 1),
            ("x86 tiny", "b8004ccd21", 1),
            ("x86 stack frame",
             "505589e583ec048b46040501008946fe8b46fe5d58c3", 1),
            ("x86 x87 code",
             "d8c1dcc1d8e1dce9dee9dee1d8f1dcf9def9def1"
             "ded9dfe09bdfe0dd3f9bdd3f9bdb e3dbe3d93f9bd93f"
             .replace(" ", "") + "d9c1ddd9d9c9d9ca", 1),
            # 6502 (CP/M-65 .COM)
            ("CP/M-65 hello",
             cpm65("a911a200a00920040060" + "48656c6c6f2c20776f726c64210d0a00"),
             2),
            ("CP/M-65 loop",
             cpm65("a9008510a208b5101865119510cad0f52004006000000000",
                   zp=0x10, reloc_hex="3050f0f0"), 2),
            ("CP/M-65 branch",
             cpm65("a90185f0a200b5f0186901c9ffd0f760", zp=2,
                   reloc_hex="0010f0f0"), 2),
            ("CP/M-65 low-nibble terminator",
             cpm65("a9008d0002a210bd000369059d0004cad0f860",
                   reloc_hex="305ff0"), 2),
            # 65C02 の命令で始まる CP/M-65 .COM（sgas --cpu=65c02 の出力）
            ("CP/M-65 65C02 STZ first",
             cpm65("6400a9008500b20160"), 2),
            ("CP/M-65 65C02 BRA first",
             cpm65("8002ea60"), 2),
            # 素の 6502 コード（頭なし）も拾う
            ("raw 6502 hello",
             "a200bd1402f00620d2ffe8d0f56048454c4c4f00", 2),
            ("raw 6502 short", "a90060", 2),
            # Z80 (CP/M-80 .COM): 先頭が JP、そのあとに Z80 固有の命令
            ("CP/M-80 sgcc-like",
             "c32301" + "00" * 32 + "ed52c9", 3),
            # Z80 の CALL 6621h（CD 21 66）を DOS の INT 21h と取り違えない（2026-12-18）
            ("CP/M-80 with CALL xx21h",
             "c32301" + "00" * 32 + "cd2166ed52c9", 3),
            # DOS の MOV AH,9; INT 21h があれば C3 始まりでも CP/M-80 としない
            ("C3 then DOS int 21h",
             "c30401b409ba0001cd21cd20", 1),
            ("raw Z80",
             "dd7e00cb27ed44c9", 3),
            # 68000
            ("sgcc 68000 flat image", make_sgcc68k().hex(), 4),
            ("OS-9/68K module", make_os9(b"\x4e\x75").hex(), 4),
            ("CP/M-68K .68K", make_cpm68k().hex(), 4),
            ("Human68k .X", make_human68k().hex(), 4),
            # 判別できないもの
            ("unknown 2 bytes", "0f0f", 0),
            ("unknown 1 byte", "00", 0),
            ("empty", "", 0),
        ]
        for name, hx, want in cases:
            got = run_hex(hx)
            check(got == want, f"{name}: got {got}, want {want}")
            # 終わりの行に出す形式の名前（2026-12-19）
            wf = {0: "-", 1: "x86 DOS", 2: "6502 CP/M-65", 3: "Z80 CP/M-80"}.get(want)
            wf = {"raw 6502 hello": "6502", "raw 6502 short": "6502",
                  "sgcc 68000 flat image": "68000 flat", "OS-9/68K module": "68000 OS-9",
                  "CP/M-68K .68K": "68000 CP/M-68K",
                  "Human68k .X": "68000 Human68k"}.get(name, wf)
            check(fmt[0] == wf, f"{name}: format {fmt[0]!r}, want {wf!r}")

    print(f"test_cpu_guess: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
