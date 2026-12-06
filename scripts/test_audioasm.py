#!/usr/bin/env python3
"""音のホットパス（snd_tick_isr / audio_poll_fifo）の C 版とアセンブラ版のビット一致試験（2026-11-19、fix/audioasm）。

scripts/host_audioasm/harness.c を
  - ホスト（x86、C 版 sndmgr.c / audio.c）で組んで実行
  - arm-none-eabi-gcc で asm 版（sndmgr_tick.S / audio_poll.S）と組んで qemu-arm-static で実行
し、32bit ワードの列（エンベロープの状態・音声側の呼び出し・PIO の FIFO の数え）を
バイト単位で比べる。乱数・無音・フルスケール・4 声同時・パン・エンベロープの境界・
命令の待ち行列・PIO の TXSTALL の入れ替わりを全部入れてある。

使い方: python3 scripts/test_audioasm.py
qemu-arm-static か arm-none-eabi-gcc が無いときは SKIP（この試験は実機を使わない）。
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST = os.path.join(ROOT, "scripts/host_audioasm")
STUBS = os.path.join(HOST, "stubs")
HARNESS = os.path.join(HOST, "harness.c")
STUBS_C = os.path.join(HOST, "audio_stubs.c")
SRC = os.path.join(ROOT, "src")

CC = os.environ.get("CC", "cc")
ARM_CC = os.environ.get("ARM_CC", "arm-none-eabi-gcc")
ARM_SIZE = os.environ.get("ARM_SIZE", "arm-none-eabi-size")
ARM_NM = os.environ.get("ARM_NM", "arm-none-eabi-nm")
QEMU = os.environ.get("QEMU_ARM", "qemu-arm-static")

COMMON_C = [
    "-O3", "-g", "-ffunction-sections", "-fdata-sections",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-pointer-to-int-cast",
    "-DSGNANO_AUDIO_ASM_TEST",
    "-I" + SRC, "-I" + STUBS,
]
ARM_FLAGS = [
    "-mcpu=cortex-m33", "-mthumb", "-march=armv8-m.main+fp+dsp",
    "-mfloat-abi=softfp", "-mcmse",
    "-O3", "-g", "-ffreestanding", "-fno-builtin",
    "-ffunction-sections", "-fdata-sections",
    "-DSGNANO_AUDIO_ASM_TEST", "-DSGNANO_ASM_TEST_ARM",
    "-I" + SRC, "-I" + STUBS,
]


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, **kw)


def build_host(exe):
    cmd = [CC] + COMMON_C + [
        "-DSGNANO_AUDIO_ASM=0",
        HARNESS, STUBS_C,
        os.path.join(SRC, "audio/sndmgr.c"),
        os.path.join(SRC, "audio/audio_poll.c"),
        "-Wl,--gc-sections",
        "-lm", "-o", exe,
    ]
    run(cmd)


def build_arm(exe):
    cmd = [ARM_CC] + ARM_FLAGS + [
        "-DSGNANO_AUDIO_ASM=1",
        HARNESS, STUBS_C,
        os.path.join(SRC, "audio/sndmgr.c"),
        os.path.join(SRC, "audio/sndmgr_tick.S"),
        os.path.join(SRC, "audio/audio_poll.S"),
        "-nostdlib", "-Wl,--gc-sections", "-Wl,-Ttext=0x10000", "-Wl,-e,_start",
        "-lgcc", "-o", exe,
    ]
    run(cmd)


def first_diff(a, b):
    n = min(len(a), len(b))
    i = next((k for k in range(n) if a[k] != b[k]), n)
    return i


def func_size(path, name):
    """name と、GCC が分割した name.part.N の大きさを足す。"""
    out = run([ARM_NM, "-S", path], capture_output=True, text=True).stdout
    total = 0
    for line in out.splitlines():
        f = line.split()
        if len(f) >= 3 and (f[-1] == name or f[-1].startswith(name + ".")):
            total += int(f[1], 16)
    return total or None


def main():
    missing = [x for x in (ARM_CC, QEMU) if not shutil.which(x)]
    if missing:
        print("SKIP: %s が見つからない（実機は使わない試験）" % ", ".join(missing))
        return 0
    tmp = tempfile.mkdtemp(prefix="audioasm_")
    c_exe = os.path.join(tmp, "audioasm_c")
    a_exe = os.path.join(tmp, "audioasm_asm.elf")
    print("build: C (host) ...")
    build_host(c_exe)
    print("build: asm (arm-none-eabi-gcc) ...")
    build_arm(a_exe)

    print("run: C ...")
    c = run([c_exe], capture_output=True).stdout
    print("run: asm (qemu-arm-static) ...")
    a = run([QEMU, a_exe], capture_output=True).stdout

    if c != a:
        d = first_diff(c, a)
        print("NG: C と asm の出力が違う（%d バイト目、C %d / asm %d バイト）" % (d, len(c), len(a)))
        w = d // 4
        print("  C  :", " ".join("%08x" % int.from_bytes(c[(w + k) * 4:(w + k) * 4 + 4], "little")
                                  for k in range(-4, 5) if 0 <= w + k < len(c) // 4))
        print("  asm:", " ".join("%08x" % int.from_bytes(a[(w + k) * 4:(w + k) * 4 + 4], "little")
                                  for k in range(-4, 5) if 0 <= w + k < len(a) // 4))
        return 1

    print("OK: C と asm の出力 %d バイトが一致（%d ワード）" % (len(c), len(c) // 4))

    # 参考の大きさ（関数単位。.text 全体ではない）
    c_obj = os.path.join(tmp, "sndmgr_c.o")
    p_obj = os.path.join(tmp, "audio_c.o")
    run([ARM_CC] + ARM_FLAGS + ["-DSGNANO_AUDIO_ASM=0", "-c",
                                os.path.join(SRC, "audio/sndmgr.c"), "-o", c_obj])
    run([ARM_CC] + ARM_FLAGS + ["-DSGNANO_AUDIO_ASM=0", "-c",
                                os.path.join(SRC, "audio/audio_poll.c"), "-o", p_obj])
    s_tick = func_size(a_exe, "snd_tick_isr")
    s_poll = func_size(a_exe, "audio_poll_fifo")
    c_tick = func_size(c_obj, "snd_tick_isr")
    c_poll = func_size(p_obj, "audio_poll_fifo")
    print("size: snd_tick_isr   C(現在) %s B -> asm %s B" % (c_tick, s_tick))
    print("size: audio_poll_fifo C(現在) %s B -> asm %s B" % (c_poll, s_poll))
    return 0


if __name__ == "__main__":
    sys.exit(main())
