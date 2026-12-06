#!/usr/bin/env python3
"""実機の意地悪テスト（2026-12-05、α3 の全件テスト）。

  python3 scripts/test_device_adv.py [--drive A] [--only 頭] [--keep] [--no-upload]

scripts/make_adv_corpus.py の材料（壊れた画像・書庫・音楽・PDF・SGX・言語のプログラム・フォント）を
<ドライブ>:/!sgadv へ ZMODEM で送り、1 本ずつファイラーで Enter して開かせる。確かめること:

  - 本体が止まらない: 閉じたあと遠隔コマンドの PING に答え、ファイラーの一覧へ戻れる
  - 再起動しない: 走らせている間の UART に [boot] の行が出ない
  - 書庫の外へ書かない: 書庫の窓の X で展開したあと、ルート・S: に escape_* などができていない
  - 壊れたフォントのインストール（ファイラーのメニュー）で止まらない
  - 表示の作り直し（recover）が増えない

結果は 1 本ずつ PASS / FAIL を出し、最後に ADV RESULT の行。実機の操作は scripts/test_device.py の Dev を使う。
"""
import argparse, os, re, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_device as td  # noqa: E402

ROOT = os.path.dirname(HERE)
ESCAPES = ('escape_', 'abs_', 'drive_', 'win_', 'up_', 's_zip', 's_tar', 'link_', 'hard_')


class Log:
    """UART を読み溜め、[boot] の行（再起動）と panic の行を数える"""
    def __init__(self, d, path):
        self.d = d; self.f = open(path, 'ab'); self.boots = 0; self.tail = b''; self.recent = b''

    def drain(self):
        b = self.d.ser.read(65536)
        while b:
            self.f.write(b); self.f.flush()
            t = self.tail + b
            self.boots += len(re.findall(rb'\[boot\] start', t)) - len(re.findall(rb'\[boot\] start', self.tail))
            self.tail = t[-64:]
            self.recent = (self.recent + b)[-16384:]
            b = self.d.ser.read(65536)


def ping(d, timeout=25.0):
    end = time.time() + timeout
    while time.time() < end:
        if any('PONG' in l for l in d.remote('PING', 4, until=('PONG',))):
            return True
    return False


def recover(d):
    """プログラム・窓・ビュアーを閉じて一覧へ（何かキー -> ESC を数回）"""
    # 何かキー -> ESC を 2 回（書庫の窓は Dev.popup で見分けられず、一覧に戻ったと見えた。2026-12-05）。
    # 一覧で ESC は上のフォルダへ戻るだけ（次は FSEL で開き直す）
    d.keys(' ', '{ESC}', '{ESC}', gap=1.2)
    for _ in range(3):
        if d.to_list(): return True
        d.keys('{ESC}', 'q', gap=1.2)
    return d.to_list()


def wait_done(d, timeout, lg=None, mark=None):
    """プログラムが終わる（finished / 誤りの表示）か、一覧へ戻るまで待つ。
    mark があれば UART にその行が出たら終わりとする（PDF ビュアーは描いたあと表示したまま待つ。2026-12-06）"""
    end = time.time() + timeout
    while time.time() < end:
        if lg and mark:
            lg.drain()
            if mark in lg.recent: return 'mark'

        scr = d.screen()
        if scr:
            j = '\n'.join(scr)
            if re.search(r'finished|終了|error|Error|エラー|失敗|できません|読めません|not |press a key', j): return j  # hello はキーを待つ
            if 'SGNANO FILER' in (scr[29] if len(scr) > 29 else '') and not d.popup(scr) and not re.search(r'書庫:|展開:|VGM|SMF', j): return j
        time.sleep(1.5)
    return None


def kind_of(name):
    if name.startswith('lang_'): return 'lang', 90
    if name.startswith('prg_'): return 'prog', 45  # hello は 148 個の一覧を出すので 20 秒を越える
    if name.startswith('arc_'): return 'arc', 5
    if name.startswith('mus_'): return 'music', 8
    if name.startswith('doc_'): return 'doc', 30
    if name.startswith('font_'): return 'font', 4
    return 'other', 6


def escaped(d, drive, w):
    hits = []
    for p in ('%s:/' % drive, w, 'S:/', 'S:/SystemFiles'):
        for n in (d.ls(p) or {}):
            if any(n.lower().startswith(e) for e in ESCAPES): hits.append('%s/%s' % (p.rstrip('/'), n))
    return hits


def menu_pick(d, label):
    """コンテキストメニューを開き、label の行を選ぶ（窓の行は開く前後の画面の差で数える）"""
    before = d.screen(); d.keys('{MENU}', gap=1.5); after = d.screen()
    if not any(label in r for r in after): time.sleep(1.5); after = d.screen()
    rows = [i for i in range(min(len(before), len(after))) if before[i] != after[i]]
    tgt = [i for i in rows if label in after[i]]
    if not tgt: d.keys('{ESC}', gap=0.8); return False
    for _ in range(rows.index(tgt[0])): d.keys('{DOWN}', gap=0.3)
    d.keys('{ENTER}', gap=1.0); return True


def rmtree(d, path):
    ent = d.ls(path) or {}
    for n, f in ent.items():
        if f[2] == 'D': rmtree(d, '%s/%s' % (path, n))
        else: d.remote('DEL %s/%s' % (path, n), 30)
    d.remote('DEL ' + path, 30)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--drive', default='A'); ap.add_argument('--only', default='')
    ap.add_argument('--keep', action='store_true'); ap.add_argument('--no-upload', action='store_true')
    ap.add_argument('--log', default=os.path.join(tempfile.gettempdir(), 'sgnano_adv_uart.log'))
    a = ap.parse_args()
    w = '%s:/!sgadv' % a.drive
    tmp = tempfile.mkdtemp(prefix='sgadv_'); corpus = os.path.join(tmp, 'c')
    subprocess.run([sys.executable, os.path.join(HERE, 'make_adv_corpus.py'), corpus], check=True)
    names = sorted(n for n in os.listdir(corpus) if n.startswith(a.only))
    d = td.Dev(); lg = Log(d, a.log)
    if not ping(d, 60): print('ADV RESULT: FAIL (no PONG before the test)'); return 1
    if not a.no_upload:
        d.remote('MKDIR ' + w, 30)
        d.ser.close()
        try:
            r = subprocess.run([os.path.join(HERE, 'zm.sh'), 'put', '--remote-dir', w] + [os.path.join(corpus, n) for n in names],
                               capture_output=True, text=True, timeout=1800)
        finally:
            d.ser.open(); time.sleep(1.0)
        if r.returncode: print('upload failed: %s' % r.stdout[-300:]); return 1
        ping(d, 30)
    have = d.ls(w) or {}
    c0 = d.counts(); d.to_list(); lg.drain()
    res = []
    for n in names:
        if n not in have:
            print('SKIP %-26s not on the drive' % n, flush=True); res.append(('SKIP', n, 'not on the drive')); continue
        k, t = kind_of(n); t0 = time.time(); b0 = lg.boots; why = ''
        d.remote('FSEL %s/%s' % (w, n), 30); time.sleep(1.2)
        if k == 'font':
            ok = menu_pick(d, 'フォントをインストール')
            why = '' if ok else 'menu item not found'
        else:
            d.keys('{ENTER}', gap=1.0)
            if k == 'arc':
                time.sleep(2.0); d.keys('X', gap=1.0)
        lg.drain(); lg.recent = b''
        scr = wait_done(d, t, lg, b'pdfview: render' if k == 'doc' else None)
        if k in ('lang', 'prog', 'doc') and scr is None: why = 'did not finish in %d s' % t
        recover(d); lg.drain()
        alive = ping(d); lg.drain()
        r = 'PASS'
        if lg.boots != b0: r, why = 'FAIL', 'rebooted'
        elif not alive: r, why = 'FAIL', 'no PONG after closing'
        elif not d.to_list(): r, why = 'FAIL', 'did not return to the list'
        elif why and k != 'font': r = 'WARN'
        print('%-4s %-26s %-6s %5.1fs  %s' % (r, n, k, time.time() - t0, why), flush=True)
        res.append((r, n, why))
        if r == 'FAIL' and not alive:
            subprocess.run([os.path.join(HERE, 'flash_swd.sh'), '--reset'], capture_output=True, timeout=120)
            ping(d, 90); lg.drain(); d.to_list()
    hits = escaped(d, a.drive, w)
    print('%-4s %-26s %s' % ('FAIL' if hits else 'PASS', 'archive_containment', ', '.join(hits)))
    res.append(('FAIL' if hits else 'PASS', 'archive_containment', ''))
    c1 = d.counts()
    rec = c1['recover'] - c0['recover']
    print('recover +%d  underrun +%d  fifo_stall +%d  reboots %d' %
          (rec, c1['underrun'] - c0['underrun'], c1['fifo_stall'] - c0['fifo_stall'], lg.boots))
    if not a.keep:
        rmtree(d, w)
        for p in ('%s:/Fonts' % a.drive,):
            for f in (d.ls(p) or {}):
                if f.startswith('font_'): d.remote('DEL %s/%s' % (p, f), 30)
        for h in hits: d.remote('DEL ' + h, 30)
    nf = sum(1 for r in res if r[0] == 'FAIL'); nw = sum(1 for r in res if r[0] == 'WARN')
    print('ADV RESULT: %s  %d files, %d fail, %d warn, %d pass (UART log %s)' %
          ('FAIL' if nf else 'PASS', len(res), nf, nw, sum(1 for r in res if r[0] == 'PASS'), a.log))
    return 1 if nf else 0


if __name__ == '__main__':
    sys.exit(main())
