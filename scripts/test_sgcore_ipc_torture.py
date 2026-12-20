#!/usr/bin/env python3
"""POSIX IPC x マルチインスタンス 意地悪複合ストレステスト（sgcore / sgnano 実機シリアル）。

使い方: scripts/test_sgcore_ipc_torture.py /dev/ttyACM1

8 つの意地悪シナリオで SMP 並列・異常終了・枯渇・世代分離・強制停止を徹底的に叩く:
  T1: 7 並列マルチインスタンス競合 (Python x3 + Ruby x2 + BASIC x2)
  T2: 再帰ロック 5 段保持のまま例外クラッシュ / 即 exit + 他タスク不正 unlock (EPERM)
  T3: unlink 済みゾンビ保持 + 同名再作成 (GEN1/GEN2 世代分離 & リーク無し)
  T4: 1 枠極小 MQ への 6 並列・優先度シャッフル爆撃 + タイムアウト空振り混在
  T5: IPC 名前テーブル 32 枠枯渇 + ランダム解放/再作成ストレス
  T6: 逆順ロック (AB/BA) タイムアウト脱出 + 強制停止 (ends) 後の REFS=0 / 再取得
  T7: 256 KB 大容量 SHM 4 並列 (Python x2 + Ruby x2) SMP 非キャッシュ一貫性攻撃
  T8: 全終了後クリーンアップ + ipcs 空 + SRAM/PSRAM リーク検知 + fsck (0 problems)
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

    def read(self, until=None, limit=30.0, quiet=0.5):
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
        self.write(b"\x1d\x03")
        time.sleep(0.15)
        self.drain()
        self.write("\r")
        self.read(until=PROMPT_RE, limit=5.0)

    def cmd(self, line, limit=40.0):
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
    def __init__(self):
        self.ok = 0
        self.ng = 0

    def check(self, name, cond, detail=""):
        if cond:
            self.ok += 1
            print(f"[PASS] {name}" + (f" ({detail})" if detail else ""))
        else:
            self.ng += 1
            print(f"[FAIL] {name}" + (f" ({detail})" if detail else ""))


def parse_mem_v(text):
    sram_free = psram_free = None
    for line in text.splitlines():
        m = re.search(r"SRAM\s+\d+\s*KB\s+total,\s+(\d+)\s*KB\s+free", line, re.I)
        if m and sram_free is None:
            sram_free = int(m.group(1))
        m2 = re.search(r"PSRAM\s+\d+\s*KB\s+total,\s+(\d+)\s*KB\s+free", line, re.I)
        if m2 and psram_free is None:
            psram_free = int(m2.group(1))
    return sram_free, psram_free


def main():
    if len(sys.argv) < 2:
        print(f"usage: {sys.argv[0]} /dev/ttyACM1", file=sys.stderr)
        sys.exit(2)

    b = Board(sys.argv[1])
    r = Runner()
    try:
        b.sync_shell()
        b.cmd("S:")
        b.cmd("rm -rf S:/ipctort")
        b.cmd("mkdir S:/ipctort")

        # 開始前メモリを記録
        _, mem_before_out = b.cmd("mem -v")
        sram0, psram0 = parse_mem_v(mem_before_out)
        print(f"[INFO] baseline mem: SRAM free={sram0} KB, PSRAM free={psram0} KB")

        # =====================================================================
        # T1: 7 並列マルチインスタンス競合 (Python x3 + Ruby x2 + BASIC x2)
        # =====================================================================
        b.put_file("S:/ipctort/t1_py.py", (
            "import sys, time, machine\n"
            "M = machine\n"
            "wid = int(sys.argv[1])\n"
            "n = int(sys.argv[2])\n"
            "s = M.SharedMemory('t1_shm', 4096)\n"
            "mx = M.Mutex('t1_mx')\n"
            "dn = M.Semaphore('t1_dn', 0)\n"
            "for i in range(n):\n"
            "    with mx:\n"
            "        v = int.from_bytes(s.read(0, 4), 'little')\n"
            "        if (i & 15) == 0: time.sleep_ms(1)\n"
            "        s.write(0, (v + 1).to_bytes(4, 'little'))\n"
            "        sv = int.from_bytes(s.read(16 + wid * 4, 4), 'little')\n"
            "        s.write(16 + wid * 4, (sv + 1).to_bytes(4, 'little'))\n"
            "dn.post()\n"
        ))
        b.put_file("S:/ipctort/t1_rb.rb", (
            "wid = ARGV[0].to_i\n"
            "n = ARGV[1].to_i\n"
            "s = Machine::SharedMemory.open('t1_shm', 4096)\n"
            "mx = Machine::Mutex.open('t1_mx')\n"
            "dn = Machine::Semaphore.open('t1_dn', 0)\n"
            "n.times do |i|\n"
            "  mx.synchronize do\n"
            "    v = s.read(0, 4).unpack('V')[0]\n"
            "    sleep(0.001) if (i & 15) == 0\n"
            "    s.write(0, [v + 1].pack('V'))\n"
            "    sv = s.read(16 + wid * 4, 4).unpack('V')[0]\n"
            "    s.write(16 + wid * 4, [sv + 1].pack('V'))\n"
            "  end\n"
            "end\n"
            "dn.post\n"
        ))
        b.put_file("S:/ipctort/t1_bas.bas", (
            "10 S=Machine.ShmOpen(\"t1_shm\",4096,Machine.IPC_CREAT)\n"
            "20 MX=Machine.MutexOpen(\"t1_mx\",Machine.IPC_CREAT)\n"
            "30 DN=Machine.SemOpen(\"t1_dn\",0,Machine.IPC_CREAT)\n"
            "40 FOR I=1 TO 150\n"
            "50   R=Machine.MutexLock(MX)\n"
            "60   V=Machine.ShmPeek(S,0)+Machine.ShmPeek(S,1)*256+Machine.ShmPeek(S,2)*65536\n"
            "70   V=V+1\n"
            "80   Machine.ShmPoke S,0,V AND 255\n"
            "90   Machine.ShmPoke S,1,INT(V/256) AND 255\n"
            "100  Machine.ShmPoke S,2,INT(V/65536) AND 255\n"
            "110  Machine.MutexUnlock MX\n"
            "120 NEXT I\n"
            "130 Machine.SemPost DN\n"
        ))
        b.cmd("ipcrm t1_shm t1_mx t1_dn")
        b.cmd("python -c 'import machine; machine.SharedMemory(\"t1_shm\", 4096); machine.Mutex(\"t1_mx\"); machine.Semaphore(\"t1_dn\", 0)'")
        b.cmd("python S:/ipctort/t1_py.py 0 200 &")
        b.cmd("python S:/ipctort/t1_py.py 1 200 &")
        b.cmd("python S:/ipctort/t1_py.py 2 200 &")
        b.cmd("mruby S:/ipctort/t1_rb.rb 3 200 &")
        b.cmd("mruby S:/ipctort/t1_rb.rb 4 200 &")
        b.cmd("basic S:/ipctort/t1_bas.bas &")
        b.cmd("basic S:/ipctort/t1_bas.bas &")
        b.cmd("wait", limit=90.0)
        _, t1_out = b.cmd(
            "python -c 'import machine; s=machine.SharedMemory(\"t1_shm\"); "
            "tot=int.from_bytes(s.read(0,4),\"little\"); "
            "slots=[int.from_bytes(s.read(16+i*4,4),\"little\") for i in range(5)]; "
            "print(\"T1_TOT=%d SLOTS=%s\" % (tot, slots))'"
        )
        b.cmd("ipcrm t1_shm t1_mx t1_dn")
        # 200*3 + 200*2 + 150*2 = 1300
        r.check("T1: 7-way multi-instance contention (Py x3 + Rb x2 + Bas x2 == 1300)",
                "T1_TOT=1300 SLOTS=[200, 200, 200, 200, 200]" in t1_out,
                t1_out.strip().splitlines()[-2] if len(t1_out.strip().splitlines()) >= 2 else t1_out.strip())

        # =====================================================================
        # T2: 再帰ロック 5 段保持クラッシュ + 他タスク不正 unlock (EPERM)
        # =====================================================================
        b.put_file("S:/ipctort/t2_crash_py.py", (
            "import machine, time\n"
            "mx = machine.Mutex('t2_mx')\n"
            "for _ in range(5): mx.lock()\n"
            "time.sleep_ms(300)\n"
            "x = 1 // 0\n"
        ))
        b.put_file("S:/ipctort/t2_crash_rb.rb", (
            "mx = Machine::Mutex.open('t2_mx')\n"
            "5.times { mx.lock }\n"
            "sleep(0.3)\n"
            "raise 'boom_while_holding_5_nested_locks'\n"
        ))
        b.put_file("S:/ipctort/t2_steal.py", (
            "import machine, time\n"
            "time.sleep_ms(100)\n"
            "mx = machine.Mutex('t2_mx')\n"
            "eperm = False\n"
            "try:\n"
            "    mx.unlock()\n"
            "except OSError:\n"
            "    eperm = True\n"
            "got = mx.lock(5.0)\n"
            "if got: mx.unlock()\n"
            "print('T2_EPERM=%s GOT=%s' % (eperm, got))\n"
        ))
        b.cmd("ipcrm t2_mx")
        b.cmd("python -c 'import machine; machine.Mutex(\"t2_mx\")'")
        b.cmd("python S:/ipctort/t2_crash_py.py &")
        _, t2a = b.cmd("python S:/ipctort/t2_steal.py", limit=15.0)
        b.cmd("wait", limit=10.0)
        b.cmd("mruby S:/ipctort/t2_crash_rb.rb &")
        _, t2b = b.cmd("python S:/ipctort/t2_steal.py", limit=15.0)
        b.cmd("wait", limit=10.0)
        b.cmd("ipcrm t2_mx")
        r.check("T2a: 5-nested lock Py crash recovery + EPERM",
                "T2_EPERM=True GOT=True" in t2a)
        r.check("T2b: 5-nested lock Rb crash recovery + EPERM",
                "T2_EPERM=True GOT=True" in t2b)

        # =====================================================================
        # T3: Unlink 済みゾンビ保持 + 同名再作成 (GEN1 / GEN2 世代分離)
        # =====================================================================
        b.put_file("S:/ipctort/t3_gen1.py", (
            "import machine, time\n"
            "s = machine.SharedMemory('t3_gen', 256, machine.IPC.CREAT | machine.IPC.EXCL)\n"
            "s.write(0, b'GEN1_OLD')\n"
            "rdy = machine.Semaphore('t3_rdy', 0)\n"
            "go = machine.Semaphore('t3_go', 0)\n"
            "rdy.post()\n"
            "go.wait(10.0)\n"
            "v = s.read(0, 8)\n"
            "s.write(8, b'ALIVE')\n"
            "v2 = s.read(0, 13)\n"
            "s.close()\n"
            "f = open('S:/ipctort/t3_g1.txt', 'w'); f.write(v.decode() + '|' + v2.decode()); f.close()\n"
        ))
        b.put_file("S:/ipctort/t3_gen2.rb", (
            "rdy = Machine::Semaphore.open('t3_rdy', 0)\n"
            "go = Machine::Semaphore.open('t3_go', 0)\n"
            "rdy.wait(10.0)\n"
            "Machine::SharedMemory.unlink('t3_gen')\n"
            "s2 = Machine::SharedMemory.open('t3_gen', 256, Machine::IPC::CREAT | Machine::IPC::EXCL)\n"
            "s2.write(0, 'GEN2_NEW')\n"
            "go.post\n"
            "sleep(0.3)\n"
            "v = s2.read(0, 8)\n"
            "s2.close\n"
            "Machine::SharedMemory.unlink('t3_gen')\n"
            "File.write('S:/ipctort/t3_g2.txt', v)\n"
        ))
        b.cmd("ipcrm t3_gen t3_rdy t3_go")
        b.cmd("python -c 'import machine; machine.Semaphore(\"t3_rdy\",0); machine.Semaphore(\"t3_go\",0)'")
        b.cmd("python S:/ipctort/t3_gen1.py &")
        b.cmd("mruby S:/ipctort/t3_gen2.rb &")
        b.cmd("wait", limit=20.0)
        _, g1 = b.cmd("cat S:/ipctort/t3_g1.txt")
        _, g2 = b.cmd("cat S:/ipctort/t3_g2.txt")
        b.cmd("ipcrm t3_gen t3_rdy t3_go")
        r.check("T3: unlinked zombie SHM + same-name recreate (GEN1/GEN2 isolated)",
                "GEN1_OLD|GEN1_OLDALIVE" in g1 and "GEN2_NEW" in g2)

        # =====================================================================
        # T4: 1 枠極小 MQ への 6 並列・優先度シャッフル爆撃 + タイムアウト混在
        # =====================================================================
        b.put_file("S:/ipctort/t4_tx.py", (
            "import sys, machine\n"
            "wid = int(sys.argv[1]); cnt = int(sys.argv[2])\n"
            "q = machine.MessageQueue('t4_q')\n"
            "to_hits = 0\n"
            "for i in range(cnt):\n"
            "    msg = ('%d:%d' % (wid, i)).encode()\n"
            "    prio = (i * 7 + wid * 11) & 31\n"
            "    while not q.send(msg, prio, 0.01):\n"
            "        to_hits += 1\n"
            "q.send(b'END', 0, 30.0)\n"
            "f = open('S:/ipctort/t4_tx%d.txt' % wid,'w'); f.write(str(to_hits)); f.close()\n"
        ))
        b.put_file("S:/ipctort/t4_tx.rb", (
            "wid = ARGV[0].to_i; cnt = ARGV[1].to_i\n"
            "q = Machine::MessageQueue.open('t4_q')\n"
            "cnt.times do |i|\n"
            "  prio = (i * 13 + wid * 5) & 31\n"
            "  q.send(\"#{wid}:#{i}\", prio, 30.0)\n"
            "end\n"
            "q.send('END', 0, 30.0)\n"
        ))
        b.put_file("S:/ipctort/t4_rx.py", (
            "import sys, machine\n"
            "rid = int(sys.argv[1])\n"
            "q = machine.MessageQueue('t4_q')\n"
            "mx = machine.Mutex('t4_mx')\n"
            "s = machine.SharedMemory('t4_s', 64)\n"
            "got = 0\n"
            "while True:\n"
            "    item = q.receive(3.0)\n"
            "    if item is None: break\n"
            "    data, _ = item\n"
            "    if data == b'END':\n"
            "        with mx:\n"
            "            e = int.from_bytes(s.read(4, 4), 'little') + 1\n"
            "            s.write(4, e.to_bytes(4, 'little'))\n"
            "        if e >= 3:\n"
            "            break\n"
            "        continue\n"
            "    with mx:\n"
            "        t = int.from_bytes(s.read(0, 4), 'little') + 1\n"
            "        s.write(0, t.to_bytes(4, 'little'))\n"
            "    got += 1\n"
            "    if t >= 120:\n"
            "        break\n"
        ))
        b.cmd("ipcrm t4_q t4_mx t4_s")
        b.cmd("python -c 'import machine; machine.MessageQueue(\"t4_q\", 1, 32); machine.Mutex(\"t4_mx\"); machine.SharedMemory(\"t4_s\", 64)'")
        b.cmd("python S:/ipctort/t4_rx.py 0 &")
        b.cmd("python S:/ipctort/t4_rx.py 1 &")
        b.cmd("python S:/ipctort/t4_rx.py 2 &")
        b.cmd("python S:/ipctort/t4_tx.py 0 40 &")
        b.cmd("python S:/ipctort/t4_tx.py 1 40 &")
        b.cmd("mruby S:/ipctort/t4_tx.rb 2 40 &")
        b.cmd("wait", limit=60.0)
        _, t4_out = b.cmd(
            "python -c 'import machine; s=machine.SharedMemory(\"t4_s\"); "
            "print(\"T4_GOT=\", int.from_bytes(s.read(0,4),\"little\"), \"ENDS=\", int.from_bytes(s.read(4,4),\"little\"))'"
        )
        b.cmd("ipcrm t4_q t4_mx t4_s")
        r.check("T4: 1-slot tiny MQ 6-way priority storm (120 msgs, 0 lost)",
                "T4_GOT= 120" in t4_out,
                t4_out.strip().splitlines()[-2] if len(t4_out.strip().splitlines()) >= 2 else t4_out.strip())

        # =====================================================================
        # T5: 名前テーブル 32 枠枯渇 + ランダム解放/再作成ストレス
        # =====================================================================
        b.put_file("S:/ipctort/t5_exhaust.py", (
            "import machine\n"
            "M = machine\n"
            "objs = []\n"
            "names = []\n"
            "for i in range(32):\n"
            "    nm = 'ex_%d' % i\n"
            "    k = i & 3\n"
            "    if k == 0: o = M.SharedMemory(nm, 64, M.IPC.CREAT | M.IPC.EXCL)\n"
            "    elif k == 1: o = M.MessageQueue(nm, 2, 16, M.IPC.CREAT | M.IPC.EXCL)\n"
            "    elif k == 2: o = M.Semaphore(nm, 1, M.IPC.CREAT | M.IPC.EXCL)\n"
            "    else: o = M.Mutex(nm, M.IPC.CREAT | M.IPC.EXCL)\n"
            "    objs.append(o); names.append(nm)\n"
            "overflow_err = False\n"
            "try:\n"
            "    M.Semaphore('ex_overflow', 1, M.IPC.CREAT | M.IPC.EXCL)\n"
            "except OSError:\n"
            "    overflow_err = True\n"
            "for i in range(0, 32, 2):\n"
            "    objs[i].close()\n"
            "    M.IPC.unlink(names[i])\n"
            "reuse_ok = True\n"
            "re_objs = []\n"
            "for i in range(0, 32, 2):\n"
            "    try:\n"
            "        re_objs.append(M.Mutex('re_%d' % i, M.IPC.CREAT | M.IPC.EXCL))\n"
            "    except OSError:\n"
            "        reuse_ok = False\n"
            "for o in re_objs: o.close()\n"
            "for i in range(0, 32, 2): M.IPC.unlink('re_%d' % i)\n"
            "for i in range(1, 32, 2):\n"
            "    objs[i].close()\n"
            "    M.IPC.unlink(names[i])\n"
            "left = len(M.IPC.list())\n"
            "print('T5_OVER=%s REUSE=%s LEFT=%d' % (overflow_err, reuse_ok, left))\n"
        ))
        _, t5_out = b.cmd("python S:/ipctort/t5_exhaust.py", limit=20.0)
        r.check("T5: 32-slot IPC table exhaustion & reuse (LEFT=0)",
                "T5_OVER=True REUSE=True LEFT=0" in t5_out,
                t5_out.strip().splitlines()[-2] if len(t5_out.strip().splitlines()) >= 2 else t5_out.strip())

        # =====================================================================
        # T6: 逆順ロック (AB/BA) タイムアウト脱出 + 強制停止 (ends) 複合
        # =====================================================================
        b.put_file("S:/ipctort/t6_ab.py", (
            "import machine, time\n"
            "a = machine.Mutex('t6_a'); b = machine.Mutex('t6_b')\n"
            "a.lock()\n"
            "time.sleep_ms(200)\n"
            "got_b = b.lock(0.2)\n"
            "a.unlock()\n"
            "f = open('S:/ipctort/t6_ab.txt','w'); f.write('GOT_B=%s' % got_b); f.close()\n"
        ))
        b.put_file("S:/ipctort/t6_ba.rb", (
            "a = Machine::Mutex.open('t6_a'); b = Machine::Mutex.open('t6_b')\n"
            "b.lock\n"
            "sleep(0.1)\n"
            "a.lock\n"
            "sleep(10)\n"
        ))
        b.cmd("ipcrm t6_a t6_b")
        b.cmd("python -c 'import machine; machine.Mutex(\"t6_a\"); machine.Mutex(\"t6_b\")'")
        b.cmd("python S:/ipctort/t6_ab.py &")
        b.cmd("mruby S:/ipctort/t6_ba.rb &")
        time.sleep(0.8)
        _, jobs_out = b.cmd("jobs")
        # 生きているジョブ番号を探して ends で強制停止
        for jid in re.findall(r"\[(\d+)\]", jobs_out):
            b.cmd(f"ends %{jid}")
        b.cmd("wait", limit=15.0)
        _, t6_ab = b.cmd("cat S:/ipctort/t6_ab.txt")
        _, t6_re = b.cmd(
            "python -c 'import machine; a=machine.Mutex(\"t6_a\"); b=machine.Mutex(\"t6_b\"); "
            "ok=a.lock(1.0) and b.lock(1.0); b.unlock(); a.unlock(); print(\"T6_RELOCK=\", ok)'"
        )
        b.cmd("ipcrm t6_a t6_b")
        r.check("T6: AB/BA deadlock timeout + ends force-stop recovery",
                "GOT_B=False" in t6_ab and "T6_RELOCK= True" in t6_re)

        # =====================================================================
        # T7: 256 KB 大容量 SHM 4 並列 SMP 非キャッシュ一貫性攻撃
        # =====================================================================
        b.put_file("S:/ipctort/t7_py.py", (
            "import sys, machine\n"
            "slot = int(sys.argv[1])\n"
            "s = machine.SharedMemory('t7_big', 262144)\n"
            "base = slot * 65536\n"
            "pat = bytes([((i * 19 + slot * 53) & 255) for i in range(4096)])\n"
            "for blk in range(16):\n"
            "    s.write(base + blk * 4096, pat)\n"
            "ok = True\n"
            "for blk in range(16):\n"
            "    if s.read(base + blk * 4096, 4096) != pat: ok = False; break\n"
            "f = open('S:/ipctort/t7_%d.txt' % slot,'w'); f.write('OK' if ok else 'NG'); f.close()\n"
        ))
        b.put_file("S:/ipctort/t7_rb.rb", (
            "slot = ARGV[0].to_i\n"
            "s = Machine::SharedMemory.open('t7_big', 262144)\n"
            "base = slot * 65536\n"
            "pat = (0...4096).map { |i| ((i * 19 + slot * 53) & 255).chr }.join\n"
            "16.times { |blk| s.write(base + blk * 4096, pat) }\n"
            "ok = true\n"
            "16.times { |blk| ok = false if s.read(base + blk * 4096, 4096) != pat }\n"
            "File.write(\"S:/ipctort/t7_#{slot}.txt\", ok ? 'OK' : 'NG')\n"
        ))
        b.cmd("ipcrm t7_big")
        b.cmd("python -c 'import machine; machine.SharedMemory(\"t7_big\", 262144)'")
        b.cmd("python S:/ipctort/t7_py.py 0 &")
        b.cmd("python S:/ipctort/t7_py.py 1 &")
        b.cmd("mruby S:/ipctort/t7_rb.rb 2 &")
        b.cmd("mruby S:/ipctort/t7_rb.rb 3 &")
        b.cmd("wait", limit=60.0)
        t7_ok = True
        for sl in range(4):
            _, o = b.cmd(f"cat S:/ipctort/t7_{sl}.txt")
            if "OK" not in o:
                t7_ok = False
        b.cmd("ipcrm t7_big")
        r.check("T7: 256 KB SHM 4-way SMP coherency (Py x2 + Rb x2)", t7_ok)

        # =====================================================================
        # T8: 全終了後クリーンアップ + ipcs 空 + SRAM/PSRAM リーク検知 + fsck
        # =====================================================================
        b.cmd("rm -rf S:/ipctort")
        _, ipcs_out = b.cmd("ipcs")
        _, mem_after_out = b.cmd("mem -v")
        sram1, psram1 = parse_mem_v(mem_after_out)
        _, fsck_out = b.cmd("fsck", limit=20.0)

        ipcs_empty = ("(none)" in ipcs_out) or (len([l for l in ipcs_out.splitlines() if re.match(r"^\s*(shm|mq|sem|mutex)\b", l, re.I)]) == 0)
        r.check("T8a: ipcs empty after all torture tests", ipcs_empty)
        sram_diff = (sram0 - sram1) if (sram0 is not None and sram1 is not None) else 999
        psram_diff = (psram0 - psram1) if (psram0 is not None and psram1 is not None) else 9999
        r.check("T8b: no SRAM/PSRAM leak (delta <= 32 KB)",
                abs(sram_diff) <= 32 and abs(psram_diff) <= 32,
                f"dSRAM={sram_diff} KB, dPSRAM={psram_diff} KB")
        r.check("T8c: fsck 0 problems",
                "0 problems" in fsck_out or "bad=0" in fsck_out)

    finally:
        b.close()

    print(f"\nIPC TORTURE SUMMARY: {r.ok} PASS, {r.ng} FAIL")
    sys.exit(1 if r.ng else 0)


if __name__ == "__main__":
    main()
