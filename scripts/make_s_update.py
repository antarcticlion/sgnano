#!/usr/bin/env python3
"""S: の更新の配布物を作る（2026-11-28、ユーザー指示: パッチではファームと更新したファイルを添付し、S: へは Ruby のインストーラで入れる）。

  python3 scripts/make_s_update.py <リリース ID> [出力フォルダ] [--build-dir <build>]

出力フォルダ（既定 build_release/<ID>/s_update）の下に
  sgnano-<ID>-s-update/
    install.rb   restore.rb   README.txt   MANIFEST.txt
    update/<S: のフォルダの / を _ にした名前>.zip   （S: のフォルダごとに 1 つ、無圧縮。中の名前はファイルの名前だけ）
と、それを固めた sgnano-<ID>-s-update.zip を作る。MANIFEST.txt は「道<TAB>大きさ<TAB>CRC32」（install.rb が照らし合わせる）。

alpha3-2026.12.2（2026-12-16）:
  - bin/less.sgx・bin/man.sgx と POSIX シェルユーティリティ 54 本を新規追加
  - bin/awk.sgx・sed.sgx・diff.sgx・df.sgx・find.sgx・grep.sgx・uuencode.sgx・uudecode.sgx を新規追加
  - bin/btop.sgx・bat.sgx・vdiff.sgx・cursesdemo.sgx を新規追加
  - bin/comrun.sgx を新規追加
  - bin/more.sgx・fumit.sgx・pc98emu.sgx と sbin/mem.sgx・ps.sgx を更新
  - マニュアルページ（build/man/en/man.7z・build/man/ja/man.7z）を S:/man へ追加
  - testapp は S: に含めない（S: のかわりに A: などの外部ドライブへ置く。別アーカイブ sgnano-<ID>-testapp.zip）
  - sgcc/sgas/make は S: に含めない（外部ストレージの bin/ へ別アーカイブ sgnano-<ID>-bin.zip）
"""
import argparse
import os
import shutil
import sys
import zipfile
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

# POSIX ユーティリティ 8 本（apps/CMakeLists.txt の個別ビルド）
POSIX_UTILS = [
    'awk', 'sed', 'diff', 'df', 'find', 'grep', 'uuencode', 'uudecode',
]

# POSIX シェルユーティリティ 54 本（apps/shutils/）
SHUTILS = [
    'basename', 'dirname', 'realpath', 'cat', 'cp', 'mkdir', 'mv', 'rm', 'rmdir', 'touch', 'ls', 'du',
    'head', 'tail', 'tee', 'wc', 'sort', 'uniq', 'cut', 'paste', 'fold', 'tr',
    'expand', 'unexpand', 'comm', 'cmp', 'cksum', 'od', 'dd', 'split', 'expr',
    'date', 'sleep', 'uname', 'id', 'logname', 'who', 'tty', 'logger', 'env', 'timeout', 'xargs', 'sh',
    'chgrp', 'chmod', 'chown', 'ln', 'mkfifo', 'readlink', 'mesg', 'nice', 'nohup', 'renice', 'stty',
]

# 新規のツール・言語処理系（sgcc/sgas/make は S: に置かず、別アーカイブで外部ストレージの bin/ へ）
TOOLS = [
    'cursesdemo', 'btop', 'bat', 'vdiff', 'comrun',
]

# S: の道 -> build ディレクトリからの相対パス（alpha3-2026.12.1 -> alpha3-2026.12.2）
BIN_SGX = [
    'fumit.sgx', 'pc98emu.sgx', 'more.sgx', 'less.sgx', 'man.sgx',
] + [n + '.sgx' for n in POSIX_UTILS + SHUTILS + TOOLS]
SBIN_SGX = ['mem.sgx', 'ps.sgx']
MAN_PAGES = ['en/man.7z', 'ja/man.7z']

BUILD_FILES = (
    [('bin/' + n, 'sgx/' + n) for n in BIN_SGX]
    + [('sbin/' + n, 'sgx/' + n) for n in SBIN_SGX]
    + [('man/' + n, 'man/' + n) for n in MAN_PAGES]
)

README = """sgnano {id} - S: update
==========================================

[日本語]
このフォルダは、本体の S: ドライブ（内蔵フラッシュのシステムのドライブ）に入れる更新のファイルです。
先にファームウェア（sgnano-{id}-firmware.uf2）を書き込んでから使ってください。
この更新は alpha3-2026.12.1 までの S: 更新を入れた S: 向けです（未適用なら先に 2026.12.1 の更新を入れてください）。

主な更新内容:
- S:/bin に POSIX シェルユーティリティ 54 本・awk/sed/diff/df/find/grep/uuencode/uudecode・less/man を追加
- S:/bin に btop/bat/vdiff/cursesdemo と comrun を追加
- S:/bin/more.sgx・fumit.sgx・pc98emu.sgx と S:/sbin/mem.sgx・ps.sgx を更新
- S:/man にマニュアルページ（英語・日本語）を追加
- testapp はこの更新に含めません。testapp は別の sgnano-{id}-testapp.zip を A: などの外部ドライブへ展開して使います
- sgcc/sgas/make はこの更新に含めません。別の sgnano-{id}-bin.zip を A: などの外部ドライブのルートへ展開し、A:/bin/ で使います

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
This update is for an S: drive that already has the S: update through alpha3-2026.12.1
(if not, apply the 2026.12.1 update first).

Summary of updates:
- Added 54 POSIX shell utilities, awk/sed/diff/df/find/grep/uuencode/uudecode, less and man to S:/bin
- Added btop/bat/vdiff/cursesdemo and comrun to S:/bin
- Updated S:/bin/more.sgx, fumit.sgx, pc98emu.sgx and S:/sbin/mem.sgx, ps.sgx
- Added manual pages (English and Japanese) to S:/man
- testapp is not included in this update. Extract the separate sgnano-{id}-testapp.zip to an external drive such as A:
- sgcc/sgas/make are not included in this update. Extract the separate sgnano-{id}-bin.zip to the root of an external drive such as A: and use A:/bin/

1. Copy this whole folder (sgnano-{id}-s-update) to an external drive such as a USB memory stick.
   (It cannot be run from S:, because the backup is kept on the external drive.)
2. In the filer, open this folder and press Enter on install.rb.
3. After checking the files and the free space on S:, press Y to install.
   Existing files on S: that are replaced are backed up under backup/ in this folder.
   Do not press ESC while it is installing.
4. Restart when it is done (Shift+F12).

To undo, press Enter on restore.rb in the same folder (it restores from the newest backup).
The list of files is in MANIFEST.txt; the result is written to S:/SystemLogs/install_{id}.txt.
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('rid', help='リリース ID（例: alpha3-2026.12.2）')
    ap.add_argument('out', nargs='?', help='出力フォルダ')
    ap.add_argument('--build-dir', default=os.path.join(ROOT, 'build'),
                    help='sgx/*.sgx・man/*/man.7z がある build フォルダ')
    args = ap.parse_args()

    rid = args.rid
    out = args.out if args.out else os.path.join(ROOT, 'build_release', rid, 's_update')
    name = 'sgnano-%s-s-update' % rid
    top = os.path.join(out, name)
    if os.path.exists(top):
        shutil.rmtree(top)
    os.makedirs(os.path.join(top, 'update'))

    files_list = [(dst, os.path.join(args.build_dir, rel)) for dst, rel in BUILD_FILES]
    files_list.sort(key=lambda x: x[0])

    seen = set()
    groups = {}
    lines = ['# release %s' % rid, '# path\tsize\tcrc32 (S:/ relative)']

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
    for g, files in sorted(groups.items()):
        with zipfile.ZipFile(os.path.join(top, 'update', g.replace('/', '_') + '.zip'), 'w', zipfile.ZIP_STORED) as z:
            for n, d in files:
                zi = zipfile.ZipInfo(n, date_time=(2026, 12, 16, 0, 0, 0))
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
