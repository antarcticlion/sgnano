#!/usr/bin/env python3
"""gfx（src/gfx/、SPEC_gfx.md）のホスト試験（2026-11-13）。

scripts/host_gfx/build.sh で gfxhost を組み、場面ごとに RGB555・CLUT8・CLUT4 の面へ描いて、性質で確かめる:
  塗りの面積と位置・輪郭・左上の規則（辺を共有する三角形を XOR で塗ってすき間・重なりが無い）・nonzero と even-odd・
  ブレゼンハムの線（両端・画素の数）・閉じた折れ線の角を 1 回だけ書く（XOR）・幅のある線・アンチエイリアスの中間の値・
  切り抜き・パスと変換行列・3 次ベジェの端・TrueType の形（2 次ベジェの輪と逆向きの穴）・扇形・弓形・角丸・ハッチ・破線・弧。
使い方: python3 scripts/test_gfx.py
"""
import math
import os
import re
import subprocess
import sys
import tempfile

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
failed = []


def check(ok, what):
    print('  %s  %s' % ('OK' if ok else 'NG', what))
    if not ok:
        failed.append(what)


def render(host, scene, fmt, tmp, arg=None, want_out=False, env=None):
    out = os.path.join(tmp, '%s_%d.raw' % (scene, fmt))
    r = subprocess.run([host, scene, str(fmt), out] + ([arg] if arg else []), check=True, capture_output=True, text=True, env=env)
    with open(out, 'rb') as f:
        head = f.readline().split()
        w, h = int(head[1]), int(head[2])
        a = np.frombuffer(f.read(), dtype='<u2').reshape(h, w)
    return (a, r.stdout) if want_out else a


def font8():
    """src/video/fonts/font128_set_normal.c の 8x8（256 字 x 64 バイト）"""
    import re
    src = open(os.path.join(ROOT, 'src/video/fonts/font128_set_normal.c')).read()
    body = src[src.index('{', src.index('font128_set_normal')) + 1:]
    body = re.sub(r'//[^\n]*', '', body)
    nums = [int(t, 0) for t in re.findall(r'0x[0-9a-fA-F]+|\b\d+\b', body)]
    return [nums[i * 64:(i + 1) * 64] for i in range(256)]


def glyph_bits(font, ch):
    g = font[ord(ch)]
    return [(x, y) for y in range(8) for x in range(8) if g[y * 8 + x]]


def make_images(tmp):
    """試しの画像（37x23 の模様）を PNG・JPEG・GIF・TIFF（無圧縮・PackBits・LZW・Deflate・グレー・パレット・1 ビット）で"""
    from PIL import Image
    w, h = 37, 23
    rgb = np.zeros((h, w, 3), np.uint8)
    for y in range(h):
        for x in range(w):
            rgb[y, x] = ((x * 7) & 255, (y * 11) & 255, ((x + y) * 5) & 255)
    im = Image.fromarray(rgb, 'RGB')
    files = {}
    def save(name, img, **kw):
        path = os.path.join(tmp, name); img.save(path, **kw); files[name] = path
    save('rgb.png', im)
    a = np.zeros((h, w, 4), np.uint8); a[:, :, :3] = rgb; a[:, :, 3] = np.linspace(0, 255, w, dtype=np.uint8)[None, :]
    save('rgba.png', Image.fromarray(a, 'RGBA'))
    save('pal.png', im.quantize(64))
    save('q95.jpg', im, quality=95)
    save('pal.gif', im.quantize(64))
    for c in ('raw', 'packbits', 'tiff_lzw', 'tiff_deflate'):
        save('rgb_%s.tif' % c, im, compression=c)
    save('gray.tif', im.convert('L'), compression='tiff_lzw')
    save('pal.tif', im.quantize(64), compression='packbits')
    save('bw.tif', im.convert('L').point(lambda v: 255 if v > 100 else 0).convert('1'), compression='raw')
    return rgb, a, files


def to555(arr):
    arr = arr.astype(int)
    return (arr[:, :, 0] >> 3) | (arr[:, :, 1] >> 3) << 5 | (arr[:, :, 2] >> 3) << 10


def images_2026_12(host, tmp, rgb, rgba, files):
    """2026-12-05: WebP の読み・EXIF・書き出し（PNG / JPEG / GIF / TIFF / WebP / BMP）・変形"""
    from PIL import Image
    h, w = rgb.shape[:2]
    exp = to555(rgb)
    # ---- WebP の読み ----
    p = os.path.join(tmp, 'll.webp'); Image.fromarray(rgb, 'RGB').save(p, lossless=True)
    a = render(host, 'image', 0, tmp, p).astype(int)
    check((a[:h, :w] == exp).all(), 'WebP lossless: same pixels as the source')
    p = os.path.join(tmp, 'lossy.webp'); Image.fromarray(rgb, 'RGB').save(p, quality=95)
    a = render(host, 'image', 0, tmp, p).astype(int)
    ref = to555(np.array(Image.open(p).convert('RGB')))
    d = np.abs(np.stack([a[:h, :w] >> k & 31 for k in (0, 5, 10)]) - np.stack([ref >> k & 31 for k in (0, 5, 10)]))
    check(d.max() <= 2, 'WebP lossy: within 2/31 of the reference decoder (max %d)' % d.max())
    p = os.path.join(tmp, 'alpha.webp'); Image.fromarray(rgba, 'RGBA').save(p, lossless=True)
    a, out = render(host, 'image', 0, tmp, p, want_out=True)
    check('IMAGE 37 23 alpha 1' in out, 'WebP with alpha: the alpha plane is kept (%s)' % out.strip())
    p = os.path.join(tmp, 'pil.bmp'); Image.fromarray(rgb, 'RGB').save(p)
    a = render(host, 'image', 0, tmp, p).astype(int)
    check((a[:h, :w] == exp).all(), 'BMP (24 bit, PIL): same pixels as the source')
    # アニメの WebP は最初の 1 枚
    p = os.path.join(tmp, 'anim.webp')
    f2 = Image.fromarray(255 - rgb, 'RGB')
    Image.fromarray(rgb, 'RGB').save(p, save_all=True, append_images=[f2], lossless=True, duration=100)
    a = render(host, 'image', 0, tmp, p).astype(int)
    check((a[:h, :w] == exp).all(), 'WebP animation: the first frame')
    # ---- EXIF ----
    from PIL import TiffImagePlugin
    ex = Image.Exif()
    ex[0x0112] = 6; ex[0x010F] = 'TestMake'; ex[0x0110] = 'Model X'; ex[0x0132] = '2026:12:05 10:20:30'
    exif_ifd = {0x9003: '2026:12:04 09:08:07', 0x829A: TiffImagePlugin.IFDRational(1, 250),
                0x829D: TiffImagePlugin.IFDRational(28, 10), 0x8827: 400, 0x920A: TiffImagePlugin.IFDRational(50, 1), 0x9209: 16}
    ex.get_ifd(0x8769).update(exif_ifd)
    gps = {1: 'N', 2: (TiffImagePlugin.IFDRational(35, 1), TiffImagePlugin.IFDRational(39, 1), TiffImagePlugin.IFDRational(36, 1)),
           3: 'E', 4: (TiffImagePlugin.IFDRational(139, 1), TiffImagePlugin.IFDRational(42, 1), TiffImagePlugin.IFDRational(0, 1)),
           6: TiffImagePlugin.IFDRational(1234, 10)}
    ex.get_ifd(0x8825).update(gps)
    jp = os.path.join(tmp, 'exif6.jpg'); Image.fromarray(rgb, 'RGB').save(jp, quality=95, exif=ex)
    _, out = render(host, 'exif', 0, tmp, jp, want_out=True)
    check('EXIF 1 orient 6 make [TestMake] model [Model X]' in out and 'dt [2026:12:05 10:20:30] dto [2026:12:04 09:08:07]' in out
          and 'exp 1/250 f 14/5 iso 400 focal 50/1 flash 16' in out, 'EXIF (JPEG): tags (%s)' % out.strip()[:120])
    m = re.search(r'gps 1 (-?\d+) (-?\d+) alt (-?\d+)', out)
    lat = 35 + 39 / 60 + 36 / 3600
    check(m and abs(int(m.group(1)) - lat * 1e7) < 2 and abs(int(m.group(2)) - (139 + 42 / 60) * 1e7) < 2 and int(m.group(3)) == 12340,
          'EXIF (JPEG): GPS %s' % (m.groups() if m else None,))
    a, out = render(host, 'image', 0, tmp, jp, want_out=True)
    ref = np.array(Image.open(jp).convert('RGB'))
    rot = np.rot90(ref, -1)   # 6 = 時計回りに 90 度で正しい向き
    got = a[:w, :h].astype(int)
    d = np.abs(np.stack([got >> k & 31 for k in (0, 5, 10)]) - np.stack([to555(rot) >> k & 31 for k in (0, 5, 10)]))
    check('IMAGE 23 37' in out and d.max() <= 2, 'EXIF orientation 6: the image is turned clockwise (%s, max %d)' % (out.strip(), d.max()))
    _, out = render(host, 'image_raw', 0, tmp, jp, want_out=True)
    check('IMAGE 37 23' in out, 'GFX_LOAD_NO_ORIENT: the image is not turned')
    for o in range(1, 9):
        e2 = Image.Exif(); e2[0x0112] = o
        pp = os.path.join(tmp, 'o%d.png' % o); Image.fromarray(rgb, 'RGB').save(pp, exif=e2)
        a, out = render(host, 'image', 0, tmp, pp, want_out=True)
        from PIL import ImageOps
        t = np.array(ImageOps.exif_transpose(Image.open(pp)).convert('RGB'))   # 正解は PIL の向きの直し
        eh, ew = t.shape[:2]
        check((a[:eh, :ew].astype(int) == to555(t)).all(), 'EXIF orientation %d (PNG eXIf)' % o)
    tp = os.path.join(tmp, 'exif.tif'); e3 = Image.Exif(); e3[0x0112] = 3; e3[0x010F] = 'TiffCam'
    Image.fromarray(rgb, 'RGB').save(tp, exif=e3)
    _, out = render(host, 'exif', 0, tmp, tp, want_out=True)
    check('orient 3 make [TiffCam]' in out, 'EXIF (TIFF): %s' % out.strip()[:60])
    wp = os.path.join(tmp, 'exif.webp'); Image.fromarray(rgb, 'RGB').save(wp, lossless=True, exif=e3)
    _, out = render(host, 'exif', 0, tmp, wp, want_out=True)
    check('orient 3 make [TiffCam]' in out, 'EXIF (WebP): %s' % out.strip()[:60])
    _, out = render(host, 'exif', 0, tmp, files['rgb.png'], want_out=True)
    check(out.startswith('EXIF 0'), 'EXIF: a PNG without eXIf has none')
    # ---- 書き出し ----
    src = files['rgb.png']
    for kind, ext, exact in ((0, 'png', True), (3, 'tif', True), (5, 'bmp', True), (4, 'webp', True), (1, 'jpg', False), (2, 'gif', False)):
        outp = os.path.join(tmp, 'saved.' + ext)
        q = '101' if ext == 'webp' else '95'
        _, o = render(host, 'save', 0, tmp, '%s|%d|%s|%s' % (src, kind, q, outp), want_out=True)
        back = np.array(Image.open(outp).convert('RGB'))
        g = to555(back)
        if exact:
            check(back.shape[:2] == (h, w) and (g == exp).all(), 'save %s: PIL reads back the same pixels (%s)' % (ext, o.strip()))
        else:
            d = np.abs(np.stack([g >> k & 31 for k in (0, 5, 10)]) - np.stack([exp >> k & 31 for k in (0, 5, 10)]))
            lim = 2 if ext == 'jpg' else 3
            check(back.shape[:2] == (h, w) and d.mean() < 1.0 and d.max() <= lim + 2,
                  'save %s: close to the source (mean %.2f, max %d)' % (ext, d.mean(), d.max()))
    outp = os.path.join(tmp, 'by_ext.webp')
    render(host, 'save', 0, tmp, '%s|-1|90|%s' % (src, outp))
    check(open(outp, 'rb').read(12)[8:] == b'WEBP', 'save: the kind from the extension (.webp lossy)')
    for ext in ('png', 'webp', 'tif', 'gif', 'bmp'):
        outp = os.path.join(tmp, 'alpha_saved.' + ext)
        render(host, 'save', 0, tmp, '%s|-1|101|%s' % (files['rgba.png'], outp))
        back = np.array(Image.open(outp).convert('RGBA'))
        if ext == 'gif':   # GIF は透明か不透明だけ
            check(((back[:, :, 3] == 0) == (rgba[:, :, 3] < 128)).all(), 'save gif with alpha: transparent where alpha < 128')
        else:
            check((back[:, :, 3] == rgba[:, :, 3]).all(), 'save %s with alpha: alpha kept' % ext)
    # 大きい GIF（LZW の表が満杯になって消し直す）: 200x150 の乱れた模様
    big = np.random.default_rng(7).integers(0, 255, (150, 200, 3)).astype(np.uint8)
    bp = os.path.join(tmp, 'noise.png'); Image.fromarray(big, 'RGB').save(bp)
    gp = os.path.join(tmp, 'noise.gif')
    _, o = render(host, 'save', 0, tmp, '%s|2|0|%s' % (bp, gp), want_out=True)
    gi = Image.open(gp)
    check(gi.size == (200, 150) and len(gi.getpalette()) // 3 <= 256, 'save gif 200x150 noise: valid file (%s)' % o.strip())
    # CLUT8 の面から GIF: 番号とパレットのまま
    _, o = render(host, 'save', 1, tmp, '%s|2|0|%s' % (src, gp), want_out=True)
    check(Image.open(gp).size == (w, h), 'save gif from CLUT8: valid file')
    # ---- 変形 ----
    def xf(op, a=0, b=0, c=0, dd=0, path=src):
        arr, out = render(host, 'xform', 0, tmp, '%s|%d|%d|%d|%d|%d' % (path, op, a, b, c, dd), want_out=True)
        m = re.search(r'IMAGE (\d+) (\d+)', out)
        return arr.astype(int), int(m.group(1)), int(m.group(2))
    for op, f, name in ((0, lambda r: np.rot90(r, -1), 'rot90'), (1, lambda r: r[::-1, ::-1], 'rot180'),
                        (2, lambda r: np.rot90(r, 1), 'rot270'), (3, lambda r: r[:, ::-1], 'flip H'), (4, lambda r: r[::-1], 'flip V')):
        a, ww, hh = xf(op)
        t = to555(f(rgb))
        check((ww, hh) == (t.shape[1], t.shape[0]) and (a[:hh, :ww] == t).all(), 'xform %s' % name)
    a, ww, hh = xf(5, 3, 4, 10, 7)
    check((ww, hh) == (10, 7) and (a[:7, :10] == exp[4:11, 3:13]).all(), 'xform crop (3, 4, 10, 7)')
    a, ww, hh = xf(6, 74, 46)
    up = a[:46, :74]
    check((ww, hh) == (74, 46) and abs(int(up[10, 10] & 31) - int(exp[5, 5] & 31)) <= 2, 'xform resize x2 (bilinear) %dx%d' % (ww, hh))
    a, ww, hh = xf(6, 18, 11)
    check((ww, hh) == (18, 11), 'xform resize down to 18x11')
    # 面積平均: 2x2 の白黒の市松を半分にすると灰色
    ck = np.zeros((20, 20, 3), np.uint8); ck[::2, ::2] = 255; ck[1::2, 1::2] = 255
    cp = os.path.join(tmp, 'check.png'); Image.fromarray(ck, 'RGB').save(cp)
    a, ww, hh = xf(6, 10, 10, path=cp)
    v = a[:10, :10] & 31
    check((ww, hh) == (10, 10) and (abs(v - 15.5) <= 1).all(), 'xform resize: area average of a checkerboard is grey (%d..%d)' % (v.min(), v.max()))
    a, ww, hh = xf(7, 6)
    check((ww, hh) == (h, w) and (a[:w, :h] == to555(np.rot90(rgb, -1))).all(), 'xform orient 6 = rot90')
    _, out = render(host, 'xform', 0, tmp, '%s|6|74|46' % files['rgba.png'], want_out=True)
    check('alpha 1' in out, 'xform keeps the alpha plane')


def main():
    tmp = tempfile.mkdtemp(prefix='test_gfx_')
    subprocess.run([os.path.join(ROOT, 'scripts/host_gfx/build.sh'), tmp], check=True)
    host = os.path.join(tmp, 'gfxhost')
    for fmt, fname in ((0, 'RGB555'), (1, 'CLUT8'), (2, 'CLUT4')):
        print('[%s]' % fname)
        r = lambda s: render(host, s, fmt, tmp)
        # 長方形: [10, 50) x [20, 60) の中は 2、輪郭（端の画素）は 1
        a = r('rect')
        inside = a[21:59, 11:49]
        check((a[20:60, 10:50] > 0).all() and (a != 0).sum() == 40 * 40, '%s rect covers exactly [10,50)x[20,60)' % fname)
        check((inside == 2).all() and (a[20, 10:50] == 1).all() and (a[59, 10:50] == 1).all()
              and (a[20:60, 10] == 1).all() and (a[20:60, 49] == 1).all(), '%s rect outline 1, inside 2' % fname)
        a = r('rect_nopen')
        check((a == 2).sum() == 40 * 40 and (a[20:60, 10:50] == 2).all(), '%s rect without pen fills the same area' % fname)
        # 楕円: 面積 ≒ πab、左右・上下の対称
        a = r('ellipse_fill')
        area = (a == 2).sum()
        check(abs(area - math.pi * 60 * 50) < 60 * 2 + 50 * 2, '%s ellipse area %d (pi*a*b %.0f)' % (fname, area, math.pi * 3000))
        m = a[10:110, 20:140] == 2
        check((m == m[:, ::-1]).all() and (m == m[::-1, :]).all(), '%s ellipse is symmetric' % fname)
        a = r('ellipse')
        m = a[10:111, 20:141] > 0
        check((m == m[:, ::-1]).all() and (m == m[::-1, :]).all() and (a[60, 20] == 1) and (a[60, 140] == 1) and (a[60, 80] == 2),
              '%s ellipse with outline is symmetric, outline at the ends' % fname)
        # 左上の規則: 2 つの三角形を XOR で → 正方形 10..109 がちょうど 1 回ずつ
        a = r('tri_xor')
        sq = a[10:110, 10:110]
        check((sq == 3).all() and (a != 0).sum() == 100 * 100, '%s two triangles sharing an edge: no gap, no overlap (XOR)' % fname)
        # 星: nonzero は真ん中を塗り、even-odd は抜く
        a, b = r('star_nonzero'), r('star_evenodd')
        check(a[55, 80] == 2 and b[55, 80] == 0 and (a == 2).sum() > (b == 2).sum(), '%s star: nonzero fills the centre, even-odd leaves it' % fname)
        # 線: 両端を含み、画素の数は max(dx, dy) + 1
        a = r('line')
        check(a[7, 5] == 1 and a[50, 125] == 1 and (a == 1).sum() == 121, '%s line: both ends, %d pixels (121)' % (fname, (a == 1).sum()))
        # 閉じた折れ線を XOR: 角を 2 回書くと消える。全部の輪郭の画素が 1 回
        a = r('square_xor')
        perim = 2 * (51 + 31) - 4
        check((a == 1).sum() == perim and a[10, 10] == 1 and a[40, 60] == 1, '%s closed polyline XOR: corners written once (%d of %d)' % (fname, (a == 1).sum(), perim))
        # 幅 9 の横線: 縦は 9 画素
        a = r('wide')
        col = a[:, 80]
        check((col == 1).sum() == 9 and col[56] == 1 and col[64] == 1, '%s wide line (9): band of %d rows' % (fname, (col == 1).sum()))
        # 平らな端は端点の画素の中心で切れる: 画素 20..139（中心 20.5 は含み、140.5 は含まない）
        check((a[:, 19] == 0).all() and a[60, 20] == 1 and a[60, 139] == 1 and (a[:, 140] == 0).all(), '%s wide line: flat caps' % fname)
        a = r('wide_xor')
        check((a == 1).sum() > 0 and (a == 0)[60, 80] and not ((a != 0) & (a != 1)).any(), '%s wide polyline XOR: joins painted once' % fname)
        # アンチエイリアス: RGB555 は端に中間の値、中は白
        a = r('aa')
        if fmt == 0:
            rr = a & 31
            mid = ((rr > 0) & (rr < 31)).sum()
            check(rr[60, 80] == 31 and mid > 100, '%s anti-aliased ellipse: %d edge pixels in between' % (fname, mid))
        else:
            check(a[60, 80] == 1 and ((a != 0) & (a != 1)).sum() == 0, '%s anti-aliasing on CLUT paints whole pixels' % fname)
        # 切り抜き
        a = r('clip')
        outside = a.copy(); outside[30:80, 40:100] = 0
        check((outside == 0).all() and (a[30:80, 40:100] != 0).any(), '%s clip: nothing outside [40,100)x[30,80)' % fname)
        # パスと変換行列: (0,0)-(1,1) の 40 倍を (20, 30) へ = [20, 60) x [30, 70)
        a = r('path_matrix')
        check((a == 2).sum() == 1600 and (a[30:70, 20:60] == 2).all(), '%s path with a matrix: [20,60)x[30,70)' % fname)
        # ベジェ: 両端を通り、上へ膨らむ
        a = r('bezier')
        ys = np.nonzero(a == 1)[0]
        check(a[100, 10] == 1 and a[100, 150] == 1 and ys.min() < 40 and (a[:, 80] == 1).sum() >= 1, '%s cubic bezier: ends and the bulge (top %d)' % (fname, ys.min()))
        # TrueType の形: 外の輪を塗り、逆向きの穴は抜く（nonzero）
        a = r('quad_glyph')
        check(a[60, 20] == 2 and a[60, 80] == 0 and a[20, 80] == 2, '%s quadratic glyph with a hole (nonzero)' % fname)
        # 扇形: 右上の 4 分の 1 だけ
        a = r('pie')
        check(a[40, 110] == 2 and a[80, 110] == 0 and a[40, 50] == 0 and a[60, 80] != 0, '%s pie: the upper right quarter' % fname)
        a = r('chord')
        check(a[30, 80] == 2 and a[90, 80] == 0, '%s chord: the upper half' % fname)
        a = r('roundrect')
        check(a[10, 10] == 0 and a[60, 80] == 2 and a[10, 80] == 1 and a[12, 12] == 0, '%s round rect: corners cut' % fname)
        a = r('hatch')
        check(a[4, 1] == 1 and a[1, 4] == 1 and a[1, 1] == 2, '%s cross hatch on an opaque background' % fname)
        a = r('dash')
        row = a[5]
        runs = np.diff(np.flatnonzero(np.diff(np.r_[0, (row == 1).astype(int), 0])))[::2]
        check(len(runs) >= 5 and runs[0] == 18, '%s dashed line: dashes of %s' % (fname, list(runs[:3])))
        a = r('arc')
        check(a[60, 20] == 1 and a[60, 140] == 1 and a[10, 80] == 1 and (a[61:, :] == 0).all(), '%s arc: the upper half only' % fname)
    # ---- ビットマップ ----
    for fmt, fname in ((0, 'RGB555'), (1, 'CLUT8'), (2, 'CLUT4')):
        a = render(host, 'blt', fmt, tmp)
        pat = np.array([[(x + y) & 7 for x in range(16)] for y in range(16)])
        check((a[10:26, 10:26] == pat).all(), '%s bitblt copies 16x16' % fname)
        check((a[10:42, 40:72] == np.kron(pat, np.ones((2, 2), int))).all(), '%s stretch_blt x2 (nearest)' % fname)
        check((a[10:26, 84:100] == pat[:, ::-1]).all(), '%s stretch_blt with a negative width mirrors' % fname)
        exp = np.where(pat == 0, 9, pat)
        check((a[60:76, 10:26] == exp).all(), '%s transparent key 0 keeps the background' % fname)
    a = render(host, 'dib', 0, tmp)
    nat = lambda r, g, b: (r >> 3) | (g >> 3) << 5 | (b >> 3) << 10
    check(a[0, 5] == nat(255, 255, 255) and a[0, 15] == 0 and a[0, 25] == nat(128, 128, 128) and a[0, 35] == nat(255, 0, 0),
          'RGB555 draw_dib RGB888 (stretched 4 -> 40)')
    a = render(host, 'dib', 1, tmp)
    check(a[0, 5] == 31 and a[0, 15] == 0 and a[0, 25] in (15, 16), 'CLUT8 draw_dib picks the nearest palette colour (got %d %d %d)' % (a[0, 5], a[0, 15], a[0, 25]))
    # ---- 画像 ----
    rgb, rgba, files = make_images(tmp)
    exp555 = (rgb[:, :, 0] >> 3).astype(int) | (rgb[:, :, 1] >> 3).astype(int) << 5 | (rgb[:, :, 2] >> 3).astype(int) << 10
    from PIL import Image
    for name, path in sorted(files.items()):
        try:
            a, out = render(host, 'image', 0, tmp, path, want_out=True)
        except subprocess.CalledProcessError as e:
            check(False, 'image %s decodes (%s)' % (name, e.stderr.strip())); continue
        got = a[:23, :37].astype(int)
        ref = np.array(Image.open(path).convert('RGBA'))
        refrgb = ref[:, :, :3].astype(int)
        if name == 'rgba.png':
            al = ref[:, :, 3].astype(int)
            src5 = refrgb >> 3
            blue = np.array([0, 0, 31])
            blend = (blue[None, None, :] * (255 - al[:, :, None]) + src5 * al[:, :, None] + 127) // 255
            blend[al == 255] = src5[al == 255]
            blend[al == 0] = blue
            e = blend[:, :, 0] | blend[:, :, 1] << 5 | blend[:, :, 2] << 10
            check('alpha 1' in out and (got == e).all(), 'image %s: alpha blended over blue' % name)
            continue
        e = (refrgb[:, :, 0] >> 3) | (refrgb[:, :, 1] >> 3) << 5 | (refrgb[:, :, 2] >> 3) << 10
        if name.endswith('.jpg'):
            d = np.abs(np.stack([got & 31, got >> 5 & 31, got >> 10 & 31]) - np.stack([e & 31, e >> 5 & 31, e >> 10 & 31]))
            check(d.max() <= 2, 'image %s: within 2 of 31 of the reference decoder (max %d)' % (name, d.max()))
        else:
            check((got == e).all(), 'image %s: same as the reference decoder (%d differ)' % (name, (got != e).sum()))
    # 大きい LZW（12 ビットの符号まで育つ）と横の差分の予測（Predictor 2）
    big = np.zeros((110, 150, 3), np.uint8)
    for y in range(110):
        for x in range(150):
            big[y, x] = ((x * 3 + y) & 255, (y * 5) & 255, ((x ^ y) * 7) & 255)
    big[::7] = np.random.default_rng(1).integers(0, 255, (len(big[::7]), 150, 3))
    for name, kw in (('big_lzw.tif', {}), ('pred_lzw.tif', {'tiffinfo': {317: 2}})):
        path = os.path.join(tmp, name)
        Image.fromarray(big, 'RGB').save(path, compression='tiff_lzw', **kw)
        a = render(host, 'image', 0, tmp, path).astype(int)
        ref = np.array(Image.open(path).convert('RGB')).astype(int)
        e = (ref[:, :, 0] >> 3) | (ref[:, :, 1] >> 3) << 5 | (ref[:, :, 2] >> 3) << 10
        check((a[:110, :150] == e).all(), 'image %s (150x110): same as the reference decoder' % name)
    # 壊れた TIFF（2026-12-18）: ファイルに書かれた位置を 0xFFFFFFFE などにしても、範囲の確かめが
    # 32 ビットで回り込まずに断る・0 として読むこと（以前は範囲の外を読んで落ちうる）
    import struct
    src_tif = os.path.join(tmp, 'evil_src.tif')
    Image.fromarray(big, 'RGB').save(src_tif, compression='raw')
    raw = bytearray(open(src_tif, 'rb').read())
    assert raw[:2] == b'II'
    ifd = struct.unpack_from('<I', raw, 4)[0]
    nent = struct.unpack_from('<H', raw, ifd)[0]
    for case, tag, typ, cnt, val in (('off', 273, 4, 2, 0xFFFFFFFE),
                                     ('cnt', 279, 4, 0x40000001, 0xFFFFFFFC),
                                     ('ifd', None, 0, 0, 0)):
        b = bytearray(raw)
        if tag is None:
            struct.pack_into('<I', b, 4, 0xFFFFFFFE)   # IFD の位置そのもの
        else:
            for k in range(nent):
                e = ifd + 2 + 12 * k
                if struct.unpack_from('<H', b, e)[0] == tag:
                    struct.pack_into('<HII', b, e + 2, typ, cnt, val)
        path = os.path.join(tmp, 'evil_%s.tif' % case)
        open(path, 'wb').write(b)
        r = subprocess.run([host, 'image', '0', os.path.join(tmp, 'evil.raw'), path],
                           capture_output=True, text=True)
        check(r.returncode in (0, 3), 'broken TIFF (%s): no crash (rc %d %s)'
              % (case, r.returncode, r.stderr.strip()[-80:]))
    a, out = render(host, 'image', 1, tmp, files['rgb.png'], want_out=True)
    check('IMAGE 37 23' in out, 'CLUT8 image: decodes into the palette of the surface')
    images_2026_12(host, tmp, rgb, rgba, files)
    # ---- 文字 ----
    font = font8()
    a, out = render(host, 'text', 0, tmp, want_out=True)
    exp = set()
    for k, ch in enumerate('Hi'):
        for gx, gy in glyph_bits(font, ch):
            for dy in range(2):
                for dx in range(2):
                    exp.add((4 + 16 * k + 2 * gx + dx, 4 + 2 * gy + dy))
    got = set((int(x), int(y)) for y, x in np.argwhere(a == 0x7FFF))
    got |= set((int(x), int(y)) for y, x in np.argwhere(a == 1))
    check(got == exp, 'text_out: "Hi" 8x8 scaled to 16 (%d of %d pixels)' % (len(got & exp), len(exp)))
    check('EXTENT 32 16' in out, 'text_extent: 32 x 16 (%s)' % out.strip())
    a = render(host, 'text_rot', 0, tmp)
    exp = set()
    for k, ch in enumerate('AB'):
        for gx, gy in glyph_bits(font, ch):
            exp.add((50 + gy, 100 - (8 * k + gx)))
    got = set((int(x), int(y)) for y, x in np.argwhere(a != 0))
    check(got == exp, 'text rotated 90 degrees (escapement 900)')
    a, out = render(host, 'drawtext', 0, tmp, want_out=True)
    check('DRAWTEXT 32 32 calc 10 10 66 42' in out, 'draw_text: 4 lines when wrapped at 64, CALCRECT 56 x 32 (%s)' % out.strip())
    xs = np.nonzero((a[10:18] != 0).any(axis=0))[0]
    check(len(xs) and xs.min() >= 14 and xs.max() < 70, 'draw_text: the first line "one two" is centred (%d..%d)' % (xs.min(), xs.max()))
    check((a[17, 14:70] != 0).sum() > 40, 'draw_text: underline on the bottom row of the cell')
    # ---- TrueType（2026-12-01）----
    ttf = os.path.join(ROOT, 'docs/fonts/NotoSansMono-Regular.ttf')
    cff = '/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc'
    if os.path.exists(ttf):
        a = render(host, 'ttf', 0, tmp, ttf)
        n = np.count_nonzero(a)
        ys, xs = np.nonzero(a)
        check(n > 80 and xs.min() >= 4 and ys.min() >= 4, 'TrueType: "Ag" drawn in the surface (%d pixels)' % n)
        aa = render(host, 'ttf_aa', 0, tmp, ttf)
        vals = np.unique(aa)
        mid = np.count_nonzero((aa != 0) & (aa != 0x7FFF))
        check(len(vals) > 5 and mid > 20, 'TrueType RGB555: anti-aliased edges (%d levels, %d partial pixels)' % (len(vals), mid))
        ol = render(host, 'ttf_outline', 0, tmp, ttf)
        other = np.count_nonzero((ol != 0) & (ol != 0x7FFF))
        check(other > 60, 'text outline: a coloured border is drawn (%d pixels)' % other)
        check(np.count_nonzero(ol == 0x7FFF) > 30, 'text outline: the body still fills')
        for fmt, label in ((0, 'RGB555'), (1, 'CLUT8'), (2, 'CLUT4')):
            rot = render(host, 'ttf_rotate', fmt, tmp, ttf)
            check(np.count_nonzero(rot) > 40, 'text rotate %s: drawn (%d pixels)' % (label, np.count_nonzero(rot)))
            ysr, xsr = np.nonzero(rot)
            check(xsr.max() > 80 and ysr.max() > 60, 'text rotate %s: the rotated copies are placed' % label)
        tx, tout = render(host, 'ttf_texture', 0, tmp, ttf, want_out=True)
        m = re.search(r'TEX (\d+) (\d+) (\d+) (\d+)', tout)
        check(m is not None, 'text texture: the scene reports its colours')
        if m:
            c1, c2, oc, sc = [int(x) for x in m.groups()]
            ntex = int(np.count_nonzero((tx != 0) & (tx != 0x7FFF)))
            check(ntex > 40, 'text texture: the body is filled with the texture (%d pixels)' % ntex)
            check(len(np.unique(tx)) > 8, 'text texture: bilinear gives intermediate colours (%d levels)' % len(np.unique(tx)))
            check(np.count_nonzero(tx == oc) > 10, 'text texture: the outline composes with the texture')
            check(np.count_nonzero(tx == sc) > 10, 'text texture: the shadow composes with the texture')
        tr, trout = render(host, 'ttf_texture_rotate', 0, tmp, ttf, want_out=True)
        m = re.search(r'TEXR (\d+) (\d+)', trout)
        check(m is not None, 'text texture + text rotate: the scene reports its colours')
        if m:
            c1r, c2r = [int(x) for x in m.groups()]
            for x0, x1, upright, label in ((0, 70, True, '0 deg'), (74, 160, False, '90 deg')):
                region = tr[:, x0:x1]
                check(np.count_nonzero(region == c1r) > 10 and np.count_nonzero(region == c2r) > 10,
                      'text texture + text rotate %s: both stripe colours are drawn' % label)
                ys, xs = np.nonzero((region == c1r) | (region == c2r))
                if len(xs):
                    w = int(xs.max() - xs.min() + 1)
                    h = int(ys.max() - ys.min() + 1)
                    if upright:
                        check(h > w, 'text texture + text rotate 0 deg: the glyph keeps its upright shape (%d x %d)' % (w, h))
                    else:
                        check(w > h, 'text texture + text rotate 90 deg: the glyph turns on its side (%d x %d)' % (w, h))
        paenv = dict(os.environ)
        paenv['TEX_PNG'] = os.path.join(ROOT, 'samples/ttfdemo/tex_alpha.png')
        pa, paout = render(host, 'ttf_texture_png', 0, tmp, ttf, want_out=True, env=paenv)
        m = re.search(r'PNGALPHA (\d+) (\d+) (\d+)', paout)
        check(m is not None and m.group(1) == '1' and int(m.group(2)) == 32,
              'PNG alpha: the decoder keeps the alpha plane (%s)' % paout.strip())
        check(np.count_nonzero(pa) > 30, 'PNG alpha: the textured glyph is drawn (%d pixels)' % np.count_nonzero(pa))
        ta, taout = render(host, 'ttf_texture_alpha', 0, tmp, ttf, want_out=True)
        m = re.search(r'TEXA (\d+)', taout)
        check(m is not None, 'text texture alpha: the scene reports its colour')
        if m:
            left = int(np.count_nonzero(ta[:, 0:60]))
            right = int(np.count_nonzero(ta[:, 74:160]))
            check(right > 20 and left < 5,
                  'text texture alpha: alpha 0 is empty and alpha 255 fills (left=%d right=%d)' % (left, right))
        sh = render(host, 'ttf_shadow', 0, tmp, ttf)
        ref = int(sh[2, 2])
        check(ref not in (0, 0x7FFF), 'text shadow: the shadow colour marker is drawn')
        check(np.count_nonzero(sh == ref) > 40, 'text shadow: the shadow is drawn in its colour')
        check(np.count_nonzero(sh == 0x7FFF) > 20, 'text shadow: the body still fills')
        al = render(host, 'ttf_alpha', 0, tmp, ttf)
        bg = 0x03E0
        body = al[20:62, 4:50]
        mid = np.count_nonzero((body != 0) & (body != bg))
        check(mid > 30, 'text alpha: the body blends with the background (%d pixels)' % mid)
        core = al[20:62, 60:106]
        check(np.count_nonzero(core == 0) > 30, 'text alpha: an opaque body keeps the core black')
        ac = render(host, 'ttf_aa', 1, tmp, ttf)
        check(set(np.unique(ac).tolist()) <= {0, 1}, 'TrueType CLUT8: no colour blending (only 0/1)')
        rot = render(host, 'ttf_rot', 0, tmp, ttf)
        ys, xs = np.nonzero(rot)
        check((ys.max() - ys.min()) > (xs.max() - xs.min()), 'TrueType: rotated 90 degrees is taller than wide')
        bold = render(host, 'ttf_bold', 0, tmp, ttf)
        check(np.count_nonzero(bold) > n, 'TrueType: bold+italic has more pixels than normal (%d > %d)' % (np.count_nonzero(bold), n))
    else:
        print('  SKIP  TrueType (docs/fonts/NotoSansMono-Regular.ttf is not present)')
    if os.path.exists(cff):
        a = render(host, 'ttf_ja', 0, tmp, cff)
        a, out = render(host, 'ttf_ttc_face', 0, tmp, cff, want_out=True)
        m = re.search(r'TTCFACE (\d+) (\d+)', out)
        check(m is not None and int(m.group(1)) > 0 and
              int(m.group(1)) == int(m.group(2)),
              'TTC face 1: in-memory and paged agree (%s)' % out.strip())
        check(np.count_nonzero(a) > 50, 'TrueType CFF: Japanese glyph from NotoSansCJK TTC (%d pixels)' % np.count_nonzero(a))
    else:
        print('  SKIP  TrueType CFF (NotoSansCJK-Regular.ttc is not present)')
    # ---- ページ読み（大きいフォントを丸ごと持たない）----
    paged = os.path.join(ROOT, 'docs/fonts/NotoSansJP-Regular.ttf')
    if os.path.exists(paged):
        a, out = render(host, 'ttf_paged', 0, tmp, paged, want_out=True)
        m = re.search(r'PAGED (\d+)', out)
        n = int(m.group(1)) if m else -1
        check(np.count_nonzero(a) > 80, 'paged TrueType: "Ag" drawn (%d pixels)' % np.count_nonzero(a))
        check(0 <= n < os.path.getsize(paged) // 2, 'paged TrueType: read %d bytes of %d (small tables + glyphs)' % (n, os.path.getsize(paged)))
    else:
        print('  SKIP  paged TrueType (NotoSansJP-Regular.ttf is not present)')
    if os.path.exists(cff):
        a, out = render(host, 'ttf_paged_ja', 0, tmp, cff, want_out=True)
        m = re.search(r'PAGED (\d+)', out)
        n = int(m.group(1)) if m else -1
        check(np.count_nonzero(a) > 50, 'paged CFF: Japanese glyph drawn (%d pixels)' % np.count_nonzero(a))
        check(0 <= n < (4 * 1024 * 1024), 'paged CFF: read %d bytes of %d (not the whole CFF table)' % (n, os.path.getsize(cff)))
    else:
        print('  SKIP  paged CFF (NotoSansCJK-Regular.ttc is not present)')
    a = render(host, 'aa_thin', 0, tmp)
    def _band(y0, y1):
        return int(a[y0:y1, 60:100].astype(int).sum())
    n05, m05 = _band(19, 22), _band(34, 37)
    n025, m025 = _band(59, 62), _band(74, 77)
    check(m05 > n05 * 1.3 and m025 > n025 * 2.0 and m05 > 900000 and m025 > 900000,
          'min width: strokes under 1 pixel become visible (%d/%d, %d/%d)' % (n05, m05, n025, m025))
    if os.path.exists(paged):
        a = render(host, 'ttf_ivs', 0, tmp, paged)
        ab, av = a[:56], a[56:]
        nb, nv = np.count_nonzero(ab), np.count_nonzero(av)
        check(nb > 80 and nv > 80 and nb != nv,
              'IVS: base and U+FE00 variant are different glyphs (%d vs %d pixels)' % (nb, nv))
        b = render(host, 'ttf_ivs_paged', 0, tmp, paged)
        check((a == b).all(), 'IVS paged: same pixels as the in-memory font')
        c, out = render(host, 'ttf_ivs_index', 0, tmp, paged, want_out=True)
        m = re.search(r'IVSIDX (\d+) (\d+) (\d+) (\d+)', out)
        nb = int(m.group(2)) if m else -1
        nv = int(m.group(3)) if m else -1
        nc = int(m.group(4)) if m else -1
        check((c == a).all() and nb > 0 and nv > 0 and nc > 0 and
              (m is not None and int(m.group(1)) == 40 + nb * 12 + nv * 8),
              'IVS index: %d bases, %d variants, %d for U+4FAE; same pixels' % (nb, nv, nc))
        out_path = os.path.join(tmp, 'lone_0.raw')
        r = subprocess.run([host, 'ttf_ivs_lone', '0', out_path, paged],
                           capture_output=True, text=True, timeout=60)
        check(r.returncode == 0 and 'LONE ok' in r.stdout,
              'IVS: a lone selector finishes (no loop in line split)')
        z, out = render(host, 'ttf_ivs_crc', 0, tmp, paged, want_out=True)
        m = re.search(r'IVSCRC (\d+) (\d+) (\d+)', out)
        check(m is not None and m.groups() == ('1', '0', '1'),
              'IVS index: CRC catches a corrupt index and old files still load (%s)' % out.strip())
    else:
        print('  SKIP  IVS (NotoSansJP-Regular.ttf is not present)')
    mono = os.path.join(ROOT, 'docs/fonts/NotoSansMono-Regular.ttf')
    if os.path.exists(mono):
        z, out = render(host, 'ttf_ivs_zero', 0, tmp, mono, want_out=True)
        m = re.search(r'IVSZERO (\d+) (\d+) (\d+)', out)
        ok = (m is not None and int(m.group(1)) == 40 and
              int(m.group(2)) == 0 and int(m.group(3)) == 0)
        check(ok and np.count_nonzero(z) > 50,
              'IVS index: a font with no variants gets a 40-byte zero index')
    else:
        print('  SKIP  IVS zero (NotoSansMono-Regular.ttf is not present)')

    if failed:
        print('NG: %d' % len(failed))
        sys.exit(1)
    print('all OK')


if __name__ == '__main__':
    main()
