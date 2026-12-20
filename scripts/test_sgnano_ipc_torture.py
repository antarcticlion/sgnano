#!/usr/bin/env python3
"""POSIX IPC x マルチインスタンス 意地悪複合ストレステスト（本流 sgnano 実機 /dev/ttyACM0）。

使い方: scripts/test_sgnano_ipc_torture.py [--tty /dev/ttyACM0]

手順:
  1. テスト用スクリプト群（T1〜T8: 7並列競合・5段ネストクラッシュ・unlink世代分離・
     1枠極小MQ 6並列爆撃・32枠枯渇再利用・逆順ロック+強制停止・256KB SHM 4並列・
     ipcs 空確認）を生成し、ZPUT (zm.py) で S:/ipctort へ一括転送する。
  2. ファイラーから FKEY 104 ('h') で sgsh を開き、source S:/ipctort/run_all.csh を実行。
     終了時に自動で exit してファイラーへ戻る。
  3. ZGET (zm.py) で S:/ipctort/result.txt を回収して全項目を判定する。
  4. S:/ipctort を削除し、SYSFSCK で bad=0 を確認する。
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time
import serial

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZM = os.path.join(ROOT, "scripts", "zm.py")

SCRIPTS = {
    "t1_py.py": (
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
    ),
    "t1_rb.rb": (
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
    ),
    "t1_bas.bas": (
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
    ),
    "t2_crash_py.py": (
        "import machine, time\n"
        "mx = machine.Mutex('t2_mx')\n"
        "for _ in range(5): mx.lock()\n"
        "time.sleep_ms(300)\n"
        "x = 1 // 0\n"
    ),
    "t2_crash_rb.rb": (
        "mx = Machine::Mutex.open('t2_mx')\n"
        "5.times { mx.lock }\n"
        "sleep(0.3)\n"
        "raise 'boom_while_holding_5_nested_locks'\n"
    ),
    "t2_steal.py": (
        "import sys, machine, time\n"
        "tag = sys.argv[1]\n"
        "time.sleep_ms(100)\n"
        "mx = machine.Mutex('t2_mx')\n"
        "eperm = False\n"
        "try:\n"
        "    mx.unlock()\n"
        "except OSError:\n"
        "    eperm = True\n"
        "got = mx.lock(5.0)\n"
        "if got: mx.unlock()\n"
        "f = open('S:/ipctort/result.txt', 'a'); f.write('%s:EPERM=%s:GOT=%s\\n' % (tag, eperm, got)); f.close()\n"
    ),
    "t3_gen1.py": (
        "import machine\n"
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
        "f = open('S:/ipctort/result.txt', 'a'); f.write('T3_G1:' + v.decode() + '|' + v2.decode() + '\\n'); f.close()\n"
    ),
    "t3_gen2.rb": (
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
        "File.open('S:/ipctort/result.txt', 'a') { |f| f.write(\"T3_G2:#{v}\\n\") }\n"
    ),
    "t4_tx.py": (
        "import sys, machine\n"
        "wid = int(sys.argv[1]); cnt = int(sys.argv[2])\n"
        "q = machine.MessageQueue('t4_q')\n"
        "for i in range(cnt):\n"
        "    msg = ('%d:%d' % (wid, i)).encode()\n"
        "    prio = (i * 7 + wid * 11) & 31\n"
        "    while not q.send(msg, prio, 0.01): pass\n"
        "q.send(b'END', 0, 30.0)\n"
    ),
    "t4_tx.rb": (
        "wid = ARGV[0].to_i; cnt = ARGV[1].to_i\n"
        "q = Machine::MessageQueue.open('t4_q')\n"
        "cnt.times do |i|\n"
        "  prio = (i * 13 + wid * 5) & 31\n"
        "  q.send(\"#{wid}:#{i}\", prio, 30.0)\n"
        "end\n"
        "q.send('END', 0, 30.0)\n"
    ),
    "t4_rx.py": (
        "import machine\n"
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
        "        if e >= 3: break\n"
        "        continue\n"
        "    with mx:\n"
        "        t = int.from_bytes(s.read(0, 4), 'little') + 1\n"
        "        s.write(0, t.to_bytes(4, 'little'))\n"
        "    if t >= 120: break\n"
    ),
    "t5_exhaust.py": (
        "import machine\n"
        "M = machine\n"
        "objs = []; names = []\n"
        "for i in range(32):\n"
        "    nm = 'ex_%d' % i\n"
        "    k = i & 3\n"
        "    if k == 0: o = M.SharedMemory(nm, 64, M.IPC.CREAT | M.IPC.EXCL)\n"
        "    elif k == 1: o = M.MessageQueue(nm, 2, 16, M.IPC.CREAT | M.IPC.EXCL)\n"
        "    elif k == 2: o = M.Semaphore(nm, 1, M.IPC.CREAT | M.IPC.EXCL)\n"
        "    else: o = M.Mutex(nm, M.IPC.CREAT | M.IPC.EXCL)\n"
        "    objs.append(o); names.append(nm)\n"
        "over = False\n"
        "try:\n"
        "    M.Semaphore('ex_overflow', 1, M.IPC.CREAT | M.IPC.EXCL)\n"
        "except OSError:\n"
        "    over = True\n"
        "for i in range(0, 32, 2):\n"
        "    objs[i].close(); M.IPC.unlink(names[i])\n"
        "reuse = True; re_objs = []\n"
        "for i in range(0, 32, 2):\n"
        "    try: re_objs.append(M.Mutex('re_%d' % i, M.IPC.CREAT | M.IPC.EXCL))\n"
        "    except OSError: reuse = False\n"
        "for o in re_objs: o.close()\n"
        "for i in range(0, 32, 2): M.IPC.unlink('re_%d' % i)\n"
        "for i in range(1, 32, 2):\n"
        "    objs[i].close(); M.IPC.unlink(names[i])\n"
        "left = len(M.IPC.list())\n"
        "f = open('S:/ipctort/result.txt', 'a'); f.write('T5:OVER=%s:REUSE=%s:LEFT=%d\\n' % (over, reuse, left)); f.close()\n"
    ),
    "t6_ab.py": (
        "import machine, time\n"
        "a = machine.Mutex('t6_a'); b = machine.Mutex('t6_b')\n"
        "a.lock(); time.sleep_ms(200)\n"
        "got_b = b.lock(0.2)\n"
        "a.unlock()\n"
        "f = open('S:/ipctort/result.txt', 'a'); f.write('T6_AB:GOT_B=%s\\n' % got_b); f.close()\n"
    ),
    "t6_ba.rb": (
        "a = Machine::Mutex.open('t6_a'); b = Machine::Mutex.open('t6_b')\n"
        "b.lock; sleep(0.1); a.lock; sleep(10)\n"
    ),
    "t7_py.py": (
        "import sys, machine\n"
        "slot = int(sys.argv[1])\n"
        "s = machine.SharedMemory('t7_big', 262144)\n"
        "base = slot * 65536\n"
        "pat = bytes([((i * 19 + slot * 53) & 255) for i in range(4096)])\n"
        "for blk in range(16): s.write(base + blk * 4096, pat)\n"
        "ok = all(s.read(base + blk * 4096, 4096) == pat for blk in range(16))\n"
        "f = open('S:/ipctort/result.txt', 'a'); f.write('T7_%d:OK=%s\\n' % (slot, ok)); f.close()\n"
    ),
    "t7_rb.rb": (
        "slot = ARGV[0].to_i\n"
        "s = Machine::SharedMemory.open('t7_big', 262144)\n"
        "base = slot * 65536\n"
        "pat = (0...4096).map { |i| ((i * 19 + slot * 53) & 255).chr }.join\n"
        "16.times { |blk| s.write(base + blk * 4096, pat) }\n"
        "ok = true\n"
        "16.times { |blk| ok = false if s.read(base + blk * 4096, 4096) != pat }\n"
        "File.open('S:/ipctort/result.txt', 'a') { |f| f.write(\"T7_#{slot}:OK=#{ok}\\n\") }\n"
    ),
    "run_all.csh": (
        "cd S:/ipctort\n"
        "rm -f result.txt\n"
        "# T1\n"
        "ipcrm t1_shm t1_mx t1_dn\n"
        "python -c 'import machine; machine.SharedMemory(\"t1_shm\",4096); machine.Mutex(\"t1_mx\"); machine.Semaphore(\"t1_dn\",0)'\n"
        "python t1_py.py 0 200 &\n"
        "python t1_py.py 1 200 &\n"
        "python t1_py.py 2 200 &\n"
        "ruby t1_rb.rb 3 200 &\n"
        "ruby t1_rb.rb 4 200 &\n"
        "sgbasic t1_bas.bas &\n"
        "sgbasic t1_bas.bas &\n"
        "wait\n"
        "python -c 'import machine; s=machine.SharedMemory(\"t1_shm\"); tot=int.from_bytes(s.read(0,4),\"little\"); sl=[int.from_bytes(s.read(16+i*4,4),\"little\") for i in range(5)]; f=open(\"S:/ipctort/result.txt\",\"a\"); f.write(\"T1:TOT=%d:SLOTS=%s\\n\" % (tot, sl)); f.close()'\n"
        "ipcrm t1_shm t1_mx t1_dn\n"
        "# T2\n"
        "ipcrm t2_mx\n"
        "python -c 'import machine; machine.Mutex(\"t2_mx\")'\n"
        "python t2_crash_py.py &\n"
        "python t2_steal.py T2A\n"
        "wait\n"
        "ruby t2_crash_rb.rb &\n"
        "python t2_steal.py T2B\n"
        "wait\n"
        "ipcrm t2_mx\n"
        "# T3\n"
        "ipcrm t3_gen t3_rdy t3_go\n"
        "python -c 'import machine; machine.Semaphore(\"t3_rdy\",0); machine.Semaphore(\"t3_go\",0)'\n"
        "python t3_gen1.py &\n"
        "ruby t3_gen2.rb &\n"
        "wait\n"
        "ipcrm t3_gen t3_rdy t3_go\n"
        "# T4\n"
        "ipcrm t4_q t4_mx t4_s\n"
        "python -c 'import machine; machine.MessageQueue(\"t4_q\",1,32); machine.Mutex(\"t4_mx\"); machine.SharedMemory(\"t4_s\",64)'\n"
        "python t4_rx.py &\n"
        "python t4_rx.py &\n"
        "python t4_rx.py &\n"
        "python t4_tx.py 0 40 &\n"
        "python t4_tx.py 1 40 &\n"
        "ruby t4_tx.rb 2 40 &\n"
        "wait\n"
        "python -c 'import machine; s=machine.SharedMemory(\"t4_s\"); f=open(\"S:/ipctort/result.txt\",\"a\"); f.write(\"T4:GOT=%d:ENDS=%d\\n\" % (int.from_bytes(s.read(0,4),\"little\"), int.from_bytes(s.read(4,4),\"little\"))); f.close()'\n"
        "ipcrm t4_q t4_mx t4_s\n"
        "# T5\n"
        "python t5_exhaust.py\n"
        "# T6\n"
        "ipcrm t6_a t6_b\n"
        "python -c 'import machine; machine.Mutex(\"t6_a\"); machine.Mutex(\"t6_b\")'\n"
        "python t6_ab.py &\n"
        "ruby t6_ba.rb &\n"
        "sleep 1\n"
        "ends %1\n"
        "ends %2\n"
        "wait\n"
        "python -c 'import machine; a=machine.Mutex(\"t6_a\"); b=machine.Mutex(\"t6_b\"); ok=a.lock(1.0) and b.lock(1.0); b.unlock(); a.unlock(); f=open(\"S:/ipctort/result.txt\",\"a\"); f.write(\"T6_RE:OK=%s\\n\" % ok); f.close()'\n"
        "ipcrm t6_a t6_b\n"
        "# T7\n"
        "ipcrm t7_big\n"
        "python -c 'import machine; machine.SharedMemory(\"t7_big\",262144)'\n"
        "python t7_py.py 0 &\n"
        "python t7_py.py 1 &\n"
        "ruby t7_rb.rb 2 &\n"
        "ruby t7_rb.rb 3 &\n"
        "wait\n"
        "ipcrm t7_big\n"
        "# T8\n"
        "python -c 'import machine; f=open(\"S:/ipctort/result.txt\",\"a\"); f.write(\"T8_LEFT:%d\\nALL_DONE\\n\" % len(machine.IPC.list())); f.close()'\n"
        "exit\n"
    ),
}


def remote(ser, line, timeout=20.0, until=("OK", "ERR")):
    ser.reset_input_buffer()
    ser.write(f"\x1e{line}\n".encode("utf-8"))
    buf = b""
    end = time.time() + timeout
    out = []
    while time.time() < end:
        buf += ser.read(4096)
        out = [l.decode("utf-8", "replace") for l in buf.replace(b"\r", b"").split(b"\n") if l.startswith(b"@SG")]
        if any(l.split("\t")[1:2] and l.split("\t")[1] in until for l in out):
            break
    return out


def wait_filer(ser, timeout=30.0):
    end = time.time() + timeout
    while time.time() < end:
        for l in remote(ser, "FSTATE", 2.0, until=("FSTATE", "ERR")):
            if l.startswith("@SG\tFSTATE"):
                st = dict(p.split("=", 1) for p in l.split("\t")[2].split() if "=" in p)
                if st.get("view") == "0" and st.get("ftask") == "1" and st.get("busy") == "0":
                    return True
        time.sleep(0.5)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tty", default=os.environ.get("SGNANO_TTY", "/dev/ttyACM0"))
    args = ap.parse_args()

    env = os.environ.copy()
    env["SGNANO_TTY"] = args.tty

    with tempfile.TemporaryDirectory() as td:
        paths = []
        for name, body in SCRIPTS.items():
            p = os.path.join(td, name)
            with open(p, "w", encoding="utf-8", newline="\n") as f:
                f.write(body)
            paths.append(p)

        ser = serial.Serial(args.tty, 921600, timeout=0.2)
        try:
            assert wait_filer(ser, 20.0), "filer not ready"
            remote(ser, "MKDIR S:/ipctort")
        finally:
            ser.close()

        # ZPUT で一括転送
        subprocess.run([sys.executable, ZM, "put", "--remote-dir", "S:/ipctort", *paths],
                       env=env, check=True)

        # シェルを起動して run_all.csh を実行
        ser = serial.Serial(args.tty, 921600, timeout=0.2)
        try:
            assert wait_filer(ser, 15.0), "filer not ready after ZPUT"
            # 'h' (104) で sgsh を起動し、RSTAT=1 (実行中) になるまで待つ
            remote(ser, "FKEY 104")
            started = False
            for _ in range(30):
                rs = " ".join(remote(ser, "RSTAT", 2.0, until=("RSTAT", "ERR")))
                if "\t1" in rs or " 1" in rs or "running=1" in rs or "busy=1" in rs:
                    started = True
                    break
                # 既にプロンプトが出ている場合もあるので FSTATE も確認
                fs = " ".join(remote(ser, "FSTATE", 2.0, until=("FSTATE", "ERR")))
                if "busy=1" in fs or "view=0" not in fs:
                    started = True
                    break
                time.sleep(0.3)
            time.sleep(1.0)
            ser.write(b"source S:/ipctort/run_all.csh\r")
            time.sleep(3.0)
            # 終了してファイラーへ戻るまで最大 240 秒待つ
            ok_back = False
            end = time.time() + 240.0
            while time.time() < end:
                # まだ実行中なら RSTAT や STAT で result.txt / ALL_DONE を待つ
                st_out = " ".join(remote(ser, "STAT S:/ipctort/result.txt", 2.0, until=("STAT", "ERR")))
                if wait_filer(ser, 2.0) and "@SG\tSTAT\tF\t" in st_out:
                    ok_back = True
                    break
                time.sleep(2.0)
            if not ok_back:
                print("[FAIL] timed out waiting for sgsh to finish and return to filer")
                sys.exit(1)
        finally:
            ser.close()

        # 結果を ZGET で回収
        subprocess.run([sys.executable, ZM, "get", "--remote-file", "S:/ipctort/result.txt", td],
                       env=env, check=True)
        res_path = os.path.join(td, "result.txt")
        with open(res_path, encoding="utf-8", errors="replace") as f:
            txt = f.read()
        print("--- S:/ipctort/result.txt ---")
        print(txt.strip())
        print("-----------------------------")

        # 掃除と SYSFSCK
        ser = serial.Serial(args.tty, 921600, timeout=0.2)
        try:
            for name in list(SCRIPTS.keys()) + ["result.txt"]:
                remote(ser, f"DEL S:/ipctort/{name}", 10.0)
            remote(ser, "DEL S:/ipctort", 10.0)
            fsck = remote(ser, "SYSFSCK", 30.0, until=("SYSFSCK", "ERR"))
            fsck_line = " ".join(fsck)
        finally:
            ser.close()

    checks = [
        ("T1: 7-way multi-instance contention == 1300", "T1:TOT=1300:SLOTS=[200, 200, 200, 200, 200]" in txt),
        ("T2a: 5-nested lock Py crash + EPERM", "T2A:EPERM=True:GOT=True" in txt),
        ("T2b: 5-nested lock Rb crash + EPERM", "T2B:EPERM=True:GOT=True" in txt),
        ("T3: unlinked zombie SHM + same-name recreate", "T3_G1:GEN1_OLD|GEN1_OLDALIVE" in txt and "T3_G2:GEN2_NEW" in txt),
        ("T4: 1-slot tiny MQ 6-way priority storm == 120", "T4:GOT=120:" in txt),
        ("T5: 32-slot IPC table exhaustion & reuse", "T5:OVER=True:REUSE=True:LEFT=0" in txt),
        ("T6: AB/BA deadlock timeout + ends force-stop", "T6_AB:GOT_B=False" in txt and "T6_RE:OK=True" in txt),
        ("T7: 256 KB SHM 4-way coherency", all(f"T7_{i}:OK=True" in txt or f"T7_{i}:OK=true" in txt for i in range(4))),
        ("T8a: ipcs empty & ALL_DONE", "T8_LEFT:0" in txt and "ALL_DONE" in txt),
        ("T8b: SYSFSCK bad=0", "bad=0" in fsck_line),
    ]
    ok = ng = 0
    for name, cond in checks:
        if cond:
            ok += 1
            print(f"[PASS] {name}")
        else:
            ng += 1
            print(f"[FAIL] {name}")
    print(f"\nSGNANO IPC TORTURE SUMMARY: {ok} PASS, {ng} FAIL")
    sys.exit(1 if ng else 0)


if __name__ == "__main__":
    main()
