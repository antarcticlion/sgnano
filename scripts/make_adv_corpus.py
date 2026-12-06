#!/usr/bin/env python3
"""実機の意地悪テストの材料を作る（2026-12-05、α3 の全件テスト）。

  python3 scripts/make_adv_corpus.py OUTDIR

壊れたファイル・境界のファイルを、決まった乱数で毎回同じに作る。scripts/test_device_adv.py が実機の
A:/!sgadv へ送り、ファイラー・言語・SGX・音楽・書庫・画像の口に読ませて、本体が止まらない・再起動しない・
書庫の外へ書かないことを確かめる。ホストの意地悪テスト（ASan で壊した入力を流す）で見つけた入力の形も入れる。
"""
import io, os, random, struct, sys, tarfile, zipfile, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R = random.Random(20261205)


def mutate(d, n=6):
    d = bytearray(d)
    for _ in range(n):
        k = R.random()
        if k < 0.5 and d:
            i = R.randrange(len(d)); d[i] ^= 1 << R.randrange(8)
        elif k < 0.7 and d:
            i = R.randrange(len(d)); d[i] = R.choice([0, 0xFF, 0x7F, 0x80])
        elif k < 0.85 and len(d) > 16:
            d = d[:R.randrange(16, len(d))]
        else:
            i = R.randrange(len(d) + 1); d[i:i] = bytes(R.randrange(256) for _ in range(R.randrange(1, 64)))
    return bytes(d)


def put(out, name, data):
    with open(os.path.join(out, name), 'wb') as f:
        f.write(data)


def images(out):
    from PIL import Image
    import numpy as np
    a = (np.random.default_rng(5).random((23, 37, 3)) * 255).astype('uint8')
    im = Image.fromarray(a, 'RGB')
    seeds = {}
    for ext, kw in (('png', {}), ('jpg', {'quality': 80}), ('gif', {}), ('tif', {}), ('webp', {'quality': 70}), ('bmp', {})):
        b = io.BytesIO(); im.save(b, format={'jpg': 'JPEG', 'tif': 'TIFF'}.get(ext, ext.upper()), **kw); seeds[ext] = b.getvalue()
    for ext, d in seeds.items():
        put(out, 'img_ok.%s' % ext, d)
        put(out, 'img_empty.%s' % ext, b'')
        for i in range(3):
            put(out, 'img_bad%d.%s' % (i, ext), mutate(d))
    # TIFF: RowsPerStrip = 0（ストリップの数を 0 で割っていた）
    t = bytearray(seeds['tif']); n = struct.unpack_from('<H', t, struct.unpack_from('<I', t, 4)[0])[0]
    base = struct.unpack_from('<I', t, 4)[0] + 2
    for k in range(n):
        tag, typ = struct.unpack_from('<HH', t, base + 12 * k)
        if tag == 278:
            struct.pack_into('<HHII', t, base + 12 * k, 278, 4, 1, 0)
    put(out, 'img_tiff_rps0.tif', bytes(t))
    # GIF: 頭の大きさが 39168x39321（巨大な画面を取りに行っていた）
    g = bytearray(seeds['gif']); struct.pack_into('<HH', g, 6, 39168, 39321)
    put(out, 'img_gif_huge.gif', bytes(g))
    # PNG: IHDR の幅・高さが 0 と 2^31-1
    p = bytearray(seeds['png']); struct.pack_into('>II', p, 16, 0x7FFFFFFF, 0x7FFFFFFF)
    put(out, 'img_png_huge.png', bytes(p))


def archives(out):
    payload = b'sgnano adversarial\n'
    # 書庫の外へ書こうとする名前（展開は行き先の中だけに書くこと）
    trav = ['../escape_zip.txt', '/abs_zip.txt', 'A:/drive_zip.txt', '..\\win_zip.txt', 'ok/../../up_zip.txt',
            'S:/SystemFiles/s_zip.txt', 'ok/inside_zip.txt', 'a' * 300 + '.txt', 'con', 'nul.txt']
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w') as z:
        for n in trav:
            z.writestr(zipfile.ZipInfo(n), payload)
    put(out, 'arc_trav.zip', b.getvalue())
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode='w', format=tarfile.GNU_FORMAT) as t:
        for n in [x.replace('_zip', '_tar') for x in trav]:
            ti = tarfile.TarInfo(n); ti.size = len(payload); t.addfile(ti, io.BytesIO(payload))
        ln = tarfile.TarInfo('ok/link_tar'); ln.type = tarfile.SYMTYPE; ln.linkname = '../../escape_link.txt'; t.addfile(ln)
        hl = tarfile.TarInfo('ok/hard_tar'); hl.type = tarfile.LNKTYPE; hl.linkname = '/abs_hard.txt'; t.addfile(hl)
    put(out, 'arc_trav.tar', b.getvalue())
    # CRC の食い違い・大きさの偽り
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('crc.txt', payload * 100)
    d = bytearray(b.getvalue())
    i = d.find(b'PK\x01\x02'); struct.pack_into('<I', d, i + 16, 0x12345678)       # 目次の CRC
    j = d.find(b'PK\x03\x04'); struct.pack_into('<I', d, j + 14, 0x12345678)       # 頭の CRC
    put(out, 'arc_badcrc.zip', bytes(d))
    # 展開すると 32MB（1000 倍に縮む）
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('zeros.bin', b'\0' * (32 * 1024 * 1024))
    put(out, 'arc_bomb32m.zip', b.getvalue())
    put(out, 'arc_bomb_g.gz', zlib.compress(b'\0' * (8 * 1024 * 1024), 9)[:2] and _gzip(b'\0' * (8 * 1024 * 1024)))
    for ext in ('zip', '7z', 'tar', 'tgz', 'gz', 'xz', 'bz2', 'lzma'):
        put(out, 'arc_empty.%s' % ext, b'')
        put(out, 'arc_junk.%s' % ext, bytes(R.randrange(256) for _ in range(3000)))
    # 正しい書庫を少し壊したもの
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        for k in range(5):
            z.writestr('f%d.txt' % k, (payload * (k + 1) * 50))
    for i in range(4):
        put(out, 'arc_bad%d.zip' % i, mutate(b.getvalue()))
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode='w:gz') as t:
        ti = tarfile.TarInfo('t.txt'); ti.size = len(payload) * 50; t.addfile(ti, io.BytesIO(payload * 50))
    for i in range(3):
        put(out, 'arc_bad%d.tgz' % i, mutate(b.getvalue()))


def _gzip(d):
    import gzip
    return gzip.compress(d, 9)


def music(out):
    import subprocess, tempfile
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run([sys.executable, os.path.join(ROOT, 'scripts', 'make_test_vgm.py'), tmp], check=True,
                       stdout=subprocess.DEVNULL)
        for i, n in enumerate(('t_ym2151.vgm', 't_ym2612.vgm', 't_c140.vgm', 't_okim6295.vgm', 't_ymf262.vgm')):
            d = open(os.path.join(tmp, n), 'rb').read()
            put(out, 'mus_bad%d.vgm' % i, mutate(d))
        # 頭の「使うチップ」の欄を全部立てた VGM（ホストでは実時間の 0.1 倍でしか鳴らせない重さ）
        d = bytearray(open(os.path.join(tmp, 't_ym2151.vgm'), 'rb').read())
        for off in range(0x0C, min(0xE0, struct.unpack_from('<I', d, 0x34)[0] + 0x34), 4):
            if off in (0x14, 0x18, 0x1C, 0x20, 0x24, 0x34, 0x40):
                continue
            struct.pack_into('<I', d, off, 4000000)
        put(out, 'mus_allchips.vgm', bytes(d))
    for ext in ('vgm', 'vgz', 'mp3', 'ogg', 'wav', 'mid', 'sgt', 'sid'):
        put(out, 'mus_empty.%s' % ext, b'')
        put(out, 'mus_junk.%s' % ext, bytes(R.randrange(256) for _ in range(5000)))
    put(out, 'mus_junk2.vgz', b'\x1f\x8b\x08\x00' + bytes(R.randrange(256) for _ in range(4000)))
    put(out, 'mus_wav_hdr.wav', b'RIFF\xff\xff\xff\xffWAVEfmt \x10\x00\x00\x00\x01\x00\x02\x00\x00\x00\x00\x00'
                                b'\x00\x00\x00\x00\x00\x00\x10\x00data\xff\xff\xff\xff')
    smf = open(os.path.join(ROOT, 'samples', 'sound', 'WTF4CH.mid'), 'rb').read()
    for i in range(4):
        put(out, 'mus_bad%d.mid' % i, mutate(smf))
    sgt = open(os.path.join(ROOT, 'samples', 'sound', 'NOISE_ROCK.SGT'), 'rb').read()
    for i in range(3):
        put(out, 'mus_bad%d.sgt' % i, mutate(sgt))
    # SMF: 長さの欄が巨大なトラック、終わりの無いトラック
    put(out, 'mus_smf_len.mid', b'MThd\x00\x00\x00\x06\x00\x00\x00\x01\x00\x60MTrk\x7f\xff\xff\xff\x00\x90\x3c\x40')
    put(out, 'mus_smf_noend.mid', b'MThd\x00\x00\x00\x06\x00\x00\x00\x01\x00\x60MTrk\x00\x00\x00\x08\x00\x90\x3c\x40\x83\x60\x3c\x00')


def documents(out):
    pdf = open(os.path.join(ROOT, 'docs', 'sgnano_keys.pdf'), 'rb').read()
    for i in range(4):
        put(out, 'doc_bad%d.pdf' % i, mutate(pdf, 10))
    put(out, 'doc_empty.pdf', b'')
    put(out, 'doc_trunc.pdf', pdf[:len(pdf) // 3])
    put(out, 'doc_nesting.pdf', b'%PDF-1.4\n1 0 obj\n' + b'[' * 50000 + b'\nendobj\ntrailer<</Root 1 0 R>>\n%%EOF\n')
    put(out, 'txt_oneline.txt', b'x' * (2 * 1024 * 1024))
    put(out, 'txt_binary.txt', bytes(R.randrange(256) for _ in range(100000)))
    put(out, 'txt_badutf8.txt', b'\xe3\x81' * 5000 + b'\n' + b'\xff\xfe\xfd' * 3000)
    put(out, 'txt_manylines.txt', b'\n' * 300000)


def programs(out):
    hello = os.path.join(ROOT, 'build', 'sgx', 'hello.sgx')
    if os.path.exists(hello):
        h = open(hello, 'rb').read()
        put(out, 'prg_trunc.sgx', h[:64])
        put(out, 'prg_half.sgx', h[:len(h) // 2])
        b = bytearray(h)
        for off in range(8, 64, 4):                           # 頭の欄を 1 つずつ巨大な値に
            c = bytearray(b); struct.pack_into('<I', c, off, 0xFFFFFFF0)
            put(out, 'prg_hdr%02d.sgx' % off, bytes(c))
    put(out, 'prg_empty.sgx', b'')
    put(out, 'prg_junk.sgx', bytes(R.randrange(256) for _ in range(4096)))
    put(out, 'prg_empty.mrb', b'')
    put(out, 'prg_junk.mrb', b'RITE0400' + bytes(R.randrange(256) for _ in range(500)))
    put(out, 'lang_recurse.rb', b'def f(n) = f(n + 1)\nbegin\n  f(0)\nrescue SystemStackError => e\n  puts "stack: #{e.class}"\nend\n')
    put(out, 'lang_memhog.rb', b'a = []\nbegin\n  loop { a << ("x" * 65536) }\nrescue NoMemoryError => e\n  puts "memory: #{e.class} #{a.size}"\nend\na = nil\n')
    put(out, 'lang_syntax.rb', b'def x(\n  puts "no end"\n')
    put(out, 'lang_recurse.py', b'import sys\ndef f(n):\n    return f(n + 1)\ntry:\n    f(0)\nexcept RecursionError as e:\n    print("stack:", type(e).__name__)\n')
    put(out, 'lang_memhog.py', b'a = []\ntry:\n    while True:\n        a.append(bytearray(65536))\nexcept MemoryError:\n    print("memory:", len(a))\na = None\n')
    put(out, 'lang_syntax.py', b'def x(:\n')
    put(out, 'lang_recurse.bas', b'10 GOSUB 10\n')
    put(out, 'lang_memhog.bas', b'10 DIM A(10000000)\n20 PRINT "dim ok"\n')
    put(out, 'lang_syntax.bas', b'10 PRINT (((\n20 GOTO 99999\n')


def fonts(out):
    """壊れたフォント（ファイラーのメニュー「フォントをインストール」で入れて、索引を作るときに読む）"""
    from fontTools import subset
    from fontTools.ttLib import TTFont
    src = os.path.join(ROOT, 'docs', 'fonts', 'NotoSansJP-Regular.ttf')
    if not os.path.exists(src):
        print('fonts: %s is not present -- skipped' % src); return
    opt = subset.Options(); opt.layout_features = []
    f = TTFont(src); sub = subset.Subsetter(opt)
    sub.populate(unicodes=[0x41, 0x61, 0x3042, 0x4FAE, 0x845B, 0x8FBB, 0xFE00, 0xE0100, 0xE0101])
    sub.subset(f); b = io.BytesIO(); f.save(b); d = b.getvalue()
    put(out, 'font_ok.ttf', d)
    put(out, 'font_empty.ttf', b'')
    put(out, 'font_junk.otf', b'OTTO' + bytes(R.randrange(256) for _ in range(3000)))
    put(out, 'font_ttc_junk.ttc', b'ttcf\x00\x01\x00\x00\x7f\xff\xff\xff' + bytes(R.randrange(256) for _ in range(500)))
    for i in range(6):
        put(out, 'font_bad%d.ttf' % i, mutate(d, 8))


def main():
    if len(sys.argv) != 2:
        print(__doc__); return 2
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for fn in (images, archives, music, documents, programs, fonts):
        fn(out)
    n = len(os.listdir(out)); sz = sum(os.path.getsize(os.path.join(out, f)) for f in os.listdir(out))
    print('adversarial corpus: %d files, %d bytes in %s' % (n, sz, out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
