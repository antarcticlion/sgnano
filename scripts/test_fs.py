#!/usr/bin/env python3
"""exFAT・NTFS の読み出し（src/fs/）をホストで確かめる（2026-10-09）。
   src/fs/ をそのまま gcc でコンパイルし、USB の読み出しをディスクイメージへの読み出しに差し替えて動かす（scripts/host_fs/main.c）。
   exFAT: mkfs.exfat（exfatprogs、無ければ apt-get download で取り出す）で作り、scripts/host_fs/exfatmk.py で中身を書き、fsck.exfat で確かめる。
   NTFS: mkntfs で作り、scripts/host_fs/ntfsmk.c（libntfs-3g を直接使う。ヘッダは ntfs-3g-dev を取り出す）で中身を書く。
   どちらもディスクの途中（LBA 2048）に置いた区画でも読む。一覧（名前・大きさ・フォルダ）と、ファイルの CRC32 を突き合わせる。
   使い方: python3 scripts/test_fs.py"""
import os, random, re, shutil, struct, subprocess, sys, tempfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
sys.path.insert(0, os.path.join(HERE, 'host_fs'))
import exfatmk
HOST_CFLAGS = __import__('os').environ.get('SGNANO_HOST_CFLAGS', '').split()   # 足す gcc の引数（例 -DMSC512_HOST_BOUNCE_ALL、2026-10-23）

fails = 0
def check(cond, what):
    global fails
    print(('  OK  ' if cond else '  NG  ') + what)
    if not cond: fails += 1

def sh(*cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode: sys.exit('failed: %s\n%s%s' % (' '.join(cmd), r.stdout, r.stderr))
    return r.stdout

def tool_from_deb(tmp, pkg, path):
    """パッケージを root なしで取り出して使う（無ければ None）"""
    d = os.path.join(tmp, pkg)
    r = subprocess.run(['apt-get', 'download', pkg], cwd=tmp, capture_output=True, text=True)
    debs = [f for f in os.listdir(tmp) if f.startswith(pkg + '_') and f.endswith('.deb')]
    if r.returncode or not debs: return None
    subprocess.run(['dpkg', '-x', os.path.join(tmp, debs[0]), d], check=True)
    p = os.path.join(d, path)
    return p if os.path.exists(p) else None

def run(prog, img, kind, lba, *ops):
    r = subprocess.run([prog, img, kind, str(lba), *ops], capture_output=True, text=True)
    return r.returncode, r.stdout

def parse(out):
    ents, streams, errs = {}, [], []
    for l in out.splitlines():
        if l.startswith('ENT '):
            _, d, size, name = l.split(' ', 3); ents[name] = (d == 'D', int(size))
        elif l.startswith('STREAM '):
            _, n, crc, ext = l.split(); streams.append((int(n), int(crc, 16), int(ext)))
        elif l.startswith('ERR') or l.startswith('LEAK'): errs.append(l)
    return ents, streams, errs

def embed(src, dst, lba):
    with open(dst, 'wb') as o, open(src, 'rb') as i:
        o.truncate(lba * 512); o.seek(lba * 512); shutil.copyfileobj(i, o)

def check_ntfs_broken(prog, img, tmp):
    """壊れた NTFS を開く・読む: 落ちず（UBSan も止めず）に「開けない・読めない」で返ること（2026-10-17）"""
    def run_broken(name, patch, args):
        bad = os.path.join(tmp, 'broken.img')
        shutil.copyfile(img, bad)
        with open(bad, 'r+b') as f:
            data = bytearray(f.read())
            patch(data)
            f.seek(0); f.write(data)
        r = subprocess.run([prog, bad, 'ntfs', '0'] + args, capture_output=True, text=True)
        if os.environ.get('FS_BROKEN_DEBUG'): print(name, repr(r.stdout[-300:]), repr(r.stderr[-300:]))
        ub = 'runtime error' in r.stderr
        check(not ub and r.returncode in (0, 1) and 'ERR' in r.stdout,
              'broken NTFS: %s -> %s' % (name, (r.stdout.strip().splitlines() or ['(no output)'])[-1][:60] if not ub else 'UB: ' + r.stderr.strip().splitlines()[0][:80]))
    def boot(off, val):
        def f(d): d[off] = val
        return f
    run_broken('cluster size byte 0x81 (2^127)', boot(0x0D, 0x81), ['L', '/'])
    run_broken('cluster size byte 0xE0 (2^32)', boot(0x0D, 0xE0), ['L', '/'])
    run_broken('MFT record size -128 (2^128)', boot(0x40, 0x80), ['L', '/'])
    run_broken('index record size -40', boot(0x44, 0xD8), ['L', '/'])
    # データの範囲の並び: /contig.bin の DATA（非常駐）の並びを「長さ 1、位置の差分 8 バイト = 負の大きな値」に書き換える
    def runlist_with(newrun):
        def f(d): runlist(d, newrun)
        return f
    def runlist(d, newrun=bytes([0x81, 0x01]) + bytes([0x00] * 7 + [0x80]) + b'\x00\x00'):   # lb = 1、ob = 8、差分の最上位バイトに 0x80
        name = 'contig.bin'.encode('utf-16-le')
        for rec in range(0, len(d), 1024):
            if d[rec:rec + 4] != b'FILE' or name not in d[rec:rec + 1024]:
                continue
            a = rec + struct.unpack_from('<H', d, rec + 0x14)[0]
            while a < rec + 1024 - 8:
                t, ln = struct.unpack_from('<II', d, a)
                if t == 0xFFFFFFFF or ln < 16: break
                if t == 0x80 and d[a + 8] == 1:
                    rl = a + struct.unpack_from('<H', d, a + 0x20)[0]
                    # 並びの場所（属性の終わりまで）は 8 バイトしか無いので、属性を 8 バイト広げて終わりの印とレコードの使用中の長さを合わせる
                    # （広げないと、読み手が「属性を越える」で先に断り、ずらす計算まで届かない）。512 バイトの境（修正配列）はかからない
                    grow = 8
                    used = struct.unpack_from('<I', d, rec + 0x18)[0]
                    assert (rl + 12) % 512 < 510 and rl // 512 == (rl + 12) // 512 and used + grow <= 1024
                    d[a + ln + grow:rec + used + grow] = d[a + ln:rec + used]   # 後ろの属性と終わりの印を後ろへ
                    struct.pack_into('<I', d, a + 4, ln + grow)
                    struct.pack_into('<I', d, rec + 0x18, used + grow)
                    d[rl:rl + 12] = newrun
                    return
                a += ln
        raise SystemExit('contig.bin data run not found')
    run_broken('data run with an 8-byte negative offset', runlist, ['S', '/contig.bin'])
    # 長さ 2^61 クラスタ（ずらすと 64 ビットで回り込み、「2TB を越える」の確かめをすり抜けていた）、位置の差分 1 バイト
    run_broken('data run with a huge length', runlist_with(bytes([0x18]) + bytes([0x00] * 7 + [0x20]) + bytes([0x10, 0x00, 0x00])), ['S', '/contig.bin'])

def main():
    tmp = tempfile.mkdtemp(prefix='sgnano_fs_')
    try:
        prog = os.path.join(tmp, 'fs')
        # 未定義の動作（ずらす量の越え・符号つきのあふれなど）は UBSan で止める（2026-10-17、壊れたボリュームの試しのため）
        sh('gcc', *HOST_CFLAGS, '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=undefined',
           '-DSGNANO_HOST_TEST', '-D__not_in_flash_func(f)=f',
           '-I', os.path.join(HERE, 'host_fat'), '-I', os.path.join(ROOT, 'src'), '-o', prog,
           os.path.join(HERE, 'host_fs', 'main.c'), *[os.path.join(ROOT, 'src', 'fs', f) for f in ('fscore.c', 'exfat.c', 'ntfs.c')])
        rnd = random.Random(7)
        files = {
            '/contig.bin': (bytes(rnd.getrandbits(8) for _ in range(200000)), True),
            '/frag.bin': (bytes(rnd.getrandbits(8) for _ in range(90000)), False),
            '/a long file name that needs two name entries.txt': (b'long name\n' * 3, True),
            '/日本語の名前.txt': ('あいうえお\n'.encode(), True),
            '/sub/a.txt': (b'hello\n', True),
            '/sub/deeper/b.bin': (bytes(rnd.getrandbits(8) for _ in range(5000)), False),
            '/empty.txt': (b'', True),
        }
        dirs = ['/sub', '/sub/deeper']

        # ---- exFAT ----
        mkfs = shutil.which('mkfs.exfat') or tool_from_deb(tmp, 'exfatprogs', 'usr/sbin/mkfs.exfat')
        if not mkfs:
            print('exFAT: mkfs.exfat not available -- skipped')
        else:
            fsck = os.path.join(os.path.dirname(mkfs), 'fsck.exfat')
            print('exFAT')
            img = os.path.join(tmp, 'x.img')
            with open(img, 'wb') as f: f.truncate(64 << 20)
            sh(mkfs, '-L', 'TESTEXFAT', '-c', '4096', img)
            im = exfatmk.Image(img)
            for d in dirs: im.mkdir(d)
            for p, (data, contig) in files.items(): im.put(p, data, contig)
            im.close()
            r = subprocess.run([fsck, '-n', img], capture_output=True, text=True)
            check(r.returncode == 0, 'fsck.exfat on the test image (%s)' % r.stdout.strip().splitlines()[-1])
            check_volume(prog, img, 'exfat', 'TESTEXFAT', files, dirs)
            img2 = os.path.join(tmp, 'x2.img'); embed(img, img2, 2048)
            check_volume(prog, img2, 'exfat', 'TESTEXFAT', files, dirs, lba=2048)
            check_exfat_write(prog, img, fsck, tmp)

        # ---- NTFS ----
        hdr = os.path.join(tmp, 'ntdev')
        inc = tool_from_deb(tmp, 'ntfs-3g-dev', 'usr/include/ntfs-3g/volume.h')
        lib = '/usr/lib/x86_64-linux-gnu/libntfs-3g.so.89'
        if not (inc and os.path.exists(lib) and shutil.which('mkntfs')):
            print('NTFS: mkntfs / libntfs-3g not available -- skipped')
        else:
            print('NTFS')
            mk = os.path.join(tmp, 'ntfsmk')
            incdir = os.path.join(tmp, 'ntfs-3g-dev', 'usr', 'include')
            sh('gcc', *HOST_CFLAGS, '-O1', '-I', os.path.join(HERE, 'host_fs'), '-I', incdir, '-I', os.path.join(incdir, 'ntfs-3g'), '-DHAVE_CONFIG_H',
               '-o', mk, os.path.join(HERE, 'host_fs', 'ntfsmk.c'), lib)
            img = os.path.join(tmp, 'n.img')
            with open(img, 'wb') as f: f.truncate(64 << 20)
            sh('mkntfs', '-q', '-F', '-Q', '-L', 'TESTNTFS', img)
            for d in dirs: sh(mk, img, 'mkdir', d)
            for p, (data, _c) in files.items():
                src = os.path.join(tmp, 'src.bin')
                with open(src, 'wb') as f: f.write(data)
                sh(mk, img, 'put', p, src)
            sh(mk, img, 'frag', '/frag2.bin', '400000', '3')   # 2 つのファイルへ交互に書いた（断片化しうる）ファイル
            nf = dict(files)
            src = os.path.join(tmp, 'src.bin')
            # INDX ブロック: 項目の多いフォルダ（INDEX_ROOT に収まらない）
            sh(mk, img, 'mkdir', '/many')
            for k in range(200):
                with open(src, 'wb') as f: f.write(('file %d\n' % k).encode())
                sh(mk, img, 'put', '/many/file_%03d.txt' % k, src)
                nf['/many/file_%03d.txt' % k] = (('file %d\n' % k).encode(), True)
            # 断片化したファイル: 4KB のファイルを 40 個並べ、残りの空きを埋め草でほぼ埋めてから 1 つおきに消し、穴へ大きなファイルを書く
            sh(mk, img, 'mkdir', '/holes')
            small = os.path.join(tmp, 'small.bin')
            with open(small, 'wb') as f: f.write(b'h' * 4096)
            for k in range(40): sh(mk, img, 'put', '/holes/h%02d' % k, small)
            free = int(re.search(r'Free Clusters:\s*(\d+)', sh('ntfsinfo', '-m', img)).group(1))
            for spare in (64, 128, 256, 512, 1024):              # 書けるまで少しずつ小さく（MFT・索引の分を残す）
                with open(src, 'wb') as f: f.write(bytes(range(256)) * ((free - spare) * 4096 // 256))
                if subprocess.run([mk, img, 'put', '/filler.bin', src], capture_output=True).returncode == 0: break
                subprocess.run([mk, img, 'rm', '/filler.bin'], capture_output=True)
            else: sys.exit('could not write the filler')
            nf['/filler.bin'] = (open(src, 'rb').read(), True)
            for k in range(0, 40, 2): sh(mk, img, 'rm', '/holes/h%02d' % k)
            nf['/fragged.bin'] = (bytes(rnd.getrandbits(8) for _ in range(100000)), False)
            with open(src, 'wb') as f: f.write(nf['/fragged.bin'][0])
            sh(mk, img, 'put', '/fragged.bin', src)
            for k in range(1, 40, 2): nf['/holes/h%02d' % k] = (b'h' * 4096, True)
            dirs = dirs + ['/holes', '/many']
            check_volume(prog, img, 'ntfs', 'TESTNTFS', nf, dirs, extra=['/frag2.bin', '/frag2.bin.pad'])
            check_ntfs_broken(prog, img, tmp)
            img2 = os.path.join(tmp, 'n2.img'); embed(img, img2, 2048)
            check_volume(prog, img2, 'ntfs', 'TESTNTFS', nf, dirs, lba=2048, extra=['/frag2.bin', '/frag2.bin.pad'])
            check_ntfs_write(prog, mk, tmp)
    finally:
        shutil.rmtree(tmp)
    print('fs: %s' % ('OK' if not fails else '%d NG' % fails))
    return 1 if fails else 0

# ---- exFAT の書き込み（2026-10-09）----
def seed_bytes(size, seed):
    """host_fs/main.c の pull と同じ擬似乱数"""
    out = bytearray(size); s = seed & 0xFFFFFFFF
    for i in range(size):
        s = (s * 1103515245 + 12345) & 0xFFFFFFFF; out[i] = (s >> 8) & 0xFF
    return bytes(out)

def exfat_walk(path):
    """別の読み手（exfatmk の道具だけを使う）: 組のチェックサム・名前のハッシュ・中身・ビットマップと使用中のクラスタの一致を確かめる。
       返り値: ({パス: (フォルダか, 大きさ, 中身)}, 問題の一覧)"""
    im = exfatmk.Image(path); probs = []; out = {}; used = set()
    def clusters(first, size, nofat):
        n = (size + im.cb - 1) // im.cb
        if not n: return []
        cl = im.chain(first, nofat, n)
        if len(cl) != n: probs.append('short chain at %d' % first)
        return cl
    def walk_dir(first, size, nofat, prefix):
        cl = clusters(first, size, nofat) if size is not None else im.chain(first, False)
        used.update(cl)
        raw = b''.join(im.read(im.clus_off(c), im.cb) for c in cl)
        i = 0
        while i + 32 <= len(raw):
            t = raw[i]
            if t == 0x81:
                bc, bl = struct.unpack_from('<IQ', raw, i + 20); used.update(clusters(bc, bl, False))
            if t == 0x82:
                uc, ul = struct.unpack_from('<IQ', raw, i + 20); used.update(clusters(uc, ul, False))
            if t == 0x85:
                sc = raw[i + 1]; ents = [raw[i + 32 * k:i + 32 * k + 32] for k in range(sc + 1)]
                if exfatmk.Image.set_checksum(ents) != struct.unpack_from('<H', ents[0], 2)[0]: probs.append('checksum at %s' % prefix)
                st = ents[1]; nl = st[3]
                name = b''.join(e[2:32] for e in ents[2:])[:nl * 2].decode('utf-16-le')
                if im.name_hash(name) != struct.unpack_from('<H', st, 4)[0]: probs.append('name hash of %s' % name)
                flags = st[1]; first_c, dlen = struct.unpack_from('<IQ', st, 20); vlen = struct.unpack_from('<Q', st, 8)[0]
                if vlen != dlen: probs.append('valid length of %s' % name)
                isdir = bool(struct.unpack_from('<H', ents[0], 4)[0] & 0x10)
                p = prefix + '/' + name
                if isdir:
                    out[p] = (True, dlen, None); walk_dir(first_c, dlen, bool(flags & 2), p)
                else:
                    cl = clusters(first_c, dlen, bool(flags & 2)); used.update(cl)
                    data = b''.join(im.read(im.clus_off(c), im.cb) for c in cl)[:dlen]
                    out[p] = (False, dlen, data)
                i += 32 * (sc + 1); continue
            i += 32
    walk_dir(im.root, None, False, '')
    bm = im.bitmap()
    marked = {k + 2 for k in range(im.clus_count) if (bm[k // 8] >> (k % 8)) & 1}
    if marked != used: probs.append('bitmap: %d marked but not used, %d used but not marked' % (len(marked - used), len(used - marked)))
    im.close()
    return out, probs

def check_free(prog, img, kind):
    """空き容量（2026-10-18、fs_free）を、別の読み手で数えた割り当ての表の 0 のビットと比べる"""
    if kind == 'exfat':
        im = exfatmk.Image(img); bm = im.bitmap(); n, cb = im.clus_count, im.cb; im.close()
    else:
        import ntfscheck
        v = ntfscheck.Vol(img); bm = v.attr_data(v.attr(v.record(6), 0x80)); n, cb = v.clusters, v.cb
    want = sum(1 for k in range(n) if not (bm[k // 8] >> (k % 8)) & 1) * cb
    rc, out = run(prog, img, kind, 0, 'F', '-')        # 道具はコマンドを「名前と引数」の組で読む（引数は使わない）
    got = [int(l.split()[1]) for l in out.splitlines() if l.startswith('FREE ')]
    check(rc == 0 and got == [want], '%s: free space %s bytes (another reader: %d)%s' % (kind, got, want, '' if got == [want] else ' ' + out[-300:]))

def check_exfat_write(prog, base, fsck, tmp):
    print('exFAT write')
    img = os.path.join(tmp, 'w.img'); shutil.copyfile(base, img)
    want = {}
    def op(*args, expect_ok=True, what=None):
        rc, out = run(prog, img, 'exfat', 0, *args)
        errs = [l for l in out.splitlines() if l.startswith('ERR') or l.startswith('LEAK')]
        if expect_ok: check(rc == 0 and not errs, what or ' '.join(args))
        else: check(rc != 0 and errs, (what or ' '.join(args)) + ' (refused: %s)' % (errs[0][4:] if errs else 'NOT refused'))
        return out
    def W(path, size, seed, **kw):
        out = op('W', path, str(size), str(seed), what='write %s (%d bytes)' % (path, size), **kw)
        if kw.get('expect_ok', True): want[path] = seed_bytes(size, seed)
        return out
    def D(path, **kw):
        op('D', path, what='delete %s' % path, **kw)
        if kw.get('expect_ok', True): want.pop(path, None)
    # 元の中身（files は test の上で作ったもの）
    before, _ = exfat_walk(img)
    for p, (d, n, data) in before.items():
        if not d: want[p] = data
    W('/new.bin', 300000, 1)
    W('/日本語の名前で書いた.txt', 1234, 2)
    W('/empty2.txt', 0, 3)
    W('/sub/a.txt', 70000, 4)                               # 置き換え（大きくなる）
    W('/contig.bin', 10, 5)                                 # 置き換え（小さくなる）
    D('/frag.bin')
    D('/sub/deeper', expect_ok=False)                       # 中が空でないフォルダ
    D('/sub/deeper/b.bin'); D('/sub/deeper')
    D('/nothing.txt', expect_ok=False)
    W('/a:b.txt', 1, 1, expect_ok=False)
    W('/sub', 1, 1, expect_ok=False)                        # 同じ名前のフォルダ
    W('/nodir/x.txt', 1, 1, expect_ok=False)
    # フォルダを伸ばす: ルート（FAT の鎖）と /sub（NoFatChain）に 1 クラスタ（128 項目）を越えるまで作る
    for k in range(50): W('/r%03d.txt' % k, 100 + k, 100 + k)
    for k in range(50): W('/sub/longer file name number %03d.txt' % k, 10 + k, 200 + k)
    # 飛び飛びの割り当て: 1 クラスタのファイルを並べ、残りを埋めてから 1 つおきに消し、穴へ 8 クラスタを書く
    for k in range(16): W('/h%02d' % k, 4096, 300 + k)
    im = exfatmk.Image(img); bm = im.bitmap()
    free = sum(1 for k in range(im.clus_count) if not (bm[k // 8] >> (k % 8)) & 1); im.close()
    W('/filler.bin', (free - 2) * 4096, 9)                  # 2 クラスタだけ残す（ディレクトリを伸ばす分）
    for k in range(0, 16, 2): D('/h%02d' % k)
    W('/fragged.bin', 8 * 4096 - 100, 10)
    W('/full.bin', 64 * 4096, 11, expect_ok=False)          # 入らない
    D('/filler.bin')                                        # 空きを戻す（下のフォルダの作成・名前の変更のため）
    # フォルダの作成・名前の変更（2026-10-11）
    op('M', '/made', what='mkdir /made')
    op('M', '/made', expect_ok=False, what='mkdir /made again')
    op('M', '/new.bin', expect_ok=False, what='mkdir over a file')
    op('M', '/nodir/x', expect_ok=False, what='mkdir under a missing folder')
    op('M', '/made/inner', what='mkdir /made/inner')
    W('/made/inner/f.txt', 5000, 21)
    op('R', '/new.bin', 'renamed.bin', what='rename (same number of entries, in place)'); want['/renamed.bin'] = want.pop('/new.bin')
    op('R', '/renamed.bin', 'a much longer name than before, so it needs more entries.bin', what='rename to a longer name')
    want['/a much longer name than before, so it needs more entries.bin'] = want.pop('/renamed.bin')
    op('R', '/contig.bin', 'CONTIG.BIN', what='rename: only the case changes'); want['/CONTIG.BIN'] = want.pop('/contig.bin')
    op('R', '/made', '作ったフォルダ', what='rename a folder (Japanese name)')
    want['/作ったフォルダ/inner/f.txt'] = want.pop('/made/inner/f.txt')
    op('R', '/empty2.txt', 'CONTIG.BIN', expect_ok=False, what='rename onto an existing name')
    op('R', '/nothing.txt', 'x.txt', expect_ok=False, what='rename a missing file')
    op('R', '/empty2.txt', 'a:b', expect_ok=False, what='rename to a bad name')
    for k in range(40): op('R', '/sub/longer file name number %03d.txt' % k, 'renamed to a long name so the folder must grow %03d.txt' % k,
                           what=None if k < 39 else 'rename 40 files in /sub (the folder grows)')
    for k in range(40): want['/sub/renamed to a long name so the folder must grow %03d.txt' % k] = want.pop('/sub/longer file name number %03d.txt' % k)
    check_attrs(prog, img, 'exfat', op, W, D, want, '/作ったフォルダ')
    r = subprocess.run([fsck, '-n', img], capture_output=True, text=True)
    check(r.returncode == 0, 'fsck.exfat after writing (%s)' % (r.stdout.strip().splitlines() or ['?'])[-1])
    got, probs = exfat_walk(img)
    check(not probs, 'another reader: checksums, name hashes, bitmap %s' % (probs[:3] or ''))
    check_free(prog, img, 'exfat')
    files_got = {p: v[2] for p, v in got.items() if not v[0]}
    missing = set(want) - set(files_got); extra = set(files_got) - set(want)
    bad = [p for p in want if p in files_got and files_got[p] != want[p]]
    check(not missing and not extra and not bad, 'another reader: %d files with the right contents %s' %
          (len(want), (sorted(missing)[:3], sorted(extra)[:3], bad[:3]) if (missing or extra or bad) else ''))
    check('/sub/deeper' not in got, 'the empty folder is gone')
    check(got.get('/作ったフォルダ', (False,))[0] and got.get('/作ったフォルダ/inner', (False,))[0] and '/made' not in got,
          'the made folders are folders, the old name is gone')
    # 自分の読み手でも
    rc, out = run(prog, img, 'exfat', 0, 'S', '/fragged.bin')
    _e, st, errs = parse(out)
    check(not errs and st and st[0][1] == zlib.crc32(want['/fragged.bin']) and st[0][2] > 1,
          'read back /fragged.bin (%d extents)' % (st[0][2] if st else -1))
    rc, out = run(prog, img, 'exfat', 0, 'L', '/sub')
    ents, _s, errs = parse(out)
    check(not errs and len(ents) == 51, '/sub lists %d entries after it grew' % len(ents))

# ---- 属性と日時（exFAT・NTFS 共通、2026-10-16）----
# 時計を決めて書き、一覧の日時と印を確かめる。読み出し専用は書く・消す・名前の変更を断る。置き換えでは作った日時を残し、アーカイブの印を立てる
def check_attrs(prog, img, kind, op, W, D, want, folder):
    T0 = 1792112524                                     # 2026-10-16 01:02:04 UTC（日本時間 10:02:04）
    def lt(path='/'):
        rc, out = run(prog, img, kind, 0, 'LT', path)
        return {l.split(' ', 7)[7]: tuple(l.split(' ')[1:7]) for l in out.splitlines() if l.startswith('ENTT ')}
    rc, out = run(prog, img, kind, 0, 'T', str(T0), 'W', '/attr test.txt', '100', '7')
    check(rc == 0 and 'WROTE' in out, '%s: write with the clock' % kind)
    want['/attr test.txt'] = seed_bytes(100, 7)
    e = lt().get('attr test.txt')
    check(e and (e[2], int(e[3]), int(e[4]), int(e[5])) == ('20', T0, T0, T0), '%s: attr and times of a new file %s' % (kind, e))
    op('A', '/attr test.txt', '0x23', what='%s: set read-only + hidden + archive' % kind)
    check((lt().get('attr test.txt') or '??')[2] == '23', '%s: the listing shows the new attributes' % kind)
    W('/attr test.txt', 10, 8, expect_ok=False); want['/attr test.txt'] = seed_bytes(100, 7)
    D('/attr test.txt', expect_ok=False); want['/attr test.txt'] = seed_bytes(100, 7)
    op('R', '/attr test.txt', 'other.txt', expect_ok=False, what='%s: rename a read-only file' % kind)
    op('A', '/attr test.txt', '0x02', what='%s: clear read-only (keep hidden)' % kind)
    rc, out = run(prog, img, kind, 0, 'T', str(T0 + 3601), 'W', '/attr test.txt', '200', '9')
    check(rc == 0 and 'WROTE' in out, '%s: replace with the clock' % kind)
    want['/attr test.txt'] = seed_bytes(200, 9)
    e = lt().get('attr test.txt')
    mt = T0 + 3601                                      # exFAT は 2 秒単位 + 10ms の端数（1 秒まで）なので、奇数の秒も表せる
    check(e and (int(e[2], 16) & 0x27, int(e[3]), int(e[4])) == (0x22, mt, T0),
          '%s: after replace: archive set, hidden kept, written time new, created time kept %s' % (kind, e))
    op('A', folder, '0x02', what='%s: hide a folder' % kind)
    check((lt().get(folder.lstrip('/')) or '??')[2] == '12', '%s: the folder keeps its folder mark' % kind)
    op('A', '/nothing here.txt', '0x01', expect_ok=False, what='%s: set attributes of a missing file' % kind)
    op('A', '/attr test.txt', '0x00', what='%s: clear all' % kind)
    TM, TC = 1767290647, 1746482889                    # 2026-01-02 03:04:07 JST に書いた・2025-05-06 07:08:09 JST に作った（奇数の秒も）
    op('AT', '/attr test.txt', '0x22', str(TM), str(TC), '0', what='%s: set attributes and times (for copies)' % kind)
    e = lt().get('attr test.txt')
    check(e and (e[2], int(e[3]), int(e[4])) == ('22', TM, TC), '%s: the listing shows the set times %s' % (kind, e))
    op('AT', '/attr test.txt', '0xFF', '0', '0', str(TM), what='%s: keep the attributes, set the access time' % kind)
    e = lt().get('attr test.txt')
    check(e and (e[2], int(e[3]), int(e[5])) == ('22', TM, TM if kind == 'ntfs' else TM - 1), '%s: attributes kept, access time set %s' % (kind, e))
    op('A', '/attr test.txt', '0x00', what='%s: clear all again' % kind)


# ---- NTFS の書き込み（2026-10-09）----
def check_ntfs_write(prog, mk, tmp):
    import ntfscheck
    print('NTFS write')
    img = os.path.join(tmp, 'nw.img')
    with open(img, 'wb') as f: f.truncate(64 << 20)
    sh('mkntfs', '-q', '-F', '-Q', '-L', 'TESTNTFS', img)
    src = os.path.join(tmp, 'src.bin')
    def put(path, data):
        with open(src, 'wb') as f: f.write(data)
        sh(mk, img, 'put', path, src)
    want = {}
    for d in ('/sub', '/emptydir', '/deep', '/deep/er', '/full dir'): sh(mk, img, 'mkdir', d)
    for path, data in (('/keep.bin', seed_bytes(70000, 21)), ('/small.txt', b'small\n'), ('/big.bin', seed_bytes(90000, 22)),
                       ('/deep/er/x.txt', b'deep\n')):
        put(path, data); want[path] = data
    want['/sub'] = want['/emptydir'] = want['/deep'] = want['/deep/er'] = want['/full dir'] = None
    pad = os.path.join(tmp, 'pad.txt')
    with open(pad, 'wb') as f: f.write(b'x')
    for k in range(300): sh(mk, img, 'put', '/pad%d.txt' % k, pad)     # MFT を伸ばしておく（伸ばすのは未対応なので）
    for k in range(300): sh(mk, img, 'rm', '/pad%d.txt' % k)
    def op(*args, expect_ok=True, what=None):
        rc, out = run(prog, img, 'ntfs', 0, *args)
        errs = [l for l in out.splitlines() if l.startswith('ERR') or l.startswith('LEAK')]
        if expect_ok: check(rc == 0 and not errs, (what or ' '.join(args)) + (' %s' % errs[:2] if errs else ''))
        else: check(rc != 0 and errs, (what or ' '.join(args)) + ' (refused: %s)' % (errs[0][4:] if errs else 'NOT refused'))
        return rc == 0 and not errs
    def W(path, size, seed, **kw):
        if op('W', path, str(size), str(seed), what='write %s (%d bytes)' % (path, size), **kw) and kw.get('expect_ok', True):
            want[path] = seed_bytes(size, seed)
    def D(path, **kw):
        if op('D', path, what='delete %s' % path, **kw) and kw.get('expect_ok', True): want.pop(path, None)
    W('/new.bin', 300000, 1); W('/tiny.txt', 100, 3); W('/empty.txt', 0, 4); W('/日本語の名前で書いた.txt', 1234, 5)
    W('/deep/er/y.bin', 20000, 6)
    W('/keep.bin', 150000, 7)                               # 置き換え（大きく）
    W('/small.txt', 5000, 8)                                # 置き換え（常駐 -> 非常駐）
    W('/big.bin', 10, 9)                                    # 置き換え（非常駐 -> 常駐）
    W('/TINY.TXT', 200, 10)                                 # 大文字小文字だけ違う: 置き換え（見える名前は元のまま）
    want['/tiny.txt'] = want.pop('/TINY.TXT')
    D('/emptydir'); D('/sub/nothing.txt', expect_ok=False); D('/deep', expect_ok=False)
    W('/sub', 1, 1, expect_ok=False); W('/a:b.txt', 1, 1, expect_ok=False); W('/trailing.', 1, 1, expect_ok=False)
    W('/nodir/x.txt', 1, 1, expect_ok=False)
    # 索引の分割・ルートの移し替え・内側の項目の削除・空の葉を外す
    names = ['/sub/long name for the index split test %03d.dat' % k for k in range(160)]
    ok = all(op('W', n, '600', str(100 + k), what='write') for k, n in enumerate(names[:0])) or True
    rc, out = run(prog, img, 'ntfs', 0, *sum((['W', n, '600', str(100 + k)] for k, n in enumerate(names)), []))
    check(rc == 0 and out.count('WROTE') == len(names), '160 files into /sub (the index root moves out and splits)')
    for k, n in enumerate(names): want[n] = seed_bytes(600, 100 + k)
    dels = names[::3]
    rc, out = run(prog, img, 'ntfs', 0, *sum((['D', n] for n in dels), []))
    check(rc == 0 and out.count('DELETED') == len(dels), 'delete every third (%d), inner entries too' % len(dels))
    for n in dels: want.pop(n)
    again = ['/sub/again %02d.bin' % k for k in range(30)]   # 消したレコードを使い回す（順番号が進む）
    rc, out = run(prog, img, 'ntfs', 0, *sum((['W', n, '3000', str(300 + k)] for k, n in enumerate(again)), []))
    check(rc == 0 and out.count('WROTE') == len(again), '30 more files reuse the freed MFT records')
    for k, n in enumerate(again): want[n] = seed_bytes(3000, 300 + k)
    # フォルダの作成・名前の変更（2026-10-11）
    op('M', '/made', what='mkdir /made'); want['/made'] = None
    op('M', '/made', expect_ok=False, what='mkdir /made again')
    op('M', '/new.bin', expect_ok=False, what='mkdir over a file')
    op('M', '/nodir/x', expect_ok=False, what='mkdir under a missing folder')
    op('M', '/made/inner', what='mkdir /made/inner'); want['/made/inner'] = None
    W('/made/inner/f.txt', 5000, 31)
    def R(path, new, **kw):
        if op('R', path, new, what='rename %s -> %s' % (path, new), **kw) and kw.get('expect_ok', True):
            base = path.rsplit('/', 1)[0]
            for k in [k for k in want if k == path or k.startswith(path + '/')]:
                want[base + '/' + new + k[len(path):]] = want.pop(k)
    R('/tiny.txt', 'renamed tiny.txt')                      # 常駐のデータ
    R('/日本語の名前で書いた.txt', '名前を変えた.txt')
    R('/keep.bin', 'KEEP.BIN')                              # 大文字小文字だけ
    R('/made', '作ったフォルダ')                            # 中身のあるフォルダ
    R('/deep/er/x.txt', 'x2.txt')                           # libntfs-3g が作ったファイル
    R('/empty.txt', 'small.txt', expect_ok=False)           # もうある
    R('/nothing.txt', 'x.txt', expect_ok=False)
    R('/empty.txt', 'a:b', expect_ok=False)
    alive = [n for n in names if n not in dels][:40]
    rc, out = run(prog, img, 'ntfs', 0, *sum((['R', n, 'long name renamed so that the index entries grow and split %03d.dat' % k] for k, n in enumerate(alive)), []))
    check(rc == 0 and out.count('RENAMED') == len(alive), 'rename 40 files in /sub to longer names (the index splits)')
    for k, n in enumerate(alive): want['/sub/long name renamed so that the index entries grow and split %03d.dat' % k] = want.pop(n)
    check_attrs(prog, img, 'ntfs', op, W, D, want, '/作ったフォルダ')
    # 子のブロックがあるフォルダ（2026-10-16）: 名前を全部消してもルートは空の葉を指したまま。ブロックを見て空と判断して消せること
    for d in ('/grown', '/grown2'):
        op('M', d, what='mkdir ' + d)
        gn = ['%s/a file name long enough to move the index out %02d.txt' % (d, k) for k in range(40)]
        rc, out = run(prog, img, 'ntfs', 0, *sum((['W', n, '10', str(500 + k)] for k, n in enumerate(gn)), []))
        rc2, out2 = run(prog, img, 'ntfs', 0, *sum((['D', n] for n in (gn if d == '/grown' else gn[1:])), []))
        errs = [l for l in (out + out2).splitlines() if l.startswith('ERR')]
        check(rc == 0 and rc2 == 0 and out.count('WROTE') == 40, '40 files into %s and delete %s %s' % (d, 'all' if d == '/grown' else 'all but one', errs[:2] or ''))
        if d == '/grown2': want[d] = None; want[gn[0]] = seed_bytes(10, 500)
    D('/grown')                                             # 空（ブロックはあるが、どれも「おしまい」だけ）
    D('/grown2', expect_ok=False)                           # 1 つ残っている（ルートは「おしまい + 子」だけ）
    # 飛び飛びの割り当て: 4KB を 16 個並べ、残りを埋め草で埋めてから 1 つおきに消し、穴へ書く
    for k in range(16): W('/h%02d' % k, 4096, 400 + k)
    free = int(re.search(r'Free Clusters:\s*(\d+)', sh('ntfsinfo', '-m', img)).group(1))
    W('/filler.bin', (free - 4) * 4096, 9)
    for k in range(0, 16, 2): D('/h%02d' % k)
    W('/fragged.bin', 8 * 4096 - 100, 11)
    W('/full.bin', 64 * 4096, 12, expect_ok=False)
    # 2026-11-05（積み残し 40）: ディスクが満杯のまま、索引の分割が要るフォルダへ 0 バイトのファイルを作る。
    # 作成に失敗したとき、MFT のレコードだけが索引に無いまま残らないこと（ntfscheck が orphan を出さない）。
    full_ok = full_bad = 0
    for k in range(100):
        name = '/full dir/a long name that forces the index to grow %03d.txt' % k
        rc, out = run(prog, img, 'ntfs', 0, 'W', name, '0', str(700 + k))
        if rc == 0 and 'WROTE' in out:
            want[name] = b''
            full_ok += 1
        else:
            full_bad += 1
    check(full_bad > 0, 'ntfs full: at least one create was refused (the index could not grow)')
    files, probs = ntfscheck.check(img)
    check(not probs, 'ntfs full: the refused create leaves no orphan record %s' % (probs[:3] or ''))
    # 別の読み手で
    files, probs = ntfscheck.check(img, check_sizes=lambda n: True)
    check(not probs, 'ntfscheck: MFT / cluster bitmaps, index order and links, sizes %s' % (probs[:3] or ''))
    check_free(prog, img, 'ntfs')
    got = {p: v for p, v in files.items()}
    bad = [p for p, d in want.items() if (p not in got) or (d is not None and got[p][2] != d)]
    extra = [p for p in got if p not in want]
    check(not bad and not extra, 'ntfscheck: %d files and folders with the right contents %s' % (len(want), (bad[:3], extra[:3]) if bad or extra else ''))
    frag = ntfscheck.Vol(img)
    # libntfs-3g でも読める・書ける
    ls = subprocess.run(['ntfsls', '-p', '/sub', img], capture_output=True, text=True)
    check(ls.returncode == 0 and sum(1 for l in ls.stdout.splitlines() if l.startswith('long name') or l.startswith('again')) == 160 - len(dels) + 30,
          'ntfsls (libntfs-3g) lists /sub')
    cat = subprocess.run(['ntfscat', img, '/new.bin'], capture_output=True)
    check(cat.returncode == 0 and cat.stdout == want['/new.bin'], 'ntfscat (libntfs-3g) reads /new.bin')
    cat = subprocess.run(['ntfscat', img, '/fragged.bin'], capture_output=True)
    check(cat.returncode == 0 and cat.stdout == want['/fragged.bin'], 'ntfscat reads /fragged.bin')
    r1 = subprocess.run([mk, img, 'rm', '/new.bin'], capture_output=True); want.pop('/new.bin')
    r2 = subprocess.run([mk, img, 'rm', '/sub/again 05.bin'], capture_output=True); want.pop('/sub/again 05.bin')
    cat = subprocess.run(['ntfscat', img, '/作ったフォルダ/inner/f.txt'], capture_output=True)
    check(cat.returncode == 0 and cat.stdout == want['/作ったフォルダ/inner/f.txt'], 'ntfscat reads a file in the made and renamed folder')
    cat = subprocess.run(['ntfscat', img, '/renamed tiny.txt'], capture_output=True)
    check(cat.returncode == 0 and cat.stdout == want['/renamed tiny.txt'], 'ntfscat reads a renamed file')
    check(r1.returncode == 0 and r2.returncode == 0, 'libntfs-3g can delete what we wrote')
    files, probs = ntfscheck.check(img)
    check(not probs, 'ntfscheck after libntfs-3g changed it %s' % (probs[:3] or ''))
    # 断るとき: dirty の印、$LogFile がきれいでない
    for kind in ('dirty', 'log'):
        bad_img = os.path.join(tmp, 'nb.img'); shutil.copyfile(img, bad_img)
        v = ntfscheck.Vol(bad_img)
        with open(bad_img, 'r+b') as f:
            if kind == 'dirty':
                r3 = v.record(3); a = v.attr(r3, 0x70)
                aoff = r3.index(a); voff = aoff + u16(a, 0x14) + 0x0A
                lcn, _n = v.mft_runs[0]
                f.seek(lcn * v.cb + 3 * v.rec + voff); f.write(b'\x01\x00')
            else:
                lcn = v.runs(v.attr(v.record(2), 0x80))[0][0]
                page = bytearray(4096); page[0:4] = b'RSTR'
                struct.pack_into('<HH', page, 4, 0x1E, 9); struct.pack_into('<II', page, 0x10, 4096, 4096); struct.pack_into('<H', page, 0x18, 0x30)
                struct.pack_into('<H', page, 0x1E, 1)
                for i in range(1, 9): page[i * 512 - 2:i * 512] = b'\x01\x00'
                # 使用中のクライアントがあり、clean の印が無く、再開位置が現在位置より前 = やり直す記録がある
                struct.pack_into('<Q', page, 0x30, 0x1000)              # current_lsn
                struct.pack_into('<HHH', page, 0x38, 1, 0xFFFF, 0)      # log_clients, free, in use
                struct.pack_into('<H', page, 0x3E, 0)                   # flags（clean なし）
                struct.pack_into('<H', page, 0x46, 0x30)                # client_array_offset
                struct.pack_into('<Q', page, 0x60, 0x800)               # oldest_lsn
                struct.pack_into('<Q', page, 0x68, 0x900)               # client_restart_lsn
                f.seek(lcn * v.cb); f.write(page)
        rc, out = run(prog, bad_img, 'ntfs', 0, 'W', '/no.bin', '10', '1')
        errs = [l for l in out.splitlines() if l.startswith('ERR')]
        if kind == 'dirty':
            check(rc == 0, 'repairs the volume dirty flag and writes (%s)' % (errs[0][4:] if errs else 'ok'))
            v2 = ntfscheck.Vol(bad_img)
            r3 = v2.record(3); a = v2.attr(r3, 0x70)
            voff = r3.index(a) + u16(a, 0x14) + 0x0A
            with open(bad_img, 'rb') as f2:
                lcn, _n = v2.mft_runs[0]
                f2.seek(lcn * v2.cb + 3 * v2.rec + voff); fl = struct.unpack('<H', f2.read(2))[0]
            check((fl & 1) == 0, 'the dirty flag is cleared')
        else:
            check(rc != 0 and errs and ('pending records' in errs[0] or 'shut down' in errs[0] or 'second $LogFile' in errs[0]),
                  'refuses to write when the log is not clean (%s)' % (errs[0][4:] if errs else 'NOT refused'))

def u16(b, o): return struct.unpack_from('<H', b, o)[0]

def check_volume(prog, img, kind, label, files, dirs, lba=0, extra=()):
    where = ' (partition at LBA %d)' % lba if lba else ''
    # 一覧: フォルダごと
    want = {}
    for p, (data, _c) in files.items():
        d, n = p.rsplit('/', 1); want.setdefault(d or '/', {})[n] = (False, len(data))
    for d in dirs:
        parent, n = d.rsplit('/', 1); want.setdefault(parent or '/', {})[n] = (True, None)
    for p in extra:
        d, n = p.rsplit('/', 1); want.setdefault(d or '/', {})[n] = (False, None)
    for d, ents_want in want.items():
        rc, out = run(prog, img, kind, lba, 'L', d)
        ents, _s, errs = parse(out)
        ok = not errs and set(ents) == set(ents_want) and all(ents[n][0] == w[0] and (w[1] is None or w[0] or ents[n][1] == w[1])
                                                              for n, w in ents_want.items())
        check(ok and ('LABEL %s' % label) in out, '%s list %s%s: %d entries %s' % (kind, d, where, len(ents), errs or ''))
    # 中身: CRC32
    for p, (data, _c) in files.items():
        rc, out = run(prog, img, kind, lba, 'S', p)
        _e, st, errs = parse(out)
        good = not errs and st and st[0][0] == len(data) and st[0][1] == zlib.crc32(data)
        check(good, '%s read %s%s: %d bytes, %d extent(s) %s' % (kind, p, where, len(data), st[0][2] if st else -1, errs or ''))
        if len(data) > 4096:                                # 置き場の一覧でイメージを直に読む（2026-10-24、Doom の WAD）。小さい NTFS のファイルは MFT の中
            rc, out = run(prog, img, kind, lba, 'X', p)
            x = [l.split() for l in out.splitlines() if l.startswith('EXT ')]
            check(x and int(x[0][1]) == len(data) and int(x[0][3], 16) == zlib.crc32(data), '%s extents of %s%s: %s' % (kind, p, where, x[0] if x else out.strip()[-80:]))
    for p in extra:
        rc, out = run(prog, img, kind, lba, 'S', p)
        _e, st, errs = parse(out)
        check(not errs and st, '%s read %s%s: %d bytes, %d extent(s) %s' % (kind, p, where, st[0][0] if st else -1, st[0][2] if st else -1, errs or ''))

if __name__ == '__main__':
    sys.exit(main())
