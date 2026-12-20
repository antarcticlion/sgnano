#!/usr/bin/env python3
"""実機の試し（2026-11-21、α2 のリリースエンジニアリング）。

ふだんの操作（正常系）と既知の問題の回帰を、1 つの場面ずつ UART のキーと遠隔コマンドで動かし、
画面（テキスト面を SWD で止めずに読む）・遠隔コマンドの返事・表示の乱れの数（vga_*_count）で確かめる。

  python3 scripts/test_device.py [--only 名前,...] [--list] [--drive A] [--keep]

前提: ファイラーの一覧が出ている・表示の言語は日本語（画面の文で確かめる場面がある）。
書き込みは --drive のドライブ（既定 A:、試し用の 320GB exFAT）の `!sgtest` フォルダにだけする。書く前に DRIVES で種類を確かめる。
最後に `!sgtest` を消す（--keep で残す）。結果は場面ごとに PASS / FAIL / SKIP の 1 行と、最後に合計。
"""
import argparse, inspect, os, re, subprocess, sys, time, unicodedata
import serial
import testapp_dev

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF = os.environ.get('SGNANO_ELF', os.path.join(ROOT, 'build', 'sgnano.elf'))
# 書き込んだビルドと番地を合わせる: SGNANO_ELF=build-t021/sgnano.elf python3 scripts/test_device.py
O = os.environ.get('OPENOCD', os.path.expanduser('~/Project/openocd/src/openocd'))
S = os.environ.get('OPENOCD_SCRIPTS', os.path.expanduser('~/Project/openocd/tcl'))

# ---- キー（scripts/console.sh の keyseq と同じ並び）----
_K = {'UP': '\033[A', 'DOWN': '\033[B', 'RIGHT': '\033[C', 'LEFT': '\033[D', 'HOME': '\033[H', 'END': '\033[F',
      'INS': '\033[2~', 'DEL': '\033[3~', 'PGUP': '\033[5~', 'PGDN': '\033[6~', 'MENU': '\033[29~',
      'ESC': '\033', 'ENTER': '\r', 'BS': '\b', 'TAB': '\t'}
_FN = {1: 'P', 2: 'Q', 3: 'R', 4: 'S'}
_FT = {5: 15, 6: 17, 7: 18, 8: 19, 9: 20, 10: 21, 11: 23, 12: 24}


def key_bytes(name):
    if name in _K: return _K[name]
    m = re.fullmatch(r'(?:([SAC])-)?F(\d+)', name)
    if m:
        mod = {'S': 2, 'A': 3, 'C': 5}.get(m.group(1)); n = int(m.group(2))
        if n in _FN: return '\033O' + _FN[n] if not mod else '\033[1;%d%s' % (mod, _FN[n])
        return '\033[%d~' % _FT[n] if not mod else '\033[%d;%d~' % (_FT[n], mod)
    raise ValueError(name)


class Dev:
    def __init__(self):
        self.ser = serial.Serial('/dev/ttyACM0', 921600, timeout=0.2)
        tm = subprocess.run(['arm-none-eabi-nm', ELF], capture_output=True, text=True).stdout
        self.tm = int(next(l.split()[0] for l in tm.splitlines() if l.split()[-1:] == ['tm']), 16)
        self.sym = {}
        for l in tm.splitlines():
            f = l.split()
            if len(f) == 3 and f[2] in ('vga_underrun_count', 'vga_fifo_stall_count', 'vga_recover_count'):
                self.sym[f[2]] = int(f[0], 16)

    # 遠隔コマンド: @SG の行を、OK / ERR / 指定の頭の行が来るまで集める
    def remote(self, line, timeout=20.0, until=('OK', 'ERR')):
        self.ser.reset_input_buffer(); self.ser.write(('\x1e%s\n' % line).encode('utf-8'))
        buf = b''; end = time.time() + timeout; out = []
        while time.time() < end:
            buf += self.ser.read(4096)
            out = [l.decode('utf-8', 'replace') for l in buf.replace(b'\r', b'').split(b'\n') if l.startswith(b'@SG')]
            if any(l.split('\t')[1:2] and l.split('\t')[1] in until for l in out): break
        return out

    def wait_ready(self, timeout=20.0):
        """ファイラーの一覧が落ち着く（view=0・ftask=1・busy=0）まで待つ（2026-12-13）。
        一覧の読み直しの途中に送ったキーが届かず、Shift+F1・F1 の場面がまれに落ちた"""
        end = time.time() + timeout
        while time.time() < end:
            for l in self.remote('FSTATE', 2.0, until=('FSTATE', 'ERR')):
                if l.startswith('@SG\tFSTATE'):
                    st = dict(p.split('=', 1) for p in l.split('\t')[2].split() if '=' in p)
                    if st.get('view') == '0' and st.get('ftask') == '1' and st.get('busy') == '0':
                        return True
            time.sleep(0.4)
        return False

    def keys(self, *names, gap=0.4):
        for n in names:
            b = key_bytes(n[1:-1]) if n.startswith('{') and n.endswith('}') else n
            self.ser.write(b.encode('utf-8')); time.sleep(gap)

    def text(self, s, gap=0.12):            # 名前の欄などへの打ち込み（1 字ずつ）
        for c in s: self.ser.write(c.encode('utf-8')); time.sleep(gap)

    def _ocd(self, *cmds):
        a = [O, '-s', S, '-f', os.path.join(os.path.dirname(os.path.realpath(__file__)), 'probe.cfg'), '-f', 'target/rp2350.cfg', '-c', 'adapter speed 5000', '-c', 'init']
        for c in cmds: a += ['-c', c]
        a += ['-c', 'rp2350.cm0 mww 0xE000EDF0 0xA05F0000', '-c', 'rp2350.cm1 mww 0xE000EDF0 0xA05F0000', '-c', 'exit']
        r = subprocess.run(a, capture_output=True, text=True, timeout=60)
        return [int(w, 16) for l in (r.stdout + r.stderr).splitlines() if l.startswith('0x') for w in l.split(':', 1)[1].split()]

    def screen(self):
        """テキスト面の 30 行（取れなければ空の並び: テキスト面を閉じている画面）"""
        try:
            p = self._ocd('mdw %d 1' % self.tm)[0]
            ch = self._ocd('mdw %d 1' % (p + 16))[0]
            w = self._ocd('mdw %d 1200' % ch)
        except Exception:
            return []
        if len(w) < 1200: return []
        c = []
        for x in w: c += [x & 0xffff, x >> 16]
        rows = []
        for r in range(30):
            s = ''; skip = False
            for k in range(80):
                v = c[r * 80 + k]
                if skip: skip = False; continue
                chv = chr(v) if 32 <= v < 0xd800 or 0xe000 <= v < 0xfffe else ' '
                s += chv
                if unicodedata.east_asian_width(chv) in 'WF': skip = True
            rows.append(s.rstrip())
        return rows

    def counts(self):
        v = self._ocd(*['mdw %d 1' % self.sym[n] for n in ('vga_underrun_count', 'vga_fifo_stall_count', 'vga_recover_count')])
        return dict(zip(('underrun', 'fifo_stall', 'recover'), v))

    def wait_screen(self, pat, timeout=10.0):
        end = time.time() + timeout; scr = []
        while time.time() < end:
            scr = self.screen()
            if any(re.search(pat, r) for r in scr): return scr
            time.sleep(0.8)
        return None

    def to_list(self):
        """開いている窓を閉じてファイラーの一覧へ戻す（ESC を数回）"""
        for _ in range(4):
            scr = self.screen()
            if scr and re.search(r'SGNANO FILER Rev', scr[29] if len(scr) > 29 else '') and not self.popup(scr): return True
            self.keys('{ESC}', gap=0.8)
        scr = self.screen()
        return bool(scr) and 'SGNANO FILER' in scr[29]

    @staticmethod
    def popup(scr):                          # 一覧の上に窓が出ているらしい（枠の線は属性なので字では分からない。代わりに題の字で）
        return any(re.search(r'ヘルプ  \d / \d|時刻を合わせる|新しいフォルダ|新しいファイル|名前を変える|削除しますか|Attributes of', r) for r in scr)

    def ls(self, path):
        out = self.remote('LIST ' + path, 30, until=('OK', 'ERR', 'LIST'))
        if any(l.startswith('@SG\tERR') for l in out): return None
        end = time.time() + 20
        while not any('\tEND\t' in l for l in out) and time.time() < end:
            out += [l.decode('utf-8', 'replace') for l in self.ser.read(8192).replace(b'\r', b'').split(b'\n') if l.startswith(b'@SG')]
        return {l.split('\t')[-1]: l.split('\t') for l in out if l.startswith('@SG\tLIST\t') and l.split('\t')[2] in ('F', 'D')}


# ---- 場面 ----
TESTS = []
def scene(name, kind):
    def deco(fn): TESTS.append((name, kind, fn)); return fn
    return deco


class Fail(Exception): pass
class Skip(Exception): pass
def need(cond, why):
    if not cond: raise Fail(why)


@scene('filer_list', 'normal')
def t_filer(d, a):
    d.remote('FCD ' + testapp_dev.TOP, 20)
    want_path = testapp_dev.TOP.replace('/', '\\')
    scr = d.wait_screen(r'^ ' + re.escape(want_path), 10); need(scr, 'the path line did not become ' + want_path)
    need('SGNANO FILER Rev' in scr[29], 'no filer status line')


@scene('help_pages', 'normal')
def t_help(d, a):
    need(d.wait_ready(), 'the filer did not settle')
    d.keys('{F1}', gap=1.0); need(d.wait_screen(r'ヘルプ  1 / 6', 6), 'F1 did not open help')
    d.keys('{RIGHT}', gap=1.0); need(d.wait_screen(r'ヘルプ  2 / 6', 6), 'Right did not turn the page')
    d.keys('{ESC}', gap=1.0); need(not d.wait_screen(r'ヘルプ  \d / 6', 2), 'ESC did not close help')


@scene('shift_f_keys', 'regression')     # α1.1 の不具合: 一覧で Shift+F1〜F12 が効かなかった
def t_shiftf(d, a):
    d.remote('FSEL ' + testapp_dev.TOP + '/ruby/MANDEL.RB', 30)   # 属性はファイルの上で（.. では開かない）
    # 【2026-11-28】カーソルが MANDEL.RB に来たのを画面（0・1 行目のフルパス）で確かめてから送る。決まった 1.5 秒だけ待っていて、
    # 一覧の読み直しが遅れた回に Shift+F1 が届かず 1 回落ちた（単独では 3/3 で通った）
    need(d.wait_screen(r'MANDEL\.RB', 8), 'the cursor did not move to MANDEL.RB')
    need(d.wait_ready(), 'the filer did not settle')
    d.keys('{S-F1}', gap=1.2)             # いまの並び: Shift+F1 = 属性の窓
    need(d.wait_screen(r'Attributes of', 6), 'Shift+F1 did not open the attribute window')
    d.keys('{ESC}', gap=1.0); d.to_list()


@scene('drive_list', 'normal')
def t_drives(d, a):
    d.keys('l', gap=1.2); scr = d.wait_screen(r'S:', 5); need(scr, 'drive list not shown')
    d.keys('{ESC}', gap=1.0); d.to_list()


def _workdir(d, a):
    return '%s:/!sgtest' % a.drive


@scene('mkdir_newfile', 'normal')
def t_mk(d, a):
    w = _workdir(d, a)
    d.remote('FCD %s:/' % a.drive, 30); time.sleep(1.5)
    d.keys('k', gap=1.0); need(d.wait_screen(r'新しいフォルダ', 5), 'K did not open the name dialog')
    d.text('!sgtest'); d.keys('{ENTER}', gap=2.0)
    need(d.ls(w) is not None, 'folder %s was not made' % w)
    d.remote('FCD ' + w, 30)
    # 一覧の読み込みが終わる（画面のパスが変わる）まで待つ。1.5 秒だけで送ると、
    # 忙しいときに n が「drive is busy」になって窓が開かない（2026-12-01）。
    need(d.wait_screen(re.escape(os.path.basename(w)), 8), 'folder did not open')
    d.keys('n', gap=1.0); need(d.wait_screen(r'新しいファイル', 5), 'N did not open the name dialog')
    d.text('note.txt'); d.keys('{ENTER}', gap=2.0)
    need('note.txt' in (d.ls(w) or {}), 'note.txt was not made')


@scene('editor_save', 'normal')
def t_edit(d, a):
    w = _workdir(d, a)
    d.remote('FSEL %s/note.txt' % w, 30); time.sleep(1.5)
    d.keys('e', gap=2.0); need(d.wait_screen(r'note\.txt', 8), 'E did not open the editor')
    d.text('hello sgnano 42'); d.keys('{ENTER}', gap=0.5)
    d.keys('{F2}', gap=2.5); d.keys('{F10}', gap=2.0); d.to_list()
    st = d.remote('STAT %s/note.txt' % w, 20, until=('STAT', 'ERR'))
    sz = next((int(l.split('\t')[3]) for l in st if l.startswith('@SG\tSTAT')), 0)
    need(sz >= 15, 'saved size %d' % sz)


@scene('viewer', 'normal')
def t_view(d, a):
    w = _workdir(d, a)
    d.remote('FSEL %s/note.txt' % w, 30); time.sleep(1.5)
    d.keys('v', gap=2.0); need(d.wait_screen(r'hello sgnano 42', 8), 'viewer did not show the text')
    d.keys('q', gap=1.5); need(d.to_list(), 'did not return to the list')


@scene('rename_delete', 'normal')
def t_ren(d, a):
    w = _workdir(d, a)
    d.remote('FSEL %s/note.txt' % w, 30); time.sleep(1.5)
    d.keys('r', gap=1.0); need(d.wait_screen(r'名前を変える', 5), 'R did not open the rename dialog')
    d.keys(*(['{BS}'] * 12), gap=0.1); d.text('memo'); d.keys('{ENTER}', gap=2.0)   # カーソルは拡張子の前（拡張子は残る）
    l = d.ls(w) or {}
    need('memo.txt' in l and 'note.txt' not in l, 'rename failed: %s' % sorted(l))
    d.remote('FSEL %s/memo.txt' % w, 30); time.sleep(1.5)
    d.keys('d', gap=1.2); d.keys('y', gap=2.5)
    need('memo.txt' not in (d.ls(w) or {}), 'delete failed')


@scene('zmodem_roundtrip', 'normal')
def t_zm(d, a):
    import hashlib, tempfile
    w = _workdir(d, a)
    tmp = tempfile.mkdtemp(); src = os.path.join(tmp, 'zm.bin')
    open(src, 'wb').write(os.urandom(48 * 1024))
    d.ser.close()
    try:
        r = subprocess.run([os.path.join(ROOT, 'scripts', 'zm.sh'), 'put', '--remote-dir', w, src], capture_output=True, text=True, timeout=200)
        need(r.returncode == 0, 'put failed: %s' % r.stdout[-200:])
        out = os.path.join(tmp, 'back'); os.makedirs(out)
        r = subprocess.run([os.path.join(ROOT, 'scripts', 'zm.sh'), 'get', '--remote-file', w + '/zm.bin', out], capture_output=True, text=True, timeout=200)
        need(r.returncode == 0, 'get failed: %s' % r.stdout[-200:])
        h1 = hashlib.md5(open(src, 'rb').read()).hexdigest(); h2 = hashlib.md5(open(os.path.join(out, 'zm.bin'), 'rb').read()).hexdigest()
        need(h1 == h2, 'md5 differs')
    finally:
        d.ser.open(); time.sleep(1.0)


def _run_prog(d, path, timeout):
    d.remote('FSEL ' + path, 30); time.sleep(1.5)
    c0 = d.counts()
    d.keys('{ENTER}', gap=1.0)
    scr = d.wait_screen(r'finished', timeout); need(scr, '%s did not finish in %d s' % (path, timeout))
    time.sleep(3.0)                          # 終わって「何かキー」を待つ間（#70: ここで fifo_stall が増えていた）
    c1 = d.counts()
    st = d.remote('RSTAT', 10, until=('RSTAT',))
    d.keys(' ', gap=2.0); need(d.to_list(), 'did not return to the list')
    return scr, c0, c1, st


@scene('run_ruby', 'normal')
def t_rb(d, a):
    scr, c0, c1, st = _run_prog(d, testapp_dev.TOP + '/ruby/MANDEL.RB', 60)
    need(any(re.search(r'コンパイル [0-9.]+ 秒  実行 [0-9.]+ 秒', r) for r in scr), 'no timing on the status line')
    need(any('\tRSTAT\t' in l and '実行' in l for l in st), 'RSTAT not in the fixed form: %s' % st)


@scene('run_python', 'normal')
def t_py(d, a): _run_prog(d, testapp_dev.TOP + '/python/mandel.py', 60)


@scene('run_basic', 'normal')
def t_bas(d, a): _run_prog(d, testapp_dev.TOP + '/basic/mandel.bas', 60)


@scene('run_sgx', 'normal')
def t_sgx(d, a): _run_prog(d, testapp_dev.TOP + '/sgx/mandel.sgx', 60)


@scene('fifo_stall_after_end', 'regression')   # #70: 終わって「何かキー」を待つ間に関所を下ろしていた
def t_70(d, a):
    _, c0, c1, _ = _run_prog(d, testapp_dev.TOP + '/ruby/MANDEL.RB', 60)
    need(c1['recover'] == c0['recover'] and c1['underrun'] == c0['underrun'], 'underrun/recover grew: %s -> %s' % (c0, c1))
    need(c1['fifo_stall'] - c0['fifo_stall'] <= 2, 'fifo_stall grew by %d' % (c1['fifo_stall'] - c0['fifo_stall']))


@scene('shell', 'normal')
def t_sh(d, a):
    d.remote('FCD S:/', 20); time.sleep(1.0)
    d.keys('h', gap=3.0); need(d.wait_screen(r'[%>$] *$|sgsh', 8), 'shell did not start')
    d.text('echo smoke$status 42'); d.keys('{ENTER}', gap=1.5)
    need(d.wait_screen(r'smoke0 42', 6), 'echo output not seen')
    d.text('exit'); d.keys('{ENTER}', gap=2.5); need(d.to_list(), 'did not return from the shell')


@scene('sgcalc', 'normal')
def t_calc(d, a):
    d.keys('{F12}', gap=4.0); need(d.wait_screen(r'A1:', 10), 'SGCALC did not open')
    d.text('123'); d.keys('{ENTER}', gap=1.0)
    need(d.wait_screen(r'\b123\b', 4), 'the typed number is not on the sheet')
    # 閉じるのはメニューから（UART では ESC と次のキーがつながるので Alt+F12 は届かない）: F12 -> ファイル -> 一番下の「終了」
    d.keys('{F12}', gap=1.5); d.keys(*(['{DOWN}'] * 6), gap=0.4); d.keys('{ENTER}', gap=2.0)
    scr = d.screen()
    if scr and any('Y = ' in r for r in scr): d.keys('n', gap=2.0)    # 保存しますか -> いいえ
    if not d.wait_screen(r'SGNANO FILER Rev', 6):
        d.remote('RSTOP', 10); time.sleep(3); raise Fail('Alt+F12 did not leave SGCALC (stopped with RSTOP)')


@scene('tracker', 'normal')
def t_trk(d, a):
    d.keys('{S-F11}', gap=4.0); need(d.wait_screen(r'SGNO TRACKER', 10), 'Shift+F11 did not open the tracker')
    d.keys('{F12}', gap=2.0)
    if not d.wait_screen(r'SGNANO FILER Rev', 6):
        d.remote('RSTOP', 10); time.sleep(3); raise Fail('F12 did not leave the tracker (stopped with RSTOP)')


@scene('clock', 'normal')
def t_clock(d, a):
    d.keys('{F11}', gap=2.0); need(d.wait_screen(r'NTP', 6), 'F11 did not show the clock')
    d.keys('{ESC}', gap=1.5); need(d.to_list(), 'did not close the clock')


@scene('settings', 'normal')
def t_set(d, a):
    before = d.screen()
    d.keys('{A-F8}', gap=1.5); need(d.screen() != before, 'Alt+F8 changed nothing')
    d.keys('{ESC}', gap=1.0); need(d.to_list(), 'did not close the settings')


@scene('context_menu', 'normal')
def t_menu(d, a):
    d.remote('FSEL ' + testapp_dev.TOP + '/ruby/MANDEL.RB', 30); time.sleep(1.5)
    before = d.screen()
    d.keys('{MENU}', gap=1.5); need(d.screen() != before, 'the menu key changed nothing')
    d.keys('{ESC}', gap=1.0); need(d.to_list(), 'did not close the context menu')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--only'); ap.add_argument('--list', action='store_true')
    ap.add_argument('--drive', default='A'); ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    if a.list:
        for n, k, _ in TESTS: print('%-22s %s' % (n, k))
        return 0
    want = set(a.only.split(',')) if a.only else None
    # 【2026-12-13】選んだ場面が使う種類だけを展開する（場面の本体のソースから
    # S:/testapp/<種類>/ を拾う）。4 種類を全部広げると約 1.84MB 要り、S: に
    # 試しのファイルが少し増えただけで満杯になって、場面を回す前に落ちた
    # 【2026-12-16】パッチ 2 で S: の空きが減ったので、場面ごとに要る種類へ
    # 入れ替える（4 種類を同時に広げない。test_launch.py と同じ考え方）
    def scene_kinds(fn):
        return set(re.findall(r'testapp/(%s)/' % '|'.join(testapp_dev.KINDS),
                              inspect.getsource(fn)))
    d = Dev()
    # 【2026-11-28】試し用のドライブの準備（区画を調べ終えて中身を読める）まで 60 秒待つ。リセットの直後に回すと、HDD の区画を
    # 調べている間（14 秒余り）に A: を使う試しへ進み、5 本が「名前の窓が開かない」「ZPUT が No such file or directory」で落ちた
    dr = {}
    end = time.time() + 60
    while time.time() < end:
        dr = {l.split('\t')[2]: l.split('\t')[3] for l in d.remote('DRIVES', 20, until=('DRIVES',)) if l.startswith('@SG\tDRV\t')}
        if dr.get(a.drive) in ('1', '3', '4') and d.ls('%s:/' % a.drive) is not None: break
        time.sleep(3)
    if dr.get(a.drive) not in ('1', '3', '4'):
        print('drive %s: is not a FAT/exFAT/NTFS drive (%s); stop' % (a.drive, dr)); return 2
    res = []
    d.to_list()
    cur = set()
    for n, k, fn in TESTS:
        if want and n not in want: continue
        ks = scene_kinds(fn)
        if ks and ks != cur:
            d.ser.close()
            testapp_dev.ensure(tuple(sorted(ks)))
            d.ser = serial.Serial('/dev/ttyACM0', 921600, timeout=0.2)
            if not d.wait_ready():
                print('the filer did not settle before %s' % n, flush=True)
                return 1
            d.to_list()
            cur = ks
        t0 = time.time()
        try:
            fn(d, a); r, why = 'PASS', ''
        except Skip as e: r, why = 'SKIP', str(e)
        except Fail as e: r, why = 'FAIL', str(e)
        except Exception as e: r, why = 'FAIL', '%s: %s' % (type(e).__name__, e)
        print('%-4s %-22s %-10s %5.1fs  %s' % (r, n, k, time.time() - t0, why), flush=True)
        res.append(r)
        if r != 'PASS': d.to_list()
    if not a.keep:
        w = '%s:/!sgtest' % a.drive
        for f in (d.ls(w) or {}): d.remote('DEL %s/%s' % (w, f), 30)
        d.remote('DEL ' + w, 30)
    print('DEVICE TEST: %d pass, %d fail, %d skip' % (res.count('PASS'), res.count('FAIL'), res.count('SKIP')))
    return 1 if 'FAIL' in res else 0


if __name__ == '__main__':
    sys.exit(main())
