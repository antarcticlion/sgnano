#!/usr/bin/env python3
"""Doom の OPL2 の BGM（dg_opl.c、2026-11-13）をホストで確かめる。2026-11-17 から dg_opl.c は別のリポジトリ sgnano_doomgeneric
（既定 ../sgnano_doomgeneric、環境変数 SGNANO_DOOM_DIR）の apps/doom にある。隣に無ければ SKIP と出して失敗にする。合成の GENMIDI と MIDI（scripts/host_doomopl/main.c）を
YM3812 の VGM に直し、VGM の再生エンジンのホスト版（scripts/host_vgm/build.sh の vgmhost）で鳴らして、音程（A4 = 440Hz）・無音でないこと・
ループの点を確かめる。"""
import os, subprocess, sys, tempfile, wave
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
DOOM = os.path.join(os.environ.get('SGNANO_DOOM_DIR') or os.path.join(os.path.dirname(ROOT), 'sgnano_doomgeneric'), 'apps', 'doom')

def main():
    if not os.path.exists(os.path.join(DOOM, 'dg_opl.c')):
        print(f'SKIP: {DOOM} is not there (git clone https://github.com/antarcticlion/sgnano_doomgeneric next to sgnano)'); return 1
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'doomopl')
        r = subprocess.run(['gcc', '-O1', '-Wall', '-Wextra', '-Werror', '-I', DOOM, '-o', exe,
                            os.path.join(HERE, 'host_doomopl', 'main.c'), os.path.join(DOOM, 'dg_opl.c'), '-lm'],
                           capture_output=True, text=True)
        if r.returncode: print(r.stderr); return 1
        vgm, wav = os.path.join(d, 't.vgm'), os.path.join(d, 't.wav')
        out = subprocess.run([exe, vgm], capture_output=True, text=True).stdout
        bad = 0
        if 'loop offset 228 (want 228)' not in out: print('NG loop offset:', out); bad += 1
        host = os.path.join(d, 'vgm')
        subprocess.run(['bash', os.path.join(HERE, 'host_vgm', 'build.sh'), host], capture_output=True)
        subprocess.run([os.path.join(host, 'vgmhost'), vgm, wav, '10'], capture_output=True)
        w = wave.open(wav); rate = w.getframerate()
        s = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).reshape(-1, 2)[:, 0].astype(float)
        for name, a, b, want in (('A4 first', 0.05, 0.45, 440.0), ('A4 fourth', 1.55, 1.95, 440.0), ('C5 two voices', 2.05, 2.45, 523.3)):
            seg = s[int(a * rate):int(b * rate)]
            f = np.abs(np.fft.rfft(seg * np.hanning(len(seg)))); k = np.argmax(f[5:]) + 5
            hz, rms = k * rate / len(seg), float(np.sqrt(np.mean(seg ** 2)))
            ok = abs(hz - want) < want * 0.02 and rms > 500
            print(('  OK  ' if ok else '  NG  ') + f'{name}: {hz:.1f} Hz (want {want}), rms {rms:.0f}')
            bad += 0 if ok else 1
        print('doom opl: ' + ('OK' if not bad else 'NG'))
        return 1 if bad else 0

sys.exit(main())
