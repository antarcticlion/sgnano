#!/usr/bin/env python3
# src/video/render.c のペアの取り合い（2026-10-16。以前は core0 = 偶数ペア・core1 = 奇数ペアの決め打ち）を、C と同じ式で
# 再現して不変条件を確認する（スケジューラは scripts/pairsched.py）。
#
#   使い方: python3 scripts/test_pairs.py
#
# 確認する不変条件:
#   (1) 表示するラインが、表示される時点で完成している（= underrun が出ない）
#   (2) 表示中のライン・表示用DMAが保持中のラインのスロットへ書き込まない（取得 DMA の先読みも）
#   (3) 同じペアを 2 回描かない、ペアは表示の順に取られる（描き終わる順は前後してよい）、重いときは両方のワーカーが描く
#   (4) 片方のワーカーが止まっても、もう片方が代わりに描く（歯抜けにならない）。止まったワーカーが予約していたペア（core1 だけが
#       予約する）は持ったままなので、それだけは間に合わないことがある（1 ペア = 2 ライン）
import sys
from pairsched import Sched

FRAMES = 30
fails = 0


def run(name, stall_worker=None, stall_lines=0, stall_at=2000, expect_max_under=0, pair_us=(75.0, 77.0), both=False):
    global fails
    s = Sched(pair_us=pair_us)
    s.start_seq = 1 << 30                  # 開始はいつも出ている（フレームの進め方は test_frame.py）
    under = over = 0
    min_ready = 0x7FFFFFFF
    d = s.V_TOTAL - 1
    for step in range(s.V_TOTAL * FRAMES):
        d += 1
        stalled = (stall_worker,) if stall_worker is not None and stall_at <= step < stall_at + stall_lines else ()
        s.run_line(d, stalled)
        u, o, r = s.check_line(d)
        under += u; over += o
        if r is not None: min_ready = min(min_ready, r)
    dup = len(s.drawn) - len(set(s.drawn))
    order = sum(1 for i in range(1, len(s.claimed)) if s.claimed[i] <= s.claimed[i - 1])
    ok = under <= expect_max_under and not over and not dup and not order and (all(s.pairs_by) or not both)
    if not ok: fails += 1
    print("%-36s %s underrun=%d overwrite=%d twice=%d out_of_order=%d min_ready=%d pairs by worker=%s"
          % (name, "OK" if ok else "NG", under, over, dup, order, min_ready, s.pairs_by))


# 1 ペアの時間は実測のモード5（75/77µs、2026-10-04）。1 ライン 31.78µs なので、1 つのワーカーだけでは 2 ラインに 63.6µs で足りない
run("both workers, 75/77 us a pair", both=True)
run("both workers, 120/120 us a pair", pair_us=(120.0, 120.0), both=True)   # 片方だけでは 2 ライン分の時間の倍。2 つで足りる
# 片方が止まる（軽いとき 50µs は 1 つのワーカーで足りるので、もう片方がほとんど取らないこともある）。止まったワーカーが描いていたペア（と core1 の予約）は持ったままなので、それだけ（最大 2 ペア = 4 ライン）は間に合わないことがある
for n in (10, 100, 600):
    run("core1 stops for %d lines (50 us)" % n, 1, n, expect_max_under=4, pair_us=(50.0, 50.0))
    run("core0 stops for %d lines (50 us)" % n, 0, n, expect_max_under=2, pair_us=(50.0, 50.0))
# 重いとき（75/77µs）に片方が 100 ライン止まる: もう片方だけでは追いつかないが、ring_lead の先行の分は持ちこたえる
run("core1 stops for 100 lines (75 us)", 1, 100, expect_max_under=4)
run("core0 stops for 100 lines (75 us)", 0, 100, expect_max_under=2)
print("pairs: %s" % ("OK" if not fails else "NG"))
sys.exit(1 if fails else 0)
