#!/usr/bin/env python3
"""sgcore のファイル転送（rz / sz と遠隔コマンド）を実機で試す。docs/notes/sgcore.md

使い方: scripts/test_sgcore_zm.py /dev/ttyACMn     S:/zmtest だけを使い、終わったら消す
"""
import os
import random
import subprocess
import sys
import tempfile
import time

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ["SGNANO_TTY"] = sys.argv[1]
import zm  # noqa: E402  （TTY を決めてから読み込む）

ok = ng = 0


def check(name, cond, got=""):
    global ok, ng
    ok, ng = ok + bool(cond), ng + (not cond)
    print(("ok  " if cond else "NG  ") + name +
          ("" if cond else ": %r" % (got,)), flush=True)


def shell(ser, line, until, seconds=15.0):
    ser.reset_input_buffer()
    ser.write(line.encode() + b"\r")
    buf, end = b"", time.time() + seconds
    while time.time() < end and until not in buf:
        b = ser.read(512)
        if b"\x1b[6n" in b:
            ser.write(b"\x1b[24;80R")
        buf += b
    return buf


def run_rz_sz(ser, args, cwd):
    """lrzsz をこの口の上で走らせる（zm.py の transfer と同じ形）"""
    import fcntl
    fd = ser.fileno()
    fl = fcntl.fcntl(fd, fcntl.F_GETFL)
    fcntl.fcntl(fd, fcntl.F_SETFL, fl & ~os.O_NONBLOCK)
    try:
        return subprocess.run(args, stdin=fd, stdout=fd, cwd=cwd, timeout=60,
                              stderr=subprocess.DEVNULL).returncode
    finally:
        fcntl.fcntl(fd, fcntl.F_SETFL, fl)


def main():
    rnd = random.Random(1)
    tmp = tempfile.mkdtemp(prefix="sgcore_zm_")
    up, down = os.path.join(tmp, "up"), os.path.join(tmp, "down")
    os.mkdir(up)
    os.mkdir(down)
    data = {"big.bin": rnd.randbytes(700001), "empty.txt": b"",
            "one.bin": b"\x18", "日本語の名前.txt": "こんにちは\n".encode(),
            # 逃がす字ばかり（ZDLE・XON / XOFF・CR）と、ちょうど 4KB
            "esc.bin": bytes([0x18, 0x11, 0x13, 0x0D, 0x10, 0x8D, 0xFF]) * 3000,
            "page.bin": rnd.randbytes(4096)}
    for n, d in data.items():
        with open(os.path.join(up, n), "wb") as f:
            f.write(d)
    os.utime(os.path.join(up, "one.bin"), (1700000000, 1700000000))
    ser = serial.Serial(zm.TTY, zm.BAUD, timeout=0.05)
    cmd = lambda s: zm.remote_cmd(ser, s, 10.0)
    ser.write(b"\x1d\x03\x15\r")
    time.sleep(0.5)
    check("BOARD says sgcore", zm.is_sgcore(ser))
    for n in data:
        cmd("DEL S:/zmtest/" + n)
    cmd("DEL S:/zmtest")
    check("MKDIR", "OK\tMKDIR" in (cmd("MKDIR S:/zmtest") or ""))
    paths = [os.path.join(up, n) for n in data]
    t = time.time()
    check("put 6 files", zm.put_files(ser, paths, "S:/zmtest") == 0)
    t1 = time.time()
    for n in data:
        zm.get_file(ser, "S:/zmtest/" + n, down)
    print("    put %.1f s, get %.1f s" % (t1 - t, time.time() - t1))
    for n, d in data.items():
        p = os.path.join(down, n)
        got = open(p, "rb").read() if os.path.exists(p) else None
        check("round trip " + n, got == d, None if got is None else len(got))
    s = cmd("STAT S:/zmtest/one.bin") or ""
    check("the date is kept", "\t1700000000\t" in s, s)
    s = cmd("REN S:/zmtest/one.bin\tpage.bin") or ""
    check("REN does not replace", s.startswith("@SG\tERR"), s)
    s = cmd("STAT S:/zmtest/none") or ""
    check("STAT of a missing file", s.startswith("@SG\tERR\t1"), s)
    check("ZPUT to a missing folder is refused",
          not zm.start_remote(ser, "ZPUT", "S:/nowhere")[0])

    # ---- シェルの rz / sz を、ふつうの端末ソフトの形で ----
    s = shell(ser, "cd S:/zmtest; rz", b"**\x18B01")
    rc = run_rz_sz(ser, [zm.tool("sz"), "-b", paths[5]], up)
    s = shell(ser, "", b"received") + shell(ser, "echo st=$status", b"st=0")
    check("rz", rc == 0 and b"st=0" in s, (rc, s))
    for f in os.listdir(down):
        os.remove(os.path.join(down, f))
    shell(ser, "sz esc.bin", b"**\x18B00")
    rc = run_rz_sz(ser, [zm.tool("rz"), "-b", "-y"], down)
    p = os.path.join(down, "esc.bin")
    check("sz", rc == 0 and os.path.exists(p) and
          open(p, "rb").read() == data["esc.bin"], rc)
    time.sleep(0.5)
    s = shell(ser, "sz nothing", b"% ", 3)
    check("sz of a missing file", b"No such file" in s, s)
    shell(ser, "rz", b"**\x18B01")
    s = shell(ser, "\x03", b"stopped", 5)
    check("Ctrl-C stops a waiting rz", b"stopped" in s, s)
    time.sleep(0.5)

    # ---- 途中で切れても、前からあるファイルは元のまま ----
    shell(ser, "rz", b"**\x18B01")
    with open(os.path.join(up, "page.bin"), "wb") as f:
        f.write(rnd.randbytes(400000))
    import fcntl
    fl = fcntl.fcntl(ser.fileno(), fcntl.F_GETFL)
    fcntl.fcntl(ser.fileno(), fcntl.F_SETFL, fl & ~os.O_NONBLOCK)
    pr = subprocess.Popen([zm.tool("sz"), "-b", paths[5]], cwd=up,
                          stdin=ser.fileno(), stdout=ser.fileno(),
                          stderr=subprocess.DEVNULL)
    time.sleep(2.5)
    pr.kill()  # この試しが始めた sz だけ
    pr.wait()
    fcntl.fcntl(ser.fileno(), fcntl.F_SETFL, fl)
    ser.write(b"\x18" * 10)  # 端末の「中止」
    time.sleep(0.5)
    ser.write(b"\x18" * 10)
    shell(ser, "", b"% ", 5)
    s = shell(ser, "ls -l page.bin", b"page.bin\r\n", 5)
    s = cmd("STAT S:/zmtest/page.bin") or ""
    check("an interrupted transfer keeps the old file", "\t4096\t" in s, s)
    with open(os.path.join(up, "huge.bin"), "wb") as f:
        f.truncate(17 * 1024 * 1024)
    rc = zm.transfer(ser, "put", [os.path.join(up, "huge.bin")],
                     "S:/zmtest", None, None)
    check("a file larger than S: is refused", rc != 0, rc)

    for n in data:
        cmd("DEL S:/zmtest/" + n)
    s = cmd("DEL S:/zmtest") or ""
    check("nothing is left", "OK\tDEL" in s, s)
    s = shell(ser, "cd S:/; fsck", b"problems", 10)
    check("fsck", b" 0 problems" in s, s)
    subprocess.run(["rm", "-r", tmp], check=True)
    print("%d OK / %d NG" % (ok, ng))
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
