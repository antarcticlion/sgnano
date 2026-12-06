#!/usr/bin/env python3
"""テキスト面の属性の拡張（2026-10-10、2026-10-27）を確かめる。src/video/text.c をそのままホストでコンパイルし（scripts/host_text/main.c）、
   決まった形の字を、属性を変えて置いて展開したグリフ・ライン合成の結果を、ここで点ごとに計算した期待値と比べる。
   属性: 色反転・ブリンク（1Hz）・アンダーライン・取り消し線・アッパーライン・左ライン・右ライン・
   ボールド（1 ビット右へずらして OR）・回転（0/90/180/270、時計回り。半角は 90 を 0、270 を 180 として扱う）。
   倍角の上下左右ラインは、2 倍に広げたあとの文字全体の外周に 1 ドットで引く（2026-10-29）。
   取り消し線は各セルに引く。
   縦倍角の上だけ / 下だけの取り消し線は、text_put_raw で片方のセルにだけ印を置いて確かめる
   使い方: python3 scripts/test_text_attr.py"""
import itertools, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
REVERSE, BLINK, UNDER, STRIKE, OVER, BOLD = 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000
ROT = [0, 0x20000, 0x40000, 0x60000]
DH, DW = 0x80000, 0x100000                                  # 倍角（2026-10-10）。位置の印は text_put が付ける
LEFT_LINE, RIGHT_LINE = 0x800000, 0x1000000                 # 左ライン・右ライン（2026-10-27）
BG_TRANS, FG_TRANS = 0x400, 0x200

# 台（host_text/main.c）と同じ字形: 点の集まり（x, y）。半角は x < 8
FONT = {
    0x41: (True, {(0, 0), (5, 9)}),
    0x42: (True, {(2, y) for y in range(16)}),
    0x3042: (False, {(0, 0), (15, 3), (9, 12)}),
    0x3044: (False, {(x, 5) for x in range(8)}),
}

def expect(cp, attr):
    """セル（半角は 1 つ、全角は左右 2 つ）のグリフ（16 行 x 8 ビット）を点で計算する。
       回転 -> ボールド -> 拡大 -> 線（1 ドット）-> 色反転、の順。上下左右ラインは倍角なら文字全体の外周のセルにだけ、
       倍角でなければ全角の外側のセルにだけ引く。"""
    half, pts = FONT.get(cp, (True, set()))
    w = 8 if half else 16
    rot = (attr >> 17) & 3
    if half and rot in (1, 3): rot = 0 if rot == 1 else 2
    out = set()
    for (x, y) in pts:
        if rot == 0: nx, ny = x, y                          # 時計回り（全角は 16x16、半角は 180 だけ）
        elif rot == 2: nx, ny = w - 1 - x, 15 - y
        elif rot == 1: nx, ny = 15 - y, x
        else: nx, ny = y, 15 - x
        out.add((nx, ny))
    if attr & BOLD: out |= {(x + 1, y) for (x, y) in out if x + 1 < w}
    # 倍角: 字形を横 sx 倍・縦 sy 倍に広げ、8x16 のセルに切り分ける。返り値は [(横のセル, 縦のセル, グリフ)]
    sx, sy = (2 if attr & DW else 1), (2 if attr & DH else 1)
    dw, dh = (attr & DW) != 0, (attr & DH) != 0
    ncols = w * sx // 8
    cells = []
    for cy in range(sy):
        for cx in range(ncols):
            g = []
            for y in range(16):
                b = 0
                for x in range(8):
                    if ((cx * 8 + x) // sx, (cy * 16 + y) // sy) in out: b |= 0x80 >> x
                g.append(b)
            # 線は拡大のあと（2026-10-27）。2026-10-29: 倍角の上下左右ラインは、
            # 倍角文字全体の外周のセルにだけ引く（半角の文字セルごとではない）
            if (attr & OVER) and (not dh or cy == 0): g[0] = 0xFF
            if attr & STRIKE: g[8] = 0xFF
            if (attr & UNDER) and (not dh or cy == sy - 1): g[15] = 0xFF
            if (attr & LEFT_LINE) and cx == 0:
                for y in range(16): g[y] |= 0x80
            if (attr & RIGHT_LINE) and cx == ncols - 1:
                for y in range(16): g[y] |= 0x01
            if attr & REVERSE: g = [b ^ 0xFF for b in g]
            cells.append((cx, cy, g))
    return cells

def main():
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'txt')
        r = subprocess.run(['gcc', '-O1', '-Wall', '-Wextra', '-Werror', '-DSGNANO_HOST_TEST', '-D__not_in_flash_func(f)=f',
                            '-I', os.path.join(HERE, 'host_text'), '-I', os.path.join(ROOT, 'src'), '-o', exe,
                            os.path.join(HERE, 'host_text', 'main.c')], capture_output=True, text=True)
        if r.returncode: print(r.stderr); return 1
        cases = []
        flags = [0, REVERSE, UNDER, STRIKE, OVER, LEFT_LINE, RIGHT_LINE, BOLD,
                 UNDER | OVER | STRIKE, LEFT_LINE | RIGHT_LINE,
                 BOLD | REVERSE, BOLD | UNDER | REVERSE,
                 BOLD | UNDER | OVER | STRIKE | LEFT_LINE | RIGHT_LINE,
                 REVERSE | LEFT_LINE | RIGHT_LINE]
        for cp in FONT:
            for rot in ROT:
                for f in flags:
                    cases.append((cp, rot | f | 0x21))           # 色は fg 1 / bg 2
        for cp in FONT:                                          # 倍角（横・縦・両方）x 回転 x 属性の一部
            for dbl in (DW, DH, DW | DH):
                for rot in ROT:
                    for f in (0, BOLD | UNDER, REVERSE | OVER | STRIKE,
                              LEFT_LINE | RIGHT_LINE,
                              UNDER | OVER | STRIKE | LEFT_LINE | RIGHT_LINE,
                              REVERSE | LEFT_LINE | RIGHT_LINE):
                        cases.append((cp, dbl | rot | f | 0x21))
        cases.append((0, UNDER | REVERSE | LEFT_LINE | RIGHT_LINE | 0x21))   # 空白のセルにも線と反転
        lines = []; want = {}
        col, row = 0, 0
        for cp, attr in cases:
            half = FONT.get(cp, (True,))[0]
            wc = (1 if half else 2) * (2 if attr & DW else 1)
            if col + wc > 80: col = 0; row += 2                  # 縦倍角のため 2 行ずつ
            lines.append('%u %u %x %x' % (col, row, cp, attr))
            for cx, cy, g in expect(cp, attr): want[(col + cx, row + cy)] = (g, cp, attr)
            col += wc
        out = subprocess.run([exe], input='\n'.join(lines) + '\n', capture_output=True, text=True).stdout
        got = {}
        for l in out.splitlines():
            p = l.split()
            if p[0] == 'G': got[(int(p[1]), int(p[2]))] = [int(v, 16) for v in p[3:]]
        bad = [(k, v[1], hex(v[2])) for k, v in want.items() if got.get(k) != v[0]]
        ok = not bad and len(got) == len(want)
        print(('  OK  ' if ok else '  NG  ') + 'glyphs of %d cells (%d cases: 4 rotations x %d attribute sets x half / full width, '
              'double width / height / both with 1-dot lines after expansion, blank cell) %s' % (len(want), len(cases), len(flags), bad[:3]))
        fails += not ok
        # 【2026-11-27】前もって描いて写す道（text_render_char + text_put_rendered、起動バナーの「Ａ」）: 同じ並びで置き、
        # 字形がふつうの展開の期待値と同じで、セルの字・属性がふつうに置いたものと同じで、展開の印が残らないこと
        qlines = ['Q ' + l for l in lines]
        out = subprocess.run([exe], input='\n'.join(qlines) + '\n', capture_output=True, text=True).stdout
        qgot, qattr = {}, {}
        for l in out.splitlines():
            p = l.split()
            if p[0] == 'G': qgot[(int(p[1]), int(p[2]))] = [int(v, 16) for v in p[3:]]
            if p[0] == 'A': qattr[(int(p[1]), int(p[2]))] = (int(p[3], 16), int(p[4], 16), int(p[5]))
        out = subprocess.run([exe], input='\n'.join(lines + ['S %u %u' % k for k in sorted(want)]) + '\n', capture_output=True, text=True).stdout
        nattr = {}
        for l in out.splitlines():
            p = l.split()
            if p[0] == 'A': nattr[(int(p[1]), int(p[2]))] = (int(p[3], 16), int(p[4], 16))
        qbad = [(k, v[1], hex(v[2])) for k, v in want.items() if qgot.get(k) != v[0]]
        abad = [k for k in want if not qattr.get(k) or qattr[k][:2] != nattr.get(k)]
        dirty = [k for k, v in qattr.items() if v[2]]
        ok = not qbad and not abad and not dirty and len(qgot) == len(want)
        print(('  OK  ' if ok else '  NG  ') + 'pre-rendered cells (text_render_char + text_put_rendered): %d cells match the expansion, '
              'same codes and attributes as text_put, no cell left to expand %s %s %s' % (len(qgot), qbad[:3], abad[:3], dirty[:3]))
        fails += not ok
        # ブリンク: 点いている半周期は字が出て、消えている半周期は空白（反転なら塗りつぶし）。色は fg=1・bg=2
        inp = ['0 0 42 %x' % (BLINK | 0x21), '1 0 42 %x' % (BLINK | REVERSE | 0x21), '2 0 42 %x' % (BLINK | BG_TRANS | 0x21), '3 0 42 21',
               'L 3 0', 'L 3 1']
        out = subprocess.run([exe], input='\n'.join(inp) + '\n', capture_output=True, text=True).stdout
        px = {int(l.split()[1]) * 0 + i: [int(v, 16) for v in l.split()[2:]] for i, l in enumerate(x for x in out.splitlines() if x.startswith('P'))}
        on, off = px.get(0), px.get(1)
        def cell(p, c): return p[c * 8:(c + 1) * 8]
        exp_on = [[1 if x == 2 else 2 for x in range(8)], [2 if x == 2 else 1 for x in range(8)], [1 if x == 2 else 0xEEEE for x in range(8)],
                  [1 if x == 2 else 2 for x in range(8)]]
        exp_off = [[2] * 8, [1] * 8, [0xEEEE] * 8, [1 if x == 2 else 2 for x in range(8)]]
        ok = on and off and all(cell(on, c) == exp_on[c] for c in range(4)) and all(cell(off, c) == exp_off[c] for c in range(4))
        print(('  OK  ' if ok else '  NG  ') + 'blink: shown / hidden half (plain, reverse, transparent background, not blinking)'
              + ('' if ok else ' %s %s' % ([cell(on, c) for c in range(4)] if on else None, [cell(off, c) for c in range(4)] if off else None)))
        fails += not ok
        # 倍角の線はセルごと（2026-10-27）。text_put_raw で上半分 / 下半分のセルだけに取り消し線を置くと、
        # 縦倍角の文字の上だけ / 下だけに 1 ドットの線になる（text_put は同じ属性を全部のセルに置く）
        DHL = 0x200000
        inp = ['R 0 0 41 %x' % (DH | STRIKE | 0x21), 'R 0 1 41 %x' % (DH | DHL | 0x21),           # 上だけ
               'R 2 0 41 %x' % (DH | 0x21),         'R 2 1 41 %x' % (DH | DHL | STRIKE | 0x21),   # 下だけ
               'R 4 0 41 %x' % (DH | OVER | LEFT_LINE | 0x21),
               'R 4 1 41 %x' % (DH | DHL | UNDER | RIGHT_LINE | 0x21)]
        out = subprocess.run([exe], input='\n'.join(inp) + '\n', capture_output=True, text=True).stdout
        g = {}
        for l in out.splitlines():
            p = l.split()
            if p[0] == 'G': g[(int(p[1]), int(p[2]))] = [int(v, 16) for v in p[3:]]
        t_up, t_lo, b_up, b_lo, e_up, e_lo = (g.get(k) for k in ((0, 0), (0, 1), (2, 0), (2, 1), (4, 0), (4, 1)))
        ok = (all(v is not None and len(v) == 16 for v in (t_up, t_lo, b_up, b_lo, e_up, e_lo))
              and t_up[8] == 0xFF and t_up.count(0xFF) == 1 and t_lo.count(0xFF) == 0       # 上だけ（1 ドット）
              and b_up.count(0xFF) == 0 and b_lo[8] == 0xFF and b_lo.count(0xFF) == 1       # 下だけ
              and e_up[0] == 0xFF and e_up[1:] == [0x80] * 15                              # アッパー・左（1 ドット）
              and e_lo[15] == 0xFF and all((v & 1) and not (v & 0x80) for v in e_lo[:15]))  # アンダー・右
        print(('  OK  ' if ok else '  NG  ') + 'double height raw cells: top-only / bottom-only strike, 1-dot over / under / left / right'
              + ('' if ok else ' %s' % (t_up, t_lo, b_up, b_lo, e_up, e_lo)))
        fails += not ok
    print('text attr: %s' % ('OK' if not fails else '%d NG' % fails))
    return 1 if fails else 0

if __name__ == '__main__':
    sys.exit(main())
