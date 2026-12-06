#!/usr/bin/env python3
# src/video/render.c のペアの取り合い（2026-10-16）を、C と同じ式で再現する部品。test_pairs.py・test_frame.py が使う。
#
# ワーカー（core0・core1）が共有の「次のペア」をロックの中で 1 つずつ取る。表示に間に合わないペアは飛ばし、ring_lead より先は取らない。
# 予約してよいワーカー（core1）は、ペアを描いたあと（手順5）次のペアを予約してその先頭ラインを先読みする。
# フレーム f が描き終わった = 共有の次のペアが f より後のフレームで、どのワーカーも f 以前のペアを持っていない。
# 時間の流れ: 1 ペアを描くのに pair_us[c] µs かかる（描いている間はそのペアを持つ）。ワーカーは、ラインの頭（ライン割り込みが起こす）と、
# ペアを描き終えた直後に次を取る。完成（2 ライン）と予約（先読み）は描き終えた時点で行う。止まっているワーカーは、描いているペアも
# 予約したペアも持ったまま、その間だけ描き終わりが遅れる。

def s32(x):
    x &= 0xFFFFFFFF
    return x - (1 << 32) if x & 0x80000000 else x


class Pair:
    __slots__ = ('f', 'k', 'y0', 'abs')

    def __init__(s, f, k, y0, a): s.f, s.k, s.y0, s.abs = f, k, y0, a

    def copy(s): return Pair(s.f, s.k, s.y0, s.abs)


class Sched:
    def __init__(s, v_active=480, v_total=525, ring=32, lead=28, workers=2, may_reserve=(False, True),
                 pair_us=(75.0, 77.0), line_us=31.78):
        s.V_ACTIVE, s.V_TOTAL, s.RING, s.LEAD = v_active, v_total, ring, lead
        s.PAIRS, s.PRIME = v_active // 2, lead // 2
        s.W = workers
        s.may_reserve = list(may_reserve) + [True] * (workers - len(may_reserve))
        s.slot_ready = [None] * ring
        s.writes = []                     # (slot, line_abs or None = 取得 DMA)
        s.drawn = []                      # 描いたペアの絶対ライン（同じペアを 2 回描かないことの確かめ。描き終えた順なので前後してよい）
        s.claimed = []                    # 取ったペアの絶対ライン（取った順）
        s.pairs_by = [0] * workers
        s.start_seq = 1                   # video_start_seq（test_pairs は進め続ける）
        line0 = v_total
        for y in range(s.PRIME * 2): s.slot_ready[y % ring] = line0 + y   # render_prime
        y = s.PRIME * 2
        s.sh = Pair(0, s.PRIME, y, line0 + y)
        s.busy = [None] * workers         # 持っているペアのいちばん前（Pair の写し）
        s.res = [None] * workers          # 予約したペア
        s.timeouts = 0
        s.late_lines = 0                  # 書かずに捨てたライン
        s.pair_us = list(pair_us) + [pair_us[-1]] * (workers - len(pair_us))
        s.line_us = line_us
        s.cur = [None] * workers          # 描いているペア
        s.finish = [0.0] * workers        # 描き終わる時刻（µs）

    def pair_next(s, p):
        p.k += 1; p.y0 += 2; p.abs += 2
        if p.k >= s.PAIRS:
            p.k = 0; p.y0 = 0; p.abs += s.V_TOTAL - s.V_ACTIVE; p.f += 1

    def claim(s, c, d, held):            # claim_locked
        guard = s.PAIRS + 4
        while True:
            if s32(s.sh.f - s.start_seq) >= 0: return None
            if s32(s.sh.abs - (d + 2)) >= 0: break
            guard -= 1
            if guard < 0: s.timeouts += 1; return None
            s.pair_next(s.sh)
        if s32((s.sh.abs + 1) - d) > s.LEAD: return None
        out = s.sh.copy()
        s.claimed.append(out.abs)         # 取った順（共有の次のペアは前へしか進まないので、表示の順になっていること）
        if not held: s.busy[c] = out.copy()
        s.pair_next(s.sh)
        return out

    def release(s, c):
        s.busy[c] = s.res[c].copy() if s.res[c] is not None else None

    def render_pair(s, c, p, d):
        for j in (0, 1):
            slot = (p.y0 + j) % s.RING
            line_abs = p.abs + j
            # 表示に追い越された（d+2 より前）、またはスロットに未来のラインが書かれている: 書かない（too_late）
            if s32(line_abs - (d + 2)) < 0 or (s.slot_ready[slot] is not None and s32(s.slot_ready[slot] - line_abs) > 0):
                s.late_lines += 1
                continue
            s.writes.append((slot, line_abs))
            s.slot_ready[slot] = line_abs
        s.drawn.append(p.abs)
        if s.may_reserve[c] and s.res[c] is None:      # 手順5: 次のペアを予約して先頭ラインを先読み
            r = s.claim(c, d, True)
            if r is not None:
                s.res[c] = r
                s.writes.append((r.y0 % s.RING, None))

    def take(s, c, d, t):                # render_step の前半: 予約したペアか、共有の次のペアを取って描き始める
        while True:
            if s.res[c] is not None:
                p = s.res[c]; s.res[c] = None
                if s32(p.abs - (d + 2)) < 0:             # 間に合わなくなった: 放す
                    s.release(c)
                    continue
            else:
                p = s.claim(c, d, False)
                if p is None: return False
            s.cur[c] = p
            s.finish[c] = t + s.pair_us[c]
            return True

    def complete(s, c, d):               # render_step の後半: 描き終えた
        s.render_pair(c, s.cur[c], d)
        s.cur[c] = None
        s.release(c)
        s.pairs_by[c] += 1

    def frame_done(s, f):                # render_frame_done
        n = s.sh.f
        for b in s.busy:
            if b is not None and s32(b.f - n) < 0: n = b.f
        return s32(n - f) > 0

    def earliest(s):                     # render_earliest_abs
        a = s.sh.abs
        for b in s.busy:
            if b is not None and s32(b.abs - a) < 0: a = b.abs
        return a

    def run_line(s, d, stalled=()):
        """1 ライン分の時間を進める（ライン d の頭から次のラインの頭まで）。stalled のワーカーはこのラインの間止まっている"""
        t0 = d * s.line_us
        t1 = t0 + s.line_us
        for c in range(s.W):
            if c in stalled:
                if s.cur[c] is not None: s.finish[c] += s.line_us   # 描いている途中で止まった: その分遅れる
                continue
            if s.cur[c] is None: s.take(c, d, t0)                     # ラインの頭で起こされる
        while True:                                                   # このラインの中で描き終わるもの（早い順）
            cs = [c for c in range(s.W) if c not in stalled and s.cur[c] is not None and s.finish[c] < t1]
            if not cs: break
            c = min(cs, key=lambda k: s.finish[k])
            t = s.finish[c]
            s.complete(c, d)
            s.take(c, d, t)                                           # 描き終えた直後に次を取る

    def check_line(s, d):
        """表示側の確かめ: (underrun, overwrite, ready)。ready = 表示の次のラインから見た余裕（表示しないラインなら None）"""
        line = d % s.V_TOTAL
        nxt = 0 if line == s.V_TOTAL - 1 else line + 1
        under = over = 0
        ready = None
        if nxt < s.V_ACTIVE:
            ready = max(0, s.earliest() - (d + 1))
            if s.slot_ready[nxt % s.RING] != d + 1: under = 1
        for (slot, a) in s.writes:
            for busy in (d, d + 1):
                bl = busy % s.V_TOTAL
                if bl < s.V_ACTIVE and bl % s.RING == slot: over += 1
        s.writes.clear()
        return under, over, ready
