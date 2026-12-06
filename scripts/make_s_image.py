#!/usr/bin/env python3
"""リリースの S: の像を、前の版の像から作る（2026-12-05、alpha3-2026.12-rc1 から）。

    python3 scripts/make_s_image.py <前の版の s_drive_4m.bin> <出力の s_drive_4m.bin> [--mtools <mtools の bin>]

docs/release/RELEASE_PROCESS.md §4 の 5 の手順を道具にしたもの:
  1. 前の版の像を写し、中のファイルごとに今の元（build/sgx・build/locale・samples・resources・apps）を名前で引く。
     元が 1 つに決まり中身が違うものだけを入れ替える（決まらないものは REPLACE_SRC で元を決める）。
  2. ADD の表のファイルを足す（無いフォルダは作る）。REMOVE の表のファイルを消す。
  3. 試しの VGM（testapp/vgmchips）は scripts/make_test_vgm.py で作り直したものにそろえる。
  4. SystemSettings/FileTypes.cfg に FILETYPES_ADD の行を足す（同じ拡張子の行が無いときだけ）。
  5. 日時は 2026-10-04 12:00（日本時間）にそろえ、fsck.fat -n が通ることを確かめる。

mtools はシステムに入れず、`apt-get download mtools` を展開したものを --mtools で渡す。
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 元が 2 つ以上あるファイルの元（像の中の道 -> リポジトリの道）
REPLACE_SRC = {
    'testapp/mode3.rb': 'samples/ruby/testapp/mode3.rb',
}

# 足すファイル（像の中の道 -> リポジトリの道）。α3 で増えたプログラムと見本
ADD = {
    'bin/sidplay.sgx': 'build/sgx/sidplay.sgx',
    'bin/pdfview.sgx': 'build/sgx/pdfview.sgx',
    'bin/fumit.sgx': 'build/sgx/fumit.sgx',
    'testapp/gjlist.sgx': 'build/sgx/gjlist.sgx',
    'testapp/lowres4.rb': 'samples/ruby/lowres4.rb',
    'testapp/lr4demo.sgx': 'build/sgx/lr4demo.sgx',
    'testapp/m7plane.sgx': 'build/sgx/m7plane.sgx',
    'testapp/mode0_vgm.sgx': 'build/sgx/mode0_vgm.sgx',
    'testapp/mode6_15k.sgx': 'build/sgx/mode6_15k.sgx',
    'testapp/mode6_24k.sgx': 'build/sgx/mode6_24k.sgx',
    'testapp/mode6_256.sgx': 'build/sgx/mode6_256.sgx',
    'testapp/mode8.sgx': 'build/sgx/mode8.sgx',
    'testapp/mode8_vgm.sgx': 'build/sgx/mode8_vgm.sgx',
    'testapp/mode8.rb': 'samples/ruby/mode8.rb',
    'testapp/mode8.py': 'samples/python/mode8.py',
    'testapp/mode8.bas': 'samples/basic/mode8.bas',
    'testapp/mode9.sgx': 'build/sgx/mode9.sgx',
    'testapp/mode9_vgm.sgx': 'build/sgx/mode9_vgm.sgx',
    'testapp/mode9.rb': 'samples/ruby/mode9.rb',
    'testapp/mode9.py': 'samples/python/mode9.py',
    'testapp/mode9.bas': 'samples/basic/mode9.bas',
    'testapp/objxform.sgx': 'build/sgx/objxform.sgx',
    'testapp/xfbench.sgx': 'build/sgx/xfbench.sgx',
    'testapp/xfdemo.sgx': 'build/sgx/xfdemo.sgx',
    'testapp/xfdemo31.sgx': 'build/sgx/xfdemo31.sgx',
    'testapp/xfdemo.rb': 'samples/ruby/xfdemo.rb',
    'testapp/xfdemo.py': 'samples/python/xfdemo.py',
    'testapp/xfdemo.bas': 'samples/basic/xfdemo.bas',
    'testapp/ttfdemo.sgx': 'build/sgx/ttfdemo.sgx',
    'testapp/ttfdemo.rb': 'samples/ruby/ttfdemo.rb',
    'testapp/ttfdemo.py': 'samples/python/ttfdemo.py',
    'testapp/ttfdemo.bas': 'samples/basic/ttfdemo.bas',
    'testapp/tex.png': 'samples/ttfdemo/tex.png',
    'testapp/tex_alpha.png': 'samples/ttfdemo/tex_alpha.png',
}

# 消すファイル（前の版の像に残っていた開発中のもの）
REMOVE = [
    'SystemSettings/sgsh_history',  # α2 の像に開発中のシェルの履歴が入っていた
]

# 試しの VGM: make_test_vgm.py が作るもののうち、像に置くもの
VGMCHIPS = [
    't_ay8910.vgm', 't_c352.vgm', 't_k054539.vgm', 't_msm5205.vgm', 't_nes.vgm',
    't_sn76489.vgm', 't_x68k.vgz', 't_ym2151.vgm', 't_ym2203.vgm', 't_ym2608.vgm',
    't_ym2608_rhythm.vgm', 't_ym2610.vgm', 't_ym2610_adpcm.vgm', 't_ym2610b.vgm',
    't_ym2612.vgm', 't_ym2612_dac.vgm', 't_ym3526.vgm', 't_ym3812.vgm', 't_ymf262.vgm',
]

FILETYPES_ADD = [
    'sid = S:/bin/sidplay.sgx %f',
    'pdf = S:/bin/pdfview.sgx %f',
]

STAMP = '2026-10-04 12:00:00 +0900'


def sha(p):
    with open(p, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('base')
    ap.add_argument('out')
    ap.add_argument('--mtools', default='')
    a = ap.parse_args()
    mt = (lambda n: os.path.join(a.mtools, n)) if a.mtools else (lambda n: n)
    env = dict(os.environ)
    rc = tempfile.NamedTemporaryFile('w', delete=False)
    rc.write('mtools_skip_check=1\n')
    rc.close()
    env['MTOOLSRC'] = rc.name

    def m(*args, **kw):
        return subprocess.run(list(args), env=env, check=True, **kw)

    work = tempfile.mkdtemp()
    tree = os.path.join(work, 'tree')
    os.mkdir(tree)
    shutil.copyfile(a.base, a.out)
    m(mt('mcopy'), '-s', '-n', '-m', '-i', a.out, '::/', tree + '/')

    # 元の索引（名前 -> 道）
    idx = {}
    def add(p):
        idx.setdefault(os.path.basename(p).lower(), []).append(p)
    for f in os.listdir(os.path.join(R, 'build/sgx')):
        if f.endswith('.sgx'):
            add(os.path.join(R, 'build/sgx', f))
    add(os.path.join(R, 'build/locale/locales.7z'))
    for top in ('samples', 'resources', 'apps'):
        for d, ds, fs in os.walk(os.path.join(R, top)):
            ds[:] = [x for x in ds if not x.startswith('build') and x not in ('.git', 'provenance')]
            for f in fs:
                add(os.path.join(d, f))

    vgm = os.path.join(work, 'vgm')
    os.mkdir(vgm)
    subprocess.run([sys.executable, os.path.join(R, 'scripts/make_test_vgm.py'), vgm], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    put = {}  # 像の中の道 -> 書く元
    ambig = []
    for d, ds, fs in os.walk(tree):
        for f in fs:
            rel = os.path.relpath(os.path.join(d, f), tree)
            if rel.startswith('testapp/vgmchips/'):
                continue
            if rel in REPLACE_SRC:
                src = os.path.join(R, REPLACE_SRC[rel])
            else:
                cands = {}
                for c in idx.get(f.lower(), []):
                    cands.setdefault(sha(c), c)
                if not cands:
                    continue
                if len(cands) > 1:
                    ambig.append((rel, sorted(cands.values())))
                    continue
                src = next(iter(cands.values()))
            if sha(src) != sha(os.path.join(d, f)):
                put[rel] = src
    if ambig:
        for rel, c in ambig:
            print('AMBIGUOUS', rel, c)
        sys.exit('元が決まらないファイルがある。REPLACE_SRC に書く')
    for rel, src in ADD.items():
        put[rel] = os.path.join(R, src)
    for name in VGMCHIPS:
        put['testapp/vgmchips/' + name] = os.path.join(vgm, name)

    # FileTypes.cfg
    ft = os.path.join(tree, 'SystemSettings/FileTypes.cfg')
    with open(ft, encoding='utf-8') as f:
        text = f.read()
    exts = {l.split('=')[0].strip() for l in text.splitlines() if '=' in l and not l.startswith('#')}
    extra = [l for l in FILETYPES_ADD if l.split('=')[0].strip() not in exts]
    if extra:
        newft = os.path.join(work, 'FileTypes.cfg')
        with open(newft, 'w', encoding='utf-8', newline='') as f:
            f.write(text.rstrip('\n') + '\n' + '\n'.join(extra) + '\n')
        put['SystemSettings/FileTypes.cfg'] = newft

    for rel in REMOVE:
        if os.path.exists(os.path.join(tree, rel)):
            m(mt('mdel'), '-i', a.out, '::/' + rel)
            print('removed', rel)

    stage = os.path.join(work, 'stage')
    made = set()
    for rel in sorted(put):
        src = put[rel]
        if not os.path.exists(src):
            sys.exit('元が無い: ' + src)
        dst = os.path.join(stage, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        subprocess.run(['touch', '-d', STAMP, dst], check=True)
        parts = rel.split('/')[:-1]
        for i in range(1, len(parts) + 1):
            dd = '/'.join(parts[:i])
            if dd not in made and not os.path.isdir(os.path.join(tree, dd)):
                m(mt('mmd'), '-i', a.out, '::/' + dd)
            made.add(dd)
        m(mt('mcopy'), '-o', '-m', '-i', a.out, dst, '::/' + rel)
        print('put', rel, '<-', os.path.relpath(src, R) if src.startswith(R) else os.path.basename(src))

    # 書いたものを取り出して照らし合わせる
    chk = os.path.join(work, 'chk')
    os.mkdir(chk)
    m(mt('mcopy'), '-s', '-n', '-m', '-i', a.out, '::/', chk + '/')
    bad = [rel for rel in put if sha(os.path.join(chk, rel)) != sha(put[rel])]
    for rel in REMOVE:
        if os.path.exists(os.path.join(chk, rel)):
            bad.append(rel)
    if bad:
        sys.exit('照らし合わせが合わない: %s' % bad)
    r = subprocess.run(['/sbin/fsck.fat', '-n', a.out], capture_output=True, text=True)
    print(r.stdout.strip().splitlines()[-1] if r.stdout else '', 'fsck rc', r.returncode)
    if r.returncode:
        print(r.stdout, r.stderr)
        sys.exit('fsck.fat が通らない')
    n = sum(len(fs) for _, _, fs in os.walk(chk))
    print('files %d, put %d, removed %d' % (n, len(put), len(REMOVE)))
    shutil.rmtree(work)
    os.unlink(rc.name)


if __name__ == '__main__':
    main()
