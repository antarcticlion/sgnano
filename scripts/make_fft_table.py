#!/usr/bin/env python3
"""FFT の回転子の表（src/dsp/fft_tab.c）を作る（2026-10-31）。

    python3 scripts/make_fft_table.py

sin(2πk/4096) の 1/4 周期（k = 0..1024 の 1025 個、4100 バイト）。フラッシュに置く。
FFT を呼ぶたびに、その点の数 n に要る分（n/4+1 個、間引いたもの）を作業場（SRAM）の後ろへ写して使う（fft_f32.c）。
フラッシュの表を段の計算から直に読むとキャッシュの外れで 1.6 倍遅く、SRAM に常駐させるとローレゾ面の SRAM が足りなかった。
倍精度で計算して単精度に丸める（cosf / sinf を毎回呼ぶより正確で速い）
"""
import math, os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TAB = 4096
N = TAB // 4 + 1

lines = [
    '// FFT の回転子の表（scripts/make_fft_table.py が作る。手で直さない）。sin(2πk/4096)、k = 0..1024（1/4 周期）。フラッシュ',
    '#include "dsp/fft_f32.h"',
    '',
    '#if defined(__has_include)',
    '#if __has_include("pico.h")',
    '#include "pico.h"                      // __in_flash（実機。QEMU・ホストの試しには無い）',
    '#endif',
    '#endif',
    '#ifndef __in_flash',
    '#define __in_flash(group)',
    '#endif',
    '',
    'const float __in_flash("fft") fft_qsin4096[FFT_QTAB_LEN] = {',
]
vals = ['%.9ef' % math.sin(2.0 * math.pi * k / TAB) for k in range(N)]
for i in range(0, N, 6):
    lines.append('    ' + ', '.join(vals[i:i + 6]) + ',')
lines.append('};')
with open(os.path.join(ROOT, 'src', 'dsp', 'fft_tab.c'), 'w') as f:
    f.write('\n'.join(lines) + '\n')
print('fft_tab.c: %d values' % N)
