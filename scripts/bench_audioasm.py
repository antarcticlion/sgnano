#!/usr/bin/env python3
"""snd_tick_isr / audio_poll_fifo の命令数を C 版と asm 版で比べる（2026-11-19、fix/audioasm）。

scripts/host_audioasm/bench.c を C 版と asm 版で組み、qemu-arm-static の
-singlestep -d exec でゲストの命令を 1 命令 1 行で出して数える。
BENCH_N=0 の起動ぶんを引いて、tick 1 回あたりの命令数にする。
実機のサイクル数ではない（分岐予測・フラッシュ・DMA の待ちは入らない）。
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST = os.path.join(ROOT, "scripts/host_audioasm")
STUBS = os.path.join(HOST, "stubs")
SRC = os.path.join(ROOT, "src")
ARM_CC = os.environ.get("ARM_CC", "arm-none-eabi-gcc")
QEMU = os.environ.get("QEMU_ARM", "qemu-arm-static")
N = int(os.environ.get("BENCH_N", "1000"))

FLAGS = [
    "-mcpu=cortex-m33", "-mthumb", "-march=armv8-m.main+fp+dsp",
    "-mfloat-abi=softfp", "-mcmse",
    "-O3", "-g", "-ffreestanding", "-fno-builtin",
    "-ffunction-sections", "-fdata-sections",
    "-DSGNANO_AUDIO_ASM_TEST", "-DSGNANO_ASM_TEST_ARM",
    "-I" + SRC, "-I" + STUBS,
]


def build(kind, n, switch, out):
    cmd = [ARM_CC] + FLAGS + [
        "-DSGNANO_AUDIO_ASM=%d" % (1 if kind == "asm" else 0),
        "-DBENCH_N=%d" % n, "-DBENCH_SWITCH=%d" % switch,
        os.path.join(HOST, "bench.c"), os.path.join(HOST, "audio_stubs.c"),
        os.path.join(SRC, "audio/sndmgr.c"),
    ]
    if kind == "asm":
        cmd += [os.path.join(SRC, "audio/sndmgr_tick.S"), os.path.join(SRC, "audio/audio_poll.S")]
    else:
        cmd += [os.path.join(SRC, "audio/audio_poll.c")]
    cmd += ["-nostdlib", "-Wl,--gc-sections", "-Wl,-Ttext=0x10000", "-Wl,-e,_start"]
    cmd += ["-lgcc", "-o", out]
    subprocess.run(cmd, check=True)


def count(exe):
    r = subprocess.run([QEMU, "-singlestep", "-d", "exec", exe],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True)
    return r.stderr.count(b"\n")


def main():
    if not shutil.which(ARM_CC) or not shutil.which(QEMU):
        print("SKIP: arm-none-eabi-gcc か qemu-arm-static が無い")
        return 0
    tmp = tempfile.mkdtemp(prefix="audiobench_")
    print("tick 1 回あたりのゲスト命令数（qemu-arm-static -singlestep。起動ぶんは引いた）")
    for switch, label in ((0, "steady（音色・音量とも変えない）"), (2, "switch（左右別の波形を作り直す）")):
        row = {}
        for kind in ("c", "asm"):
            exe0 = os.path.join(tmp, "%s_%d_0.elf" % (kind, switch))
            exeN = os.path.join(tmp, "%s_%d_%d.elf" % (kind, switch, N))
            build(kind, 0, switch, exe0)
            build(kind, N, switch, exeN)
            row[kind] = (count(exeN) - count(exe0)) / N
        print("  %-34s C %8.1f  asm %8.1f  (%.2fx)" %
              (label, row["c"], row["asm"], row["c"] / row["asm"] if row["asm"] else 0))
    return 0


if __name__ == "__main__":
    sys.exit(main())
