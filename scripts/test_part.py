#!/usr/bin/env python3
"""USB ストレージの区画の一覧（src/input/usbpart.c）と、区画を指定した FAT の読み書き（usbfat_use_part_lba）をホストで確かめる（2026-10-09）。
   usbpart.c をそのまま gcc でコンパイルし、USB の読み出しをディスクイメージへの読み出しに差し替えて動かす。
   イメージ: MBR（基本区画 FAT16・ext4、拡張区画の中に論理区画 FAT32・NTFS・exFAT（印だけ））、GPT（3区画、日本語の名前）、
   区画の表なし（全体が FAT16）。sfdisk の表と、ファイルシステム・ラベルを突き合わせる。
   使い方: python3 scripts/test_part.py（sfdisk・mkfs.fat・mkfs.ext4・mkntfs・fsck.fat・gcc が要る）"""
import json, os, shutil, struct, subprocess, sys, tempfile
HOST_CFLAGS = __import__('os').environ.get('SGNANO_HOST_CFLAGS', '').split()   # 足す gcc の引数（例 -DMSC512_HOST_BOUNCE_ALL、2026-10-23）

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
MiB = 1024 * 1024
fails = 0

def sh(*cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit('failed: %s\n%s%s' % (' '.join(cmd), r.stdout, r.stderr))
    return r.stdout

def check(cond, what):
    global fails
    print(('  OK  ' if cond else '  NG  ') + what)
    if not cond:
        fails += 1

def make_fs(tmp, kind, size, label):
    """区画の中身を別のファイルで作る"""
    f = os.path.join(tmp, 'fs_%s_%s.img' % (kind, label))
    with open(f, 'wb') as fp:
        fp.truncate(size)
    if kind in ('fat16', 'fat32'):
        sh('mkfs.fat', '-F', kind[3:], '-s', '1', '-n', label, f)
    elif kind == 'ext4':
        sh('mkfs.ext4', '-q', '-F', '-L', label, f)
    elif kind == 'ntfs':
        sh('mkntfs', '-q', '-F', '-Q', '-L', label, f)
    elif kind == 'exfat':                                    # mkfs.exfat が無いので、ブートセクタの印だけ
        with open(f, 'r+b') as fp:
            fp.write(b'\xeb\x76\x90EXFAT   ' + b'\0' * 499 + b'\x55\xaa')
    return f

def place(img, f, lba):
    with open(img, 'r+b') as dst, open(f, 'rb') as src:
        dst.seek(lba * 512)
        dst.write(src.read())

def table(img):
    return json.loads(sh('sfdisk', '-J', img))['partitiontable']

def scan(prog, img):
    out = subprocess.run([prog, img], capture_output=True, text=True)
    if out.returncode:
        sys.exit('part failed:\n' + out.stdout + out.stderr)
    lines = out.stdout.splitlines()
    head = lines[0].split()
    parts = []
    for l in lines[1:]:
        _, lba, secs, fs, t, label = l.split(' ', 5)
        parts.append((int(lba), int(secs), fs, int(t, 16), label))
    return head[1], int(head[2]), parts

def main():
    tmp = tempfile.mkdtemp(prefix='sgnano_part_')
    try:
        prog = os.path.join(tmp, 'part')
        sh('gcc', *HOST_CFLAGS, '-O1', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(HERE, 'host_fat'), '-I', os.path.join(ROOT, 'src'),
           '-o', prog, os.path.join(HERE, 'host_part', 'main.c'))
        fatprog = os.path.join(tmp, 'fat')
        sh('gcc', *HOST_CFLAGS, '-O1', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(HERE, 'host_fat'), '-I', os.path.join(ROOT, 'src'),
           '-o', fatprog, os.path.join(HERE, 'host_fat', 'main.c'))

        # ---- MBR: 基本区画2つ + 拡張区画（論理区画3つ）----
        print('MBR (primary FAT16 + ext4, extended: FAT32 / NTFS / exFAT)')
        img = os.path.join(tmp, 'mbr.img')
        with open(img, 'wb') as fp:
            fp.truncate(160 * MiB)
        sh('sfdisk', '-q', img, input='label: dos\n,16M,0e\n,16M,83\n,,05\n,48M,0c\n,16M,07\n,8M,07\n')
        t = table(img)['partitions']
        fs = [('fat16', 'PRIMARY1'), ('ext4', 'LINUXP'), None, ('fat32', 'LOGICAL5'), ('ntfs', 'NTFSV'), ('exfat', 'X')]
        for p, f in zip(t, fs):
            if f:
                place(img, make_fs(tmp, f[0], p['size'] * 512, f[1]), p['start'])
        scheme, n, parts = scan(prog, img)
        want = [(p['start'], p['size'], int(p['type'], 16)) for p in t if p['type'] != '5']
        check(scheme == 'MBR' and n == 5, 'MBR with 5 partitions (got %s %d)' % (scheme, n))
        check([(a, b, c) for a, b, _, c, _ in parts] == want, 'start / size / type match sfdisk (logical ones from the EBR chain)')
        check([p[2] for p in parts] == ['FAT16', 'ext4', 'FAT32', 'NTFS', 'exFAT'], 'file systems: %s' % [p[2] for p in parts])
        check([p[4] for p in parts] == ['PRIMARY1', 'LINUXP', 'LOGICAL5', '-', '-'], 'labels: %s' % [p[4] for p in parts])

        # 論理区画（FAT32）に書いて読み返し、その区画と隣の基本区画を fsck する
        l5 = parts[2][0]
        out = subprocess.run([fatprog, img, 'P', str(l5), 'w', 'HELLO.TXT', '70000', '7', 'P', str(l5), 'r', 'HELLO.TXT'],
                             capture_output=True, text=True)
        check(out.returncode == 0 and 'READ 70000' in out.stdout, 'write and read back a file on the logical FAT32 partition')
        if out.returncode or 'READ 70000' not in out.stdout: print(out.stdout[-600:], out.stderr[-300:])
        for name, (lba, secs) in (('logical FAT32', (l5, parts[2][1])), ('primary FAT16', (parts[0][0], parts[0][1]))):
            part = os.path.join(tmp, 'check.img')
            with open(img, 'rb') as src, open(part, 'wb') as dst:
                src.seek(lba * 512); dst.write(src.read(secs * 512))
            r = subprocess.run(['fsck.fat', '-n', part], capture_output=True, text=True)
            check(r.returncode == 0, 'fsck.fat on the %s partition' % name)
        out = subprocess.run([fatprog, img, 'P', str(parts[0][0]), 'L', '/'], capture_output=True, text=True)
        check(out.returncode == 0 and 'HELLO' not in out.stdout, 'the primary FAT16 partition does not see the new file')

        # ---- GPT ----
        print('GPT (4 partitions, the last one unformatted with a Japanese name)')
        img = os.path.join(tmp, 'gpt.img')
        with open(img, 'wb') as fp:
            fp.truncate(128 * MiB)
        sh('sfdisk', '-q', img, input='label: gpt\nsize=40M, type=U, name="EFI system"\nsize=32M, type=L, name="data"\nsize=32M, type=L, name="linux"\ntype=L, name="空き領域"\n')
        t = table(img)['partitions']
        for p, f in zip(t, [('fat32', 'ESP'), ('fat16', 'DATA'), ('ext4', 'ROOTFS')]):
            place(img, make_fs(tmp, f[0], p['size'] * 512, f[1]), p['start'])
        scheme, n, parts = scan(prog, img)
        check(scheme == 'GPT' and n == 4, 'GPT with 4 partitions (got %s %d)' % (scheme, n))
        check([(a, b) for a, b, _, _, _ in parts] == [(p['start'], p['size']) for p in t], 'start / size match sfdisk')
        check([p[2] for p in parts] == ['FAT32', 'FAT16', 'ext4', '?'], 'file systems: %s' % [p[2] for p in parts])
        check([p[4] for p in parts] == ['ESP', 'DATA', 'ROOTFS', '空き領域'], 'labels (the volume label wins, else the GPT name in UTF-8): %s' % [p[4] for p in parts])

        # ---- 区画の表なし ----
        print('no partition table (the whole drive is FAT16)')
        img = os.path.join(tmp, 'whole.img')
        f = make_fs(tmp, 'fat16', 32 * MiB, 'WHOLE')
        shutil.copy(f, img)
        scheme, n, parts = scan(prog, img)
        check(scheme == 'NONE' and n == 1 and parts[0][0] == 0 and parts[0][2] == 'FAT16' and parts[0][4] == 'WHOLE',
              'one volume at LBA 0: %s %d %s' % (scheme, n, parts))
    finally:
        shutil.rmtree(tmp)
    print('partitions: %s' % ('OK' if not fails else '%d NG' % fails))
    return 1 if fails else 0

if __name__ == '__main__':
    sys.exit(main())
