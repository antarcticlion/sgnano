#!/usr/bin/env python3
"""S:/testapp の見本を、種類ごとの 7z にまとめる（2026-12-11）。

S: は 4MB しかなく、平文の testapp だけで 2.2MB（クラスタの切り上げ込み）を
占めていた。種類ごとに LZMA のソリッドの 7z にすると約 0.35MB になる。

  python3 scripts/make_testapp_7z.py <testapp のフォルダ> <出力のフォルダ>

できるもの: ruby python basic sgx sgcalc_demo vgmchips media（.7z）と、
平文のまま残す WTF4CH.mid / WTF4CH.vgz（S:/testapp/WTF4CH.* を絶対パスで
開く見本があるため）。書庫の中身はフォルダなしで入れる。ファイラーの X は
書庫の名前のフォルダへ展開するので、S:/testapp/ruby/mode0.rb の形になる。

見本は同じフォルダの WTF4CH.* と tex*.png を開くので、各言語と sgx の書庫には
それも入れる（ほかのドライブへ展開しても、そのまま動く）。
作り手はファームと同じ src/archive/（scripts/host_arc/、辞書 512KB）。
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIND = {'.rb': 'ruby', '.py': 'python', '.bas': 'basic', '.sgx': 'sgx'}
PLAIN = ('WTF4CH.mid', 'WTF4CH.vgz')
SHARED = PLAIN + ('tex.png', 'tex_alpha.png')


def tree(top):
    """top の下のファイルの相対パス -> 中身"""
    out = {}
    for d, _, fs in os.walk(top):
        for f in fs:
            p = os.path.join(d, f)
            with open(p, 'rb') as h:
                out[os.path.relpath(p, top)] = h.read()
    return out


def pack(src, out):
    """src（平文の testapp）を out に書庫と平文の 2 本にする。作った名前を返す"""
    os.makedirs(out, exist_ok=True)
    work = tempfile.mkdtemp()
    tool = os.path.join(work, 'arctool')
    subprocess.run([os.path.join(ROOT, 'scripts/host_arc/build.sh'), tool],
                   check=True, capture_output=True)
    kinds = {}
    for n in sorted(os.listdir(src)):
        p = os.path.join(src, n)
        if os.path.isdir(p):
            kinds[n] = [os.path.join(p, x) for x in sorted(os.listdir(p))]
        elif n.startswith('gfxsave.') or n.startswith('~'):
            continue  # gfx の見本が書き出したもの。元のファイルではない
        elif n not in SHARED:
            k = KIND.get(os.path.splitext(n)[1].lower(), 'media')
            kinds.setdefault(k, []).append(p)
    made = []
    for k, files in sorted(kinds.items()):
        if k in KIND.values():
            files = files + [os.path.join(src, s) for s in SHARED
                             if os.path.exists(os.path.join(src, s))]
        o = os.path.join(out, k + '.7z')
        if os.path.exists(o):
            os.remove(o)
        subprocess.run([tool, 'create', '7z', 'store', '2', '0', o] + files,
                       check=True, capture_output=True)
        # 確かめ: 自分の読み手（作業場 1.5MB）で展開し、元と 1 バイトずつ比べる
        x = os.path.join(work, 'x_' + k)
        os.mkdir(x)
        subprocess.run([tool, 'x', o, x], check=True, capture_output=True,
                       env=dict(os.environ, ARC_MEMLIM='1500000'))
        want = {}
        for f in files:
            if os.path.isdir(f):
                b = os.path.basename(f)
                want.update({os.path.join(b, r): v
                             for r, v in tree(f).items()})
            else:
                with open(f, 'rb') as h:
                    want[os.path.basename(f)] = h.read()
        if tree(x) != want:
            sys.exit('%s: the extracted files differ' % o)
        raw = sum((len(v) + 4095) // 4096 * 4 for v in want.values())
        print('%-15s %3d files %5d KB -> %4d KB' %
              (k + '.7z', len(want), raw,
               (os.path.getsize(o) + 4095) // 4096 * 4))
        made.append(k + '.7z')
    for n in PLAIN:
        if os.path.exists(os.path.join(src, n)):
            shutil.copyfile(os.path.join(src, n), os.path.join(out, n))
            made.append(n)
    shutil.rmtree(work)
    return made


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    pack(sys.argv[1], sys.argv[2])
