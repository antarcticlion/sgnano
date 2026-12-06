#!/usr/bin/env python3
"""S: の更新の配布物を作る（2026-11-28、ユーザー指示: パッチではファームと更新したファイルを添付し、S: へは Ruby のインストーラで入れる）。

  python3 scripts/make_s_update.py <リリース ID> [出力フォルダ]

出力フォルダ（既定 build_release/<ID>/s_update）の下に
  sgnano-<ID>-s-update/
    install.rb   restore.rb   README.txt   MANIFEST.txt
    update/<S: のフォルダの / を _ にした名前>.zip   （S: のフォルダごとに 1 つ、無圧縮。中の名前はファイルの名前だけ）
と、それを固めた sgnano-<ID>-s-update.zip を作る。MANIFEST.txt は「道<TAB>大きさ<TAB>CRC32」（install.rb が照らし合わせる）。

入れるファイルは下の FILES（S: の道 -> 元）。α2（alpha2-2026.11）の S: の像と比べて、ソースが変わったものと新しいものだけ
（SGX の組み直しで中身が変わっただけのものは入れない。2026-11-28 に洗い出した）。版を出すたびに見直すこと。
"""
import os, shutil, sys, zipfile, zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

# S: の道 -> リポジトリの中の元（alpha2-2026.11 -> alpha2-2026.11.2）
FILES = [
    # 画面・音のプレイヤー（スペクトログラムの直し・範囲の切り替え・音量 200%）
    ('bin/mplay.sgx',              'build/sgx/mplay.sgx'),
    ('bin/vgmplay.sgx',            'build/sgx/vgmplay.sgx'),
    # C64 の SID の曲のプレイヤー（新しい）
    ('bin/sidplay.sgx',            'build/sgx/sidplay.sgx'),
    # ps: Core 0 のサブタスクとコアの列（ABI 5.19）
    ('sbin/ps.sgx',                'build/sgx/ps.sgx'),
    # 表示の言語（全言語の訳の直し・キーの名前の誤訳の直し・壁紙の文）
    ('SystemFiles/Locale/locales.7z', 'build/locale/locales.7z'),
    # テスト用アプリ: ADC の録音の止め、JUMPS のパッドの上、負荷試験の結果の行、15kHz / 24kHz の画面
    ('testapp/adcrec.sgx',         'build/sgx/adcrec.sgx'),
    ('testapp/jumps.sgx',          'build/sgx/jumps.sgx'),
    ('testapp/jumps_vgm.sgx',      'build/sgx/jumps_vgm.sgx'),
    ('testapp/jumps.rb',           'samples/ruby/testapp/jumps.rb'),
    ('testapp/jumps_mp3.rb',       'samples/ruby/testapp/jumps_mp3.rb'),
    ('testapp/jumps_vgm.rb',       'samples/ruby/testapp/jumps_vgm.rb'),
    ('testapp/jumps.py',           'samples/python/testapp/jumps.py'),
    ('testapp/jumps.bas',          'samples/basic/testapp/jumps.bas'),
    ('testapp/stress.sgx',         'build/sgx/stress.sgx'),
    ('testapp/lr4demo.sgx',        'build/sgx/lr4demo.sgx'),
    ('testapp/lowres4.rb',         'samples/ruby/lowres4.rb'),
    ('testapp/mode6_256.sgx',      'build/sgx/mode6_256.sgx'),
    ('testapp/mode8.rb',           'samples/ruby/mode8.rb'),
    ('testapp/mode8.py',           'samples/python/mode8.py'),
    ('testapp/mode8.bas',          'samples/basic/mode8.bas'),
    ('testapp/mode8.sgx',          'build/sgx/mode8.sgx'),
    ('testapp/mode8_vgm.sgx',      'build/sgx/mode8_vgm.sgx'),
    ('testapp/mode9.sgx',          'build/sgx/mode9.sgx'),
    ('testapp/mode9_vgm.sgx',      'build/sgx/mode9_vgm.sgx'),
    ('testapp/mode9.rb',           'samples/ruby/mode9.rb'),
    ('testapp/mode9.py',           'samples/python/mode9.py'),
    ('testapp/mode9.bas',          'samples/basic/mode9.bas'),
] + [('testapp/mode%d.sgx' % m, 'build/sgx/mode%d.sgx' % m) for m in range(7)] \
  + [('testapp/mode%d_vgm.sgx' % m, 'build/sgx/mode%d_vgm.sgx' % m) for m in range(1, 7)] \
  + [('testapp/mode6_15k.sgx', 'build/sgx/mode6_15k.sgx'), ('testapp/mode6_24k.sgx', 'build/sgx/mode6_24k.sgx')]

README = """sgnano {id} - S: update
==========================================

[日本語]
このフォルダは、本体の S: ドライブ（内蔵フラッシュのシステムのドライブ）に入れる更新のファイルです。
先にファームウェア（sgnano-{id}-firmware.uf2）を書き込んでから使ってください。

1. このフォルダ（sgnano-{id}-s-update）を丸ごと USB メモリなどの外部のドライブに写します。
   （S: に写して走らせることはできません。控えを外部のドライブに取るためです）
2. 本体のファイラーでこのフォルダに入り、install.rb を Enter で走らせます。
3. ファイルの確かめ・S: の空きの確かめのあと、Y を押すと入れ始めます。
   上書きする S: のファイルは、このフォルダの backup/ の下に控えます。
   入れている間は ESC を押さないでください。
4. 終わったら本体を再起動します（Shift+F12）。

元に戻すときは、同じフォルダの restore.rb を Enter で走らせます（いちばん新しい控えから戻します）。
入れたファイルの一覧は MANIFEST.txt、結果は S:/SystemLogs/install_{id}.txt にあります。

[English]
This folder holds the files to update the S: drive (the system drive in the internal flash).
Write the firmware (sgnano-{id}-firmware.uf2) first.

1. Copy this whole folder (sgnano-{id}-s-update) to an external drive such as a USB memory stick.
   (It cannot be run from S:, because the backup is kept on the external drive.)
2. In the filer, open this folder and press Enter on install.rb.
3. After checking the files and the free space on S:, press Y to install.
   The files on S: that are replaced are backed up under backup/ in this folder.
   Do not press ESC while it is installing.
4. Restart when it is done (Shift+F12).

To undo, press Enter on restore.rb in the same folder (it restores from the newest backup).
The list of files is in MANIFEST.txt; the result is written to S:/SystemLogs/install_{id}.txt.
"""


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    rid = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'build_release', rid, 's_update')
    name = 'sgnano-%s-s-update' % rid
    top = os.path.join(out, name)
    if os.path.exists(top):
        shutil.rmtree(top)
    os.makedirs(os.path.join(top, 'update'))
    seen = set()
    groups = {}
    lines = ['# release %s' % rid, '# path\tsize\tcrc32 (S:/ relative)']
    for dst, src in FILES:
        if dst.lower() in seen:
            raise SystemExit('duplicate S: path: ' + dst)
        seen.add(dst.lower())
        sp = os.path.join(ROOT, src)
        if not os.path.isfile(sp):
            raise SystemExit('missing source: ' + src)
        d = open(sp, 'rb').read()
        groups.setdefault(os.path.dirname(dst), []).append((os.path.basename(dst), d))
        lines.append('%s\t%d\t%08x' % (dst, len(d), zlib.crc32(d) & 0xFFFFFFFF))
    # install.rb が Machine::Archive で展開する（ファイルからファイルへ C の側で流す。展開のとき CRC32 を確かめる）
    for g, files in groups.items():
        with zipfile.ZipFile(os.path.join(top, 'update', g.replace('/', '_') + '.zip'), 'w', zipfile.ZIP_STORED) as z:
            for n, d in files:
                zi = zipfile.ZipInfo(n, date_time=(2026, 11, 28, 0, 0, 0))
                zi.external_attr = 0o644 << 16
                z.writestr(zi, d)
    open(os.path.join(top, 'MANIFEST.txt'), 'w', newline='\n').write('\n'.join(lines) + '\n')
    for f in ('install.rb', 'restore.rb'):
        shutil.copy(os.path.join(ROOT, 'resources', 'update', f), os.path.join(top, f))
    open(os.path.join(top, 'README.txt'), 'w', newline='\r\n').write(README.format(id=rid))
    zp = os.path.join(out, name + '.zip')
    with zipfile.ZipFile(zp, 'w', zipfile.ZIP_DEFLATED) as z:
        for dp, dn, fn in os.walk(top):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                z.write(p, os.path.relpath(p, out))
    total = sum(os.path.getsize(os.path.join(ROOT, s)) for _, s in FILES)
    print('%s: %d files, %d bytes -> %s' % (name, len(FILES), total, zp))


if __name__ == '__main__':
    main()
