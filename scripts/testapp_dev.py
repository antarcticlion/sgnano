#!/usr/bin/env python3
"""実機の testapp（既定 A:/testapp。S:/testapp/<種類>.7z の形なら展開・片づけ）を用意する（2026-12-11）。

見本は S: の空きのため種類ごとの 7z にしてある（make_testapp_7z.py）。試しの
スクリプトは始める前に ensure() を呼び、S:/testapp/<種類>/ に展開してから使う。

  python3 scripts/testapp_dev.py extract [種類...]   無いものだけ展開する（ほかは残す）
  python3 scripts/testapp_dev.py clean [種類...]     展開したフォルダを消す

種類: ruby python basic sgx sgcalc_demo vgmchips media（省くと全部）
"""
import os
import subprocess
import sys
import tempfile
import time

import serial

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = '/dev/ttyACM0'
# 【2026-12-18】testapp は A: に置く（2026-12-17 ユーザー指示。別アーカイブを展開したもの）。S: の 7z の形で
# 試すときは SGNANO_TESTAPP=S:/testapp。S: 以外は配った中身そのものなので、片づけ（フォルダの削除）をしない
TOP = os.environ.get('SGNANO_TESTAPP', 'A:/testapp')
PACKED = TOP.upper().startswith('S:')
KINDS = ('ruby', 'python', 'basic', 'sgx', 'sgcalc_demo', 'vgmchips', 'media')
EXT = {'.rb': 'ruby', '.py': 'python', '.bas': 'basic', '.sgx': 'sgx'}

EXTRACT = '''ARGV.each do |k|
  d = "%s/" + k
  Dir.mkdir(d) unless File.directory?(d)
  puts "TADEV #{k} #{Machine::Archive.extract(d + ".7z", d)}"
end
puts "TADEV end"
''' % TOP
CLEAN = '''def rmr(d)
  Dir.entries(d).each do |e|
    next if e == "." || e == ".."
    p = d + "/" + e
    File.directory?(p) ? rmr(p) : File.delete(p)
  end
  Dir.rmdir(d)
end
ARGV.each { |k| d = "%s/" + k ; rmr(d) if File.directory?(d) }
puts "TADEV end"
''' % TOP


def path(name):
    """見本の名前 -> 展開したあとの実機のパス"""
    return '%s/%s/%s' % (TOP, EXT[os.path.splitext(name)[1].lower()], name)


def _remote(line, until, limit):
    with serial.Serial(PORT, 921600, timeout=0.1) as s:
        s.reset_input_buffer()
        s.write(b'\x1e' + line.encode() + b'\n')
        b, t = b'', time.time()
        while time.time() - t < limit and not any(u in b for u in until):
            b += s.read(4096)
        time.sleep(0.2)
        b += s.read(4096)
    return b.decode('utf-8', 'replace').replace('\r', '')


def folders():
    t = _remote('LIST ' + TOP, (b'LIST\tEND', b'@SG\tERR'), 20)
    if 'LIST\tEND' not in t:
        sys.exit('testapp_dev: cannot list %s:\n%s' % (TOP, t))
    rows = [x.split('\t') for x in t.split('\n')]
    return {r[6] for r in rows if len(r) >= 7 and r[2] == 'D'}


def _run(source, kinds):
    """小さい Ruby を送って走らせ、終わったらファイラーへ戻して消す"""
    with tempfile.TemporaryDirectory() as w:
        f = os.path.join(w, '_tadev.rb')
        with open(f, 'w') as h:
            h.write(source)
        subprocess.run([sys.executable, os.path.join(ROOT, 'scripts/zm.py'),
                        'put', '--remote-dir', TOP, f],
                       check=True, stdout=subprocess.DEVNULL)
    out = _remote('RBRUN %s/_tadev.rb\t%s' % (TOP, '\t'.join(kinds)),
                  (b'TADEV end', b'@SG\tERR', b'[boot] start'), 400)
    time.sleep(1.0)
    with serial.Serial(PORT, 921600, timeout=0.1) as s:
        s.write(b' ')  # 終わりの「何かキー」
    time.sleep(2.0)
    _remote('DEL %s/_tadev.rb' % TOP, (b'@SG\tOK', b'@SG\tERR'), 20)
    if 'TADEV end' not in out:
        sys.exit('testapp_dev: the script on the board failed:\n' +
                 out[-1500:])


def ensure(kinds=KINDS, only=True):
    """まだ展開していない種類だけを展開する（ポートを開く前に呼ぶ）。

    only なら、kinds に無い展開済みの種類を先に片づける（2026-12-13）。全部を
    広げると約 2.3MB で S: に入らないことがあるので、試しは要る種類だけを
    広げる。1 つずつ回す試しは ensure((種類,)) を種類ごとに呼ぶ"""
    have = folders()
    if not PACKED:
        miss = [k for k in kinds if k not in have]
        if miss:
            sys.exit('testapp_dev: %s has no folder: %s' % (TOP, ' '.join(miss)))
        return
    if only:
        drop = [k for k in KINDS if ((k in have) and (k not in kinds))]
        if drop:
            print('cleaning on the board: ' + ' '.join(drop), flush=True)
            _run(CLEAN, drop)
            have -= set(drop)
    need = [k for k in kinds if k not in have]
    if need:
        print('extracting on the board: ' + ' '.join(need), flush=True)
        _run(EXTRACT, need)


def clean(kinds=KINDS):
    if not PACKED:
        return
    have = folders()
    drop = [k for k in kinds if k in have]
    if drop:
        _run(CLEAN, drop)


if __name__ == '__main__':
    a = sys.argv[1:]
    if (not a or a[0] not in ('extract', 'clean') or
            any(k not in KINDS for k in a[1:])):
        sys.exit(__doc__)
    if a[0] == 'extract':
        ensure((tuple(a[1:]) or KINDS), only=False)  # 手で足すときは残す
    else:
        clean(tuple(a[1:]) or KINDS)
