#!/usr/bin/env python3
"""計測アプリ（cpubench）の負荷に使う曲を作る（2026-11-20、ユーザー指示: オリジナル。いまは YM2151 + C352、sgnano で公開するのは伴奏だけ）。

曲: 「Skyward Pulse」。BPM 150・F メジャー・28 小節（約 45 秒）をくり返す。80 年代のアーケードの縦シューティングの 1 面のような
軽快なポップロックの方向性で、コード進行はシティポップ寄り（メジャー 7th・セカンダリードミナント・IVmaj7 -> III7 -> vi など）。
メロディ・伴奏・ドラムの並びはこの台本で書き起こしたもの。

  YM2151（8 声）: ch0 FM のスラップベース / ch1・ch2 リード（2 声を少しずらして重ねる） / ch3〜5 エレピ風のコードのスタブ /
                  ch6 サビの 16 分のアルペジオ（ベル） / ch7 B のパッド
  C352: ドラム（21 版から。以前は SegaPCM）。変換用のサウンドフォント（MuseScore_General、MIT）のキット 16（Power）と 808 のスネアを smf2vgm.py で置く

段取り: ドラムだけの MIDI を作って `smf2vgm.py --chip c352`（--pcm で替えられる）で PCM の VGM にし、ここで作る YM2151 の書き込みと時刻で混ぜる。

使い方:
  python3 scripts/make_bench_song.py [out.vgz] [--sf2 path]
既定の出力は resources/bench/skyward_pulse.vgz と、同じ曲の SMF（format 1、GM の音色）の resources/bench/skyward_pulse.mid
"""
import argparse
import gzip
import math
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

RATE = 44100
BPM = 150
S16 = RATE * 60 // BPM // 4          # 16 分音符 1 つの標本数（150 なら 4410 ちょうど）
assert S16 * 4 * BPM == RATE * 60
BAR = 16 * S16
YM_CLOCK = 3579545
SEGAPCM_CLOCK = 4000000

# ---------------------------------------------------------------- 音名とコード
NOTE = {'C': 0, 'D': 2, 'E': 4, 'F': 5, 'G': 7, 'A': 9, 'B': 11}


def n(s):
    """'A5' / 'C#6' / 'Bb4' -> MIDI の番号（C4 = 60）"""
    v = NOTE[s[0]]
    i = 1
    while s[i] in '#b':
        v += 1 if s[i] == '#' else -1
        i += 1
    return v + 12 * (int(s[i:]) + 1)


CHORD = {  # 根音からの音程（ベースの音を除いた上の声に使う）
    'maj7': (4, 7, 11), '7': (4, 10, 14), 'm7': (3, 7, 10), 'm7b5': (3, 6, 10), '7sus4': (5, 10, 14),
    'm6': (3, 7, 9), '9': (4, 10, 14), '6/9': (4, 9, 14), 'maj': (4, 7, 12),
}


def chord(sym):
    """'Bbmaj7' / 'C/Bb' / 'Dm7/C' -> (ベースの音の pitch class, 根音の pitch class, 音程)"""
    bass = None
    if '/' in sym and not sym.endswith('6/9'):
        sym, b = sym.split('/')
        bass = NOTE[b[0]] + (1 if b[1:2] == '#' else -1 if b[1:2] == 'b' else 0)
    root = NOTE[sym[0]]
    i = 1
    if sym[1:2] in ('#', 'b'):
        root += 1 if sym[1] == '#' else -1
        i = 2
    q = sym[i:] or 'maj'
    return (root if bass is None else bass) % 12, root % 12, CHORD[q]


# ---------------------------------------------------------------- 曲（小節ごと: コード [(拍, コード)] と旋律 [(16 分の位置, 長さ, 音)]）
# 旋律は 1 小節 16 マス。音は n('A5') など
def bar(chords, mel):
    return {'chords': chords, 'mel': [(a, b, n(c)) for a, b, c in mel]}


# 【15 版】メロディを書き直した（ユーザー指示: メロディは A から。ジャズの女性シンガーのような歌い方の方向性 = しっとりした所は
# やさしく、パワフルな所は力強い長い音。A はささやくように、B はメロディアスに甘く、サビは力強く、C はエモく）。
# B とサビは 16 小節（コードは 8 小節を 2 回）。旋律はどれもこの台本の書き起こし。強さは LEAD_VEL（セクションごと）
LEAD_VEL = {'A': 0.6, 'B': 0.8, 'chorus': 1.0, 'C': 0.9}
# 【28 版、2026-11-20 ユーザー判断】AI が書いたメロディのデータは外した（sgnano で公開するのは伴奏だけ。歌の詞とメロディは人間が
# 別に作る）。各小節の 2 つ目の引数（旋律）は空。外す前の旋律は、比べる元としてリポジトリの外に保存した（provenance/CONTRIBUTION.md）
INTRO = [   # イントロ: リードは無し（メロディは A から）
    bar([(0, 'Bbmaj7')], []),
    bar([(0, 'C/Bb')], []),
    bar([(0, 'Am7')], []),
    bar([(0, 'D')], []),              # 30 版（ユーザーの手直し）: Gm7 / C7 -> D
]
SEC_A = [
    bar([(0, 'Fmaj7')], []),
    bar([(0, 'Em7b5'), (8, 'A7')], []),
    bar([(0, 'Dm7')], []),
    bar([(0, 'Cm7'), (8, 'F7')], []),
    bar([(0, 'Bbmaj7')], []),
    bar([(0, 'Bbm6'), (8, 'Eb9')], []),
    bar([(0, 'Am7'), (8, 'D7')], []),
    bar([(0, 'Gm7'), (8, 'C7sus4')], []),
]
SEC_B = [
    bar([(0, 'Bbmaj7')], []),
    bar([(0, 'A7')], []),
    bar([(0, 'Dm7')], []),
    bar([(0, 'Dm7/C')], []),
    bar([(0, 'Gm7')], []),
    bar([(0, 'C7')], []),
    bar([(0, 'Fmaj7')], []),
    bar([(0, 'Fm7/D')], []),          # 30 版（ユーザーの手直し）: 1 回目の Fm7/C のベースを D に
    bar([(0, 'Bbmaj7')], []),
    bar([(0, 'A7')], []),
    bar([(0, 'Dm7')], []),
    bar([(0, 'Dm7/C')], []),
    bar([(0, 'Gm7')], []),
    bar([(0, 'C7')], []),
    bar([(0, 'Fmaj7')], []),
    bar([(0, 'Fm7/C')], []),
]
SEC_C = [
    bar([(0, 'Bbmaj7'), (8, 'C/Bb')], []),
    bar([(0, 'Am7'), (8, 'Dm7')], []),
    bar([(0, 'Gm7'), (8, 'C7')], []),
    bar([(0, 'Fmaj7'), (8, 'F7')], []),
    bar([(0, 'Bbmaj7')], []),      # 30 版（ユーザーの手直し）: 後半の C/Bb をやめた（1 回目の頭の小節は C/Bb のまま）
    bar([(0, 'Am7'), (8, 'D7')], []),
    bar([(0, 'Gm7'), (8, 'C7sus4')], []),
    bar([(0, 'F6/9'), (12, 'C7')], []),
    bar([(0, 'Bbmaj7')], []),      # 30 版（ユーザーの手直し）: 後半の C/Bb をやめた（1 回目の頭の小節は C/Bb のまま）
    bar([(0, 'Am7'), (8, 'Dm7')], []),
    bar([(0, 'Gm7'), (8, 'C7')], []),
    bar([(0, 'Fmaj7'), (8, 'F7')], []),
    bar([(0, 'Bbmaj7')], []),      # 30 版（ユーザーの手直し）: 後半の C/Bb をやめた（1 回目の頭の小節は C/Bb のまま）
    bar([(0, 'Am7'), (8, 'D7')], []),
    bar([(0, 'Gm7'), (8, 'C7sus4')], []),
    bar([(0, 'F6/9'), (12, 'C7')], []),
]
# 【2026-11-20 3 版】イントロを倍に（ユーザー指示）: 頭に「タメ」の 4 小節（イントロと同じコード、旋律なし。おとなしい 4 つ打ちと
# エレピのコード・薄いパッドで、ゆっくり盛り上げ始める）
BUILD = [bar([(0, 'Bbmaj7')], []), bar([(0, 'C/Bb')], []), bar([(0, 'Am7')], []), bar([(0, 'D'), (12, 'D/C')], [])]   # 30 版: 4 小節目は D（4 拍目のフィルのベースは C のまま）
# 【5 版】C メロとアウトロを足した。【6 版】C を 8 小節に。コードは 11〜13 版でユーザーのコード譜に合わせた。
# 【15 版】旋律をエモく書き直した: 前半はメジャー 7th へ上る大きな跳躍と、C7 で 3 度から下がって溜める。後半は Ab6・Bb6 まで上がり、
# 最後は A6 を伸ばしてサビへ
SEC_D = [
    bar([(0, 'Dbmaj7')], []),
    bar([(0, 'Ebmaj7')], []),
    bar([(0, 'C7/Bb')], []),          # 30 版（ユーザーの手直し）: C7 -> C7/Bb
    bar([(0, 'Fmaj7')], []),          # 30 版: C7 / C7sus4 -> Fmaj7
    bar([(0, 'Dbmaj7')], []),
    bar([(0, 'Ebmaj7')], []),
    bar([(0, 'C/F'), (8, 'C/G')], []),   # 30 版: Bbmaj7 / C7sus4 -> C/F / C/G
    bar([(0, 'Am7'), (8, 'Bbmaj7')], []),
]
OUTRO = INTRO[:3] + [bar([(0, 'Gm7'), (8, 'C7')], [])]       # アウトロの前半: イントロと同じ 4 小節（リードは無し。15 版）。
                                                              # 30 版: イントロの 4 小節目は D に手直ししたが、アウトロは元の Gm7 / C7 のまま
ENDING = [bar([(0, 'Bbmaj7')], []), bar([(0, 'C/Bb')], []),   # 後半（13 版）: 動きはそのまま、アウトロ全体でフェードアウト。リードは無し（15 版）
          bar([(0, 'Am7')], []), bar([(0, 'Fmaj7')], [])]
SECTIONS = [('build', BUILD), ('intro', INTRO), ('A', SEC_A), ('B', SEC_B), ('chorus', SEC_C), ('A', SEC_A), ('B', SEC_B),
            ('chorus', SEC_C), ('C', SEC_D), ('chorus', SEC_C), ('outro', OUTRO), ('ending', ENDING)]
SEC_NAME = {'build': 'Intro (build)', 'intro': 'Intro', 'A': 'A', 'B': 'B', 'chorus': 'Chorus', 'C': 'C', 'outro': 'Outro', 'ending': 'Outro (ending)'}


def fade_window(bars):
    """フェードアウトの区間（標本）: アウトロの頭から曲の終わりまで（13 版、ユーザー指示: ばーんと終わらずにフェードアウト）"""
    first = next((i for i, b in enumerate(bars) if b['sec'] == 'outro'), len(bars))
    return first * BAR, len(bars) * BAR


def fade_at(win, t):
    """時刻 t の音量の倍率（1 -> 0 に直線で）"""
    t0, t1 = win
    if t < t0:
        return 1.0
    return max(0.0, 1.0 - (t - t0) / float(t1 - t0))


def song_bars():
    out = []
    for name, bars in SECTIONS:
        for i, b in enumerate(bars):
            out.append(dict(b, sec=name, idx=i, last=i == len(bars) - 1))
    return out


def chord_at(b, step):
    cur = b['chords'][0][1]
    for s, c in b['chords']:
        if s <= step:
            cur = c
    return cur


# ---------------------------------------------------------------- YM2151
class YM:
    """YM2151 の書き込みを (時刻, レジスタ, 値) で集める"""
    SLOT = (0, 16, 8, 24)            # 演算子 M1, C1, M2, C2 のレジスタのずれ（並びは YM2151 の M1, M2, C1, C2 = 0, 8, 16, 24）

    def __init__(self):
        self.w = []
        self.patch = [None] * 8
        self.on = [False] * 8
        self.notes = []                  # (時刻, ch, 音, 長さ, 強さ, kf): 同じ曲の SMF を書くため（2026-11-20）
        self.fade = None                 # フェードアウトの区間（13 版）
        self.mute = set()                # 音を出さないチャンネル（音符は notes に残す。21 版）

    def wr(self, t, reg, val):
        self.w.append((t, reg & 0xFF, val & 0xFF))

    def set_patch(self, t, ch, p, pan=3):
        """p = 音色（ym2151_patches の形）"""
        self.patch[ch] = p
        write_patch(self.wr, t, ch, p, pan)

    CARRIERS = {0: (3,), 1: (3,), 2: (3,), 3: (3,), 4: (1, 3), 5: (1, 2, 3), 6: (1, 2, 3), 7: (0, 1, 2, 3)}

    def note(self, t, ch, midi, dur, vel=1.0, kf=0, pan=None, bright=0):
        """bright = 変調の演算子の TL をその音だけ下げる段（23 版: スラップのオクターブ上のプルを明るく目立たせる）"""
        """t から dur 標本だけ鳴らす。vel は 0..1（出力の演算子の TL に足す）。pan = 1 左 / 2 右 / 3 両方（None はそのまま）"""
        self.notes.append((t, ch, midi, dur, vel, kf, pan))
        if ch in self.mute:                                      # PCM で鳴らすパート（21 版: ベースは C352）: 音符だけ控える
            return
        p = self.patch[ch]
        if pan is not None:                                      # 0x20: bit6 = 左、bit7 = 右（ymfm の OPM と同じ）
            self.wr(t, 0x20 + ch, (pan << 6) | (p['fb'] << 3) | p['con'])
        # 音の高さ: 3.58MHz で A4 = 440Hz は KC の oct 4・A。C# から始まる 12 音に、飛び番の符号を振る
        m = midi - 61
        oct_ = 4 + m // 12
        code = (0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14)[m % 12]
        oct_ = max(0, min(7, oct_))
        att = int(round((1.0 - vel) * 24))                      # 強さ: 出力の演算子を最大 24 段（約 18dB）下げる
        att += CH_ATT.get(ch, 0) + YM_MASTER_ATT                 # パートごとの音量の釣り合い（20 版）と全体（21 版）
        if self.fade:                                            # フェードアウト（13 版）: 倍率を dB にして段（0.75dB）を足す
            f = max(fade_at(self.fade, t), 0.003)
            att += int(round(-20.0 * math.log10(f) / 0.75))
        for k in self.CARRIERS[p['con']]:
            self.wr(t, 0x60 + self.SLOT[k] + ch, min(127, p['ops'][k]['tl'] + att))
        if p.get('bright_ch'):                                   # 音ごとに明るさを変える音色: 変調の演算子の TL を毎回書く
            for k in range(4):
                if k not in self.CARRIERS[p['con']]:
                    b = bright if k in p.get('bright_ops', range(4)) else 0   # 深くする演算子（25 版: M2 だけにできる）
                    self.wr(t, 0x60 + self.SLOT[k] + ch, max(0, p['ops'][k]['tl'] - b))
        self.wr(t, 0x08, ch)                                     # 前の音を離す（同じ時刻に押し直す）
        self.wr(t, 0x28 + ch, (oct_ << 4) | code)
        self.wr(t, 0x30 + ch, (kf & 0x3F) << 2)
        self.wr(t, 0x08, 0x78 | ch)                              # 4 つの演算子を押す
        self.wr(t + max(1, dur), 0x08, ch)


# パートごとの音量の釣り合い（20 版、ユーザー指示: エレピとアルペジオが前に出すぎ、ドラムとベースが負けている）。
# 出力の演算子に足す段（1 段 = 0.75dB）。VGZ だけにかかる（SMF の強さは変えない）
CH_ATT = {3: 5, 4: 5, 5: 5, 6: 5}            # エレピ 3 声とアルペジオを約 3.75dB 下げる
YM_MASTER_ATT = 8                            # YM2151 全体を 8 段（6dB）下げる（21 版: C352 のドラムは音量をいっぱいにしても SegaPCM の版の
                                             # 0.52 倍なので、ほかを下げて釣り合いを前の版に合わせる）


from ym2151_patches import op, SLAP_BASS, FM_BASS, DX_BASS, LEAD, EPIANO, BELL, PAD, write_patch   # 音色はライブラリに（27 版）

BASS_PATCH = FM_BASS

# 30 版（2026-11-21、ユーザー指示）: ユーザーが SMF（resources/bench/skyward_pulse.mid）で手直しした小節の音。和音記号で表せる所は
# 上の SECTIONS の和音を書き替え、それでも台本の決まりから外れる所（小節の終わりの先取りをやめた・パッドの音の高さなど）だけを
# ここに持つ。鍵は (区間, 区間の中の小節)。B とサビは 2 周目・最後のサビにも同じ鍵で当たる（ユーザー指示: 1 周目の手直しに合わせる）。
# 音は (16 分の 1/120 を単位にした小節の頭からの位置, 長さ, 音, 強さ 1..127, パン 1 左 / 2 右 / None)。
# 作り方: python3 scripts/make_bench_song.py --edits-from <手直しした SMF>（下の _edits_from）。パートは bass / ep / arp / pad
from skyward_pulse_edits import EDITS

PART_CH = {'bass': (0,), 'ep': (3, 4, 5), 'arp': (6,), 'pad': (7,)}


def play_edit(ym, base, part, evs):
    """差し替えの音を鳴らす。エレピは同じ時刻の音を低い順に ch3〜5 へ。ベースの強さ 127 はオクターブ上のプル（明るく）"""
    groups = {}
    for tk, dk, m, v, pan in evs:
        groups.setdefault(tk, []).append((m, dk, v, pan))
    for tk in sorted(groups):
        t = base + int(round(tk * S16 / 120))
        for ch, (m, dk, v, pan) in zip(PART_CH[part] if part == 'ep' else PART_CH[part] * 8, sorted(groups[tk])):
            dur = int(round(dk * S16 / 120))
            ym.note(t, ch, m, dur, v / 127.0, pan=pan, bright=BASS_PULL_BRIGHT if part == 'bass' and v == 127 else 0)
BASS_PULL_BRIGHT = 2                         # オクターブ上のプルだけ変調を深くする（23 版で 6 段、26 版で 2 段: 聞き比べの C。ドラムと最もなじんだ）


def build_fm(bars, ym, lead=True):
    """lead = False でリードを鳴らさない（17 版: メロディを煮詰める間、伴奏だけの VGZ を作るため）"""
    t0 = 0
    ym.fade = fade_window(bars)
    # LFO（リードとパッドのビブラート）
    # LFO（8 版）: 0x83 = 歩幅 (16 + 3) << 8 = 4864 -> 4864 x 55930 Hz / 2^30 = 約 0.253 Hz（1 周 3.95 秒）。ymfm の OPM と同じ数え方
    # （歩幅 = (16 + 下 4 ビット) << 上 4 ビット、カウンタの 22〜29 ビットが LFO の位相）。LFO は 1 つなのでビブラート（PMD）は 0
    ym.wr(0, 0x18, 0x83)
    ym.wr(0, 0x19, 0x80 | 0)                         # PMD = 0（4 秒周期で音程が揺れると、音程のずれに聞こえる）
    ym.wr(0, 0x19, 0x00 | 100)                       # AMD = 100（リードの M2 の倍音のスイープの深さ）
    ym.wr(0, 0x1B, 2)                                # 三角波
    for ch, p, pan in ((0, BASS_PATCH, 3), (1, LEAD, 3), (2, LEAD, 3), (3, EPIANO, 2), (4, EPIANO, 3), (5, EPIANO, 1),
                       (6, BELL, 1), (7, PAD, 2)):
        ym.set_patch(0, ch, p, pan)
    for bi, b in enumerate(bars):
        base = t0 + bi * BAR
        sec = b['sec']
        ov = EDITS.get((sec, b['idx']), {})            # 30 版: ユーザーが SMF で手直しした小節（パートごとに音を差し替える）
        for part, evs in ov.items():
            play_edit(ym, base, part, evs)
        # ---- スラップベース: 16 分のパターン（R = 根音、O = オクターブ上のプル、x = ゴースト、- = 休み）
        bvel, ovel = 1.0, 1.0                          # 根音・ゴーストの強さ、オクターブ上のプルの強さ
        if sec == 'build':                             # タメ: ベースは無し。4 小節目の 4 拍目だけ軽いフィルでイントロへ（4 版、ユーザー指示）
            pat = '------------R-OO' if b['last'] else ''
            bvel, ovel = 0.7, 0.7
        elif sec == 'A':                               # A: おとなしめ（3 版）。裏拍のプルは少し強く（4 版、ユーザー指示）
            pat = 'R-O-R-O-R-O-ROOO' if b['last'] else 'R-O-R-O-R-O-R-O-'   # 22 版: 8 分の裏すべてにプル（ユーザー指示）
            bvel, ovel = 0.8, 1.0
        elif sec in ('intro', 'outro') and b['idx'] < 3:   # イントロの 1〜3 小節目はおとなしく（4 版）。アウトロの前半も同じ
            pat = 'R---R---R---R-O-'
        elif sec == 'C' and b['idx'] < 4:              # C の前半はおとなしく（6 版: 後半との差をつける）
            pat = 'R---R-O-R---R-O-'
        elif sec == 'C':                               # C の後半: 細かく強く、最後の小節は詰めて押し込む（6 版）
            pat = 'R-OROROROROROROO' if b['last'] else 'R-xO-R-OR-xO-RxO'
            if b.get('brk'):
                pat = pat[:b['brk']] + 'x' + '-' * (15 - b['brk'])   # ブレイク（9 版）: 3 拍目の頭は短い 1 発だけ
            bvel, ovel = 1.0, 1.0
        else:
            pat = 'R-xO-R-OR-xO-RxO'
            if b['last'] and sec == 'B':
                pat = 'R-xO-R-OR-OROROO'               # 区切りの小節は詰める
        for step, c in enumerate('' if 'bass' in ov else pat):
            if c == '-':
                continue
            bass_pc, root_pc, iv = chord(chord_at(b, step))
            low = 24 + ((bass_pc - 0) % 12)                 # C1..B1
            if low > 29:
                low -= 12                                   # F#0..F1（2026-11-20 2 版: ユーザーの指示で 1 オクターブ下げた）
            if c == 'R':
                ym.note(base + step * S16, 0, low, int(S16 * 1.6), 0.88 * bvel)   # 根音は少し控えてプルを目立たせる（23 版。以前は 0.95）
            elif c == 'O':
                ym.note(base + step * S16, 0, low + 12, int(S16 * 0.9), 1.0 * ovel, bright=BASS_PULL_BRIGHT)   # プルは明るく（23 版）
            else:
                ym.note(base + step * S16, 0, low, int(S16 * 0.35), 0.45 * bvel)
        # ---- リード（2 声を少しずらして重ねる）
        for a, d, m in (b['mel'] if lead else ()):
            t = base + a * S16
            ln = d * S16 - S16 // 4
            lv = LEAD_VEL.get(sec, 0.95)                 # セクションごとの歌い方の強さ（15 版）
            ym.note(t, 1, m, ln, lv)
            ym.note(t, 2, m, ln, lv * 0.85, kf=6)
        # ---- コードのスタブ（エレピ。食った刻み: 1 拍目の頭・2 拍目の裏・4 拍目の裏で次のコードを先取り）
        c_hot = sec == 'C' and b['idx'] >= 4            # C の後半（6 版）
        stabs = (0, 6, 10, 14) if sec in ('A', 'chorus', 'intro', 'outro', 'ending') or c_hot else (0, 8)
        if sec == 'build':
            stabs = (0, 6)                             # タメ（14 版、ユーザー指示）: 8 分 3 つぶん + 5 つぶんの長さで鳴らす（3 5 3 5 …）
        if b.get('brk'):
            stabs = tuple(st for st in stabs if st < b['brk']) + (b['brk'],)   # ブレイク（9 版）: 3 拍目の頭で 1 発、そのあと無し
        grow = 0.45 + 0.1 * b['idx']                   # タメ: 4 小節かけて少しずつ強く
        for step in (() if 'ep' in ov else stabs):
            look = step + 2 if step == 14 and bi + 1 < len(bars) and bars[bi + 1]['sec'] != 'build' else step
            if look >= 16:
                cb = bars[bi + 1]
                sym = chord_at(cb, 0)
            else:
                sym = chord_at(b, look)
            bass_pc, root_pc, iv = chord(sym)
            # 3 声を F4..E5 のあたりに寄せる
            notes = sorted(((root_pc + x) % 12) + 60 for x in iv)
            notes = [x if x >= 62 else x + 12 for x in notes]
            dur = S16 * (7 if sec == 'B' or (sec == 'C' and not c_hot) else 2)
            if sec == 'build':
                dur = S16 * (6 if step == 0 else 10) - S16 // 4   # 8 分 3 つぶん / 5 つぶん（次の和音の手前で少し切る）
            vel = grow if sec == 'build' else 0.95 if c_hot else 0.7 if sec in ('B', 'C') else 0.85

            for ch, m in zip((3, 4, 5), sorted(notes)):
                ym.note(base + step * S16, ch, m, dur, vel)
        # ---- サビの 16 分のアルペジオ（ベル）: 1 拍ごとに根音から上へ 4 つ上るだけ（3 版、ユーザー指示）。左右に交互に振る
        if sec == 'chorus' and not b['last'] and 'arp' not in ov:
            for step in range(16):
                bass_pc, root_pc, iv = chord(chord_at(b, step))
                run, p = [], 72 + root_pc                  # C5 から B5 の根音から上へ
                for k in range(4):
                    pc = root_pc if k == 0 else (root_pc + iv[k - 1]) % 12
                    while p < (run[-1] + 1 if run else 72 + root_pc) or (p % 12) != pc:
                        p += 1
                    run.append(p)
                ym.note(base + step * S16, 6, run[step % 4], S16 - 200, 0.6 * 0.81, pan=1 if step % 2 == 0 else 2)   # 強さ 81%（3 版 65%、4 版で 25% 上げた）
        # ---- B とタメのパッド（小節ごとに 3 度か 7 度を伸ばす。タメは薄く、少しずつ強く）
        if sec in ('B', 'build', 'C') and 'pad' not in ov:
            bass_pc, root_pc, iv = chord(chord_at(b, 0))
            ym.note(base, 7, 60 + (root_pc + iv[-1 if len(iv) < 3 else 2]) % 12, (b['brk'] * S16) if b.get('brk') else BAR - S16,
                    0.35 + 0.08 * b['idx'] if sec == 'build' else 0.75)
    return len(bars) * BAR


# ---------------------------------------------------------------- ドラム（MIDI -> smf2vgm）
BD, SD, CH, OH, CR, TL, TM, TH, RD = 36, 38, 42, 46, 49, 45, 47, 50, 51
C352_GAIN = 1.0                                  # C352 の音量に掛ける（上限 255。釣り合いは書き出した音で測って決める）
BASS_PCM_VEL = 0.8                               # C352 のベースの強さ（21 版）
DRUM_GAIN = 1.875                                # VGZ のドラムの音量（18 版で 1.5、19 版でさらに 25% 上げた）
SNARE808_VEL = 0.45                              # スネアに薄く重ねる 808 のスネアの強さ（19 版、ユーザー指示。VGZ だけ）
HH16 = (100, 35, 63, 41)                         # 6 版でさらに 25% 上げた                           # 16 分のハイハットの強さ（拍の頭・16 分裏・8 分裏・16 分裏。強弱を大きく、全体に小さめ。3 版）


def drum_events(bars, fade=False):
    """fade = True でフェードアウトの倍率を強さに掛ける（VGZ 用のドラムの MIDI。SMF は CC11 で下げるので掛けない）"""
    ev = drum_events_raw(bars)
    if not fade:
        return ev
    win = fade_window(bars)
    out = []
    for st, n, v in ev:
        v2 = int(round(v * fade_at(win, st * S16)))
        if v2 > 0:
            out.append((st, n, v2))
    return out


def drum_events_raw(bars):
    ev = []                                          # (16 分の通し番号, 音, 強さ)
    for bi, b in enumerate(bars):
        s0 = bi * 16
        sec, idx, last = b['sec'], b['idx'], b['last']
        if sec == 'build':                            # タメ（3 版）: おとなしい 4 つ打ち。小節ごとに少し強く、ハイハットは 3 小節目から、
            for q in range(0, 16, 4):                 # 4 小節目の 4 拍目は小さなスネアの 16 分で上げていく
                ev.append((s0 + q, BD, 70 + idx * 10))
            if idx >= 2:                              # 3 小節目から 16 分（イントロのハイハット、3 版）。タメなのでさらに小さく
                for q in range(16):
                    ev.append((s0 + q, CH, max(12, HH16[q % 4] - 14 + (idx - 2) * 6)))
            if last:
                ev += [(s0 + 12, SD, 60), (s0 + 13, SD, 72), (s0 + 14, SD, 86), (s0 + 15, SD, 100)]
            continue
        if idx == 0:
            ev.append((s0, CR, 120))
        if sec in ('intro', 'outro') and idx < 2:                # イントロの頭は 4 分のバスドラとハイハット（16 分、小さめで強弱を大きく。3 版）だけ
            for q in range(0, 16, 4):
                ev.append((s0 + q, BD, 118))
            for q in range(16):
                ev.append((s0 + q, CH, HH16[q % 4]))
            continue
        if last and sec != 'ending':                  # 区切りの小節: 前半はふつう、後半はタムのフィル（フェードアウトの最後は入れない）
            for q in (0, 6):
                ev.append((s0 + q, BD, 120))
            ev.append((s0 + 4, SD, 120))
            for q in range(0, 8, 2):
                ev.append((s0 + q, CH, 127))               # 4 版・6 版で上げた（上限 127）
            fill = [(8, SD, 110), (9, SD, 70), (10, TH, 112), (11, TH, 100), (12, TM, 112), (13, TM, 100), (14, TL, 118), (15, BD, 120)]
            if sec == 'A':                             # A はおとなしめ（3 版）: フィルも弱く
                fill = [(q, nn, v - 22) for q, nn, v in fill]
            if sec == 'chorus':
                fill = [(8, SD, 118), (10, SD, 118), (12, SD, 118), (13, SD, 90), (14, SD, 120), (15, SD, 124)]
            if sec == 'C':                              # C の最後（6 版）: スネアの 16 分を強くしていってサビへ
                fill = [(8 + k, SD, 80 + k * 6) for k in range(8)]
            ev += [(s0 + q, nn, v) for q, nn, v in fill]
            continue
        if sec == 'C' and idx >= 4:                     # C の後半（6 版）: 強めの 16 分のハイハット、食いの入ったバスドラ、スネアのゴースト
            brk = b.get('brk', 16)                       # ブレイク（9 版）: ここで全員 1 発、そのあと止める
            if brk < 16:
                ev += [(s0 + brk, CR, 126), (s0 + brk, BD, 126)]
            if idx == 4:
                ev.append((s0, CR, 124))
            for q in (0, 3, 7, 8, 10, 14):
                if q < brk:
                    ev.append((s0 + q, BD, 124 if q in (0, 8) else 110))
            for q in (4, 12):
                if q < brk:
                    ev.append((s0 + q, SD, 126))
            for q in (6, 11, 15):
                if q < brk:
                    ev.append((s0 + q, SD, 58))
            for q in range(min(16, brk)):
                ev.append((s0 + q, CH, min(127, HH16[q % 4] + 20)))
            continue
        if sec == 'A':                                 # A はおとなしめ（3 版、ユーザー指示）: 16 分の食いを外し、全体に弱く
            for q in (0, 8, 10):
                ev.append((s0 + q, BD, 100 if q in (0, 8) else 84))
            for q in (4, 12):
                ev.append((s0 + q, SD, 100))
            for q in range(0, 16, 2):
                ev.append((s0 + q, CH, 112 if q % 4 == 0 else 81))   # 4 版・6 版で 25% ずつ上げた。裏拍は 9 版で 10% 下げた
            continue
        # 8 ビート: バスドラ 1 拍目・2 拍目の 16 分裏・3 拍目と 3 拍目の裏、スネア 2・4 拍目
        for q in (0, 7, 8, 10):
            ev.append((s0 + q, BD, 122 if q in (0, 8) else 108))
        for q in (4, 12):
            ev.append((s0 + q, SD, 124))
        if sec == 'chorus':
            ev.append((s0 + 15, SD, 64))                # 裏のゴースト
        if sec in ('intro', 'outro', 'ending'):        # イントロのハイハットは 16 分（小さめ、強弱を大きく。3 版）。アウトロも
            for q in range(16):
                ev.append((s0 + q, CH, HH16[q % 4]))
        else:                                          # B・サビは 8 分（サビのオープンハイハットは外した。裏拍はライド。3 版）
            for q in range(0, 16, 2):
                ev.append((s0 + q, CH, 127 if q % 4 == 0 else 122))  # 4 版・6 版で 25% ずつ上げた（上限 127）
        if sec in ('B', 'chorus', 'C'):                # 裏拍にライド（中くらい。右だけ: SMF は XG / GS のドラムの楽器ごとのパン）
            for q in range(2, 16, 4):
                ev.append((s0 + q, RD, 84))
        if sec in ('B', 'C') and idx % 2:
            ev.append((s0 + 13, CH, 60))
    return ev


# ---------------------------------------------------------------- 同じ曲の SMF（2026-11-20、ユーザー指示）
# YM2151 の ch -> (MIDI のチャンネル, GM の音色 0 始まり, 名前)。ch2 はリードを少しずらして重ねた 2 声目なので書かない
SMF_PARTS = {0: (0, 36, 'Slap Bass'), 1: (1, 81, 'Lead'), 3: (2, 4, 'E.Piano'), 4: (2, 4, 'E.Piano'), 5: (2, 4, 'E.Piano'),
             6: (3, 9, 'Arpeggio'), 7: (4, 89, 'Pad')}


def _vlq(v):
    out = [v & 0x7F]
    v >>= 7
    while v:
        out.insert(0, 0x80 | (v & 0x7F))
        v >>= 7
    return bytes(out)


def _track(name, events, end_tick):
    """events = (tick, bytes)。名前の頭に置いて時刻順に並べ、end_tick で閉じる"""
    trk = bytearray(b'\x00\xFF\x03' + _vlq(len(name.encode())) + name.encode())
    last = 0
    for t, b in sorted(events, key=lambda e: (e[0], 0 if (e[1][0] & 0xF0) == 0x80 else 1)):
        trk += _vlq(t - last) + b
        last = t
    trk += _vlq(max(0, end_tick - last)) + b'\xFF\x2F\x00'
    return b'MTrk' + struct.pack('>I', len(trk)) + bytes(trk)


def write_song_midi(path, ym, bars, total):
    tpq = 480
    t16 = tpq // 4
    # 頭に GM リセットと 2 小節の無音（16 版、ユーザー指示: シーケンサーでくり返すと状態が戻らなかった）。音符・テキスト・マーカー・
    # CC はすべて 2 小節後ろへずらし、音色・音量・パンの設定はリセットの 1 小節後（無音の 2 小節目の頭）に置く
    lead_in = 2 * 16 * t16
    setup_t = 16 * t16

    def tick(samples):
        return int(round(samples * t16 / S16)) + lead_in
    end_tick = tick(total)
    tracks = []
    meta = [(0, b'\xFF\x51\x03' + (60000000 // BPM).to_bytes(3, 'big')), (0, b'\xFF\x58\x04\x04\x02\x18\x08'),
            (0, b'\xFF\x59\x02\xFF\x00'),                      # 4/4、F メジャー（sf = -1 = フラット 1 つ。以前は 01 = G メジャーと書いていた）
            (0, b'\xF0\x05\x7E\x7F\x09\x01\xF7')]              # GM リセット（16 版）
    # 各小節の頭にコードのテキスト（FF 01）、セクションの頭にマーカー（FF 06）。エディタから参照するため（2026-11-20、ユーザー指示）。
    # コード進行表は別に skyward_pulse_chords.txt にも書く（XS Works などテキストのイベントを出さないシーケンサー向け）
    sec_name = SEC_NAME
    for bi, b in enumerate(bars):
        t = bi * 16 * t16 + lead_in
        if b['idx'] == 0:
            mk = sec_name[b['sec']].encode()
            meta.append((t, b'\xFF\x06' + _vlq(len(mk)) + mk))
        chords = '  '.join('%s(%d)' % (c, s16 // 4 + 1) for s16, c in b['chords'])
        txt = ('Bar %02d %s: %s' % (bi + 1, sec_name[b['sec']], chords)).encode()
        meta.append((t, b'\xFF\x01' + _vlq(len(txt)) + txt))
    tracks.append(_track('Skyward Pulse', meta, end_tick))
    by_chan = {}
    for ch, (mc, prog, name) in SMF_PARTS.items():
        by_chan.setdefault(mc, (prog, name, []))
    for t, ch, m, dur, vel, kf, pan in ym.notes:
        if ch not in SMF_PARTS:
            continue
        mc = SMF_PARTS[ch][0]
        v = max(1, min(127, int(round(vel * 127))))
        a, b = tick(t), tick(t + dur)
        if pan is not None:                            # 左右に振る音（サビのアルペジオ）: 音の前に CC10
            by_chan[mc][2].append((a, bytes((0xB0 | mc, 10, 16 if pan == 1 else 112 if pan == 2 else 64))))
        by_chan[mc][2].append((a, bytes((0x90 | mc, m, v))))
        by_chan[mc][2].append((max(a + 1, b), bytes((0x80 | mc, m, 0))))
    # リードの音づくり（倍音のスイープ）は YM2151 の側だけでする（2026-11-20、ユーザー指示: SMF は Windows の GS シンセで聞くので、フィルターの CC は入れない）
    # フェードアウト（13 版）: アウトロの頭から 1 拍ごとにエクスプレッション（CC11）を 127 x 倍率に下げる。ドラムも
    win = fade_window(bars)
    fade_ev = []
    for k in range(int(win[0] / S16), int(win[1] / S16) + 1, 4):
        fade_ev.append((tick(k * S16), int(round(127 * fade_at(win, k * S16)))))
    for mc in by_chan:
        by_chan[mc][2].extend((t, bytes((0xB0 | mc, 11, v))) for t, v in fade_ev)
    for mc in sorted(by_chan):
        prog, name, ev = by_chan[mc]
        if not any(e[1][0] & 0xF0 == 0x90 for e in ev):   # 音の無いパート（伴奏だけの版のリード）はトラックを作らない
            continue
        vol = 81 if name == 'Arpeggio' else 100        # アルペジオは音量 81（3 版 65、4 版で 25% 上げた）
        ev = [(setup_t, bytes((0xC0 | mc, prog))), (setup_t, bytes((0xB0 | mc, 7, vol)))] + ev
        tracks.append(_track(name, ev, end_tick))
    dev = [(setup_t, b'\xC9\x10'), (setup_t, b'\xB9\x07\x7F')]       # チャンネル 10 のキット 16（Power）
    # ライド（51）だけを右へ: XG / GS のドラムの楽器ごとのパン（NRPN 1Ch、LSB = 楽器、値 127 = 右いっぱい）。CC10 はキット全体にかかるため
    dev += [(setup_t + 1, b'\xB9\x63\x1C'), (setup_t + 1, b'\xB9\x62' + bytes((RD,))), (setup_t + 1, b'\xB9\x06\x7F')]
    for st, note, vel in drum_events(bars):
        dev.append((st * t16 + lead_in, bytes((0x99, note, vel))))
        dev.append((st * t16 + t16 // 2 + lead_in, bytes((0x89, note, 0))))
    dev += [(t, bytes((0xB9, 11, v))) for t, v in fade_ev]
    tracks.append(_track('Drums', dev, end_tick))
    with open(path, 'wb') as f:
        f.write(b'MThd' + struct.pack('>IHHH', 6, 1, len(tracks), tpq))
        for tr in tracks:
            f.write(tr)


def write_drum_midi(path, bars, end_steps, bass=()):
    """PCM のチップで鳴らす分の MIDI。ドラム（ch10・ch11）と、bass = YM の notes のベース（21 版: C352 のスラップベース、ch1）"""
    tpq = 480
    t16 = tpq // 4

    def tk(samples):
        return int(round(samples * t16 / S16))
    ev = []
    win = fade_window(bars)
    for t, ch, m, dur, vel, kf, pan in bass:
        v = max(1, min(127, int(round(vel * 127 * BASS_PCM_VEL * fade_at(win, t)))))
        a, b = tk(t), tk(t + dur)
        ev.append((a, 0x90, m, v))
        ev.append((max(a + 1, b), 0x80, m, 0))
    for st, note, vel in drum_events(bars, fade=True):
        ev.append((st * t16, 0x99, note, vel))
        ev.append((st * t16 + t16 // 2, 0x89, note, 0))
        if note == SD:                                 # 808 のスネアを薄く重ねる（19 版）: スパーンと抜ける高い成分を足す
            v8 = max(1, int(round(vel * SNARE808_VEL)))
            ev.append((st * t16, 0x9A, SD, v8))
            ev.append((st * t16 + t16 // 2, 0x8A, SD, 0))
    ev.sort(key=lambda e: (e[0], 0 if e[1] == 0x89 else 1))
    trk = bytearray()
    trk += b'\x00\xFF\x51\x03' + (60000000 // BPM).to_bytes(3, 'big')
    trk += b'\x00\xC9\x10'                             # チャンネル 10 のキット 16（Power）
    trk += b'\x00\xB9\x07\x7F'
    trk += b'\x00\xBA\x00\x7F\x00\xCA\x19\x00\xBA\x07\x7F'   # チャンネル 11: バンク 127 = ドラム（smf2vgm は XG の形を受ける）のキット 25（TR-808）
    trk += b'\x00\xC0\x24\x00\xB0\x07\x7F'                   # チャンネル 1: GM 37 番 Slap Bass 1（21 版）
    last = 0

    def vlq(v):
        out = [v & 0x7F]
        v >>= 7
        while v:
            out.insert(0, 0x80 | (v & 0x7F))
            v >>= 7
        return bytes(out)
    for t, st, a, b in ev:
        trk += vlq(t - last) + bytes((st, a, b))
        last = t
    end = end_steps * t16
    trk += vlq(end - last) + b'\xB9\x07\x7F'           # 曲の終わりの時刻に印（ドラムの VGM の長さを合わせる）
    trk += b'\x00\xFF\x2F\x00'
    with open(path, 'wb') as f:
        f.write(b'MThd' + struct.pack('>IHHH', 6, 0, 1, tpq))
        f.write(b'MTrk' + struct.pack('>I', len(trk)) + trk)


# ---------------------------------------------------------------- VGM の読み書き
def read_vgm(path):
    d = open(path, 'rb').read()
    if d[:2] == b'\x1f\x8b':
        d = gzip.decompress(d)
    assert d[:4] == b'Vgm '
    hdr = bytearray(d[:max(0x40, 0x34 + struct.unpack_from('<I', d, 0x34)[0])])
    p = 0x34 + struct.unpack_from('<I', d, 0x34)[0]
    blocks, cmds = [], []
    t = 0
    while p < len(d):
        c = d[p]
        if c == 0x66:
            break
        if c == 0x67:
            sz = struct.unpack_from('<I', d, p + 3)[0] & 0x7FFFFFFF
            blocks.append(d[p:p + 7 + sz])
            p += 7 + sz
        elif c == 0x61:
            t += struct.unpack_from('<H', d, p + 1)[0]; p += 3
        elif c == 0x62:
            t += 735; p += 1
        elif c == 0x63:
            t += 882; p += 1
        elif 0x70 <= c <= 0x7F:
            t += (c & 15) + 1; p += 1
        elif c == 0xC0:
            cmds.append((t, d[p:p + 4])); p += 4
        elif c == 0xE1:                                  # C352（21 版）
            cmds.append((t, d[p:p + 5])); p += 5
        elif 0x50 <= c <= 0x5F or 0xA0 <= c <= 0xBF:
            cmds.append((t, d[p:p + 3])); p += 3
        else:
            raise ValueError('unknown VGM command %02x at %x' % (c, p))
    return hdr, blocks, cmds, t


def gd3(title_en, title_jp, author_en, author_jp, game='SGNANO cpubench', system='YM2151 + C352'):
    def s(x):
        return x.encode('utf-16-le') + b'\0\0'
    body = s(title_en) + s(title_jp) + s(game) + s(game) + s(system) + s(system) + s(author_en) + s(author_jp) \
        + s('2026/11/20') + s('make_bench_song.py') + s('Original composition for the sgnano CPU benchmark (loops).')
    return b'Gd3 ' + struct.pack('<II', 0x100, len(body)) + body


def write_vgm(path, blocks, setup, cmds, total, pcm_hdr, system):
    """setup = 曲の頭（くり返しの手前）に 1 回だけ書くもの。cmds = (時刻, bytes)。くり返しは setup の後から最後まで"""
    body = bytearray()
    for b in blocks:
        body += b
    for c in setup:
        body += c
    loop_at = len(body)
    t = 0
    for ct, c in sorted(cmds, key=lambda x: x[0]):
        ct = min(ct, total)
        while ct > t:
            w = min(ct - t, 65535)
            body += b'\x61' + struct.pack('<H', w)
            t += w
        body += c
    while total > t:
        w = min(total - t, 65535)
        body += b'\x61' + struct.pack('<H', w)
        t += w
    body += b'\x66'
    hdr = bytearray(0x100)
    hdr[0:4] = b'Vgm '
    struct.pack_into('<I', hdr, 0x08, 0x171)
    hdr[0x38:min(0x100, len(pcm_hdr))] = pcm_hdr[0x38:0x100]   # PCM のチップのクロック・つなぎ方（SegaPCM 0x38・0x3C / C352 0xD6・0xDC）
    struct.pack_into('<I', hdr, 0x30, YM_CLOCK)
    struct.pack_into('<I', hdr, 0x34, 0x100 - 0x34)
    struct.pack_into('<I', hdr, 0x18, total)
    struct.pack_into('<I', hdr, 0x1C, 0x100 + loop_at - 0x1C)
    struct.pack_into('<I', hdr, 0x20, total)
    g = gd3('Skyward Pulse', 'スカイワード・パルス', 'sgnano project', 'sgnano プロジェクト', system=system)
    data = bytes(hdr) + bytes(body)
    struct.pack_into('<I', hdr, 0x14, len(data) - 0x14)
    data = bytes(hdr) + bytes(body) + g
    data = bytearray(data)
    struct.pack_into('<I', data, 0x04, len(data) - 4)
    raw = bytes(data)
    if path.endswith('.vgz'):
        with gzip.open(path, 'wb', compresslevel=9) as f:
            f.write(raw)
    else:
        open(path, 'wb').write(raw)
    return len(raw)


def write_chart(path, bars):
    """コード進行表（テキスト）。(n) はそのコードが始まる拍"""
    with open(path, 'w', encoding='utf-8') as f:
        f.write('Skyward Pulse  chord chart  (F major, BPM %d, 4/4, %d bars, loops)\n' % (BPM, len(bars)))
        f.write('(n) = the beat the chord starts on\n')
        for bi, b in enumerate(bars):
            if b['idx'] == 0:
                f.write('\n[%s]\n' % SEC_NAME[b['sec']])
            f.write('  %2d: %s\n' % (bi + 1, '  '.join('%s(%d)' % (c, s16 // 4 + 1) for s16, c in b['chords'])))



# ---------------------------------------------------------------- 手直しした SMF から差し替えを作る（30 版）
SMF_TRACK_PART = {'Slap Bass': 'bass', 'E.Piano': 'ep', 'Arpeggio': 'arp', 'Pad': 'pad'}


def read_smf_notes(path):
    """SMF（format 1）のトラックの名前 -> [(開始の tick, 長さの tick, 音, 強さ, パン)]。パンはその音の直前の CC10（16 = 左、112 = 右）"""
    d = open(path, 'rb').read()
    p, out = 14, {}
    while p < len(d):
        ln = struct.unpack('>I', d[p + 4:p + 8])[0]
        body, tag, p = d[p + 8:p + 8 + ln], d[p:p + 4], p + 8 + ln
        if tag != b'MTrk':
            continue
        q, t, rs, name, on, notes, pan = 0, 0, 0, '', {}, [], {}

        def vlq():
            nonlocal q
            v = 0
            while True:
                c = body[q]; q += 1; v = (v << 7) | (c & 0x7F)
                if c < 0x80:
                    return v
        while q < len(body):
            t += vlq()
            st = body[q]
            if st == 0xFF:
                ty = body[q + 1]; q += 2; l = vlq()
                if ty == 3:
                    name = body[q:q + l].decode('latin1')
                q += l
                continue
            if st in (0xF0, 0xF7):
                q += 1; q += vlq()
                continue
            if st & 0x80:
                rs = st; q += 1
            hi, ch = rs & 0xF0, rs & 15
            a = body[q:q + (1 if hi in (0xC0, 0xD0) else 2)]; q += len(a)
            if hi == 0xB0 and a[0] == 10:
                pan[ch] = 1 if a[1] < 48 else 2 if a[1] > 80 else None
            elif hi == 0x90 and a[1]:
                on[(ch, a[0])] = (t, a[1], pan.get(ch))
            elif hi in (0x80, 0x90) and (ch, a[0]) in on:
                s0, v, pn = on.pop((ch, a[0]))
                notes.append((s0, t - s0, a[0], v, pn))
        if name:
            out[name] = sorted(notes)
    return out


def _edits_from(path, bars):
    """手直しした SMF と、差し替え無しで作った SMF を小節・パートごとに比べ、違う所を skyward_pulse_edits.py に書く。
    比べるのは各鍵（区間, 小節）の 1 回目だけ（2 回目以降は同じ鍵の差し替えが当たる）"""
    global EDITS
    EDITS = {}
    ym = YM()
    total = build_fm(bars, ym, lead=False)
    with tempfile.TemporaryDirectory() as d:
        gen = os.path.join(d, 'gen.mid')
        write_song_midi(gen, ym, bars, total)
        g, u = read_smf_notes(gen), read_smf_notes(path)
    lead_in, tb = 2 * 1920, 1920
    seen, edits = set(), {}
    for bi, b in enumerate(bars):
        key = (b['sec'], b['idx'])
        if key in seen:
            continue
        seen.add(key)
        for tn, part in SMF_TRACK_PART.items():
            def cut(ns):
                return [(s0 - lead_in - bi * tb, dk, m, v, pn) for s0, dk, m, v, pn in ns.get(tn, [])
                        if lead_in + bi * tb <= s0 < lead_in + (bi + 1) * tb]
            if cut(g) != cut(u):
                edits.setdefault(key, {})[part] = cut(u)
    out = os.path.join(HERE, 'skyward_pulse_edits.py')
    with open(out, 'w', encoding='utf-8') as f:
        f.write('# 自動で書く（make_bench_song.py --edits-from %s）。手で直さない\n' % os.path.basename(path))
        f.write('# 鍵 (区間, 小節) -> パート -> [(位置 tick, 長さ tick, 音, 強さ, パン)]。tick は 16 分 = 120\n')
        f.write('EDITS = {\n')
        for key in sorted(edits, key=lambda k: [x['sec'] for x in bars].index(k[0]) * 100 + k[1]):
            f.write('    %r: {\n' % (key,))
            for part, evs in sorted(edits[key].items()):
                f.write('        %r: %r,\n' % (part, evs))
            f.write('    },\n')
        f.write('}\n')
    print('%s: %d bars edited (%s)' % (out, len(edits), ', '.join('%s %d:%s' % (k[0], k[1] + 1, '/'.join(sorted(v))) for k, v in edits.items())))

def main():
    ap = argparse.ArgumentParser(description='make the cpubench song (YM2151 + C352 VGM)')
    ap.add_argument('output', nargs='?', default=os.path.join(ROOT, 'resources', 'bench', 'skyward_pulse.vgz'))
    ap.add_argument('--sf2', default='/usr/share/sounds/sf2/MuseScore_General_Full.sf2')
    ap.add_argument('--midi-out', default=None, help='ドラムの MIDI も残す')
    ap.add_argument('--pcm', choices=['c352', 'segapcm'], default='c352',
                    help='ドラムを鳴らす PCM のチップ（21 版から C352）')
    ap.add_argument('--pcm-bass', action='store_true', help='ベースを C352 のスラップベース（SF2）で鳴らす（21 版の形）')
    ap.add_argument('--no-lead', action='store_true',
                    help='リード（メロディ）を入れない（VGZ も SMF も。sgnano で公開する版は伴奏だけ: 2026-11-20 ユーザー判断）')
    ap.add_argument('--smf-only', action='store_true', help='SMF とコード進行表だけを書く（VGM は作らない。アレンジの確かめ用）')
    ap.add_argument('--edits-from', default=None,
                    help='手直しした SMF から差し替え（scripts/skyward_pulse_edits.py）を作り直して終わる（30 版）')
    a = ap.parse_args()
    bars = song_bars()
    if a.edits_from:
        _edits_from(a.edits_from, bars)
        return
    ym = YM()
    total = build_fm(bars, ym, lead=not a.no_lead)
    base = os.path.splitext(a.output)[0]
    write_chart(base + '_chords.txt', bars)
    write_song_midi(base + '.mid', ym, bars, total)
    print('%s.mid: the same song as SMF (format 1, %d notes, %d bars, %.1f s); chord chart %s_chords.txt' %
          (base, sum(1 for x in ym.notes if x[1] in SMF_PARTS), len(bars), total / RATE, base))
    if a.smf_only:
        return
    ym = YM()
    if a.pcm_bass:
        ym.mute = {0}                                  # ベースを C352 で（YM2151 の ch0 は鳴らさない。21 版。22 版で既定は YM2151 に戻した）
    total = build_fm(bars, ym, lead=not a.no_lead)    # --no-lead: 伴奏だけ
    bass = [n for n in ym.notes if n[1] == 0] if a.pcm_bass else []
    with tempfile.TemporaryDirectory() as d:
        mid = a.midi_out or os.path.join(d, 'drums.mid')
        write_drum_midi(mid, bars, len(bars) * 16, bass)
        dv = os.path.join(d, 'drums.vgm')
        r = subprocess.run([sys.executable, os.path.join(HERE, 'smf2vgm.py'), mid, dv, '--chip', a.pcm,
                            '--sf2', a.sf2, '--tail', '0'], capture_output=True, text=True)
        if r.returncode:
            sys.exit(r.stdout + r.stderr)
        hdr, blocks, dcmds, dend = read_vgm(dv)
    # ドラムの音量を 1.5 倍に（18 版、ユーザー指示: もう 50% 上げる）。SegaPCM の左右の音量（ボイスごとの +2・+3）の値を掛ける。
    # smf2vgm は 1.0 を 32 に置くので 127 まで余裕がある
    def louder(c):
        if c[0] == 0xE1:                               # C352: 前の左右の音量（ボイスの +0、上位 = 左・下位 = 右）
            addr = c[1] << 8 | c[2]
            if addr < 0x100 and (addr & 7) == 0:
                l = min(255, int(round(c[3] * C352_GAIN)))
                r_ = min(255, int(round(c[4] * C352_GAIN)))
                return c[:3] + bytes((l, r_))
        if c[0] == 0xC0:
            addr = c[1] | c[2] << 8
            if addr < 0x80 and (addr & 7) in (2, 3):
                return c[:3] + bytes((min(127, int(round(c[3] * DRUM_GAIN))),))
        return c
    dcmds = [(t, louder(c)) for t, c in dcmds]
    setup = [b'\x54' + bytes((reg, val)) for t, reg, val in ym.w if t == 0 and reg != 0x08]
    cmds = [(t, b'\x54' + bytes((reg, val))) for t, reg, val in ym.w if not (t == 0 and reg != 0x08)]
    # SegaPCM の頭の書き込み（音量・ROM のバンク）も、くり返しの手前でよいものは 0 の時刻のまま本体に残す（鳴らすのと同じ扱い）
    cmds += dcmds
    system = 'YM2151 + C352' if a.pcm == 'c352' else 'YM2151 + SegaPCM'
    size = write_vgm(a.output, blocks, setup, cmds, total, hdr, system)
    print('%s: %s, %d bars, %.1f s, %d YM2151 writes, %d PCM writes, %d bytes (PCM VGM ended at %.2f s)' %
          (a.output, system, len(bars), total / RATE, len(ym.w), len(dcmds), size, dend / RATE))

if __name__ == '__main__':
    main()
