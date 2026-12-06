#!/usr/bin/env python3
"""1 セクタ 2048 バイトの機器（MO）の読み書き（2026-10-17）。
   src/input/msc512.c（512 単位の読み書きを機器のセクタへ直す）と、usbfat.c の BPB のセクタが 2048 バイトのときの扱い、usbpart.c の
   区画の表の LBA の直しを、ディスクイメージで確かめる。機器のセクタの大きさは環境変数 SGNANO_HOST_BS（scripts/host_fat/hostbs.h）。
   (1) 区画なし（MO をふつうに初期化した形）の FAT16、(2) MBR の区画の中の FAT16。書いたものは fsck.fat と読み返しで確かめる。
   使い方: python3 scripts/test_msc2048.py（mkfs.fat・fsck.fat・gcc が要る）"""
import os, re, shutil, subprocess, sys, tempfile, zlib
HOST_CFLAGS = __import__('os').environ.get('SGNANO_HOST_CFLAGS', '').split()   # 足す gcc の引数（例 -DMSC512_HOST_BOUNCE_ALL、2026-10-23）

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
fails = 0


def check(cond, what):
    global fails
    print(('  OK  ' if cond else '  NG  ') + what)
    if not cond: fails += 1


def sh(*cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode: sys.exit('failed: %s\n%s%s' % (' '.join(cmd), r.stdout, r.stderr))
    return r.stdout


def pattern(size, seed):                    # scripts/host_fat/main.c の w と同じ中身
    return bytes(((k * seed + (k >> 9) + seed) & 255) for k in range(size))


ENV = dict(os.environ, SGNANO_HOST_BS='2048')


def fat(prog, img, *args):
    return subprocess.run([prog, img] + [str(a) for a in args], capture_output=True, text=True, env=ENV)


def read_ok(out, size, seed):
    return f'READ {size} {zlib.crc32(pattern(size, seed)):08x}' in out


def battery(prog, img, label, part=None):
    pre = ['P', part] if part is not None else []
    files = [('big.bin', 200000, 7), ('sub/a.txt', 1234, 3), ('odd.bin', 1000, 5), ('sub/deep/z.bin', 70000, 11)]
    args = pre + ['m', 'sub', 'm', 'sub/deep']
    for p, n, s in files: args += ['w', p, n, s]
    r = fat(prog, img, *args)
    check(r.returncode == 0, f'{label}: write 4 files and 2 folders ({r.stdout.strip().splitlines()[-1][:60] if r.stdout.strip() else r.stderr.strip()[:60]})')
    for p, n, s in files:
        r = fat(prog, img, *pre, 'r', p)
        check(read_ok(r.stdout, n, s), f'{label}: read back {p} ({n} bytes)')
    r = fat(prog, img, *pre, 'n', 'odd.bin', 'odd2.bin', 'd', 'big.bin')
    check(r.returncode == 0, f'{label}: rename odd.bin and delete big.bin')
    r = fat(prog, img, *pre, 'r', 'odd2.bin')
    check(read_ok(r.stdout, 1000, 5), f'{label}: read the renamed file')
    r = fat(prog, img, *pre, 'L', '/')
    names = sorted(re.findall(r'^ENT [DF] \d+ (.+)$', r.stdout, re.M))
    check(names == ['odd2.bin', 'sub'], f'{label}: root listing {names}')
    if part is None:                        # 区画の中は main が取り出して確かめる
        r = subprocess.run(['fsck.fat', '-n', img], capture_output=True, text=True)
        check(r.returncode == 0, f'{label}: fsck.fat -n ({(r.stdout.strip().splitlines() or [""])[-1][:70]})')


def main():
    for t in ('mkfs.fat', 'fsck.fat', 'gcc'):
        if not shutil.which(t): print(f'msc2048: {t} not available -- skipped'); return 0
    tmp = tempfile.mkdtemp(prefix='sgnano_mo_')
    try:
        prog = os.path.join(tmp, 'fat'); part = os.path.join(tmp, 'part')
        sh('gcc', *HOST_CFLAGS, '-O1', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(HERE, 'host_fat'), '-I', os.path.join(ROOT, 'src'),
           '-o', prog, os.path.join(HERE, 'host_fat', 'main.c'))
        sh('gcc', *HOST_CFLAGS, '-O1', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(HERE, 'host_fat'), '-I', os.path.join(ROOT, 'src'),
           '-o', part, os.path.join(HERE, 'host_part', 'main.c'))
        # (1) 区画なしの FAT16（MO を初期化した形。1 セクタ 2048 バイト、クラスタ 8KB）
        print('superfloppy FAT16, 2048-byte sectors')
        img = os.path.join(tmp, 'mo.img')
        with open(img, 'wb') as f: f.truncate(64 << 20)
        sh('mkfs.fat', '-F', '16', '-S', '2048', '-s', '4', '-n', 'MOTEST', img)
        r = subprocess.run([part, img], capture_output=True, text=True, env=ENV)
        check('FAT16' in r.stdout and re.search(r'\b0\b', r.stdout) is not None, f'partitions: the whole drive is FAT16 ({r.stdout.strip().splitlines()[-1][:60] if r.stdout.strip() else ""})')
        battery(prog, img, 'superfloppy')
        # (2) MBR の区画（LBA は機器のセクタの単位: 区画の先頭 256 = 512 単位で 1024）
        print('MBR partition, 2048-byte sectors')
        img2 = os.path.join(tmp, 'mbr.img')
        with open(img2, 'wb') as f: f.truncate(64 << 20)
        parti = os.path.join(tmp, 'p1.img')
        nsec = (64 << 20) // 2048 - 256
        mbr = bytearray(2048)                                       # MBR を自分で書く（sfdisk はイメージに 2048 バイトのセクタの表を作れない）
        mbr[446 + 4] = 0x06; mbr[446 + 8:446 + 12] = (256).to_bytes(4, 'little'); mbr[446 + 12:446 + 16] = nsec.to_bytes(4, 'little')
        mbr[510:512] = b'\x55\xAA'
        with open(img2, 'r+b') as f: f.write(mbr)
        with open(parti, 'wb') as f: f.truncate(nsec * 2048)
        sh('mkfs.fat', '-F', '16', '-S', '2048', '-s', '4', '-h', '256', parti)
        with open(img2, 'r+b') as o, open(parti, 'rb') as i:
            o.seek(256 * 2048); shutil.copyfileobj(i, o)
        r = subprocess.run([part, img2], capture_output=True, text=True, env=ENV)
        check(re.search(r'\b1024\b', r.stdout) is not None and 'FAT16' in r.stdout, f'partitions: one FAT16 at LBA 1024 (512-byte units) ({r.stdout.strip().splitlines()[-1][:70] if r.stdout.strip() else ""})')
        battery(prog, img2, 'MBR partition', part=1024)
        with open(img2, 'rb') as i, open(parti, 'wb') as o:          # 区画だけを取り出して fsck
            i.seek(256 * 2048); o.write(i.read(nsec * 2048))
        r = subprocess.run(['fsck.fat', '-n', parti], capture_output=True, text=True)
        check(r.returncode == 0, 'MBR partition: fsck.fat -n on the partition')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('msc2048: ' + ('OK' if not fails else f'{fails} NG'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
