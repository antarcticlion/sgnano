#!/usr/bin/env python3
"""MP3 のシーク（music_meta + sgn_codec）のホスト試験（2026-11-18、積み残し #75）。

実ファイル l3-he_32khz.mp3 の 150 フレームをそのまま使い、先頭に Xing（TOC 付き）の
情報フレームを足した MP3 を作る。music.c の do_seek と同じ順番（TOC -> フレームヘッダへ
そろえる -> 開き直す -> 目標まで捨てる）でデコードし、頭から目標までデコードした音と
比べる。20 フレーム（MP3 のビットの貯金が落ち着くまで）を飛ばしたあと、1 塊が完全に一致すること。
使い方: python3 scripts/test_music_seek.py
"""
import os
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, 'src', 'sgnano-audio', 'tests', 'data')
MP3 = os.path.join(DATA, 'l3-he_32khz.mp3')

failed = []


def check(ok, what):
    print('  %s  %s' % ('OK' if ok else 'NG', what))
    if not ok:
        failed.append(what)


def frame_offsets(d):
    offs = []
    p = 0
    while p + 4 <= len(d):
        h = int.from_bytes(d[p:p + 4], 'big')
        br = (h >> 12) & 0xF
        sr = (h >> 10) & 3
        pad = (h >> 9) & 1
        brs = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320][br]
        srs = [44100, 48000, 32000][sr]
        fb = 144 * brs * 1000 // srs + pad
        offs.append(p)
        p += fb
    return offs


def make_xing_copy(path):
    """最初の実フレームを Xing の情報フレームにして、TOC を実フレームの位置に合わせる。"""
    d = open(MP3, 'rb').read()
    offs = frame_offsets(d)
    total_frames = len(offs) + 1
    total_bytes = len(d) + 144
    info = bytearray(d[:144])
    # モノラルなので side info は 17 バイト（4 + 17 = 21）
    x = 21
    info[x:x + 4] = b'Xing'
    info[x + 4:x + 8] = (0x07).to_bytes(4, 'little')
    info[x + 8:x + 12] = total_frames.to_bytes(4, 'little')
    info[x + 12:x + 16] = total_bytes.to_bytes(4, 'little')
    toc = bytes(min(255, (offs[i * total_frames // 100] + 144) * 256 // total_bytes)
                for i in range(100))
    info[x + 16:x + 116] = toc
    open(path, 'wb').write(info + d)


def main():
    tmp = tempfile.mkdtemp(prefix='musicseek_')
    tagged = os.path.join(tmp, 'xing_real.mp3')
    make_xing_copy(tagged)
    exe = os.path.join(tmp, 'seek_test')
    sa = os.path.join(ROOT, 'src', 'sgnano-audio')
    r = subprocess.run(['cc', '-std=c11', '-O2', '-w',
                        '-I' + os.path.join(ROOT, 'src'), '-I' + os.path.join(sa, 'include'),
                        '-I' + os.path.join(sa, 'third_party', 'minimp3'),
                        '-I' + os.path.join(sa, 'third_party', 'stb'),
                        '-DSTB_VORBIS_NO_STDIO',
                        os.path.join(ROOT, 'scripts', 'host_music', 'seek_test.c'),
                        os.path.join(ROOT, 'src', 'audio', 'music', 'music_meta.c'),
                        os.path.join(sa, 'src', 'codec', 'sgn_codec.c'),
                        os.path.join(sa, 'src', 'codec', 'minimp3_impl.c'),
                        os.path.join(sa, 'third_party', 'stb', 'stb_vorbis.c'),
                        '-lm', '-o', exe], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        print('music_seek: NG (build)')
        return 1

    for ms in (1000, 3000, 5000):
        r = subprocess.run([exe, tagged, str(ms)], capture_output=True, text=True)
        out = r.stdout.strip()
        print('  %s' % (out or '(no output)'))
        check(r.returncode == 0, 'Xing seek to %d ms decodes the same PCM as decoding from the head' % ms)

    # Xing が無い実ファイル: 頭から捨てる道（VBR）が動くこと
    r = subprocess.run([exe, MP3, '3000'], capture_output=True, text=True)
    print('  %s' % (r.stdout.strip() or '(no output)'))
    check(r.returncode == 0, 'VBR without Xing falls back to decode-from-the-head')

    print('music_seek: %s' % ('OK' if not failed else 'NG'))
    return 0 if not failed else 1


if __name__ == '__main__':
    sys.exit(main())
