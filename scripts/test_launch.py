#!/usr/bin/env python3
"""Run every executable file in S:/testapp once and record START / NO-START.

Uses the UART remote protocol.  A stuck app is stopped with RSTOP; if it still
runs, the board is reset through SWD and the test continues.  After a reset the
USB partition scan is allowed to finish (an HDD can take ~14 s), because
starting an app during the scan is what made the HDD-connected run look
unstable before (2026-11-05).

After every program the SRAM arena is read with the remote MEM command, and
anything the program left behind is reported as a LEAK (2026-11-27: a lowres
plane left open by mode6_15k.sgx filled SRAM until the filer could not get the
memory for its file list).  The exit status is 1 when a leak was seen.
"""
import os
import re
import subprocess
import sys
import time
import serial
import testapp_dev

PORT = '/dev/ttyACM0'
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXTS = {'.sgx', '.rb', '.py', '.bas', '.mrb', '.sgb'}
KINDS = ('sgx', 'ruby', 'python', 'basic')
O = os.environ.get('OPENOCD', os.path.expanduser('~/Project/openocd/src/openocd'))
S = os.environ.get('OPENOCD_SCRIPTS', os.path.expanduser('~/Project/openocd/tcl'))


def drives(s):
    t = cmd(s, 'DRIVES', .8)
    out = []
    for l in t.split('\n'):
        f = l.split('\t')
        if len(f) >= 5 and f[0] == '@SG' and f[1] == 'DRV':
            out.append((f[2], f[3], f[4]))
    return out


def wait_drives(s, timeout=35):
    """Wait until an exFAT/NTFS partition (the HDD) is ready, if one is present."""
    end = time.time() + timeout
    while time.time() < end:
        d = drives(s)
        if any(t in ('3', '4') and r == '1' for _, t, r in d):
            return True
        time.sleep(1.5)
    return False


def wait_ufi(s, timeout=30):
    """Wait until the CD/UFI driver module has been loaded (its plane appears in MEM)."""
    end = time.time() + timeout
    while time.time() < end:
        if 'ufi' in mem(s)[4]:
            return True
        time.sleep(1)
    return False


def reset_board(s, wait_hdd):
    cmd = [O, '-s', S, '-f', os.path.join(os.path.dirname(os.path.realpath(__file__)), 'probe.cfg'), '-f', 'target/rp2350.cfg',
           '-c', 'adapter speed 5000', '-c', 'init', '-c', 'reset',
           '-c', 'rp2350.cm0 mww 0xE000EDF0 0xA05F0000',
           '-c', 'rp2350.cm1 mww 0xE000EDF0 0xA05F0000', '-c', 'exit']
    subprocess.run(cmd, capture_output=True, timeout=60)
    time.sleep(8)
    if wait_hdd:
        wait_drives(s)
    if any(t == '5' for _, t, _ in drives(s)):
        wait_ufi(s)


def cmd(s, c, wait=1.0):
    s.reset_input_buffer()
    s.write(b'\x1e' + c.encode() + b'\n')
    end = time.time() + wait
    buf = b''
    while time.time() < end:
        b = s.read(65536)
        if b:
            buf += b
    return buf.decode('utf-8', 'replace').replace('\r', '')


def fstate(s):
    t = cmd(s, 'FSTATE', .45)
    for l in t.split('\n'):
        if l.startswith('@SG\tFSTATE'):
            d = {}
            for p in l.split('\t')[2].split():
                if '=' in p:
                    k, v = p.split('=', 1)
                    d[k] = v
            return d
    return {}


def wait_ready(s, timeout=25):
    end = time.time() + timeout
    while time.time() < end:
        st = fstate(s)
        if st.get('view') == '0' and st.get('ftask') == '1' and st.get('busy') == '0':
            return True
        time.sleep(.5)
    return False


def list_files(s, kinds=KINDS):
    names = []
    for k in kinds:  # 種類ごとのフォルダ（testapp_dev.py が展開する）
        t = cmd(s, 'LIST ' + testapp_dev.TOP + '/' + k, 2.5)
        for l in t.split('\n'):
            f = l.split('\t')
            if len(f) >= 7 and f[1] == 'LIST' and f[2] == 'F':
                names.append(k + '/' + f[-1])
    return names


def mem(s):
    """SRAM のアリーナの様子（2026-11-27: プログラムの後に面・置き場が残らないかを見る）。
    (空きの合計, 最大の塊, グリフの行の数, ローレゾ面の置き場の数, 置き場の名前の一覧)"""
    t = cmd(s, 'MEM', 2.0)
    lines = [l for l in t.split('\n') if l.startswith('[mem]')]
    head = next((l for l in lines if 'arena' in l), '')
    m = re.search(r'free (\d+) B \(largest (\d+) B\)', head)
    free, largest = (int(m.group(1)), int(m.group(2))) if m else (-1, -1)
    names = [l.split('B  ')[-1].strip() for l in lines if ' plane ' in l]
    return (free, largest, names.count('text glyph row'), sum(1 for n in names if n.startswith('lowres')),
            sorted(n for n in names if n not in ('(free)', 'text glyph row')))


def leaks(base, prev, cur):
    """前のプログラムのあとから増えて残ったもの。ローレゾ面（ファイラーは使わない）・グリフの行の 30 行超え・
    置き場の名前の数の増え（前より増え、かつ試しの始めより多いもの。戻ってきた「music engine」などは数えない）"""
    out = []
    if cur[3] and not prev[3]:
        out.append('lowres plane left open')
    if cur[2] > 30:
        out.append('text glyph rows %d > 30' % cur[2])
    for n in sorted(set(cur[4])):
        if cur[4].count(n) > prev[4].count(n) and cur[4].count(n) > base[4].count(n):
            out.append('%s x%d' % (n, cur[4].count(n) - prev[4].count(n)))
    return out


def each_file(s, wait_hdd):
    """種類ごとに展開して、(種類, 名前) を返す。種類を替えたあとは (新しい
    ポート, None) を返す（展開の間は testapp_dev がポートを使うので閉じる）"""
    for n, k in enumerate(KINDS):
        if n:
            s.close()
            testapp_dev.ensure((k,))
            s = serial.Serial(PORT, 921600, timeout=.05)
            wait_ready(s)
            yield (s, None)
        files = sorted(x for x in list_files(s, (k,))
                       if os.path.splitext(x)[1].lower() in EXTS)
        print('%s: files %d' % (k, len(files)), flush=True)
        for name in files:
            yield (k, name)


def main():
    # 【2026-12-13】種類を 1 つずつ「展開 -> 走らせる」の順に回す。7 種類を
    # 全部広げると約 2.3MB で、S: の空き（約 1.8MB）に入らなかった。次の種類を
    # 展開するときに前の種類を片づける（testapp_dev.ensure の only）
    testapp_dev.ensure(KINDS[:1])
    s = serial.Serial(PORT, 921600, timeout=.05)
    if not wait_ready(s):
        print('the filer is not ready', flush=True)
        return 1
    initial = drives(s)
    wait_hdd = any(t in ('3', '4') for _, t, _ in initial)
    if wait_hdd:
        wait_drives(s)
    if any(t == '5' for _, t, _ in initial):
        wait_ufi(s)  # the CD driver loads after the first scan; keep it out of the leak count
    results = []
    base = prev = mem(s)
    print('mem before: free %d largest %d glyph rows %d' % base[:3], flush=True)
    leaked = []
    i = 0
    for kind, name in each_file(s, wait_hdd):
        if name is None:  # 次の種類を展開した。s は開き直してある
            s = kind
            prev = mem(s)
            continue
        i += 1
        ext = os.path.splitext(name)[1].lower()
        path = testapp_dev.TOP + '/' + name
        ok = False
        for attempt in range(5):
            if not wait_ready(s, 15):
                reset_board(s, wait_hdd)
                continue
            # Ruby/Python は SRAM が細かいと起動に数秒かかる（mode7.rb が 3 秒で NO-START になった）
            t = cmd(s, ('PYRUN ' if ext == '.py' else 'RBRUN ') + path, 8.0)
            if '@SG\tOK\t' in t:
                ok = True
                break
            if 'busy' in t:
                cmd(s, 'RSTOP', .5)
                time.sleep(1.0)
                continue
            time.sleep(4.0)
        if not ok:
            results.append((name, 'NO-START'))
            print('%3d %-20s NO-START' % (i, name), flush=True)
            reset_board(s, wait_hdd)
            continue
        time.sleep(2.5)
        if ext == '.py':
            cmd(s, 'PYKEY 113', .5)        # q: quit the Python samples (mode7.py etc.)
        else:
            cmd(s, 'RSTOP', .5)
        time.sleep(1.2)
        r = cmd(s, 'RSTAT', .5)
        active = '@SG\tRSTAT\t1' in r
        if active:
            if ext == '.py': cmd(s, 'PYKEY 27', .5)
            else: cmd(s, 'RSTOP', .5)
            time.sleep(1.2)
            r = cmd(s, 'RSTAT', .5)
            active = '@SG\tRSTAT\t1' in r
        if active:
            # 止まって「何かキー」を待っている間も RSTAT は 1（2026-11-21: Python の 5 本が START-STOPFAIL に見えた）。キーを 1 つ送って確かめ直す
            s.write(b' '); time.sleep(1.5)
            r = cmd(s, 'RSTAT', .5)
            active = '@SG\tRSTAT\t1' in r
        results.append((name, 'START' if not active else 'START-STOPFAIL'))
        print('%3d %-20s %s' % (i, name, results[-1][1]), flush=True)
        if active:
            reset_board(s, wait_hdd)
            prev = mem(s)
            continue
        cur = mem(s)
        lk = leaks(base, prev, cur)
        if lk:
            leaked.append((name, lk))
            print('    LEAK after %s: %s' % (name, ', '.join(lk)), flush=True)
        prev = cur
    start = sum(1 for _, r in results if r.startswith('START'))
    print('RESULT %d/%d START' % (start, len(results)), flush=True)
    end = mem(s)
    print('mem after: free %d largest %d glyph rows %d (before: free %d largest %d)' % (end[0], end[1], end[2], base[0], base[1]), flush=True)
    print('LEAKS %d' % len(leaked), flush=True)
    for n, lk in leaked:
        print('  LEAK %s: %s' % (n, ', '.join(lk)), flush=True)
    s.close()
    testapp_dev.clean()  # S: の空きを戻す
    for n, r in results:
        if not r.startswith('START'):
            print('  %s %s' % (r, n), flush=True)
    return 1 if leaked else 0


if __name__ == '__main__':
    sys.exit(main())
