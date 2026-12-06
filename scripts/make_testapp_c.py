#!/usr/bin/env python3
# テスト用アプリの C 版（apps/testapp、外部実行ファイル）の表を書き出す（2026-10-25）。
#   python3 scripts/make_testapp_c.py   -> apps/testapp/tdata.h
# ローレゾの 8x8 の字形（Ruby 版と同じ font128 "normal" の ' '..'~'、1 行 1 バイト）と、ローレゾのデモの正弦の表（64 個、-127..127）
import math, os, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def font8():
    src = open(os.path.join(ROOT, 'src/video/fonts/font128_set_normal.c'), encoding='utf-8').read()
    body = re.sub(r'//[^\n]*', '', src[src.index('={') + 1:])
    nums = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]+)', body)]
    assert len(nums) == 256 * 64, len(nums)
    out = []
    for c in range(0x20, 0x7F):
        g = nums[c * 64:(c + 1) * 64]
        for y in range(8):
            out.append(sum(0x80 >> x for x in range(8) if g[y * 8 + x]))
    return out


def main():
    f = font8()
    sint = [int(127 * math.sin(2 * math.pi * i / 64)) for i in range(64)]   # Ruby 版と同じ（to_i は 0 へ切り捨て）
    lines = ['// 生成: scripts/make_testapp_c.py（手で直さない）', '#pragma once', '#include <stdint.h>',
             '// 8x8 の字形 \' \'..\'~\'（95 字 x 8 行、bit7 が左）', 'static const uint8_t FONT8[95 * 8] = {']
    for i in range(0, len(f), 16):
        lines.append('    ' + ', '.join('0x%02x' % v for v in f[i:i + 16]) + ',')
    lines += ['};', 'static const int8_t SINT[64] = {']
    for i in range(0, 64, 16):
        lines.append('    ' + ', '.join('%d' % v for v in sint[i:i + 16]) + ',')
    lines.append('};')
    p = os.path.join(ROOT, 'apps/testapp/tdata.h')
    open(p, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('wrote', os.path.relpath(p, ROOT))


if __name__ == '__main__':
    main()
