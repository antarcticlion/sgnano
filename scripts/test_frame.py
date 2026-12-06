#!/usr/bin/env python3
# src/video/video.c のフレーム進行（描画終了 -> アプリ時間 -> 開始、期限つき）を
# src/video/render.c のペアの取り合い（scripts/pairsched.py）と合わせて再現し、不変条件を確認する。
#
#   使い方: python3 scripts/test_frame.py [アプリ時間の長さ(ライン)] [フレーム数]
#
# 確認する不変条件:
#   (1) 表示するラインが、表示される時点で完成している（= underrun が出ない）
#   (2) 表示中・表示用DMAが保持中のラインのスロットへ書き込まない
#   (3) 開始が止まらない（start_seq が毎フレーム進む = デッドロックしない）
#   (4) アプリが応答しなくても、期限で強制開始されて表示が続く
#   (5) アプリ時間が期限を越えるときだけ late_start が数えられる
#   (6) 1 フレームだけ描画が期限に終わらずライン 0 を越えても、次のフレームから戻る（2026-10-09。1 フレーム遅れのまま固定され、
#       毎ライン underrun が続いた不具合の再現。ライン 0 で past_deadline を下ろしていた）
import sys

V_ACTIVE, V_TOTAL, RING, LEAD = 480, 525, 32, 28
PAIRS = V_ACTIVE // 2
PRIME = LEAD // 2
DEADLINE = 500

APP_LINES = int(sys.argv[1]) if len(sys.argv) > 1 else 10   # アプリが書き換えに使うライン数
FRAMES    = int(sys.argv[2]) if len(sys.argv) > 2 else 30
OLD_LINE0 = False       # True: ライン 0 で past_deadline を必ず下ろす（2026-10-09 より前の video.c）
NO_RESYNC = False       # True: 開始のとき、表示し終えたフレームを飛ばさない（2026-10-09 の 2 つ目の直しより前）
OLD_LATE = False        # True: 表示中のフレームの分の開始（遅れた開始）でも start_issued を立てる（2026-10-09 の 3 つ目の直しより前）


from pairsched import Sched, s32


class Sim:
    def __init__(s):
        s.sch = Sched()                    # ペアの取り合い（render.c）
        s.start_issued = False
        s.past_deadline = False
        s.done_seen = False
        s.carried = False
        s.late_start = s.late_render = 0
        s.underrun = s.overwrite = 0
        s.min_ready = 0x7FFFFFFF
        s.start_seq_at_frame = []
        s.d = V_TOTAL - 1

    @property
    def start_seq(s): return s.sch.start_seq

    @start_seq.setter
    def start_seq(s, v): s.sch.start_seq = v

    # ---- video.c ----
    def render_done(s):
        return s.sch.frame_done(s.start_seq - 1)

    def issue_start(s):
        s.start_issued = True
        s.past_deadline = False
        s.done_seen = False
        s.start_seq += 1
        # 描画が次に始めるフレームの先頭（共有の次のペアの絶対ライン）が、もう表示し終えたフレームなら、その分だけ開始を進めて
        # 丸ごと飛ばさせる（video.c の issue_start と同じ）
        if not NO_RESYNC:
            a = s.sch.sh.abs
            frame0 = s.d - s.d % V_TOTAL
            while a + V_TOTAL - frame0 <= 0:
                a += V_TOTAL; s.start_seq += 1
            # 表示中のフレームの分（遅れた開始）なら、このフレームの開始の枠を使わない（窓で次のフレームの開始も出す）
            if not OLD_LATE and a - frame0 <= 0: s.start_issued = False

    def line_tick(s, line):
        if line == 0:
            if s.start_issued or OLD_LINE0: s.past_deadline = False   # 開始が出ていなければ残す（video.c と同じ）
            elif s.past_deadline: s.carried = True
            s.start_issued = False
        done = s.render_done()
        if done and not s.done_seen:
            s.done_seen = True
        if s.start_issued:
            return
        if line == DEADLINE:
            if done:
                s.issue_start(); s.late_start += 1
            else:
                s.late_render += 1; s.past_deadline = True
        elif s.past_deadline and done:
            s.issue_start()
            if s.carried: s.carried = False; s.start_issued = False   # 表示中のフレームの分。窓で次の開始も出す

    def run(s, frames, app_lines, app_alive=True, stall_window=None, stall_frames=None, rogue_start=None, stall_workers=(0, 1)):
        app_timer = None                             # None = 描画終了待ち
        for _ in range(V_TOTAL * frames):
            s.d += 1
            line = s.d % V_TOTAL
            if line == 0:
                s.start_seq_at_frame.append(s.start_seq)
            s.line_tick(line)
            # stall_window: 描画がその表示ライン範囲で動けない（late_render の経路を通す試験）。2026-10-16 からペアを取り合うので、
            # 片方のワーカーが止まっても、もう片方が描く。描画そのものが止まる場面は、両方のワーカーを止めて表す
            stalled = stall_window is not None and (
                (stall_window[0] <= line < stall_window[1] and (stall_frames is None or s.d // V_TOTAL in stall_frames)) or
                (len(stall_window) > 2 and stall_window[2] <= s.d < stall_window[3]))   # 絶対ラインの範囲（フレームをまたぐ）
            s.sch.run_line(s.d, stall_workers if stalled else ())
            # アプリが表示の途中で 1 回だけ開始を出す（video_wait_render_done の上限で諦めたときなど）
            if rogue_start is not None and s.d == rogue_start and s.render_done() and not s.start_issued: s.issue_start()
            # アプリ: 描画終了を待ち、表示ラインがアプリ時間の窓（V_ACTIVE - LEAD から期限まで）に入ってから書き換え、
            # 終わったら開始を出す（video_wait_render_done と同じ）
            if app_alive:
                if app_timer is None:
                    if s.render_done() and V_ACTIVE - LEAD <= line < DEADLINE: app_timer = app_lines
                else:
                    app_timer -= 1
                    if app_timer <= 0:
                        if not s.start_issued: s.issue_start()
                        app_timer = None
            # 表示側の確認
            u, o, r = s.sch.check_line(s.d)
            s.underrun += u; s.overwrite += o
            if r is not None: s.min_ready = min(s.min_ready, r)


def report(name, s, frames):
    steps = s.start_seq_at_frame
    stuck = sum(1 for i in range(1, len(steps)) if steps[i] == steps[i - 1])
    print("%-34s underrun=%-6d overwrite=%d min_ready=%-3d late_start=%-4d late_render=%-4d "
          "start_seq=%d/%d frames stalled=%d late_lines=%d"
          % (name, s.underrun, s.overwrite, s.min_ready, s.late_start, s.late_render,
             s.start_seq, frames, stuck, s.sch.late_lines))
    return s


print("deadline=line %d, app time=%d lines\n" % (DEADLINE, APP_LINES))
for n in (2, 10, 40, 49, 60, 200):
    s = Sim(); s.run(FRAMES, n)
    report("app time %3d lines" % n, s, FRAMES)
s = Sim(); s.run(FRAMES, 0, app_alive=False)
report("app never responds", s, FRAMES)
# 期限の時点で描画が終わっていない場合（late_render -> 終わった時点で自動開始）。両方のワーカーが止まる
for w in ((470, 505), (470, 520), (400, 524)):
    s = Sim(); s.run(FRAMES, APP_LINES, stall_window=w)
    report("rendering stalled on lines %d-%d" % w, s, FRAMES)
# 片方（core1）だけが止まる: もう片方が代わりに描くので、late_render も underrun も（止まったワーカーが持っていたペアのほかは）出ない（2026-10-16）
# 片方（core1）だけが毎フレーム 400〜524 ラインで止まる。1 ペア 75µs のワーカー 1 つでは追いつかないので歯抜けは出るが、
# 決め打ち（以前の core0 = 偶数・core1 = 奇数）のときの約 840 よりずっと少ないこと
s = Sim(); s.run(FRAMES, APP_LINES, stall_window=(400, 524), stall_workers=(1,))
report("only core1 stalled on lines 400-524", s, FRAMES)
fails_extra = 1 if s.underrun > 400 or s.overwrite else 0
# 片方だけが 1 フレーム（5 番）124 ライン止まる: 止まったワーカーが持っていたペアと、もう片方だけでは追いつかない分（1 ペア 75µs）のほかは
# 歯抜けにならない（決め打ちなら約 28）
s = Sim(); s.run(FRAMES, APP_LINES, stall_window=(400, 524), stall_frames={5}, stall_workers=(1,))
report("only core1 stalled once on 400-524", s, FRAMES)
if s.underrun >= 20 or s.overwrite: fails_extra = 1

# (6) 1 フレーム（5 番）だけ、描画が期限の前からライン 0 を越えて止まる。そのあとは戻ること
fails = fails_extra
for old in (True, False):
    OLD_LINE0 = old
    s = Sim(); s.run(FRAMES, APP_LINES, stall_window=(400, V_TOTAL), stall_frames={5})
    s2 = Sim(); s2.run(FRAMES, APP_LINES, stall_window=(0, 30), stall_frames={6})
    name = "one frame stalled past line 0 (%s)" % ("old: line 0 clears past_deadline" if old else "fixed")
    report(name, s, FRAMES)
    # 止まったフレームとその次の分（2 フレーム）を超える underrun は「固定された」
    ok = s.underrun < 2 * V_ACTIVE and not s.overwrite
    print("  -> %s" % ("recovers" if ok else "STUCK one frame behind (or overwrote)"))
    if not old and not ok: fails += 1
OLD_LINE0 = False
# (7) 描画が 2 フレーム以上止まる（絶対ライン 5 フレーム目の途中から 2.5 フレーム）。そのあとは戻ること
for nr in (True, False):
    NO_RESYNC = nr
    s = Sim(); s.run(FRAMES, APP_LINES, stall_window=(0, 0, 5 * V_TOTAL + 300, 8 * V_TOTAL))
    name = "stalled 2.5 frames (%s)" % ("old: no resync" if nr else "fixed")
    report(name, s, FRAMES)
    ok = s.underrun < 5 * V_ACTIVE and not s.overwrite
    print("  -> %s" % ("recovers" if ok else "STUCK behind"))
    if not nr and not ok: fails += 1
NO_RESYNC = False
# (8) アプリが表示の途中（6 フレーム目のライン 100）で 1 回だけ開始を出す（上限で諦めた待ちのあと）。そのあとは戻ること
for ol in (True, False):
    OLD_LATE = ol
    s = Sim(); s.run(FRAMES, APP_LINES, rogue_start=6 * V_TOTAL + 100)
    name = "a start in the middle of a frame (%s)" % ("old" if ol else "fixed")
    report(name, s, FRAMES)
    ok = s.underrun < 2 * V_ACTIVE
    print("  -> %s" % ("recovers" if ok else "STUCK behind"))
    if not ol and not ok: fails += 1
OLD_LATE = False
# (9) 描画の止まりが次のフレームの期限を越えて終わる（5 フレーム目のライン 300 から 6 フレーム目のライン 505 まで）
for ol in (True, False):
    OLD_LATE = ol
    s = Sim(); s.run(FRAMES, APP_LINES, stall_window=(0, 0, 5 * V_TOTAL + 300, 6 * V_TOTAL + 505))
    name = "stalled past the next deadline (%s)" % ("old" if ol else "fixed")
    report(name, s, FRAMES)
    ok = s.underrun < 3 * V_ACTIVE and not s.overwrite
    print("  -> %s" % ("recovers" if ok else "STUCK behind"))
    if not ol and not ok: fails += 1
OLD_LATE = False
print("frame: %s" % ("OK" if not fails else "NG"))
sys.exit(1 if fails else 0)
