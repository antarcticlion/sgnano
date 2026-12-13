#!/usr/bin/env python3
"""S: の更新の配布物を作る（2026-11-28、ユーザー指示: パッチではファームと更新したファイルを添付し、S: へは Ruby のインストーラで入れる）。

  python3 scripts/make_s_update.py <リリース ID> [出力フォルダ] [--build-dir <build>] [--testapp-dir <ta7z>]

出力フォルダ（既定 build_release/<ID>/s_update）の下に
  sgnano-<ID>-s-update/
    install.rb   restore.rb   README.txt   MANIFEST.txt
    update/<S: のフォルダの / を _ にした名前>.zip   （S: のフォルダごとに 1 つ、無圧縮。中の名前はファイルの名前だけ）
と、それを固めた sgnano-<ID>-s-update.zip を作る。MANIFEST.txt は「道<TAB>大きさ<TAB>CRC32」（install.rb が照らし合わせる）。

alpha3-2026.12.1（2026-12-13）:
  - bin/pcemu.sgx・bin/pc98emu.sgx を新規追加（プレビュー版）
  - bin/fumit.sgx・bin/pdfview.sgx を更新（sgcalc はファームウェア内蔵）
  - S:/testapp を平置きから種類ごとの 7z へ置き換え（# purge testapp で既存を外部ドライブへ控え、約 1.8MB の空きを確保）
"""
import argparse
import os
import shutil
import sys
import zipfile
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

# S: の道 -> build ディレクトリからの相対パス（alpha3-2026.12 -> alpha3-2026.12.1）
BUILD_FILES = [
    # PC/AT・PC-9801 互換エミュレータ（プレビュー版、新規）
    ('bin/pcemu.sgx',   'sgx/pcemu.sgx'),
    ('bin/pc98emu.sgx', 'sgx/pc98emu.sgx'),
    # 更新アプリ（不具合修正・静的解析修正。sgcalc はファームウェア内蔵）
    ('bin/fumit.sgx',   'sgx/fumit.sgx'),
    ('bin/pdfview.sgx', 'sgx/pdfview.sgx'),
]

# 入れ替え前に中身を丸ごとバックアップして空にするフォルダ
PURGES = ['testapp']

README = """sgnano {id} - S: update
==========================================

[日本語]
このフォルダは、本体の S: ドライブ（内蔵フラッシュのシステムのドライブ）に入れる更新のファイルです。
先にファームウェア（sgnano-{id}-firmware.uf2）を書き込んでから使ってください。

主な更新内容:
- S:/bin/pcemu.sgx・S:/bin/pc98emu.sgx（プレビュー版）を追加
- S:/bin/fumit.sgx・pdfview.sgx を更新
- S:/testapp を 7z 書庫形式へ整理（S: の空き容量を約 1.8 MB 確保）

1. このフォルダ（sgnano-{id}-s-update）を丸ごと USB メモリなどの外部のドライブに写します。
   （S: に写して走らせることはできません。控えを外部のドライブに取るためです）
2. 本体のファイラーでこのフォルダに入り、install.rb を Enter で走らせます。
3. ファイルの確かめ・S: の空きの確かめのあと、Y を押すと入れ始めます。
   上書き・整理する S: のファイルは、このフォルダの backup/ の下に控えます。
   入れている間は ESC を押さないでください。
4. 終わったら本体を再起動します（Shift+F12）。

元に戻すときは、同じフォルダの restore.rb を Enter で走らせます（いちばん新しい控えから戻します）。
入れたファイルの一覧は MANIFEST.txt、結果は S:/SystemLogs/install_{id}.txt にあります。

[English]
This folder holds the files to update the S: drive (the system drive in the internal flash).
Write the firmware (sgnano-{id}-firmware.uf2) first.

Summary of updates:
- Added S:/bin/pcemu.sgx and S:/bin/pc98emu.sgx (preview builds)
- Updated S:/bin/fumit.sgx and pdfview.sgx
- Packed S:/testapp into per-kind .7z archives (~1.8 MB additional free space on S:)

1. Copy this whole folder (sgnano-{id}-s-update) to an external drive such as a USB memory stick.
   (It cannot be run from S:, because the backup is kept on the external drive.)
2. In the filer, open this folder and press Enter on install.rb.
3. After checking the files and the free space on S:, press Y to install.
   Existing files on S: that are replaced or reorganized are backed up under backup/ in this folder.
   Do not press ESC while it is installing.
4. Restart when it is done (Shift+F12).

To undo, press Enter on restore.rb in the same folder (it restores from the newest backup).
The list of files is in MANIFEST.txt; the result is written to S:/SystemLogs/install_{id}.txt.
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('rid', help='リリース ID（例: alpha3-2026.12.1）')
    ap.add_argument('out', nargs='?', help='出力フォルダ')
    ap.add_argument('--build-dir', default=os.path.join(ROOT, 'build'),
                    help='sgx/*.sgx がある build フォルダ')
    ap.add_argument('--testapp-dir', required=True,
                    help='make_testapp_7z.py で作った 7z と WTF4CH.* があるフォルダ')
    args = ap.parse_args()

    rid = args.rid
    out = args.out if args.out else os.path.join(ROOT, 'build_release', rid, 's_update')
    name = 'sgnano-%s-s-update' % rid
    top = os.path.join(out, name)
    if os.path.exists(top):
        shutil.rmtree(top)
    os.makedirs(os.path.join(top, 'update'))

    files_list = []
    for dst, rel in BUILD_FILES:
        files_list.append((dst, os.path.join(args.build_dir, rel)))
    for fn in sorted(os.listdir(args.testapp_dir)):
        p = os.path.join(args.testapp_dir, fn)
        if os.path.isfile(p):
            files_list.append(('testapp/' + fn, p))

    seen = set()
    groups = {}
    lines = ['# release %s' % rid]
    for pdir in PURGES:
        lines.append('# purge %s' % pdir)
    lines.append('# path\tsize\tcrc32 (S:/ relative)')

    total = 0
    for dst, sp in files_list:
        if dst.lower() in seen:
            raise SystemExit('duplicate S: path: ' + dst)
        seen.add(dst.lower())
        if not os.path.isfile(sp):
            raise SystemExit('missing source: ' + sp)
        with open(sp, 'rb') as f:
            d = f.read()
        total += len(d)
        groups.setdefault(os.path.dirname(dst), []).append((os.path.basename(dst), d))
        lines.append('%s\t%d\t%08x' % (dst, len(d), zlib.crc32(d) & 0xFFFFFFFF))

    # install.rb が Machine::Archive で展開する（ファイルからファイルへ C の側で流す。展開のとき CRC32 を確かめる）
    for g, files in groups.items():
        with zipfile.ZipFile(os.path.join(top, 'update', g.replace('/', '_') + '.zip'), 'w', zipfile.ZIP_STORED) as z:
            for n, d in files:
                zi = zipfile.ZipInfo(n, date_time=(2026, 12, 13, 0, 0, 0))
                zi.external_attr = 0o644 << 16
                z.writestr(zi, d)
    with open(os.path.join(top, 'MANIFEST.txt'), 'w', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    for f in ('install.rb', 'restore.rb'):
        shutil.copy(os.path.join(ROOT, 'resources', 'update', f), os.path.join(top, f))
    with open(os.path.join(top, 'README.txt'), 'w', newline='\r\n') as f:
        f.write(README.format(id=rid))
    zp = os.path.join(out, name + '.zip')
    with zipfile.ZipFile(zp, 'w', zipfile.ZIP_DEFLATED) as z:
        for dp, dn, fn in os.walk(top):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                z.write(p, os.path.relpath(p, out))
    print('%s: %d files, %d bytes -> %s' % (name, len(files_list), total, zp))


if __name__ == '__main__':
    main()
