#!/usr/bin/env python3
# core1 を M33BEATOS にしたときの描画の分担（2026-10-17）を、scripts/pairsched.py の取り合いの上で模擬する。
#
# 新しい形:
#   - core0（ベアメタル）: いつも描く。割り込みはライン割り込みだけなので、予約（先読み）してよい
#   - core1（RTOS）: いちばん高い優先度の「描画の手伝い」のタスク。描画が遅れたときだけ起きる:
#       表示の余裕（まだ描いていないいちばん前のライン - 表示中のライン）が on 本を切ったら、core0 のライン割り込みが core1 へ doorbell を鳴らし、
#       手伝いのタスクが wake_us 後に起きて描く。余裕が off 本以上に戻り、描いているペアが無くなったら、また眠る
#     core1 では USB などの割り込みが手伝いのタスクを止めることがあるので、予約はしない（持ったまま止まると歯抜けになる）。
#     mask=True: 1 ペアを描く間だけ core1 の割り込みを止める（割り込みはペアとペアの間で走る。持ったまま止まらない）。
#     ライン割り込みは core0 にあるので、core1 で 1 ペアぶん（約 90µs）止めても表示は遅れない
#
# 見るもの: underrun（表示に間に合わないライン）・上書き・同じペアを 2 回・順番、core1 が描くのに使った時間の割合、手伝いの起きた回数（毎秒）
#
#   使い方: python3 scripts/test_pairs_rtos.py        （-v で表を全部出す）
import random
import sys
from pairsched import Sched

FRAMES = 30
FPS = 59.925
fails = 0
verbose = "-v" in sys.argv


class RtosSched(Sched):
    def __init__(s, on, off, wake_us, usb=None, seed=1, mask=False, **kw):
        super().__init__(may_reserve=(True, False), **kw)
        s.on, s.off, s.wake_us = on, off, wake_us
        s.active = False                  # 手伝いのタスクが起きている
        s.wake_at = 0.0                   # 起きて描き始められる時刻
        s.wakes = 0
        s.busy_us = [0.0, 0.0]            # 描いていた時間
        s.usb = usb                       # (間隔の平均 µs, 長さ µs, 長いものの割合, 長いものの長さ µs)
        s.rnd = random.Random(seed)
        s.next_usb = s.rnd.expovariate(1.0 / usb[0]) if usb else float("inf")
        s.mask = mask
        s.pending = 0.0                   # 割り込みを止めていた間に溜まった割り込みの時間（ペアを描き終えてから走る）

    def stall_core1(s, t0, t1):
        """このラインの間に core1 が USB の割り込みに取られる時間（µs）"""
        lost = 0.0
        while s.next_usb < t1:
            ln = s.usb[3] if s.rnd.random() < s.usb[2] else s.usb[1]
            lost += ln
            s.next_usb += ln + s.rnd.expovariate(1.0 / s.usb[0])
        return lost

    def run_line(s, d, stalled=()):
        t0 = d * s.line_us
        t1 = t0 + s.line_us
        ready = s.earliest() - (d + 1)
        # 手伝いを起こす・眠らせる（ライン割り込みで余裕を見る）
        if not s.active and ready < s.on:
            s.active = True; s.wakes += 1; s.wake_at = t0 + s.wake_us
        elif s.active and ready >= s.off and s.cur[1] is None:
            s.active = False
        lost = s.stall_core1(t0, t1)
        if s.mask: s.pending += lost; lost = 0.0                  # 割り込みは描いていない間に走る
        elif s.cur[1] is not None: s.finish[1] += lost; lost = 0.0   # 描いている途中で割り込みに取られた分だけ遅れる
        # ラインの頭: core0 はいつも、core1 は起きていて描き始められれば
        if s.cur[0] is None: s.take(0, d, t0)
        if s.cur[1] is None:
            start = max(t0, s.wake_at) + lost + s.pending        # 溜まった割り込みを済ませてから
            if s.active and start < t1:
                s.pending = 0.0
                s.take(1, d, start)
            elif s.pending: s.pending = max(0.0, start - t1)      # このラインの中では割り込みを済ませきれない
        while True:
            cs = [c for c in range(2) if s.cur[c] is not None and s.finish[c] < t1]
            if not cs: break
            c = min(cs, key=lambda k: s.finish[k])
            t = s.finish[c]
            s.busy_us[c] += s.pair_us[c]
            s.complete(c, d)
            if c == 0: s.take(0, d, t)
            elif s.active:
                s.take(1, d, t + s.pending); s.pending = 0.0
            if c == 1 and s.cur[1] is None and s.earliest() - (d + 1) >= s.off: s.active = False


def run(name, on, off, wake_us, pair_us, usb=None, expect_ok=True, mask=True):
    global fails
    s = RtosSched(on, off, wake_us, usb=usb, pair_us=pair_us, mask=mask)
    s.start_seq = 1 << 30
    under = over = 0
    min_ready = 0x7FFFFFFF
    d = s.V_TOTAL - 1
    for _ in range(s.V_TOTAL * FRAMES):
        d += 1
        s.run_line(d)
        u, o, r = s.check_line(d)
        under += u; over += o
        if r is not None: min_ready = min(min_ready, r)
    dup = len(s.drawn) - len(set(s.drawn))
    order = sum(1 for i in range(1, len(s.claimed)) if s.claimed[i] <= s.claimed[i - 1])
    total_us = s.V_TOTAL * FRAMES * s.line_us
    c1 = s.busy_us[1] / total_us
    good = under == 0 and not over and not dup and not order
    ok = expect_ok is None or good == expect_ok
    if not ok: fails += 1
    if name:
        print("%-44s %s underrun=%-5d min_ready=%-3d core1 renders %4.1f%%  wakes/s=%-5.0f pairs=%s"
              % (name or "on=%d off=%d wake=%dus" % (on, off, wake_us), "OK" if ok else "NG",
                 under, min_ready, 100 * c1, s.wakes / (FRAMES / FPS), s.pairs_by))
    return under, c1, s.wakes / (FRAMES / FPS)


# 1 ペアの時間（実測の最大を毎ペアに。実際は平均がもっと短いので重めの見積もり）。core1 は予約しないので取得の待ちのぶん +5µs
MODE5 = (82.0, 87.0)       # テキスト + ローレゾ（2026-10-16 の取り合いの形で 82/80µs）
RGB555 = (70.0, 75.0)
HEAVY = (104.0, 109.0)     # CLUT8 + ローレゾで短く待たせる形（2026-10-17 に試して戻したもの）。1 ライン 2 本で 63.6µs なので core0 だけでは足りない
USB_LIGHT = (1000.0, 8.0, 0.0, 0.0)          # 1ms ごとに 8µs（HID のポーリングの割り込み）
USB_HEAVY = (300.0, 15.0, 0.05, 40.0)        # 0.3ms ごとに 15µs、5% は 40µs（割り込みは短く、長い仕事は手伝いより低いタスクへ回した形）
USB_LONG_ISR = (300.0, 15.0, 0.05, 400.0)    # 長い仕事を割り込みの中でする形（いまの epx の裏転送の受け口など）: 手伝いが 400µs 起きられない

print("-- policy sweep (heavy 104 us a pair, USB heavy, wake-up 20 us): on / off = lines of margin to wake / sleep the helper")
best = None
for on in (4, 8, 12, 16, 20):
    for off in sorted({on + 4, on + 8, 26}):
        if off > 28: continue
        u, c1, w = run(None, on, off, 20, HEAVY, USB_HEAVY, expect_ok=None)
        if verbose: print("   on=%-2d off=%-2d underrun=%-5d core1 %4.1f%% wakes/s=%.0f" % (on, off, u, 100 * c1, w))
        if u == 0 and (best is None or (round(c1, 3), w) < (round(best[2], 3), best[3])): best = (on, off, c1, w)
print("   least core1 time with no underrun: on=%d off=%d (core1 %.1f%%, %.0f wakes/s)" % (best[0], best[1], 100 * best[2], best[3]))
ON, OFF = 12, 20                       # 下の確かめで使う値（少し余裕を見て）

print("-- the chosen policy (on=%d off=%d)" % (ON, OFF))
run("mode 5, USB light", ON, OFF, 5, MODE5, USB_LIGHT)
run("mode 5, USB heavy", ON, OFF, 5, MODE5, USB_HEAVY)
run("mode 5, USB heavy, not masked during a pair", ON, OFF, 5, MODE5, USB_HEAVY, mask=False)
run("heavy 104 us, 400 us interrupts (expect underrun)", ON, OFF, 5, HEAVY, USB_LONG_ISR, expect_ok=False)
run("mode 5, slow wake-up (20 us)", ON, OFF, 20, MODE5, USB_HEAVY)
run("RGB555, USB heavy", ON, OFF, 5, RGB555, USB_HEAVY)
run("mode 6 (34 us, core0 alone is enough)", ON, OFF, 5, (34.0, 39.0), USB_HEAVY)
run("heavy 104 us a pair, USB heavy", ON, OFF, 5, HEAVY, USB_HEAVY)
run("120 us a pair (both cores just enough)", ON, OFF, 5, (120.0, 125.0), USB_LIGHT)
# 比べ: いまの形（core1 がいつも描く・core0 は USB に止められる）でのモード 5 の core1 の割合
print("-- for comparison: helper always on (on=29)")
run("mode 5, helper always on", 29, 30, 0, MODE5, USB_LIGHT)
print("pairs (rtos): %s" % ("OK" if not fails else "NG"))
sys.exit(1 if fails else 0)
