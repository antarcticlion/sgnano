#!/usr/bin/env python3
# src/video/vga.pio の2つのSMを1サイクル単位でシミュレートし、
# 「TX FIFO が枯渇してラインがずれたあと、RGB用SMが自力でライン同期を取り直せるか」を確認する。
#
#   使い方: python3 scripts/test_vga_sync.py
#
# 背景: RGB用SMは wait 1 irq 4 でライン先頭を待つ。一度ずれると「フラグが既に立っている」ので
# 素通りし、以後 7682clk/ライン で自走してしまう（ライン長 9612clk より短い）。
# データが追いつかず毎ライン枯渇し、ずれたまま安定して自力では戻らない。
# 対策として wait の前に irq clear 4 を入れた。その効果をここで確かめる。

LINE = 9612          # 1ライン
IRQ4_AT = 1738       # HSYNC用SMが irq nowait 4 を実行するサイクル（ライン内）
# 最初の out のライン内位置。実機は wait の完了に1サイクル余分にかかるので 1740 だが、
# ここでは「全ラインで同じ位相か」を見るので、正常時の値を基準にする。
FIRST_PIXEL = 1739
PAIRS = 320          # 2ピクセル組の数


class Rgb:
    """RGB用SM。clear_first=True なら wait の前に irq clear 4 を入れる（対策あり）。"""

    def __init__(s, clear_first):
        s.clear_first = clear_first
        s.pc = 0            # 0:mov x,y  1:irq clear 4(対策時のみ)  2:wait  3..:out ループ  9:mov pins,null
        s.delay = 0
        s.i = 0
        s.starts = []       # 各ラインの最初の out を実行したサイクル

    def step(s, t, irq4, fifo_has_data):
        """1サイクル進める。irq4 はフラグの状態（list で参照渡し）。"""
        if s.delay > 0:
            s.delay -= 1
            return
        if s.pc == 0:                       # mov x, y
            s.i = 0
            s.pc = 1 if s.clear_first else 2
        elif s.pc == 1:                     # irq clear 4
            irq4[0] = False
            s.pc = 2
        elif s.pc == 2:                     # wait 1 irq 4（成立したサイクルでフラグをクリア）
            if irq4[0]:
                irq4[0] = False
                s.pc = 3
        elif s.pc == 3:                     # out pins,16 [11]（奇数ピクセル）
            if not fifo_has_data:
                return                      # autopull が空 -> ストール
            if s.i == 0:
                s.starts.append(t)
            s.delay = 11
            s.pc = 4
        elif s.pc == 4:                     # out pins,16 [10]（偶数ピクセル）
            s.delay = 10
            s.pc = 5
        elif s.pc == 5:                     # jmp x--, lp_px
            s.i += 1
            s.pc = 3 if s.i < PAIRS else 9
        elif s.pc == 9:                     # mov pins, null
            s.pc = 0


def run(clear_first, starve_line, starve_cycles, lines=40):
    """starve_line 番目のラインで starve_cycles サイクルぶん FIFO を空にする。"""
    rgb = Rgb(clear_first)
    irq4 = [False]
    starve_from = starve_line * LINE + FIRST_PIXEL + 100
    for t in range(lines * LINE):
        if t % LINE == IRQ4_AT:
            irq4[0] = True                  # irq nowait 4
        has_data = not (starve_from <= t < starve_from + starve_cycles)
        rgb.step(t, irq4, has_data)
    return rgb.starts


def check(name, starts, lines):
    # 枯渇の前は必ず正常なので、そこを基準の位相とする
    ref = starts[0] % LINE if starts else FIRST_PIXEL
    bad = [t for t in starts if t % LINE != ref]
    # 見るべきは「ずれた位相のまま出力してしまったライン数」。0 なら、ずれた分は出さずに
    # 次のライン先頭で取り直せている（黒が1〜2本入るだけで、同期は保たれる）。
    print("%-44s 出力 %2d 本 / ずれた位相で出力 %2d 本  %s"
          % (name, len(starts), len(bad), "OK" if not bad else "NG"))
    return len(bad)


print("1ライン=%d clk、フラグ4は t=%d、最初の out は t=%d のはず\n" % (LINE, IRQ4_AT, FIRST_PIXEL))
LINES = 40
ng = 0
for cycles, label in ((0, "枯渇なし"), (500, "枯渇 500clk（余裕1928clk内）"),
                      (3000, "枯渇 3000clk（1ライン遅れる）"), (20000, "枯渇 20000clk（2ライン超）")):
    for clear_first in (False, True):
        starts = run(clear_first, 10, cycles, LINES)
        tag = "対策あり(irq clear 4)" if clear_first else "対策なし(従来)     "
        n = check("%s  %s" % (tag, label), starts, LINES)
        if clear_first:
            ng += n
print()
print("対策ありで「ずれた位相で出力」した合計: %d" % ng)
print("0 なら、枯渇でずれた分は出力せず、次のライン先頭で必ず同期を取り直せている。")
print("（従来は、ずれた位相のまま出力を続けてしまう。実機ではさらに、SMが 7682clk/ライン で")
print("  自走してデータが追いつかなくなり、毎ライン枯渇したまま戻らない状態に落ちる。）")
