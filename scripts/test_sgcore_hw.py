#!/usr/bin/env python3
"""sgcore（ヘッドレス構成）を実機のシリアルで試す。説明は docs/notes/sgcore.md。

使い方: scripts/test_sgcore_hw.py /dev/ttyACM1 [--no-psram] [--long]
S:/sgtest だけを使い、終わったら消す。相手の端末のふりをして、大きさの問い合わせ
（ESC [ 6 n）に答え、出力を 80x24 の小さな端末の模型に通して行の編集も確かめる。
"""
import os
import re
import select
import sys
import termios
import time
import tty

COLS, ROWS = 80, 24


class Screen:
    """行の編集の確かめに要るだけの端末の模型（幅 2 の字・折り返し待ち）。"""

    def __init__(self):
        self.c = [[" "] * COLS for _ in range(ROWS)]
        self.y, self.x, self.pend = 0, 0, False
        self.st, self.arg = 0, ""

    def nl(self):
        if self.y == ROWS - 1:
            self.c.pop(0)
            self.c.append([" "] * COLS)
        else:
            self.y += 1

    def put(self, ch):
        w = 2 if ord(ch) >= 0x1100 else 1
        if self.pend or self.x + w > COLS:
            self.x, self.pend = 0, False
            self.nl()
        self.c[self.y][self.x] = ch
        if w == 2:
            self.c[self.y][self.x + 1] = ""
        self.x += w
        if self.x >= COLS:
            self.x, self.pend = COLS - 1, True

    def csi(self, f):
        p = [int(v) if v.isdigit() else 0 for v in self.arg.split(";")]
        n = max(p[0], 1)
        if f == "A":
            self.y = max(self.y - n, 0)
        elif f == "B":
            self.y = min(self.y + n, ROWS - 1)
        elif f == "C":
            self.x = min(self.x + n, COLS - 1)
        elif f == "H":
            self.y = min(n, ROWS) - 1
            self.x = min(max(p[1], 1), COLS) - 1 if len(p) > 1 else 0
        elif f == "J":
            first = 0 if p[0] == 2 else self.y + 1
            if p[0] != 2:
                self.c[self.y][self.x:] = [" "] * (COLS - self.x)
            for r in range(first, ROWS):
                self.c[r] = [" "] * COLS
        self.pend = False

    def feed(self, s):
        for ch in s:
            if self.st == 1:
                self.st = 2 if ch == "[" else 0
                self.arg = ""
            elif self.st == 2:
                if "@" <= ch <= "~":
                    self.st = 0
                    if not self.arg.startswith("?"):
                        self.csi(ch)
                else:
                    self.arg += ch
            elif ch == "\x1b":
                self.st = 1
            elif ch == "\r":
                self.x, self.pend = 0, False
            elif ch == "\n":
                self.nl()
                self.pend = False
            elif ch >= " ":
                self.put(ch)

    def row(self, y):
        return "".join(self.c[y]).rstrip()


class Board:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        a = termios.tcgetattr(self.fd)
        a[4] = a[5] = termios.B921600
        a[2] |= termios.CLOCAL
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.scr = Screen()

    def read(self, until=None, limit=20.0, quiet=0.4):
        out, end, last = b"", time.time() + limit, time.time()
        while time.time() < end:
            if select.select([self.fd], [], [], 0.05)[0]:
                d = os.read(self.fd, 4096)
                out += d
                last = time.time()
                if b"\x1b[6n" in d:
                    os.write(self.fd, b"\x1b[%d;%dR" % (ROWS, COLS))
            elif until is None and time.time() - last > quiet:
                break
            if until is not None and re.search(until, out):
                break
        s = out.decode("utf-8", "replace")
        self.scr.feed(s)
        return s

    def keys(self, s, **kw):
        os.write(self.fd, s.encode() if isinstance(s, str) else s)
        return self.read(**kw)

    def cmd(self, line, limit=12.0):
        """1 行を走らせて、出力だけを返す（終わりは印の echo で見る）。"""
        self.n = getattr(self, "n", 0) + 1
        mark = "=%d=" % self.n
        os.write(self.fd, (line + "; echo =\"%d\"=\r" % self.n).encode())
        s = self.read(until=("\r\n" + mark).encode() + b"\r\n[^\r\n]*% ",
                      limit=limit)
        s = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[78]", "", s)
        s = s.replace("\r", "")
        body = s.split(mark)[0] if mark in s else "TIMEOUT " + s
        return body.split('"=\n', 1)[-1].strip("\n")


ok = ng = 0


def check(name, cond, got=""):
    global ok, ng
    if cond:
        ok += 1
    else:
        ng += 1
    print(("ok  " if cond else "NG  ") + name + ("" if cond else ": %r" % (got,)))


def main():
    b = Board(sys.argv[1])
    no_ps = "--no-psram" in sys.argv
    b.keys("\x03\x15\r")
    s = b.cmd("board")
    check("board", "2 cores" in s and "free pins" in s, s)
    check("psram", ("PSRAM     none" in s) == no_ps, s)
    s = b.cmd("ps")
    check("both cores are idle-capable", s.count("idle") == 2, s)

    b.cmd("rm -rf S:/sgtest")
    s = b.cmd("mkdir S:/sgtest; cd S:/sgtest; pwd")
    check("mkdir", s == "S:/sgtest", s)
    b.cmd('echo "one two" > a.txt; echo three >> a.txt')
    s = b.cmd("cat a.txt")
    check("write / append / read", s == "one two\nthree", s)
    s = b.cmd("cat a.txt | sort | wc -l")
    check("pipe", s.split()[:1] == ["2"], s)
    # 倍々にして、書いて読む（クラスタを何枚もまたぐ）
    b.cmd("cp a.txt d0")
    k = 12 if not no_ps else 10
    t = time.time()
    for i in range(k):
        b.cmd("cat d%d d%d > d%d" % (i, i, i + 1))
    size = 14 << k
    s = b.cmd("ls -l d%d" % k)
    check("grow to %d bytes" % size, str(size) in s, s)
    print("    %.1f s" % (time.time() - t))
    t = time.time()
    s = b.cmd("cp d%d e; sort -u e" % k)
    check("copy and read back", s == "one two\nthree", s)
    print("    %.1f s" % (time.time() - t))
    s = b.cmd("mv e 長い名前のファイル.txt; ls")
    check("long Japanese name", "長い名前のファイル.txt" in s, s)
    s = b.cmd("cat nothing")
    check("missing file", "No such file" in s, s)
    s = b.keys("repeat 3 echo x\r")
    check("repeat", "\r\nx\r\nx\r\nx\r\n" in s, s)
    b.keys("foreach i (1 2 3)\recho n$i\r")
    s = b.keys("end\r")
    check("foreach", "\r\nn1\r\nn2\r\nn3\r\n" in s, s)
    many = " ".join("f%d" % i for i in range(60))
    b.cmd("touch " + many, limit=60)
    s = b.cmd("ls f* | wc -l")
    check("60 files in a folder", s.split()[:1] == ["60"], s)
    s = b.cmd("fsck")
    check("fsck", " 0 problems" in s, s)

    # ---- 行の編集: 折り返し・全角・途中への挿入・行の頭へ ----
    b.keys("clear\r")
    line = "echo " + "0123456789" * 9 + "日本語"
    b.keys(line)
    b.keys("\x01")  # Ctrl-A
    b.keys("#" * 3)
    want = "S:/sgtest% ###" + line
    rows = [b.scr.row(y) for y in range(ROWS)]
    check("edit a wrapped line", "".join(rows).startswith(want), rows[:4])
    b.keys("\x05\x15")
    rows = [b.scr.row(y) for y in range(ROWS)]
    check("Ctrl-U clears both rows",
          rows[0] == "S:/sgtest%" and not any(rows[1:]), rows[:4])
    # 画面のいちばん下で折り返しても同じ
    b.keys("\r" * 30)
    b.keys(line)
    b.keys("\x1b[D" * 3 + "x")
    rows = [b.scr.row(y) for y in range(ROWS)]
    check("edit at the bottom", "".join(rows[-2:]).endswith("9x日本語"),
          rows[-3:])
    b.keys("\x03")
    s = b.keys("\x1b[A\x1b[A")  # 履歴
    b.keys("\x15")
    s = b.keys("ech\t") + b.keys("hi\r")
    check("Tab completion", "\r\nhi\r\n" in s, s)

    # ---- 表示の切り替え ----
    s = b.keys("\x1d")
    check("Ctrl-] in the shell does nothing", s == "", s)
    s = b.keys("\x1b")
    check("Ctrl-[ shows the log", "debug log" in s and "[fatwr]" in s, s)
    s = b.keys("ls\r")
    check("the shell gets no key meanwhile", "d0" not in s, s)
    b.keys("\x1b")
    s = b.keys("\x1b[A\x1bOc\x1b[1;5c")
    check("escape sequences do nothing in the log", s == "", s)
    s = b.keys("\x1d")
    check("Ctrl-] goes back", "\x1b[?1049l" in s, s)
    b.keys("\x15")
    # ログを見ている間のシェルの出力は捨てずに待つ
    os.write(b.fd, b"sleep 1; echo kept\r")
    time.sleep(0.3)
    b.keys("\x1b")
    time.sleep(1.2)
    s = b.keys("\x1d", quiet=1.0)
    check("output waits for the shell view", "kept\r\n" in s, s)
    s = b.cmd("echo alive")
    check("alive", s == "alive", s)
    os.write(b.fd, b"sleep 30\r")
    time.sleep(0.5)
    t = time.time()
    b.keys("\x03", until=b"% ", limit=5)
    check("Ctrl-C stops a command", time.time() - t < 3)

    # ---- 書きながらの受け取り（消去の 45ms の間に届いた字を落とさない）----
    b.cmd("sleep 0")
    os.write(b.fd, b"cp d%d g; cp d%d h\r" % (k, k))
    time.sleep(0.3)
    typed = "echo " + "abcdefghij" * 20
    for i in range(0, len(typed), 5):
        os.write(b.fd, typed[i:i + 5].encode())
        time.sleep(0.01)
    s = b.keys("\r", until=b"j\r\n[^\r\n]*% ", limit=30)
    check("keys typed while S: is written",
          ("\r\n" + "abcdefghij" * 20 + "\r\n") in s, s[-300:])

    # ---- 再起動をまたいで残る ----
    os.write(b.fd, b"reboot\r")
    s = b.read(until=b"S:/% ", limit=15)
    check("reboot", "sgsh 1.0" in s, s)
    s = b.cmd("sort -u S:/sgtest/g; cat S:/sgtest/a.txt")
    check("files are kept", s == "one two\nthree\none two\nthree", s)
    s = b.keys("\x1b[A\x1b[A")
    check("history is kept", "reboot" in s, s)
    b.keys("\x15")
    if "--long" in sys.argv:
        for i in range(20):
            b.cmd("cp S:/sgtest/d%d S:/sgtest/x%d; rm S:/sgtest/x%d"
                  % (k - 2, i, i))
    b.cmd("cd S:/; rm -rf S:/sgtest", limit=60)
    s = b.cmd("fsck")
    check("fsck after cleaning", " 0 problems" in s, s)
    s = b.cmd("ps")
    print(s)
    s = b.cmd("dmesg")
    check("no errors in the log",
          not re.search(r"STOP|FAULT|broken|PANIC|cannot", s), s)
    print("%d OK / %d NG" % (ok, ng))
    return 1 if ng else 0


if __name__ == "__main__":
    sys.exit(main())
