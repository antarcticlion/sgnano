#!/usr/bin/env python3
"""VGM の再生エンジン（src/audio/music の vgm_engine.c・vgm_ymfm.cpp・vgm_pcm.c・vgm_extra.c・vgm_extra2.c と third_party/ymfm）のホスト試験（2026-11-08）。

scripts/host_vgm/build.sh で vgmhost を組み、scripts/make_test_vgm.py のチップごとの試しの曲を鳴らして確かめる:
  - チップの見分け（VGM の頭の値）・出力の数と並び（チップごとに 1 つ）・長さ（頭の総標本数どおり）・無音でないこと
  - 音の高さ: YM2151 の音階の最初の音（C4 = 261.6Hz）と YM2149 の分散和音の最初の音
  - 打ち直し（Ys II の 8 曲目でベースが抜けた件の回帰）: YM2203 で 1 音を 1.5ms の間をあけて 40 回打ち直し、
    その数だけ音が途切れてまた立ち上がること（以前の sgnano-audio の包みは 2.3ms ずつ作り置きして、打ち直しが消えた）
使い方: python3 scripts/test_vgm.py
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import wave

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'scripts'))
import make_test_vgm as mk   # noqa: E402

failed = []


def check(ok, what):
    print('  %s  %s' % ('OK' if ok else 'NG', what))
    if not ok:
        failed.append(what)


def run(host, path, wav, mode=None):
    cmd = [host, path, wav, '60'] + ([mode] if mode else [])
    out = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
    m = re.search(r'OK ver \w+ chips ([0-9a-f]+) unsupported (\d+) total (\d+) loop (\d+) frames (\d+) rms (\d+) peak (\d+)', out)
    outs = re.findall(r'out (\d+) chip ([0-9a-f]+) rms (\d+)', out)
    return m, outs


def load(wav):
    w = wave.open(wav)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').reshape(-1, 2).astype(float)
    return a.mean(axis=1)


def peak_hz(x, rate=44100):
    X = np.abs(np.fft.rfft(x * np.hanning(len(x))))
    X[:int(50 * len(x) / rate)] = 0                     # 直流と 50Hz より下は見ない
    return np.fft.rfftfreq(len(x), 1 / rate)[int(np.argmax(X))]


def peak_hz_band(x, lo, hi, rate=44100):
    """lo..hi の帯の中の最大（矩形波の高調波や直流に邪魔されない音程の試し）"""
    X = np.abs(np.fft.rfft(x * np.hanning(len(x))))
    f = np.fft.rfftfreq(len(x), 1 / rate)
    X[(f < lo) | (f > hi)] = 0
    return f[int(np.argmax(X))]


def make_retrigger(path, gap_s):
    """YM2203 の 1 音（減衰を最大の RR 15）を 20ms 鳴らして gap_s 止め、を 40 回"""
    v = mk.Vgm()
    clk = 3993600
    v.clock(0x44, clk)
    w = lambda r, d: v.cmd(0x55, r, d)
    w(0xB0, 0x07)                                        # CON 7
    for op, off in enumerate([0, 8, 4, 12]):
        w(0x30 + off, 0x01)
        w(0x40 + off, 0x00 if op == 0 else 0x7F)         # M1 だけ鳴らす
        w(0x50 + off, 0x1F)
        w(0x60 + off, 0x00)
        w(0x70 + off, 0x00)
        w(0x80 + off, 0x0F)                              # SL 0、RR 15（離したらすぐ消える）
    fn = int(mk.hz(57) * 144 * (1 << (21 - 4)) / clk)
    w(0xA4, (4 << 3) | (fn >> 8)); w(0xA0, fn & 0xFF)
    for _ in range(40):
        w(0x28, 0x10)
        v.wait(int(0.020 * mk.RATE))
        w(0x28, 0x00)
        v.wait(int(gap_s * mk.RATE))
    v.wait_s(0.2)
    v.save(path, 'YM2203 retrigger', 'YM2203')


def main():
    tmp = tempfile.mkdtemp(prefix='test_vgm_')
    subprocess.run([os.path.join(ROOT, 'scripts/host_vgm/build.sh'), os.path.join(tmp, 'bin')], check=True,
                   stdout=subprocess.DEVNULL)
    host = os.path.join(tmp, 'bin/vgmhost')
    subprocess.run([sys.executable, os.path.join(ROOT, 'scripts/make_test_vgm.py'), tmp], check=True, stdout=subprocess.DEVNULL)
    wav = os.path.join(tmp, 'out.wav')
    # (ファイル, チップの印, 出力のチップの並び)
    cases = [('t_ym2151.vgm', 0x04, ['04']), ('t_ym2203.vgm', 0x01, ['01']), ('t_ym2149.vgm', 0x08, ['08']),
             ('t_oki.vgm', 0x10, ['10']), ('t_segapcm.vgm', 0x20, ['20']), ('t_x68k.vgz', 0x14, ['04', '10']),
             ('t_sn76489.vgm', 0x40, ['40']), ('t_ym2612.vgm', 0x80, ['80']),
             ('t_ym2612_dac.vgm', 0x80, ['80']), ('t_ay8910.vgm', 0x200, ['200']),
             ('t_ym2610.vgm', 0x400, ['400']), ('t_ym2610b.vgm', 0x800, ['800']),
             ('t_ym2610_adpcm.vgm', 0x400, ['400']),
             ('t_ym2608.vgm', 0x10000, ['10000']), ('t_ym2608_rhythm.vgm', 0x10000, ['10000']),
             ('t_ym3526.vgm', 0x40000, ['40000']), ('t_ym3812.vgm', 0x20000, ['20000']),
             ('t_ymf262.vgm', 0x80000, ['80000']),
             ('t_nes.vgm', 0x100, ['100']), ('t_msm5205.vgm', 0x1000, ['1000']),
             ('t_c140.vgm', 0x100000, ['100000']), ('t_fds.vgm', 0x200100, ['100', '200000']),
             ('t_huc6280.vgm', 0x400000, ['400000']), ('t_k051649.vgm', 0x800000, ['800000']),
             ('t_okim6295.vgm', 0x1000000, ['1000000']), ('t_k054539.vgm', 0x2000000, ['2000000']),
             ('t_c352.vgm', 0x4000000, ['4000000']),
             ('t_ym2612x2.vgm', 0x8000080, ['80', '8000000']), ('t_rf5c68.vgm', 0x10000000, ['10000000'])]
    for name, chips, order in cases:
        m, outs = run(host, os.path.join(tmp, name), wav)
        check(m is not None, '%s: played' % name)
        if not m:
            continue
        got = int(m.group(1), 16)                       # vgmhost は 16 進で出す
        check(got == chips and int(m.group(2)) == 0, '%s: chips 0x%02x (got 0x%02x)' % (name, chips, got))
        check([o[1] for o in outs] == order, '%s: outputs %s (got %s)' % (name, order, [o[1] for o in outs]))
        check(int(m.group(5)) == int(m.group(3)), '%s: length %s frames' % (name, m.group(3)))
        lim = 200 if name == 't_ym2608_rhythm.vgm' else 1000   # リズムは叩く間が空くので小さい
        if name == 't_fds.vgm':                                # NES APU の口も開くが、鳴るのは FDS だけ
            check(int(m.group(6)) > lim and int(outs[1][2]) > lim, '%s: not silent (rms %s)' % (name, m.group(6)))
        else:
            check(int(m.group(6)) > lim and all(int(o[2]) > lim for o in outs), '%s: not silent (rms %s)' % (name, m.group(6)))
        if name == 't_ym2151.vgm':
            x = load(wav)
            f = peak_hz(x[int(0.05 * 44100):int(0.25 * 44100)])
            check(abs(f / mk.hz(60) - 1) < 0.02, 't_ym2151.vgm: first note %.1f Hz (C4 %.1f)' % (f, mk.hz(60)))
        if name == 't_ym2149.vgm':
            x = load(wav)
            f = peak_hz_band(x[int(0.02 * 44100):int(0.10 * 44100)], 180, 360)
            check(abs(f / mk.hz(60) - 1) < 0.05, 't_ym2149.vgm: first note %.1f Hz (C4 %.1f)' % (f, mk.hz(60)))
        if name in ('t_sn76489.vgm', 't_ym2612.vgm', 't_ym2610.vgm', 't_ym2610b.vgm', 't_nes.vgm',
                    't_ym2608.vgm', 't_ym3526.vgm', 't_ym3812.vgm', 't_ymf262.vgm',
                    't_c140.vgm', 't_fds.vgm', 't_huc6280.vgm', 't_k051649.vgm',
                    't_okim6295.vgm', 't_k054539.vgm', 't_c352.vgm', 't_rf5c68.vgm'):
            x = load(wav)

            f = peak_hz_band(x[int(0.05 * 44100):int(0.25 * 44100)], 180, 360)
            check(abs(f / mk.hz(60) - 1) < 0.06, '%s: first note %.1f Hz (C4 %.1f)' % (name, f, mk.hz(60)))
        if name == 't_msm5205.vgm':
            x = load(wav)
            f = peak_hz_band(x[int(0.05 * 44100):int(0.60 * 44100)], 350, 550)
            check(abs(f / 440.0 - 1) < 0.08, 't_msm5205.vgm: 440 Hz tone (got %.1f)' % f)
        if name == 't_ym2612_dac.vgm':
            x = load(wav)
            f = peak_hz_band(x[int(0.02 * 44100):int(0.18 * 44100)], 800, 1200)
            check(abs(f / 1000.0 - 1) < 0.08, 't_ym2612_dac.vgm: 1 kHz tone (got %.1f)' % f)
    # 1 I2S（mixed）: multi と同じ長さで、無音でないこと（2026-11-10）
    wav_mixed = os.path.join(tmp, 'mixed.wav')
    mm, _ = run(host, os.path.join(tmp, 't_x68k.vgz'), wav_mixed, 'mixed')
    check(mm is not None, 'mixed t_x68k.vgz: played')
    if mm:
        check(int(mm.group(5)) == int(mm.group(3)), 'mixed: length %s frames' % mm.group(3))
        check(int(mm.group(6)) > 1000, 'mixed: not silent (rms %s)' % mm.group(6))
    # 打ち直し
    rt = os.path.join(tmp, 't_retrig.vgm')
    make_retrigger(rt, 0.0015)                           # 以前の作り置き（2.3ms）より短い間
    m, _ = run(host, rt, wav)
    x = load(wav)
    # 打ち直すと位相が 0 に戻り、立ち上がりから同じ波形になる: キーオンの直後 4ms を最初の音と比べる
    period = int(0.020 * mk.RATE) + int(0.0015 * mk.RATE)
    seg = int(0.004 * mk.RATE)
    ref = x[0:seg]
    rises = 0
    for k in range(40):
        y = x[k * period:k * period + seg]
        if len(y) == seg and np.std(y) > 0 and np.corrcoef(ref, y)[0, 1] > 0.9:
            rises += 1
    check(rises >= 38, 'retrigger (YM2203): %d of 40 notes started again after a 1.5 ms gap' % rises)
    if failed:
        print('NG: %d' % len(failed))
        sys.exit(1)
    print('all OK')


if __name__ == '__main__':
    main()
