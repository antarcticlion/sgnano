#!/usr/bin/env python3
# 画面の仕組みのパイプライン化（2026-10-18、積み残し 46）の模擬。PSRAM の FB からリングのスロットへの取得を core0 の専用の処理（1 本の DMA、
# 取り終えた知らせの割り込みが次を続ける）に任せ、ワーカー（core0 の描画のループ・core1 の手伝い）は取得の済んだラインに重ねるだけにする。
#
# 取得の処理: 表示の順に 1 ラインずつ取る。取ってよいのは「フレームの開始が出ている」「表示中のライン d から ring_lead 先まで」のライン。
#   間に合わない（表示に追い越された）ラインは飛ばす。止まったら、ライン割り込み（毎ライン）が起こし直す
# ワーカー: ペアを取ったら（pairsched の取り合い）、ローレゾ（取得と無関係）を描き、y0 の取得を待って仕上げ、y1 の取得を待って仕上げる
#
# 確かめること:
#   (1) underrun が出ない（実測の重さで）
#   (2) 取得を終えたラインだけを仕上げる（取得の前に仕上げない）
#   (3) 取得の処理が、表示中のライン・表示用 DMA が持っているライン・まだ表示していないラインのスロットに書かない
#   (4) ワーカーの時間がどれだけ空くか（いまの形の実測と比べる）
#
#   使い方: python3 scripts/test_fetch_pipe.py [-v]
import sys
from pairsched import Sched, s32

LINE_US = 31.78
FRAMES = 20
verbose = "-v" in sys.argv
fails = 0


class Pipe(Sched):
    def __init__(s, t_fetch, t_lr, t_fin, helper_on=12, helper_off=20, **kw):
        super().__init__(may_reserve=(False, False), pair_us=(t_lr + 2 * t_fin, t_lr + 2 * t_fin), **kw)
        s.t_fetch, s.t_lr, s.t_fin = t_fetch, t_lr, t_fin
        s.fetched = {}                    # 絶対ライン -> 取り終えた時刻
        line0 = s.V_TOTAL
        for y in range(s.PRIME * 2): s.fetched[line0 + y] = 0.0   # render_prime（取得も済み）
        y = s.PRIME * 2
        s.fe = [0, y, line0 + y]          # 取得の次のライン: フレーム・y・絶対ライン
        s.fe_busy_until = None            # 取っているラインの終わる時刻（None = 止まっている）
        s.fe_line = None
        s.fe_writes = []                  # (slot, 絶対ライン, 書いた時刻)
        s.fe_skipped = 0
        s.early = 0                       # 取得の前に仕上げた（(2) の違反）
        s.helper_on, s.helper_off = helper_on, helper_off
        s.active = False
        s.busy_us = [0.0, 0.0]
        s.wait_us = [0.0, 0.0]
        s.stage = [None, None]            # ワーカーの段: (段, 時刻)
        s.fe_busy_total = 0.0

    def fe_next(s):
        s.fe[1] += 1; s.fe[2] += 1
        if s.fe[1] >= s.V_ACTIVE: s.fe[1] = 0; s.fe[2] += s.V_TOTAL - s.V_ACTIVE; s.fe[0] += 1

    def fe_try(s, d, t):                  # 取得の処理: 取れるなら次のラインを始める
        if s.fe_busy_until is not None: return
        for _ in range(s.V_TOTAL):
            f, y, a = s.fe
            if s32(f - s.start_seq) >= 0: return            # そのフレームの開始が出ていない
            if s32(a - (d + 2)) < 0: s.fe_skipped += 1; s.fe_next(); continue   # 間に合わない: 飛ばす
            if s32(a - d) > s.LEAD: return                  # 先へ行きすぎない
            s.fe_line = a; s.fe_busy_until = t + s.t_fetch
            s.fe_writes.append((y % s.RING, a))
            s.fe_next()
            return

    # ワーカー 1 つのペア: 段 0 = ローレゾ、段 1 = y0 の取得を待つ・仕上げ、段 2 = y1
    def advance(s, c, d, t, t_end):
        while s.cur[c] is not None and t < t_end:
            p = s.cur[c]
            st, ts = s.stage[c]
            if st == 0:
                t2 = ts + s.t_lr
                if t2 > t_end: return t_end
                s.stage[c] = (1, t2); t = t2; continue
            a = p.abs + (st - 1)
            fa = s.fetched.get(a)
            late = s32(a - (d + 2)) < 0
            if fa is None and not late:                     # 取得を待つ
                s.wait_us[c] += 0.5; t = ts + 0.5
                s.stage[c] = (st, t)
                if t >= t_end: return t_end
                continue
            start = max(ts, fa) if fa is not None else ts
            t2 = start + s.t_fin
            if t2 > t_end: return t_end
            if not late:
                if fa is None or fa > start: s.early += 1
                s.slot_ready[(p.y0 + st - 1) % s.RING] = a
            if st == 1: s.stage[c] = (2, t2); t = t2; continue
            s.drawn.append(p.abs); s.cur[c] = None; s.release(c); s.pairs_by[c] += 1
            s.busy_us[c] += t2 - s.started[c]
            if c == 0 or s.active:
                if s.take2(c, d, t2): continue
            return t2
        return t

    def take2(s, c, d, t):
        if s.take(c, d, t):
            s.stage[c] = (0, t); s.started[c] = t
            return True
        return False

    def run_line(s, d, stalled=()):
        t0 = d * s.line_us; t1 = t0 + s.line_us
        if not hasattr(s, 'started'): s.started = [0.0, 0.0]
        ready = s.earliest() - (d + 1)
        if not s.active and ready < s.helper_on: s.active = True
        elif s.active and ready >= s.helper_off and s.cur[1] is None: s.active = False
        s.fe_try(d, t0)                                     # ライン割り込みが起こす
        # 小さな刻みで時間を進める（取得の完了とワーカーの段を、起きた順に）
        t = t0
        while t < t1:
            tn = min(t + 0.5, t1)
            if s.fe_busy_until is not None and s.fe_busy_until <= tn:
                s.fetched[s.fe_line] = s.fe_busy_until; s.fe_busy_total += s.t_fetch
                tt = s.fe_busy_until; s.fe_busy_until = None; s.fe_try(d, tt)   # 取り終えた知らせの割り込みが次を続ける
            for c in (0, 1):
                if c == 1 and not s.active and s.cur[1] is None: continue
                if s.cur[c] is None: s.take2(c, d, t)
                s.advance(c, d, t, tn)
            t = tn

    def check_line(s, d):
        u, o, r = super().check_line(d)
        for (slot, a) in s.fe_writes:                       # (3): 表示中・保持中、まだ表示していない前の周のラインのスロットに書かない
            for busy in (d, d + 1):
                bl = busy % s.V_TOTAL
                if bl < s.V_ACTIVE and bl % s.RING == slot and busy != a: o += 1
            if s32(a - d) > s.RING - 1: o += 1
        s.fe_writes.clear()
        return u, o, r


def run(name, t_fetch, t_lr, t_fin, expect_ok=True):
    global fails
    s = Pipe(t_fetch, t_lr, t_fin)
    s.start_seq = 1 << 30
    under = over = 0; min_ready = 1 << 30
    d = s.V_TOTAL - 1
    for _ in range(s.V_TOTAL * FRAMES):
        d += 1
        s.run_line(d)
        u, o, r = s.check_line(d)
        under += u; over += o
        if r is not None: min_ready = min(min_ready, r)
    total = s.V_TOTAL * FRAMES * LINE_US
    ok = (under == 0 and over == 0 and s.early == 0) == expect_ok
    if not ok: fails += 1
    pairs = s.pairs_by[0] + s.pairs_by[1]
    print("%-46s %s underrun=%d overwrite=%d early=%d min_ready=%d  core0 busy %.0f%%  core1 renders %.0f%%  fetch DMA %.0f%%  pair %.0f us"
          % (name, "OK" if ok else "NG", under, over, s.early, min_ready, 100 * s.busy_us[0] / total, 100 * s.busy_us[1] / total,
             100 * s.fe_busy_total / total, (s.busy_us[0] + s.busy_us[1]) / pairs if pairs else 0))


# 実測（2026-10-18）から: 取得の時間（1 ライン）、ローレゾ（ペアに 1 回）、1 ラインの仕上げ（CLUT の展開・ローレゾ・テキスト）
run("RGB555 filer (fetch 19, finish 9)", 19.0, 0.0, 9.0)
run("Ruby mode 3 CLUT8+lowres (fetch 12, lr 40, finish 17)", 12.0, 40.0, 17.0)
run("Ruby mode 4 CLUT4+lowres (fetch 6, lr 45, finish 22)", 6.0, 45.0, 22.0)
run("heavy CLUT8+lowres 110 us of work a pair", 12.0, 60.0, 25.0)
run("RGB555 slow fetch (25 us a line)", 25.0, 0.0, 9.0)
run("fetch slower than the display (34 us a line)", 34.0, 0.0, 9.0, expect_ok=False)   # 1 ライン 31.8µs より遅い取得は追いつかない
print("fetch pipe: %s" % ("OK" if not fails else "NG"))
sys.exit(1 if fails else 0)
