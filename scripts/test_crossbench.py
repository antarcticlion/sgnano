#!/usr/bin/env python3
"""crossbench（x86/6502/Z80/68000/M33 共通のテキスト・グラフィック版ベンチマーク）のホスト試験。

    python3 scripts/test_crossbench.py [--out DIR]

ホストの sgcc で 4 CPU（68000 はフラット・Human68k .X・CP/M-68K .68K・OS-9 モジュール）の
テキスト版と、グラフィック版（sgnano 専用ブリッジ、4 CPU）を組み、ホストの comrun で
走らせて出力・画面チェックサムを確かめる。M33（m33-sgx）のテキスト版とグラフィック版も組み、
scripts/sgcc_c99_harness のローダーで QEMU（mps2-an505）に載せて同じ出力・チェックサムになることを
確かめる。--out DIR を付けると実機へ送るバイナリを残す。
"""
import argparse
import hostcc
import os
import re
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
SHIM = os.path.join(REPO, "scripts", "host_cpu", "comrun_host.c")
SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c",
        "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))
COMRUN_SRCS = [
    os.path.join(REPO, "apps", "comrun", "comrun.c"),
    os.path.join(REPO, "apps", "comrun", "m68krun.c"),
    os.path.join(REPO, "apps", "lib", "cpu", "cpu6502.c"),
    os.path.join(REPO, "apps", "lib", "cpu", "cpu386.c"),
    os.path.join(REPO, "apps", "lib", "cpu", "cpu_z80.c"),
    os.path.join(REPO, "apps", "lib", "cpu", "cpu68000.c"),
    os.path.join(REPO, "src", "sgx", "cpu_guess.c"),
    SHIM,
]

TEXT_TARGETS = [
    ("x86", "CROSS86.COM", ["--target=x86", "--cpu=8086", "--fpu=none"]),
    ("6502", "CROSS65.COM", ["--target=6502", "--cpu=6502"]),
    ("z80", "CROSS80.COM", ["--target=z80", "--cpu=z80"]),
    ("68000", "CROSS68.BIN", ["--target=68000", "--cpu=68000"]),
    ("68000-human", "CROSS68H.X", ["--target=68000-human"]),
    ("68000-cpm", "CROSS68C.68K", ["--target=68000-cpm"]),
    ("68000-os9", "CROSS68O.OS9", ["--target=68000-os9"]),
]
M33_NAME = "CROSSM33.SGX"
QEMU = os.path.join(REPO, "build_tools", "qemu", "root")
M33_HARNESS = os.path.join(REPO, "scripts", "sgcc_c99_harness")
GFX_TARGETS = [
    ("x86", "GFX86.COM", ["--target=x86", "--cpu=8086", "--fpu=none"]),
    ("6502", "GFX65.COM", ["--target=6502", "--cpu=6502"]),
    ("z80", "GFX80.COM", ["--target=z80", "--cpu=z80"]),
    ("68000", "GFX68.BIN", ["--target=68000", "--cpu=68000"]),
]


def check_text_output(data):
    if b"\x1b" in data:
        return False, "contains ESC"
    for ch in data:
        if ch not in (10, 13) and not (32 <= ch < 127):
            return False, f"non-printable byte 0x{ch:02x}"
    if data and not data.endswith(b"\r\n"):
        return False, "does not end with CRLF"
    if b"\n" in data.replace(b"\r\n", b""):
        return False, "lone LF"
    if b"\r" in data.replace(b"\r\n", b""):
        return False, "lone CR"
    for line in data.split(b"\r\n"):
        if len(line) > 80:
            return False, f"line over 80 columns ({len(line)})"
    return True, ""


def build_m33_loader(td, check):
    """scripts/sgcc_c99_harness/run.c を M33 の QEMU 用に組む。"""
    run_c = os.path.join(td, "run.c")
    open(run_c, "wb").write(
        open(os.path.join(M33_HARNESS, "run.c"), "rb").read())
    run_o = os.path.join(td, "run.o")
    cc = subprocess.run([
        "arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
        "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16", "-O1",
        "-I", os.path.join(REPO, "sdk", "sgx", "include"),
        "-c", run_c, "-o", run_o,
    ], capture_output=True, text=True)
    check(cc.returncode == 0,
          f"m33 loader: build ({cc.stderr.strip()[-200:]})")
    return run_o, cc.returncode == 0


def run_m33_sgx(sgcc, td, run_o, src, name, label, outdir, check):
    """M33 の .sgx を組み、QEMU（mps2-an505）で走らせて標準出力を返す。"""
    sgx = os.path.join(td, name)
    rr = subprocess.run([sgcc, "--target=m33-sgx", "-o", sgx, src],
                        capture_output=True, text=True)
    check(rr.returncode == 0, f"{label}: build ({rr.stderr.strip()})")
    if rr.returncode != 0:
        return None
    if outdir:
        open(os.path.join(outdir, name), "wb").write(open(sgx, "rb").read())
    if not run_o:
        return None
    so = os.path.join(td, name + ".S")
    with open(so, "w", encoding="utf-8") as f:
        f.write('.section .rodata\n.balign 16\n.global sgx_bin\n'
                'sgx_bin:\n.incbin "%s"\n' % sgx)
    elf = os.path.join(td, name + ".elf")
    lk = subprocess.run([
        "arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
        "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16",
        "-nostartfiles", "--specs=nosys.specs",
        "-T", os.path.join(M33_HARNESS, "an505.ld"),
        run_o, so, "-lm", "-o", elf,
    ], capture_output=True, text=True)
    check(lk.returncode == 0,
          f"{label}: loader link ({lk.stderr.strip()[-200:]})")
    if lk.returncode != 0:
        return None
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = (
        os.path.join(QEMU, "usr/lib/x86_64-linux-gnu") + ":" +
        os.path.join(QEMU, "lib/x86_64-linux-gnu"))
    rq = subprocess.run([
        os.path.join(QEMU, "usr/bin/qemu-system-arm"),
        "-machine", "mps2-an505", "-cpu", "cortex-m33",
        "-nographic", "-semihosting", "-kernel", elf,
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
       timeout=60, env=env)
    out = rq.stdout
    exit_code = None
    if b"\n@@EXIT " in out:
        head, tail = out.rsplit(b"\n@@EXIT ", 1)
        out = head
        try:
            exit_code = int(tail.split()[0])
        except (ValueError, IndexError):
            exit_code = None
    check(exit_code == 0,
          f"{label}: rc=0 (got {exit_code}, err={out[-200:]!r})")
    good, why = check_text_output(out)
    check(good, f"{label}: text rules ({why})")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=None, help="save generated binaries here")
    args = ap.parse_args()
    ok = 0
    ng = 0

    def check(cond, name):
        nonlocal ok, ng
        if cond:
            ok += 1
        else:
            sys.stderr.write(f"FAIL: {name}\n")
            ng += 1

    with tempfile.TemporaryDirectory(prefix="crossbench_test_") as td:
        sgcc = os.path.join(td, "sgcc_host")
        # M33（m33-sgx）はホストの sgcc を 32 ビットで組む必要がある（sgx_api_t の
        # 欄の位置を offsetof で埋め込むため。docs/sgcc_manual.md 4.6 の注）
        r = hostcc.run([
            "gcc", "-m32", "-O1", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-DSGCC_HOST_TEST", f"-I{os.path.join(REPO, 'sdk', 'sgx', 'include')}",
            f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}", *SGCC_SRCS,
            "-lm", "-o", sgcc,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stderr)
            return 1
        comrun = os.path.join(td, "comrun_host")
        r = hostcc.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-I", os.path.join(REPO, "sdk", "sgx", "include"),
            "-I", os.path.join(REPO, "src", "sgx"),
            "-I", os.path.join(REPO, "apps", "lib", "cpu"),
            *COMRUN_SRCS, "-lm", "-o", comrun,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("COMRUN COMPILE FAILED:\n" + r.stderr)
            return 1

        if args.out:
            os.makedirs(args.out, exist_ok=True)

        src_text = os.path.join(REPO, "apps", "crossbench", "crossbench.c")
        text_outputs = {}
        for label, name, flags in TEXT_TARGETS:
            out = os.path.join(td, name)
            rr = subprocess.run([sgcc, *flags, "-o", out, src_text],
                                capture_output=True, text=True)
            check(rr.returncode == 0, f"text {label}: build ({rr.stderr.strip()})")
            if rr.returncode != 0:
                continue
            if args.out:
                open(os.path.join(args.out, name), "wb").write(open(out, "rb").read())
            rr = subprocess.run([comrun, out], input=b"", capture_output=True,
                                timeout=120)
            good, why = check_text_output(rr.stdout)
            check(rr.returncode == 0, f"text {label}: rc=0 (got {rr.returncode}, err={rr.stderr!r})")
            check(good, f"text {label}: text rules ({why})")
            check(b"RESULT PASS\r\n" in rr.stdout and
                  b"count=303 sum=0x00043A3A\r\n" in rr.stdout and
                  b"hash=0x174B4345\r\n" in rr.stdout and
                  b"crc=0xF483035C\r\n" in rr.stdout,
                  f"text {label}: result and checksums")
            text_outputs[label] = rr.stdout
        base = text_outputs.get("x86")
        check(base is not None, "text x86 produced output")
        for label, data in text_outputs.items():
            check(data == base, f"text {label}: identical output to x86")

        # M33（m33-sgx）: QEMU の .sgx ローダーで走らせ、ほかの CPU と同じ出力になること
        run_o, loader_ok = build_m33_loader(td, check)
        if not loader_ok:
            run_o = None
        m33_out = run_m33_sgx(sgcc, td, run_o, src_text, M33_NAME,
                              "text m33", args.out, check)
        if m33_out is not None:
            check(b"RESULT PASS\r\n" in m33_out and
                  b"count=303 sum=0x00043A3A\r\n" in m33_out and
                  b"hash=0x174B4345\r\n" in m33_out and
                  b"crc=0xF483035C\r\n" in m33_out,
                  "text m33: result and checksums")
            check(base is not None and m33_out == base,
                  "text m33: identical output to x86")

        src_gfx = os.path.join(REPO, "apps", "crossbench", "crossbench_gfx.c")
        gfx_sum = {}
        for label, name, flags in GFX_TARGETS:
            out = os.path.join(td, name)
            rr = subprocess.run([sgcc, *flags, "-o", out, src_gfx],
                                capture_output=True, text=True)
            check(rr.returncode == 0, f"gfx {label}: build ({rr.stderr.strip()})")
            if rr.returncode != 0:
                continue
            if args.out:
                open(os.path.join(args.out, name), "wb").write(open(out, "rb").read())
            rr = subprocess.run([comrun, out], input=b"", capture_output=True,
                                timeout=120)
            good, why = check_text_output(rr.stdout)
            check(rr.returncode == 0, f"gfx {label}: rc=0 (got {rr.returncode}, err={rr.stderr!r})")
            check(good, f"gfx {label}: text rules ({why})")
            check(b"OPEN OK\r\n" in rr.stdout and b"RESULT PASS\r\n" in rr.stdout,
                  f"gfx {label}: result")
            m1 = re.search(rb"PLASMA ms=0x[0-9A-F]{8} sum=0x([0-9A-F]{8})", rr.stdout)
            m2 = re.search(rb"PRIMS  ms=0x[0-9A-F]{8} sum=0x([0-9A-F]{8})", rr.stdout)
            check(m1 is not None and m1.group(1) == b"AE352705",
                  f"gfx {label}: plasma checksum")
            check(m2 is not None and m2.group(1) == b"1071CC87",
                  f"gfx {label}: primitives checksum")
            gfx_sum[label] = (m1.group(1) if m1 else None,
                              m2.group(1) if m2 else None)
        m33_gfx = run_m33_sgx(sgcc, td, run_o, src_gfx, "GFXM33.SGX",
                              "gfx m33", args.out, check)
        if m33_gfx is not None:
            check(b"OPEN OK\r\n" in m33_gfx and b"RESULT PASS\r\n" in m33_gfx,
                  "gfx m33: result")
            m1 = re.search(rb"PLASMA ms=0x[0-9A-F]{8} sum=0x([0-9A-F]{8})", m33_gfx)
            m2 = re.search(rb"PRIMS  ms=0x[0-9A-F]{8} sum=0x([0-9A-F]{8})", m33_gfx)
            check(m1 is not None and m1.group(1) == b"AE352705",
                  "gfx m33: plasma checksum")
            check(m2 is not None and m2.group(1) == b"1071CC87",
                  "gfx m33: primitives checksum")
            gfx_sum["m33"] = (m1.group(1) if m1 else None,
                              m2.group(1) if m2 else None)
        check(len(gfx_sum) == len(GFX_TARGETS) + 1 and
              len(set(gfx_sum.values())) == 1,
              f"gfx all CPUs: same checksums ({gfx_sum})")

    print(f"test_crossbench: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
