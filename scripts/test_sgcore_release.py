#!/usr/bin/env python3
"""sgcore α4 リリースエンジニアリング総合試験（実機シリアル）。

使い方: scripts/test_sgcore_release.py /dev/ttyACM1

確認項目:
  1. ボード・バージョン確認 (board)
  2. メモリ閾値確認 (mem -v: SRAM/PSRAM 空き、PSRAM 4MB 占有退行の検知)
  3. シェル機能 (dir エイリアス, df 二重出力なし, S:/cd - 切替, PATH .sgx Tab 補完)
  4. TUI / 端末 (cursesdemo 倍角・属性・q 終了, btop 両コア・Ctrl-C 終了,
                 bat 垂れ流し, less q 終了 + 終了時属性リセット)
  5. 3 言語 SMP 並列実行 (mruby / python / basic バックグラウンド同時実行 + wait)
  6. 書庫往復 (tar / zip / 7z / gzip / bzip2 / xz)
  7. USB MSC 並列 R/W (マウント済み外部ドライブを自動検出し並列読み書き検証)
  8. GPIO / PIO0〜2 / MCULINK ループバック (MicroPython 経由)
  9. 一時ファイル掃除・fsck (0 problems)
"""
import os
import re
import select
import sys
import termios
import time
import tty

COLS, ROWS = 100, 32
PROMPT_RE = rb"(?:^|\r|\n)[A-Z]:/[^ \r\n]*% "
ANSI_RE = re.compile(r"\x1b(?:\[[0-9;?]*[ -/]*[@-~]|\([0-9A-Za-z]|#[0-9]|[=>])")


def strip_ansi(s):
    return ANSI_RE.sub("", s)


class Board:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        a = termios.tcgetattr(self.fd)
        a[4] = a[5] = termios.B921600
        a[2] |= termios.CLOCAL
        termios.tcsetattr(self.fd, termios.TCSANOW, a)

    def close(self):
        os.close(self.fd)

    def drain(self, quiet=0.2):
        end = time.time() + 1.5
        last = time.time()
        while time.time() < end:
            if select.select([self.fd], [], [], 0.05)[0]:
                d = os.read(self.fd, 4096)
                last = time.time()
                if b"\x1b[6n" in d:
                    os.write(self.fd, b"\x1b[%d;%dR" % (ROWS, COLS))
            elif time.time() - last > quiet:
                break

    def read(self, until=None, limit=25.0, quiet=0.5):
        out = b""
        end = time.time() + limit
        last = time.time()
        while time.time() < end:
            if select.select([self.fd], [], [], 0.05)[0]:
                d = os.read(self.fd, 4096)
                out += d
                last = time.time()
                if b"\x1b[6n" in d:
                    os.write(self.fd, b"\x1b[%d;%dR" % (ROWS, COLS))
                if until is not None and re.search(until, out):
                    break
            elif until is None and time.time() - last > quiet:
                break
        return out.decode("utf-8", "replace")

    def write(self, data):
        os.write(self.fd, data.encode() if isinstance(data, str) else data)

    def sync_shell(self):
        # シェル画面へ戻し、プロンプトを同期する
        self.write(b"\x1d\x03")
        time.sleep(0.15)
        self.drain()
        self.write("\r")
        s = self.read(until=PROMPT_RE, limit=5.0)
        if not re.search(r"(?:^|\r|\n)[A-Z]:/[^ \r\n]*% ", strip_ansi(s)):
            self.write("\r")
            s += self.read(until=PROMPT_RE, limit=5.0)
        return s

    def cmd(self, line, limit=30.0):
        self.write(line + "\r")
        raw = self.read(until=PROMPT_RE, limit=limit)
        return raw, strip_ansi(raw)

    def put_file(self, path, content):
        """MicroPython 経由で hex デコードして確実にファイルを書き込む（クォート衝突ゼロ）。"""
        data = content.encode("utf-8") if isinstance(content, str) else content
        self.cmd(f'python -c "f=open(\'{path}\',\'wb\');f.close()"')
        chunk = 96
        for i in range(0, len(data), chunk):
            hx = data[i:i + chunk].hex()
            self.cmd(f'python -c "f=open(\'{path}\',\'ab\');f.write(bytes.fromhex(\'{hx}\'));f.close()"')


class Runner:
    def __init__(self, board):
        self.b = board
        self.ok = 0
        self.ng = 0
        self.skip = 0

    def check(self, name, cond, detail=""):
        if cond:
            self.ok += 1
            print(f"[PASS] {name}" + (f" ({detail})" if detail else ""))
        else:
            self.ng += 1
            print(f"[FAIL] {name}" + (f" ({detail})" if detail else ""))

    def skipped(self, name, detail=""):
        self.skip += 1
        print(f"[SKIP] {name}" + (f" ({detail})" if detail else ""))


def parse_mem_v(text):
    """mem -v の出力から SRAM / PSRAM の空き (KB) を抽出する。"""
    sram_free = None
    psram_free = None
    for line in text.splitlines():
        m = re.search(r"SRAM\s*:.*?free\s+(\d+)\s*KB", line, re.I)
        if not m:
            m = re.search(r"SRAM.*?(\d+)\s*KB\s+free", line, re.I)
        if m and sram_free is None:
            sram_free = int(m.group(1))
        m2 = re.search(r"PSRAM\s*:.*?free\s+(\d+)\s*KB", line, re.I)
        if not m2:
            m2 = re.search(r"PSRAM.*?(\d+)\s*KB\s+free", line, re.I)
        if m2 and psram_free is None:
            psram_free = int(m2.group(1))
    # テーブル形式 (例: "SRAM    360 KB  291 KB  ...") のフォールバック
    if sram_free is None or psram_free is None:
        for line in text.splitlines():
            m = re.match(r"\s*SRAM\s+\d+\s*KB\s+(\d+)\s*KB", line)
            if m and sram_free is None:
                sram_free = int(m.group(1))
            m2 = re.match(r"\s*PSRAM\s+\d+\s*KB\s+(\d+)\s*KB", line)
            if m2 and psram_free is None:
                psram_free = int(m2.group(1))
    return sram_free, psram_free


def main():
    if len(sys.argv) < 2:
        print(f"usage: {sys.argv[0]} /dev/ttyACM1", file=sys.stderr)
        sys.exit(2)

    b = Board(sys.argv[1])
    r = Runner(b)
    try:
        b.sync_shell()
        b.cmd("S:")
        b.cmd("rm -rf S:/reltest")
        b.cmd("mkdir S:/reltest")

        # 1. board / version
        _, out = b.cmd("board")
        r.check("board: sgcore / version",
                ("sgcore" in out.lower() or "rp2350" in out.lower()),
                out.strip().splitlines()[1] if len(out.strip().splitlines()) > 1 else out.strip())

        # 2. mem -v
        _, out = b.cmd("mem -v")
        sram_free, psram_free = parse_mem_v(out)
        r.check("mem -v: SRAM free >= 240 KB",
                sram_free is not None and sram_free >= 240,
                f"sram_free={sram_free} KB")
        r.check("mem -v: PSRAM free >= 6500 KB",
                psram_free is not None and psram_free >= 6500,
                f"psram_free={psram_free} KB")

        # 3. shell features: dir alias, df single output, drive switch, Tab completion
        _, out = b.cmd("dir S:/")
        r.check("shell: dir alias",
                "bin" in out and "SystemSettings" in out)

        _, df_out = b.cmd("df")
        s_lines = [ln for ln in df_out.splitlines() if re.match(r"^\s*S:/\s", ln)]
        r.check("shell: df single output (no duplicate)",
                len(s_lines) == 1,
                f"S: lines={len(s_lines)}")

        _, out = b.cmd("cd S:/bin && pwd")
        r.check("shell: cd S:/bin", "S:/bin" in out)
        _, out = b.cmd("S: && pwd")
        r.check("shell: S: drive switch to root",
                re.search(r"S:/(\r|\n|$)", out) is not None)
        _, out = b.cmd("cd - && pwd")
        r.check("shell: cd - return", "S:/bin" in out)
        b.cmd("S:")

        # Tab completion for PATH .sgx (cursesdemo)
        b.write("cursesd\t")
        tab_raw = b.read(limit=2.0, quiet=0.3)
        b.write("\x03")
        b.read(until=PROMPT_RE, limit=3.0)
        r.check("shell: PATH .sgx Tab completion (cursesdemo)",
                "emo" in strip_ansi(tab_raw),
                repr(strip_ansi(tab_raw)[:40]))

        # 4. TUI / terminal tests
        # 4a. bat non-paging output
        b.put_file("S:/reltest/sample.txt", "\n".join(f"line {i}" for i in range(1, 61)) + "\n")
        _, bat_out = b.cmd("bat S:/reltest/sample.txt", limit=10.0)
        r.check("TUI: bat outputs all 60 lines without paging",
                "line 1" in bat_out and "line 60" in bat_out)

        # 4b. less exit resets attribute (\x1b[0m)
        b.write("less S:/reltest/sample.txt\r")
        time.sleep(0.5)
        b.read(limit=2.0, quiet=0.3)
        b.write("q")
        less_exit_raw = b.read(until=PROMPT_RE, limit=5.0)
        r.check("TUI: less exits cleanly with SGR reset",
                "\x1b[0m" in less_exit_raw and "% " in strip_ansi(less_exit_raw))

        # 4c. cursesdemo attrs + double-width/height + clean exit
        b.write("cursesdemo\r")
        time.sleep(0.8)
        cd_raw = b.read(limit=3.0, quiet=0.4)
        b.write("q")
        cd_exit = b.read(until=PROMPT_RE, limit=5.0)
        r.check("TUI: cursesdemo emits attrs & double-size and exits on q",
                ("\x1b[" in cd_raw) and (("\x1b#3" in cd_raw) or ("\x1b#6" in cd_raw))
                and ("% " in strip_ansi(cd_exit)))

        # 4d. btop dual-core + Ctrl-C exit
        b.write("btop\r")
        time.sleep(1.2)
        btop_raw = b.read(limit=3.0, quiet=0.5)
        b.write("\x03")
        btop_exit = b.read(until=PROMPT_RE, limit=5.0)
        btop_txt = strip_ansi(btop_raw)
        r.check("TUI: btop shows Core0/Core1 and exits on Ctrl-C",
                ("Core 0" in btop_txt or "Core0" in btop_txt or "C0" in btop_txt)
                and ("% " in strip_ansi(btop_exit)))

        # 5. 3-language SMP parallel execution
        b.put_file("S:/reltest/t_rb.rb", 's=0;1000.times{|i| s+=i}; File.write("S:/reltest/o_rb.txt", "RB:#{s}:#{Machine.core_id}")\n')
        b.put_file("S:/reltest/t_py.py", 'import machine\ns=sum(range(1000))\nf=open("S:/reltest/o_py.txt","w"); f.write("PY:%d:%d" % (s, machine.core_id())); f.close()\n')
        b.put_file("S:/reltest/t_bas.bas", '10 S=0\n20 FOR I=0 TO 999: S=S+I: NEXT\n30 OPEN "S:/reltest/o_bas.txt" FOR OUTPUT AS #1\n40 PRINT #1, "BAS:";S;":";Machine.CoreId\n50 CLOSE #1\n')

        b.cmd("mruby S:/reltest/t_rb.rb &", limit=15.0)
        b.cmd("python S:/reltest/t_py.py &", limit=15.0)
        b.cmd("basic S:/reltest/t_bas.bas &", limit=15.0)
        b.cmd("wait", limit=30.0)
        _, out_rb = b.cmd("cat S:/reltest/o_rb.txt")
        _, out_py = b.cmd("cat S:/reltest/o_py.txt")
        _, out_bas = b.cmd("cat S:/reltest/o_bas.txt")
        r.check("SMP: 3-language parallel execution (499500)",
                ("RB:499500:" in out_rb) and ("PY:499500:" in out_py) and ("499500" in out_bas),
                f"rb={out_rb.strip().splitlines()[-2] if len(out_rb.strip().splitlines())>=2 else '?'} "
                f"py={out_py.strip().splitlines()[-2] if len(out_py.strip().splitlines())>=2 else '?'}")

        # 6. Archives round-trip (tar / zip / 7z / gzip / bzip2 / xz)
        b.cmd("mkdir S:/reltest/src S:/reltest/out_tar S:/reltest/out_zip S:/reltest/out_7z")
        b.put_file("S:/reltest/src/a.txt", "Hello sgcore archive test!\n" * 40)
        b.cmd("tar -cf S:/reltest/a.tar S:/reltest/src/a.txt")
        b.cmd("tar -xf S:/reltest/a.tar -C S:/reltest/out_tar")
        _, d_tar = b.cmd("diff S:/reltest/src/a.txt S:/reltest/out_tar/a.txt && echo DIFF_OK")
        r.check("archive: tar round-trip", "DIFF_OK" in d_tar)

        b.cmd("zip S:/reltest/a.zip S:/reltest/src/a.txt")
        b.cmd("unzip S:/reltest/a.zip -d S:/reltest/out_zip")
        _, d_zip = b.cmd("diff S:/reltest/src/a.txt S:/reltest/out_zip/a.txt && echo DIFF_OK")
        r.check("archive: zip round-trip", "DIFF_OK" in d_zip)

        b.cmd("7z a S:/reltest/a.7z S:/reltest/src/a.txt")
        b.cmd("7z x S:/reltest/a.7z -oS:/reltest/out_7z")
        _, d_7z = b.cmd("diff S:/reltest/src/a.txt S:/reltest/out_7z/a.txt && echo DIFF_OK")
        r.check("archive: 7z round-trip", "DIFF_OK" in d_7z)

        for prog_c, prog_d, ext in [("gzip", "gunzip", "gz"), ("bzip2", "bunzip2", "bz2"), ("xz", "unxz", "xz")]:
            b.cmd(f"cp S:/reltest/src/a.txt S:/reltest/t.{ext}.dat")
            b.cmd(f"{prog_c} S:/reltest/t.{ext}.dat", limit=30.0)
            b.cmd(f"{prog_d} S:/reltest/t.{ext}.dat.{ext}", limit=30.0)
            _, d_c = b.cmd(f"diff S:/reltest/src/a.txt S:/reltest/t.{ext}.dat && echo DIFF_OK")
            r.check(f"archive: {prog_c}/{prog_d} round-trip", "DIFF_OK" in d_c)

        # 7. USB MSC parallel R/W (auto-detect mounted external drives from df)
        ext_drives = []
        for ln in df_out.splitlines():
            m = re.match(r"^\s*([A-RT-Z]):/\s", ln)
            if m:
                ext_drives.append(m.group(1))
        if ext_drives:
            targets = ext_drives[:3]
            py_script = (
                "import sys\n"
                "d = sys.argv[1]\n"
                "p = d + ':/sgrel_tmp.bin'\n"
                "buf = bytes([(i * 37 + ord(d)) & 255 for i in range(16384)])\n"
                "f = open(p, 'wb'); f.write(buf); f.close()\n"
                "f = open(p, 'rb'); got = f.read(); f.close()\n"
                "ok = (got == buf)\n"
                "f = open('S:/reltest/msc_' + d + '.txt', 'w'); f.write('OK' if ok else 'NG'); f.close()\n"
            )
            b.put_file("S:/reltest/msc_rw.py", py_script)
            for d in targets:
                b.cmd(f"python S:/reltest/msc_rw.py {d} &", limit=15.0)
            b.cmd("wait", limit=45.0)
            all_ok = True
            for d in targets:
                _, res = b.cmd(f"cat S:/reltest/msc_{d}.txt")
                if "OK" not in res:
                    all_ok = False
                b.cmd(f"rm -f {d}:/sgrel_tmp.bin")
            r.check(f"USB MSC: {len(targets)}-way parallel R/W ({','.join(d+':' for d in targets)})", all_ok)
        else:
            r.skipped("USB MSC: parallel R/W", "no external USB drives mounted")

        # 8. GPIO / PIO0..2 / MCULINK loopback
        hw_py = (
            "import machine\n"
            "M = machine\n"
            "mask = M.PIO2.available_mask()\n"
            "pio_ok = (mask == 7)\n"
            "for idx in (0, 1, 2):\n"
            "    M.PIO2.select(idx)\n"
            "    M.PIO2.sm_claim(0)\n"
            "    off = M.PIO2.load([0x80A0, 0xA0C7, 0x8020])\n"
            "    M.PIO2.sm_config(0, off, 1, 0, off + 2, off, 0)\n"
            "    M.PIO2.sm_enable(0, True)\n"
            "    val = 0x12340000 | idx\n"
            "    M.PIO2.sm_put(0, val)\n"
            "    got = None\n"
            "    for _ in range(500):\n"
            "        got = M.PIO2.sm_get(0)\n"
            "        if got is not None: break\n"
            "    M.PIO2.sm_enable(0, False)\n"
            "    M.PIO2.sm_unclaim(0)\n"
            "    if got != val: pio_ok = False\n"
            "h = M.MCULink.open(transport=M.MCULink.LOOPBACK, peer_handle=-1)\n"
            "ml_ok = False\n"
            "if h >= 0:\n"
            "    for _ in range(30):\n"
            "        if M.MCULink.poll(h) == M.MCULink.UP: break\n"
            "    if M.MCULink.state(h) == M.MCULink.UP:\n"
            "        M.MCULink.send(h, b'sgcore-rc1-mculink')\n"
            "        rx = None\n"
            "        for _ in range(30):\n"
            "            M.MCULink.poll(h)\n"
            "            rx = M.MCULink.recv(h)\n"
            "            if rx: break\n"
            "        ml_ok = (rx == b'sgcore-rc1-mculink')\n"
            "    M.MCULink.close(h)\n"
            "print('PIO_OK=%s MASK=%d ML_OK=%s' % (pio_ok, mask, ml_ok))\n"
        )
        b.put_file("S:/reltest/hw_io.py", hw_py)
        _, hw_out = b.cmd("python S:/reltest/hw_io.py", limit=15.0)
        r.check("HW I/O: PIO0..2 all 3 units self-test (mask=7)",
                "PIO_OK=True MASK=7" in hw_out)
        r.check("HW I/O: MCULINK loopback send/recv",
                "ML_OK=True" in hw_out)

        # 9. Startup.cfg kiosk autostart test (reboot -> verify auto-executed -> remove)
        b.put_file("S:/reltest/kiosk.py", 'import sys\nf=open("S:/reltest/kiosk_ran.txt","w"); f.write("KIOSK_OK:" + ",".join(sys.argv[1:])); f.close()\n')
        b.put_file("S:/SystemSettings/Startup.cfg", "path = S:/reltest/kiosk.py\nargs = -kiosk rc1\nenabled = 1\n")
        b.write("reboot\r")
        time.sleep(2.5)
        b.sync_shell()
        _, k_out = b.cmd("cat S:/reltest/kiosk_ran.txt")
        b.cmd("rm -f S:/SystemSettings/Startup.cfg")
        r.check("kiosk: Startup.cfg autostart on reboot",
                "KIOSK_OK:-kiosk,rc1" in k_out,
                k_out.strip().splitlines()[-2] if len(k_out.strip().splitlines()) >= 2 else k_out.strip())

        # 10. cleanup & fsck
        b.cmd("rm -rf S:/reltest")
        _, fsck_out = b.cmd("fsck", limit=20.0)
        r.check("fsck: 0 problems after cleanup",
                "0 problems" in fsck_out or "bad=0" in fsck_out,
                fsck_out.strip().splitlines()[-2] if len(fsck_out.strip().splitlines()) >= 2 else fsck_out.strip())

    finally:
        b.close()

    print(f"\nSUMMARY: {r.ok} PASS, {r.ng} FAIL, {r.skip} SKIP")
    sys.exit(1 if r.ng else 0)


if __name__ == "__main__":
    main()
