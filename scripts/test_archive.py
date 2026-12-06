#!/usr/bin/env python3
"""圧縮と書庫の層（src/archive/）のホスト試験（2026-11-17）。

ファームと同じソースをホストで組み（scripts/host_arc/build.sh）、次を確かめる:
  1. 7 つの形（無圧縮・deflate・zlib・gzip・bzip2・LZMA・xz）の往復と、Python の gzip / bz2 / lzma / zlib で読めること・Python が作ったものを読めること
  2. 作業場を 3MB に絞っても圧縮でき、使った作業場がそれを越えないこと（実機の PSRAM の空きの見当）
  3. 書庫を作る（ZIP: 無圧縮・deflate・bzip2・LZMA、7z、tar と .tar.gz / .tar.bz2 / .tar.xz / .tar.lzma）。1 回で書き直す形と 2 回とおす形。
     自分で展開して元と一致、Python の zipfile / tarfile と 7z（あれば）・GNU tar で展開して元と一致
  4. PC の道具が作った書庫（7z の LZMA / LZMA2 / BCJ / 無圧縮 / ソリッドでない、ZIP、GNU と pax の tar、xz の既定の辞書）を 3MB の作業場で展開
  5. 壊れたものは EDATA（CRC の不一致）で断る
元のフォルダには日本語の名前・空のファイル・空のフォルダ・100 バイトを越えるパスを混ぜる。
"""
import bz2, gzip, lzma, os, random, shutil, subprocess, sys, tarfile, tempfile, zipfile, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FAIL = []
def check(ok, what):
    print(('  OK  ' if ok else '  NG  ') + what)
    if not ok: FAIL.append(what)

def run(tool, *args, env=None):
    e = dict(os.environ); e.update(env or {})
    r = subprocess.run([tool, *args], capture_output=True, text=True, env=e)
    return r.returncode, (r.stdout + r.stderr)

def peak_of(out):
    for w in out.split('\n'):
        if 'peak' in w:
            return int(w.split('peak')[1].split()[0])
    return -1

def same_tree(a, b):
    return subprocess.run(['diff', '-r', a, b], capture_output=True).returncode == 0

def main():
    d = tempfile.mkdtemp(prefix='arc_')
    tool = os.path.join(d, 'arctool')
    r = subprocess.run([os.path.join(ROOT, 'scripts', 'host_arc', 'build.sh'), tool], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr); return 1
    # 元のフォルダ
    src = os.path.join(d, 'src')
    shutil.copytree(os.path.join(ROOT, 'src', 'filer'), os.path.join(src, 'filer'))
    os.makedirs(os.path.join(src, '日本語 フォルダ', '空'))
    with open(os.path.join(src, '日本語 フォルダ', 'テキスト.txt'), 'w', encoding='utf-8') as f: f.write('こんにちは\n')
    open(os.path.join(src, 'empty.bin'), 'wb').close()
    deep = os.path.join(src, 'd' * 60, 'e' * 60)
    os.makedirs(deep)
    with open(os.path.join(deep, 'f' * 60 + '.txt'), 'w') as f: f.write('long path\n')
    rnd = random.Random(1)
    with open(os.path.join(src, 'random.bin'), 'wb') as f: f.write(bytes(rnd.randrange(256) for _ in range(300000)))
    blob = open(os.path.join(ROOT, 'src', 'filer', 'filer.c'), 'rb').read() * 3
    bpath = os.path.join(d, 'blob.bin')
    with open(bpath, 'wb') as f: f.write(blob)

    print('[1] 7 つの形の往復と Python との行き来')
    py_dec = {'gzip': gzip.decompress, 'bzip2': bz2.decompress, 'xz': lzma.decompress, 'lzma': lambda b: lzma.decompress(b, format=lzma.FORMAT_ALONE),
              'zlib': zlib.decompress, 'deflate': lambda b: zlib.decompress(b, -15), 'store': lambda b: b}
    py_enc = {'gzip': gzip.compress, 'bzip2': bz2.compress, 'xz': lzma.compress, 'lzma': lambda b: lzma.compress(b, format=lzma.FORMAT_ALONE),
              'zlib': zlib.compress, 'deflate': lambda b: zlib.compress(b)[2:-4], 'store': lambda b: b}
    for fmt in ['store', 'deflate', 'zlib', 'gzip', 'bzip2', 'lzma', 'xz']:
        c, r_ = os.path.join(d, 'c.' + fmt), os.path.join(d, 'r.' + fmt)
        rc1, _ = run(tool, 'c', fmt, '6', bpath, c)
        rc2, _ = run(tool, 'd', fmt, c, r_)
        ok = rc1 == 0 and rc2 == 0 and open(r_, 'rb').read() == blob
        try: ok = ok and py_dec[fmt](open(c, 'rb').read()) == blob
        except Exception as e: ok = False; print('     ', e)
        p = os.path.join(d, 'p.' + fmt)
        with open(p, 'wb') as f: f.write(py_enc[fmt](blob))
        rc3, _ = run(tool, 'd', fmt, p, r_)
        ok = ok and rc3 == 0 and open(r_, 'rb').read() == blob
        check(ok, f'{fmt}: 往復・Python が読む・Python のものを読む（{len(blob)} -> {os.path.getsize(c)} B）')

    print('[2] 作業場 3MB での圧縮')
    for fmt in ['deflate', 'bzip2', 'lzma', 'xz']:
        for lvl in ['1', '9']:
            c, r_ = os.path.join(d, 'm.' + fmt), os.path.join(d, 'mr.' + fmt)
            rc1, o1 = run(tool, 'c', fmt, lvl, bpath, c, '3000000')
            rc2, o2 = run(tool, 'd', fmt, c, r_, '3000000')
            ok = rc1 == 0 and rc2 == 0 and open(r_, 'rb').read() == blob and 0 < peak_of(o1) <= 3000000 and 0 < peak_of(o2) <= 3000000
            check(ok, f'{fmt} -{lvl}: 圧縮の作業場 {peak_of(o1)} B・伸張 {peak_of(o2)} B')

    print('[3] 書庫を作って展開する')
    have7z = shutil.which('7z') is not None
    cases = [('zip', 'store'), ('zip', 'deflate'), ('zip', 'bzip2'), ('zip', 'lzma'), ('7z', 'store'),
             ('tar', 'store'), ('tar', 'gzip'), ('tar', 'bzip2'), ('tar', 'xz'), ('tar', 'lzma')]
    ext = {'store': 'tar', 'gzip': 'tar.gz', 'bzip2': 'tar.bz2', 'xz': 'tar.xz', 'lzma': 'tar.lzma'}
    for kind, method in cases:
        for p in (['0', '2'] if kind != 'tar' else ['0']):
            out = os.path.join(d, f'a_{kind}_{method}_{p}.' + (ext[method] if kind == 'tar' else kind))
            rc, o = run(tool, 'create', kind, method, '6', p, out, src, env={'ARC_MEMLIM': '3000000'})
            x = os.path.join(d, 'x'); shutil.rmtree(x, ignore_errors=True); os.makedirs(x)
            rc2, o2 = run(tool, 'x', out, x, env={'ARC_MEMLIM': '3000000'})
            ok = rc == 0 and rc2 == 0 and same_tree(src, os.path.join(x, 'src'))
            # ほかの読み手
            y = os.path.join(d, 'y'); shutil.rmtree(y, ignore_errors=True); os.makedirs(y)
            other = ''
            if kind == 'zip' and method in ('store', 'deflate', 'bzip2'):
                z = zipfile.ZipFile(out); ok = ok and z.testzip() is None; z.extractall(y); other = 'zipfile'
                ok = ok and same_tree(src, os.path.join(y, 'src'))
            elif kind == 'tar':
                with tarfile.open(out) as t: t.extractall(y, filter='data')
                ok = ok and same_tree(src, os.path.join(y, 'src')); other = 'tarfile'
                g = os.path.join(d, 'g'); shutil.rmtree(g, ignore_errors=True); os.makedirs(g)
                ok = ok and subprocess.run(['tar', '-xf', out, '-C', g], capture_output=True).returncode == 0 and same_tree(src, os.path.join(g, 'src')); other += '・GNU tar'
            if have7z and kind in ('zip', '7z'):
                y7 = os.path.join(d, 'y7'); shutil.rmtree(y7, ignore_errors=True)
                ok = ok and subprocess.run(['7z', 'x', '-o' + y7, out], capture_output=True).returncode == 0 and same_tree(src, os.path.join(y7, 'src'))
                other += ('・' if other else '') + '7z'
            check(ok, f'{os.path.basename(out)}: 作る（{"2 回とおし" if p == "2" else "書き直し"}・作業場 {peak_of(o)} B）・自分で展開・{other}')

    print('[4] PC の道具が作った書庫を 3MB で展開')
    made = []
    def mk(name, args):
        out = os.path.join(d, name)
        if subprocess.run(args + [out, 'src'], cwd=d, capture_output=True).returncode == 0: made.append(out)
    if have7z:
        mk('t_lzma2.7z', ['7z', 'a', '-t7z']); mk('t_lzma.7z', ['7z', 'a', '-t7z', '-m0=lzma']); mk('t_bcj.7z', ['7z', 'a', '-t7z', '-mf=BCJ'])
        mk('t_nosolid.7z', ['7z', 'a', '-t7z', '-ms=off']); mk('t_copy.7z', ['7z', 'a', '-t7z', '-m0=copy']); mk('t_7z.zip', ['7z', 'a', '-tzip'])
        mk('t_7zbz.zip', ['7z', 'a', '-tzip', '-mm=bzip2']); mk('t_7zlz.zip', ['7z', 'a', '-tzip', '-mm=lzma'])
    for name, opt in [('t_gnu.tar.gz', '-czf'), ('t_gnu.tar.bz2', '-cjf'), ('t_gnu.tar.xz', '-cJf')]:
        out = os.path.join(d, name)
        if subprocess.run(['tar', opt, out, 'src'], cwd=d, capture_output=True).returncode == 0: made.append(out)
    out = os.path.join(d, 't_pax.tar')
    if subprocess.run(['tar', '--format=posix', '-cf', out, 'src'], cwd=d, capture_output=True).returncode == 0: made.append(out)
    out = os.path.join(d, 't_py.zip')
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for r0, ds, fs in os.walk(src):
            for n in ds + fs: z.write(os.path.join(r0, n), os.path.relpath(os.path.join(r0, n), d))
    made.append(out)
    for out in made:
        x = os.path.join(d, 'x'); shutil.rmtree(x, ignore_errors=True); os.makedirs(x)
        rc, o = run(tool, 'x', out, x, env={'ARC_MEMLIM': '3000000'})
        check(rc == 0 and same_tree(src, os.path.join(x, 'src')), f'{os.path.basename(out)}: 作業場 {peak_of(o)} B')

    print('[5] 壊れたものを断る')
    for out in [os.path.join(d, 'a_zip_deflate_0.zip'), os.path.join(d, 'a_tar_gzip_0.tar.gz'), os.path.join(d, 'a_7z_store_0.7z'), os.path.join(d, 'a_tar_xz_0.tar.xz')]:
        b = bytearray(open(out, 'rb').read())
        b[len(b) // 3] ^= 0x55
        bad = out + '.bad' + os.path.splitext(out)[1]
        if out.endswith('.tar.gz'): bad = out[:-7] + '_bad.tar.gz'
        if out.endswith('.tar.xz'): bad = out[:-7] + '_bad.tar.xz'
        with open(bad, 'wb') as f: f.write(b)
        x = os.path.join(d, 'x'); shutil.rmtree(x, ignore_errors=True); os.makedirs(x)
        rc, o = run(tool, 'x', bad, x)
        check(rc != 0, f'{os.path.basename(out)} の 1 バイトを壊す -> 断る（{o.strip().splitlines()[-1] if o.strip() else ""}）')

    shutil.rmtree(d, ignore_errors=True)
    print(f'archive: {"OK" if not FAIL else "NG"}  ({len(FAIL)} failures)')
    return 1 if FAIL else 0

sys.exit(main())
