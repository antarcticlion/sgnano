#!/usr/bin/env python3
"""アセンブラの DSP の部品を QEMU mps2-an505（Cortex-M33）で走らせて確かめる（2026-10-31）。

    python3 scripts/test_dsp_asm.py

- FFT（src/dsp/fft_f32.S）: 2〜4096 点の順・逆変換と実数の大きさを、numpy の倍精度の FFT と比べる
  （誤差は 2 乗平均で入力の大きさの 1e-6·log2n 以下）
- ローレゾの合成（src/video/lowres_m33.S）: lowres.c の C の版と、乱数の 60 場面 x 240 ライン（2026-11-29 から BG 0〜4 面・優先度 5 段階）で 1 バイトずつ比べる
  （scripts/qemu_dsp/test_lowres.c。透過どうしの画素の値の違いは同じと見る）
QEMU は scripts/test_rtos.py と同じ build_tools/qemu を使う（無ければ取り出す）。arm-none-eabi-gcc か QEMU が無ければ飛ばす
"""
import os, shutil, subprocess, sys, tempfile
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'scripts'))
import test_rtos  # noqa: E402  QEMU の取り出しを使い回す

D = os.path.join(ROOT, 'scripts', 'qemu_dsp')
CFLAGS = ['-mcpu=cortex-m33', '-mthumb', '-mfloat-abi=softfp', '-mfpu=fpv5-sp-d16', '-O2', '-g', '-Wall', '-Wextra', '-Werror',
          '-I', os.path.join(ROOT, 'src'), '-nostartfiles', '--specs=nosys.specs', '-T', os.path.join(D, 'an505.ld')]


def run_qemu(gcc, q, tmp, name, srcs, extra=()):
    elf = os.path.join(tmp, name + '.elf')
    r = subprocess.run([gcc] + CFLAGS + list(extra) + ['-o', elf, os.path.join(D, 'start.c')] + srcs + ['-lm'], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr); return None
    lib = os.path.join(test_rtos.QDIR, 'root', 'usr', 'lib', 'x86_64-linux-gnu') + ':' + \
          os.path.join(test_rtos.QDIR, 'root', 'lib', 'x86_64-linux-gnu')
    r = subprocess.run([q, '-machine', 'mps2-an505', '-cpu', 'cortex-m33', '-nographic', '-semihosting', '-kernel', elf],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600,
                       env=dict(os.environ, LD_LIBRARY_PATH=lib))   # セミホスティングの出力は stderr に出ることがある
    if r.returncode and 'END' not in r.stdout:
        print(r.stdout[-2000:]); return None
    return r.stdout                                     # 不一致があれば終わりの値は 1（中身は呼び手が見る）


def f32(words):
    return np.array([int(w, 16) for w in words], dtype=np.uint32).view(np.float32).astype(np.float64)


def check_fft(out):
    lines = out.split('\n')
    ok = True
    cases = 0
    i = 0
    while i < len(lines):
        t = lines[i].split()
        if not t: i += 1; continue
        if t[0] == 'CASE':
            n, inv = int(t[1]), int(t[2])
            xr, xi = f32(lines[i + 1].split()[1:]), f32(lines[i + 2].split()[1:])
            yr, yi = f32(lines[i + 3].split()[1:]), f32(lines[i + 4].split()[1:])
            x = xr + 1j * xi
            ref = np.fft.ifft(x) * n if inv else np.fft.fft(x)
            err = np.sqrt(np.mean(np.abs((yr + 1j * yi) - ref) ** 2)) / np.sqrt(np.mean(np.abs(ref) ** 2))
            lim = 1e-6 * np.log2(n) + 1e-7
            if not (err <= lim):
                print('  NG  fft n=%d %s: relative rms error %.3g (limit %.3g)' % (n, 'inverse' if inv else 'forward', err, lim)); ok = False
            cases += 1; i += 5; continue
        if t[0] == 'REAL':
            n = int(t[1])
            x = f32(lines[i + 1].split()[1:])
            mag = f32(lines[i + 2].split()[1:])
            ref = np.abs(np.fft.fft(x))[:n // 2 + 1]
            err = np.max(np.abs(mag - ref)) / (np.max(ref) + 1e-30)
            if not (err <= 1e-6 * np.log2(n) + 1e-7):
                print('  NG  real magnitude n=%d: error %.3g' % (n, err)); ok = False
            cases += 1; i += 3; continue
        if t[0].startswith('FAIL') or t[0] == 'HARDFAULT':
            print('  NG  ' + lines[i]); ok = False
        i += 1
    if 'END' not in out:
        print('  NG  the test did not reach the end'); ok = False
    print('  %s  fft: %d cases (2..4096 points, forward / inverse / real magnitude) against numpy' % ('OK' if ok else 'NG', cases))
    return ok


def check_lowres(out):
    ng = [l for l in out.split('\n') if l.startswith('LOWRES NG') or l.startswith('HARDFAULT')]
    for l in ng[:20]: print('  NG  ' + l)
    end = [l for l in out.split('\n') if l.startswith('END ')]
    if not end:
        print('  NG  lowres: the test did not reach the end'); return False
    lines, bad = int(end[0].split()[1]), int(end[0].split()[2])
    print('  %s  lowres: %d lines (%d scenes), %d mismatches against the C version' % ('OK' if not bad and not ng else 'NG', lines, lines // 240, bad))
    return not bad and not ng


def main():
    gcc = shutil.which('arm-none-eabi-gcc')
    q = test_rtos.qemu_bin()
    if not gcc or not q:
        print('dsp asm: skipped (%s)' % ('no arm-none-eabi-gcc' if not gcc else 'no qemu-system-arm')); return 0
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        out = run_qemu(gcc, q, tmp, 'fft', [os.path.join(D, 'test_fft.c'), os.path.join(ROOT, 'src/dsp/fft_f32.c'),
                                             os.path.join(ROOT, 'src/dsp/fft_f32.S'), os.path.join(ROOT, 'src/dsp/fft_tab.c')])
        ok &= out is not None and check_fft(out)
        out = run_qemu(gcc, q, tmp, 'lowres', [os.path.join(D, 'test_lowres.c'), os.path.join(ROOT, 'src/video/lowres_m33.S'),
                                                os.path.join(ROOT, 'src/video/lowres_m7.c')],   # M7（2026-11-29〜。lowres_ref.c が呼ぶ）
                       ['-DSGNANO_HOST_TEST', '-DLR_TEST_BOTH', '-I', os.path.join(ROOT, 'scripts', 'host_lowres'), '-Wno-unused-function'])
        ok &= out is not None and check_lowres(out)
    print('dsp asm: %s' % ('OK' if ok else 'NG'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
