#!/usr/bin/env python3
"""pc98emu（386SX / EGC / YM2608B / PC-98 HLE BIOS）のホスト単体テスト。"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "host_pc98emu_test")


def main() -> int:
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    cmd = [
        "gcc",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-std=c11",
        f"-I{os.path.join(ROOT, 'apps', 'pc98emu')}",
        f"-I{os.path.join(ROOT, 'apps', 'lib', 'cpu')}",
        f"-I{os.path.join(ROOT, 'src', 'audio', 'music')}",
        f"-I{os.path.join(ROOT, 'src', 'sgx')}",
        f"-I{os.path.join(ROOT, 'sdk', 'sgx', 'include')}",
        os.path.join(ROOT, "apps", "lib", "cpu", "cpu386.c"),
        os.path.join(ROOT, "apps", "pc98emu", "egc.c"),
        os.path.join(ROOT, "apps", "pc98emu", "opna.c"),
        os.path.join(ROOT, "apps", "pc98emu", "opna_synth.c"),
        os.path.join(ROOT, "apps", "pc98emu", "disk98.c"),
        os.path.join(ROOT, "apps", "pc98emu", "cfg98.c"),
        os.path.join(ROOT, "apps", "pc98emu", "netdrv98.c"),
        os.path.join(ROOT, "apps", "pc98emu", "pc98.c"),
        os.path.join(ROOT, "apps", "pc98emu", "bios98.c"),
        os.path.join(ROOT, "src", "sgx", "sgx_file_select.c"),
        os.path.join(ROOT, "scripts", "host_cpu", "test_pc98emu.c"),
        "-o",
        BIN,
        "-lm",
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([BIN], check=False)
    return res.returncode


if __name__ == "__main__":
    sys.exit(main())
