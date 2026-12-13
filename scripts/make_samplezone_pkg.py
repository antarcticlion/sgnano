#!/usr/bin/env python3
"""SAMPLE ZONE（samplezone.sgx + music/*.vgz）の S: インストーラ配布物を作る（2026-12-13）。

  python3 scripts/make_samplezone_pkg.py <リリース ID> [dist フォルダ] [出力フォルダ]

出力フォルダ（既定 build_release/<ID>/samplezone）の下に
  sgnano-<ID>-samplezone/
    install.rb   restore.rb   README.txt   MANIFEST.txt
    update/SampleZone.zip   update/SampleZone_music.zip
と、それを固めた sgnano-<ID>-samplezone.zip を作る。
"""
import os
import shutil
import sys
import zipfile
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
DEFAULT_DIST = os.path.expanduser('~/Project/sgnano_samplezone/dist')

README = """sgnano {id} - SAMPLE ZONE installer
==========================================

[日本語]
RP2350B / sgnano 向けサンプルゲーム「SAMPLE ZONE」を本体の S:/SampleZone/ へ
入れるためのインストーラです（samplezone.sgx + BGM 8 曲、約 564 KB）。

前提:
  先にファームウェア（sgnano-{id}-firmware.uf2）と S: 更新（sgnano-{id}-s-update）を
  適用しておいてください（S: ドライブに約 570 KB の空きが必要です）。

入れ方:
1. このフォルダ（sgnano-{id}-samplezone）を丸ごと USB メモリなどの外部ドライブに写します。
   （S: に写して走らせることはできません）
2. 本体のファイラーでこのフォルダに入り、install.rb を Enter で走らせます。
3. ファイルの確かめ・S: の空きの確かめのあと、Y を押すと S:/SampleZone/ へ入ります。
   入れている間は ESC を押さないでください。
4. 終わったらファイラーで S:/SampleZone/samplezone.sgx を Enter で起動できます。

アンインストール（元に戻す）:
  同じフォルダの restore.rb を Enter で走らせると、S:/SampleZone/ から削除します。

[English]
Installer for the sample game "SAMPLE ZONE" (samplezone.sgx + 8 VGZ music tracks,
~564 KB) into S:/SampleZone/ on the internal flash drive.

Prerequisites:
  Apply the firmware (sgnano-{id}-firmware.uf2) and S: update (sgnano-{id}-s-update)
  first (~570 KB free space on S: is required).

Installation:
1. Copy this whole folder (sgnano-{id}-samplezone) to an external drive (e.g. USB stick).
   (Do not run install.rb from S:.)
2. In the filer, open this folder and press Enter on install.rb.
3. After checking files and free space on S:, press Y to install into S:/SampleZone/.
   Do not press ESC while installing.
4. Launch S:/SampleZone/samplezone.sgx from the filer.

Uninstall:
  Run restore.rb in the same folder to remove the installed files from S:/SampleZone/.
"""


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    rid = sys.argv[1]
    dist = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_DIST
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(ROOT, 'build_release', rid, 'samplezone')

    sgx_path = os.path.join(dist, 'samplezone.sgx')
    music_dir = os.path.join(dist, 'music')
    if not os.path.isfile(sgx_path):
        raise SystemExit('missing: ' + sgx_path)
    if not os.path.isdir(music_dir):
        raise SystemExit('missing: ' + music_dir)

    files = [('SampleZone/samplezone.sgx', sgx_path)]
    for fn in sorted(os.listdir(music_dir)):
        if fn.lower().endswith('.vgz'):
            files.append(('SampleZone/music/' + fn, os.path.join(music_dir, fn)))
    if len(files) < 2:
        raise SystemExit('no .vgz files found in ' + music_dir)

    name = 'sgnano-%s-samplezone' % rid
    top = os.path.join(out, name)
    if os.path.exists(top):
        shutil.rmtree(top)
    os.makedirs(os.path.join(top, 'update'))

    groups = {}
    lines = ['# release %s-samplezone' % rid, '# path\tsize\tcrc32 (S:/ relative)']
    total = 0
    for dst, src in files:
        with open(src, 'rb') as f:
            d = f.read()
        total += len(d)
        groups.setdefault(os.path.dirname(dst), []).append((os.path.basename(dst), d))
        lines.append('%s\t%d\t%08x' % (dst, len(d), zlib.crc32(d) & 0xFFFFFFFF))

    for g, flist in groups.items():
        zp = os.path.join(top, 'update', g.replace('/', '_') + '.zip')
        with zipfile.ZipFile(zp, 'w', zipfile.ZIP_STORED) as z:
            for n, d in flist:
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
    print('%s: %d files, %d bytes -> %s' % (name, len(files), total, zp))


if __name__ == '__main__':
    main()
