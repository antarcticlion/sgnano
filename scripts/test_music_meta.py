#!/usr/bin/env python3
"""音楽の長さと飛び先（src/audio/music/music_meta.c、積み残し #75）のホスト試験（2026-11-18）。

MP3:
  - ID3v2 を飛ばして最初のフレームを探す
  - Xing / Info のフレーム数・バイト数・TOC、VBRI を読む
  - Xing が無い CBR は大きさとビットレートから、VBR は頭の窓の平均から長さを出す
  - TOC / CBR の比例で target_ms の近くのフレーム位置を返し、その位置がフレームヘッダである
OGG:
  - 最後のページの granule position から総標本数を出す（test_sine.ogg は 88200 標本 = 2.000 秒）
使い方: python3 scripts/test_music_meta.py
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, 'src', 'sgnano-audio', 'tests', 'data')

failed = []


def check(ok, what):
    print('  %s  %s' % ('OK' if ok else 'NG', what))
    if not ok:
        failed.append(what)


def frame(bitrate, rate, pad=0, fill=0x55):
    """MPEG-1 Layer III、ステレオの 1 フレーム（中身は音ではない）。"""
    br = {32: 1, 40: 2, 48: 3, 56: 4, 64: 5, 80: 6, 96: 7, 112: 8,
          128: 9, 160: 10, 192: 11, 224: 12, 256: 13, 320: 14}[bitrate]
    sr = {44100: 0, 48000: 1, 32000: 2}[rate]
    n = 144 * bitrate * 1000 // rate + pad
    h = bytes([0xFF, 0xFB, (br << 4) | (sr << 2) | (pad << 1), 0x00])
    return h + bytes([fill]) * (n - 4), n


def cbr_file(frames=1000, bitrate=128, rate=48000):
    out = bytearray()
    for _ in range(frames):
        data, _ = frame(bitrate, rate)
        out += data
    return bytes(out), [len(out) // frames] * frames


def xing_vbr_file(count=1000, rate=48000):
    """Xing の情報フレーム + 128/192kbps を交互に並べた VBR File。"""
    audio = []
    for i in range(count):
        data, n = frame(128 if i % 2 == 0 else 192, rate)
        audio.append(data)
    sizes = [len(a) for a in audio]
    # 情報フレームは 128kbps の大きさを使い、ヘッダの後ろを Xing で上書きする
    info = bytearray(frame(128, rate)[0])
    total_frames = count + 1
    total_bytes = len(info) + sum(sizes)
    offsets = [0]
    for s in [len(info)] + sizes[:-1]:
        offsets.append(offsets[-1] + s)
    toc = bytes(min(255, offsets[i * total_frames // 100] * 256 // total_bytes) for i in range(100))
    x = 36                                       # 4 + ステレオの side info 32
    info[x:x + 4] = b'Xing'
    info[x + 4:x + 8] = (0x07).to_bytes(4, 'little')
    info[x + 8:x + 12] = total_frames.to_bytes(4, 'little')
    info[x + 12:x + 16] = total_bytes.to_bytes(4, 'little')
    info[x + 16:x + 116] = toc
    return bytes(info) + b''.join(audio), offsets + [total_bytes], total_frames


def id3v2(size=990):
    n = size
    sync = bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])
    return b'ID3' + bytes([4, 0, 0]) + sync + bytes(n)


def run(exe, *args):
    r = subprocess.run([exe] + list(args), capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError('%s: %s%s' % (' '.join(args), r.stdout, r.stderr))
    out = {}
    for line in r.stdout.splitlines():
        for kv in line.split():
            if '=' in kv:
                k, v = kv.split('=', 1)
                out[k] = int(v)
    return out


def main():
    tmp = tempfile.mkdtemp(prefix='musicmeta_')
    exe = os.path.join(tmp, 'meta_test')
    r = subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-I' + os.path.join(ROOT, 'src'),
                        os.path.join(ROOT, 'scripts', 'host_music', 'meta_test.c'),
                        os.path.join(ROOT, 'src', 'audio', 'music', 'music_meta.c'),
                        '-o', exe], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        print('music_meta: NG (build)')
        return 1

    # --- CBR（Xing 無し）。長さは大きさとビットレートから、シークは比例で ---
    p = os.path.join(tmp, 'cbr.mp3')
    cbr, sizes = cbr_file()
    open(p, 'wb').write(cbr)
    m = run(exe, 'mp3', p)
    check(m['rate'] == 48000 and m['frame_samples'] == 1152, 'CBR header: 48000 Hz, 1152 samples/frame')
    check(m['audio_start'] == 0 and m['scan_frames'] > 0, 'CBR first frame at 0')
    check(m['vbr'] == 0 and m['complete'] == 0, 'CBR is not mistaken for VBR')
    check(m['len_ms'] == 24000 and m['exact'] == 1, 'CBR length = 24.000 s from the file size and bitrate')
    s = run(exe, 'seek', p, '12000')
    check(s['offset'] == 192000 and s['header'] == 1, 'CBR seek 12 s -> byte 192000, a frame header')
    check(s['frame_at'] // 1152 == 499, 'CBR seek lower bound is frame 499 (one frame of safety)')

    # --- ID3v2 を飛ばす ---
    p = os.path.join(tmp, 'id3.mp3')
    tag = id3v2()
    open(p, 'wb').write(tag + cbr)
    m = run(exe, 'mp3', p)
    check(m['audio_start'] == len(tag), 'ID3v2 tag skipped (audio_start = %d)' % len(tag))
    check(m['len_ms'] == 24000 and m['exact'] == 1, 'CBR length is unchanged by the ID3v2 tag')
    s = run(exe, 'seek', p, '12000')
    check(s['offset'] == len(tag) + 192000 and s['header'] == 1, 'CBR seek is shifted by the ID3v2 tag')

    # --- ID3v1 は音の終わりから除く（全体を読めたとき）---
    p = os.path.join(tmp, 'id3v1.mp3')
    open(p, 'wb').write(cbr + b'TAG' + bytes(125))
    m = run(exe, 'mp3full', p)
    check(m['audio_end'] == len(cbr) and m['complete'] == 1, 'ID3v1 tag excluded from the audio end')
    check(m['len_ms'] == 24000 and m['exact'] == 1, 'CBR length is unchanged by the ID3v1 tag')

    # --- Xing / Info（VBR）: 長さはフレーム数、シークは TOC ---
    p = os.path.join(tmp, 'xing.mp3')
    xing, offsets, total_frames = xing_vbr_file()
    open(p, 'wb').write(xing)
    m = run(exe, 'mp3', p)
    check(m['xing_frames'] == total_frames and m['has_toc'] == 1, 'Xing frames and TOC read')
    check(m['vbr'] == 1, 'VBR is detected in the audio frames')
    expect = total_frames * 1152 * 1000 // 48000
    check(m['len_ms'] == expect and m['exact'] == 1, 'VBR length = %d ms from the Xing frame count' % expect)
    s = run(exe, 'seek', p, '12000')
    check(s['header'] == 1, 'Xing TOC seek lands on a frame header')
    target_frame = 12000 * 48000 // 1000 // 1152
    idx = target_frame * 100 // total_frames
    check(abs(s['frame_at'] // 1152 - idx * total_frames // 100) <= 1, 'Xing seek lower bound matches the TOC entry')
    check(abs(s['aligned'] - offsets[idx * total_frames // 100]) <= 4096,
          'Xing seek starts near the TOC byte offset')

    # --- VBRI（Xing の代わりに最初のフレームの 36 バイト目に置く）---
    p = os.path.join(tmp, 'vbri.mp3')
    vbri = bytearray(cbr)
    x = 36
    vbri[x:x + 4] = b'VBRI'
    vbri[x + 4:x + 6] = (1).to_bytes(2, 'little')
    vbri[x + 6:x + 8] = (0).to_bytes(2, 'little')
    vbri[x + 8:x + 10] = (0).to_bytes(2, 'little')
    vbri[x + 10:x + 14] = len(cbr).to_bytes(4, 'little')
    vbri[x + 14:x + 18] = (1000).to_bytes(4, 'little')
    open(p, 'wb').write(vbri)
    m = run(exe, 'mp3', p)
    check(m['xing_frames'] == 1000 and m['has_toc'] == 0, 'VBRI frame count read (no TOC)')
    check(m['len_ms'] == 24000 and m['exact'] == 1, 'VBRI length = 24.000 s from the frame count')

    # --- VBR で Xing が無い: 頭の窓の平均で見積もる（exact ではない） ---
    p = os.path.join(tmp, 'vbr.mp3')
    vbr, _ = xing_vbr_file()[0][384:], None                  # 情報フレームを落として Xing を無くす
    open(p, 'wb').write(vbr)
    m = run(exe, 'mp3', p)
    check(m['xing_frames'] == 0 and m['vbr'] == 1, 'VBR without Xing is detected as VBR')
    check(m['exact'] == 0, 'VBR without Xing is reported as an estimate')
    check(abs(m['len_ms'] - 24000) < 600, 'VBR without Xing estimate is within 0.6 s of 24 s')
    s = run(exe, 'seek', p, '12000')
    check(s['offset'] == 0 and s['frame_at'] == 0, 'VBR without Xing seeks by restarting from the first frame')

    # --- 実ファイル（Xing 無し・VBR）: 窓に収まるので走査し切って正確 ---
    m = run(exe, 'mp3full', os.path.join(DATA, 'l3-he_32khz.mp3'))
    check(m['rate'] == 32000 and m['scan_frames'] == 150, 'test MP3: 150 frames at 32000 Hz')
    check(m['vbr'] == 1 and m['complete'] == 1, 'test MP3: VBR and fully scanned')
    check(m['len_ms'] == 5400 and m['exact'] == 1, 'test MP3: exact 5.400 s from the frame walk')

    # --- OGG: 最後のページの granule ---
    p = os.path.join(tmp, 'short.ogg')
    ogg = open(os.path.join(DATA, 'test_sine.ogg'), 'rb').read()
    open(p, 'wb').write(ogg[:8583])                          # 最後のページを落とす
    m = run(exe, 'ogg', os.path.join(DATA, 'test_sine.ogg'))
    check(m['samples'] == 88200 and m['ms'] == 2000, 'OGG length = 88200 samples (2.000 s) from the last page')
    m = run(exe, 'ogg', p)
    check(m['samples'] == 74304, 'truncated OGG uses the last complete page (74304 samples)')

    print('music_meta: %s' % ('OK' if not failed else 'NG'))
    return 0 if not failed else 1


if __name__ == '__main__':
    sys.exit(main())
