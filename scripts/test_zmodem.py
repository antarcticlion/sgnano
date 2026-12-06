#!/usr/bin/env python3
# ZMODEM（src/filer/zmodem.c）のホスト試験（2026-10-16）。lrzsz の sz / rz（scripts/fetch_lrzsz.sh で build_tools/lrzsz に取る）を
# 擬似端末につないで（scripts/host_zm/zmtest.c）、受け取り・送りの中身を元と比べる。誤りを混ぜた場合（ビットの反転・落ち）も。
#   使い方: python3 scripts/test_zmodem.py
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LRZSZ = os.path.join(ROOT, "build_tools", "lrzsz", "root", "usr", "bin")
fails = 0


def check(name, ok, extra=""):
    global fails
    print("%-48s %s %s" % (name, "OK" if ok else "NG", extra))
    if not ok: fails += 1


def main():
    if not os.path.exists(os.path.join(LRZSZ, "sz")):
        r = subprocess.run([os.path.join(ROOT, "scripts", "fetch_lrzsz.sh")])
        if r.returncode: print("lrzsz is not available"); return 1
    tmp = tempfile.mkdtemp(prefix="zmtest_")
    exe = os.path.join(tmp, "zmtest")
    r = subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe,
                        os.path.join(ROOT, "scripts", "host_zm", "zmtest.c"), os.path.join(ROOT, "src", "filer", "zmodem.c")])
    if r.returncode: print("build failed"); return 1
    files = {}
    def mk(name, data):
        p = os.path.join(tmp, name)
        open(p, "wb").write(data)
        files[name] = data
        return p
    big = mk("big.bin", os.urandom(300000))
    # 逃がす文字（ZDLE・XON・XOFF・CR・0x7F・0xFF）だけでできたもの
    esc = mk("escape.bin", bytes([0x18, 0x11, 0x13, 0x91, 0x93, 0x10, 0x90, 0x0D, 0x8D, 0x7F, 0xFF, ord('*')]) * 3000)
    empty = mk("empty.txt", b"")
    small = mk("small name.txt", b"hello, sgnano\n")

    def recv(label, paths, rxbuf=4096, err=0):
        out = tempfile.mkdtemp(dir=tmp)
        cmd = "%s/sz -b %s 2>/dev/null" % (LRZSZ, " ".join("'%s'" % p for p in paths))
        r = subprocess.run([exe, "recv", out, str(rxbuf), str(err)], env=dict(os.environ, ZMT_CMD=cmd),
                           stderr=subprocess.PIPE, timeout=300)
        ok = r.returncode == 0
        for p in paths:
            n = os.path.basename(p)
            q = os.path.join(out, n)
            ok = ok and os.path.exists(q) and open(q, "rb").read() == files[n]
        tail = r.stderr.decode(errors="replace").strip().splitlines()[-1] if r.stderr else ""
        check(label, ok, tail[tail.find("receive:"):] if "receive:" in tail else tail)

    def send(label, path, err=0):
        out = tempfile.mkdtemp(dir=tmp)
        cmd = "%s/rz -b -y 2>/dev/null" % LRZSZ
        r = subprocess.run([exe, "send", path, str(err)], env=dict(os.environ, ZMT_CMD=cmd, ZMT_CWD=out),
                           stderr=subprocess.PIPE, timeout=300)
        n = os.path.basename(path)
        q = os.path.join(out, n)
        ok = r.returncode == 0 and os.path.exists(q) and open(q, "rb").read() == files[n]
        tail = r.stderr.decode(errors="replace").strip().splitlines()[-1] if r.stderr else ""
        check(label, ok, tail[tail.find("send:"):] if "send:" in tail else tail)

    recv("receive 300KB (receiver buffer 4096)", [big])
    recv("receive 300KB (no receiver buffer: streaming)", [big], rxbuf=0)
    recv("receive the escape characters", [esc])
    recv("receive 3 files (one empty, one with a space)", [small, empty, big])
    recv("receive 300KB, 1 error / 3000 bytes", [big], err=3000)
    recv("receive 300KB, 1 error / 800 bytes", [big], err=800)
    send("send 300KB", big)
    send("send the escape characters", esc)
    send("send an empty file", empty)
    send("send a name with a space", small)
    send("send 300KB, 1 error / 3000 bytes", big, err=3000)
    print("zmodem: %s" % ("OK" if not fails else "NG"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
