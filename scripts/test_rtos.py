#!/usr/bin/env python3
"""M33BEATOS（src/rtos/）の試し（2026-10-17）。

1. ホストの模擬器（scripts/host_rtos/）: カーネルの論理を ucontext と仮想の時計で。場面ごとの順番・時刻と、乱数で混ぜた操作の
   不変の条件（列・ビットの表・貸し出し・プリエンプションを許可する優先度上限）。ASan / UBSan つき
2. QEMU mps2-an505（scripts/qemu_rtos/）: 本物の PendSV・SVC・UsageFault・浮動小数点の遅延保存・PSPLIM・アラームの割り込み。
   QEMU は build_tools/qemu に取り出したもの（無ければ apt-get download で取り出す。root は要らない）。
   arm-none-eabi-gcc が無い・QEMU を取り出せないときは、その段を飛ばしたと出す（失敗にはしない）
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RTOS = os.path.join(ROOT, "src", "rtos")
QDIR = os.path.join(ROOT, "build_tools", "qemu")
QPKGS = ["qemu-system-arm", "libpmem1", "librdmacm1", "libibverbs1", "liburing2", "libaio1", "libndctl6", "libdaxctl1"]


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **kw)


def host(tmp):
    exe = os.path.join(tmp, "rtos_host")
    d = os.path.join(ROOT, "scripts", "host_rtos")
    r = run(["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
             "-I", RTOS, "-o", exe, os.path.join(d, "test_kernel.c"), os.path.join(d, "port_host.c")])
    if r.returncode:
        print(r.stdout); return False
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")
    r = run([exe], env=env, timeout=900)
    out = "\n".join(l for l in r.stdout.splitlines() if "WARNING: ASan" not in l)
    print(out)
    if r.returncode != 0 or "NG" in out:
        return False
    # sgnano の core1 のタスクの取り合い（2026-10-23、test_tasks.c）。仮想の時計で数十秒ぶん回すので ASan は付けない（付けると 10 倍以上遅い）
    exe2 = os.path.join(tmp, "tasks_host")
    r = run(["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", RTOS, "-o", exe2,
             os.path.join(d, "test_tasks.c"), os.path.join(d, "port_host.c")])
    if r.returncode:
        print(r.stdout); return False
    r = run([exe2], timeout=900)
    print(r.stdout)
    return r.returncode == 0 and "NG" not in r.stdout


def qemu_bin():
    q = os.path.join(QDIR, "root", "usr", "bin", "qemu-system-arm")
    if os.path.exists(q):
        return q
    if not shutil.which("apt-get") or not shutil.which("dpkg-deb"):
        return None
    os.makedirs(QDIR, exist_ok=True)
    if run(["apt-get", "download"] + QPKGS, cwd=QDIR).returncode:
        return None
    for f in os.listdir(QDIR):
        if f.endswith(".deb"):
            run(["dpkg-deb", "-x", f, "root"], cwd=QDIR)
    return q if os.path.exists(q) else None


def qemu(tmp):
    gcc = shutil.which("arm-none-eabi-gcc")
    q = qemu_bin()
    if not gcc or not q:
        print("  -- QEMU stage skipped (%s)" % ("no arm-none-eabi-gcc" if not gcc else "no qemu-system-arm"))
        return True
    d = os.path.join(ROOT, "scripts", "qemu_rtos")
    elf = os.path.join(tmp, "m33test.elf")
    r = run([gcc, "-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16", "-O2", "-g", "-ffunction-sections",
             "-Wall", "-Wextra", "-Werror", "-DMB_HAS_DCP=0", "-I", RTOS, "-nostartfiles", "--specs=nosys.specs",
             "-T", os.path.join(d, "an505.ld"), "-o", elf,
             os.path.join(d, "port_an505.c"), os.path.join(d, "test_m33.c"),
             os.path.join(RTOS, "mb_kernel.c"), os.path.join(RTOS, "mb_port_m33.c"), os.path.join(RTOS, "mb_port_m33.S")])
    if r.returncode:
        print(r.stdout); return False
    lib = os.path.join(QDIR, "root", "usr", "lib", "x86_64-linux-gnu") + ":" + os.path.join(QDIR, "root", "lib", "x86_64-linux-gnu")
    env = dict(os.environ, LD_LIBRARY_PATH=lib)
    # -icount: 時計を命令の数に結び付ける（ホストの忙しさで QEMU の時計が飛ばないように。起きる遅れを測れる）
    r = run([q, "-machine", "mps2-an505", "-cpu", "cortex-m33", "-nographic", "-semihosting", "-icount", "shift=3,sleep=off",
             "-kernel", elf], env=env, timeout=300)
    print(r.stdout)
    return r.returncode == 0 and "m33 port: OK" in r.stdout and "NG" not in r.stdout


def main():
    with tempfile.TemporaryDirectory() as tmp:
        print("== host simulator")
        ok1 = host(tmp)
        print("== QEMU mps2-an505 (Cortex-M33)")
        ok2 = qemu(tmp)
    print("rtos: %s" % ("OK" if ok1 and ok2 else "NG"))
    return 0 if ok1 and ok2 else 1


if __name__ == "__main__":
    sys.exit(main())
