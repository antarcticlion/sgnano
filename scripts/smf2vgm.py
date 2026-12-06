#!/usr/bin/env python3
"""SMF（標準 MIDI ファイル）-> VGM/VGZ の変換（ホスト、2026-11-13）。

サウンドフォント（SF2）のサンプルを VGM の PCM チップへ置き、MIDI の音を鳴らす。
  - c352: Namco C352（8 ビット PCM・32 声・ループ・ステレオ。既定）
  - c140: Namco C140（8 ビット PCM・24 声・ループ）
  - ym2151: YM2151（FM 8 声。サウンドフォントは使わず、簡単な内蔵音色）

使い方:
  python3 scripts/smf2vgm.py in.mid out.vgz --chip c352 \
      --sf2 MuseScore_General.sf2 --sf2 VSCO2_Orchestral.sf2

SF2 は複数渡すと、先のファイルに bank/program があればそれを使い、無ければ次を使う。
MIDI のチャンネル 10（0 始まりの 9）は bank 128 のドラムとして引く。

限界（最初の版）:
  - SF2 の音量包絡線は delay/attack/hold/decay/sustain/release を使う。PCM チップには
    包絡線が無いので、8 ビットの音量が 1 段変わる時刻に音量レジスタを書く（3ms〜50ms）。
  - SF2 の既定モジュレータ（velocity/CC7/CC11 → attenuation の concave、CC10 → pan）と
    initial attenuation の EMU8k/10k 互換 0.4 倍を使う。フィルター/ビブラート系と
    SF2 独自モジュレータ（pmod/imod）、LFO は使わない。
  - 1 つの音に重なる preset zone は全部鳴らし、ステレオ L/R はモノ化する。
  - 64KB を超えるサンプルは区間へ分けて同じ声で再トリガーする。C352/C140 は
    128 バンク（8MB）、SegaPCM は 32 バンク（2MB）まで。入りきらない層は警告を出して落とす。
  - YM2151 はサウンドフォントを使わない（内蔵の 1 音色。フィードバックだけ program で変える）。
"""
import argparse
import bisect
import copy
import gzip
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sf2 import SoundFontSet

RATE = 44100


# ---------------------------------------------------------------- SMF
def _vlq(d, i):
    v = 0
    while True:
        b = d[i]
        i += 1
        v = (v << 7) | (b & 0x7F)
        if not (b & 0x80):
            return v, i


def parse_smf(path):
    d = open(path, 'rb').read()
    if d[:4] != b'MThd':
        raise ValueError('not a Standard MIDI File')
    hlen = struct.unpack_from('>I', d, 4)[0]
    fmt, ntrk, div = struct.unpack_from('>HHH', d, 8)
    if fmt > 1:
        raise ValueError('SMF format 2 is not supported')
    if div & 0x8000:
        raise ValueError('SMPTE time division is not supported')
    pos = 8 + hlen
    tracks = []
    for _ in range(ntrk):
        if d[pos:pos + 4] != b'MTrk':
            raise ValueError('bad MTrk')
        ln = struct.unpack_from('>I', d, pos + 4)[0]
        body = d[pos + 8:pos + 8 + ln]
        pos += 8 + ln
        ev = []
        i = tick = running = 0
        while i < len(body):
            dt, i = _vlq(body, i)
            tick += dt
            if i >= len(body):
                break
            b = body[i]
            if b == 0xFF:
                i += 1
                typ = body[i]
                i += 1
                l, i = _vlq(body, i)
                data = body[i:i + l]
                i += l
                ev.append((tick, 'meta', typ, data))
                continue
            if b in (0xF0, 0xF7):
                i += 1
                l, i = _vlq(body, i)
                i += l
                continue
            if b & 0x80:
                i += 1
                status = b
                running = status
            else:
                status = running
            typ = status & 0xF0
            ch = status & 0x0F
            n = 1 if typ in (0xC0, 0xD0) else 2
            data = body[i:i + n]
            i += n
            ev.append((tick, typ, ch, data))
        tracks.append(ev)
    return fmt, div, tracks


class TempoMap:
    def __init__(self, tracks, div):
        self.div = div
        tempos = []
        for tr in tracks:
            for tick, typ, a, b in tr:
                if typ == 'meta' and a == 0x51 and len(b) >= 3:
                    tempos.append((tick, int.from_bytes(b[:3], 'big')))
        if not tempos:
            tempos = [(0, 500000)]
        tempos.sort()
        tm = []
        for tick, us in tempos:
            if tm and tm[-1][0] == tick:
                tm[-1] = (tick, us)
            else:
                tm.append((tick, us))
        self.ticks = [t for t, _ in tm]
        self.tempos = [u for _, u in tm]
        self.prefix = [0.0]
        for i in range(1, len(tm)):
            dt = tm[i][0] - tm[i - 1][0]
            self.prefix.append(self.prefix[-1] + dt * tm[i - 1][1] / 1e6 / div)

    def seconds(self, tick):
        i = bisect.bisect_right(self.ticks, tick) - 1
        if i < 0:
            i = 0
        return self.prefix[i] + (tick - self.ticks[i]) * self.tempos[i] / 1e6 / self.div


def midi_events(tracks, tempo):
    ev = []
    for ti, tr in enumerate(tracks):
        for oi, (tick, typ, ch, data) in enumerate(tr):
            if typ not in (0x80, 0x90, 0xB0, 0xC0, 0xE0):
                continue
            if typ == 0x90 and len(data) > 1 and (data[1] & 0x7F) == 0:
                typ = 0x80
            prio = 0 if typ in (0xB0, 0xC0, 0xE0) else 1 if typ == 0x80 else 2
            ev.append((tick, prio, ti, oi, typ, ch, data))
    ev.sort(key=lambda x: (x[0], x[1], x[2], x[3]))
    return [(tempo.seconds(tick), typ, ch, data) for tick, _, _, _, typ, ch, data in ev]


# ---------------------------------------------------------------- VGM
SF2_NOTE_MAX = 6000                 # GD3 の注釈に入れる ICMT（ライセンス文）の上限（バイト）


def utf16_of_bytes(b):
    """UTF-8 のバイト列を UTF-16LE に（C 版の utf8_to_16 と同じ決まり: 形の合わないバイトはそのまま 1 文字に）。"""
    out = bytearray()
    i = 0
    n = len(b)

    def cont(k):
        return i + k < n and (b[i + k] & 0xC0) == 0x80

    while i < n and b[i]:
        c = b[i]
        if 0xC0 <= c < 0xE0 and cont(1):
            c = ((c & 0x1F) << 6) | (b[i + 1] & 0x3F)
            i += 2
        elif 0xE0 <= c < 0xF0 and cont(1) and cont(2):
            c = ((c & 0x0F) << 12) | ((b[i + 1] & 0x3F) << 6) | (b[i + 2] & 0x3F)
            i += 3
        elif c >= 0xF0 and cont(1) and cont(2) and cont(3):
            c = ((c & 0x07) << 18) | ((b[i + 1] & 0x3F) << 12) | ((b[i + 2] & 0x3F) << 6) | (b[i + 3] & 0x3F)
            i += 4
            c -= 0x10000
            hi = (0xD800 + (c >> 10)) & 0xFFFF
            out += bytes((hi & 0xFF, hi >> 8))
            c = 0xDC00 + (c & 0x3FF)
        else:
            i += 1
        out += bytes((c & 0xFF, (c >> 8) & 0xFF))
    return bytes(out)


def sf2_notes(sfs):
    """GD3 の注釈: 使ったサウンドフォントごとに「SoundFont: 名前 / 著作権表示 / 注釈（ライセンス文）」。

    変換した VGM には標本が ROM として入るので、サウンドフォントの表示を一緒に持たせる（2026-11-14）。
    """
    parts = []
    for sf in sfs.fonts:
        info = getattr(sf, 'info', {})
        t = b'SoundFont: ' + (info.get(b'INAM') or sf.name.encode('utf-8', 'replace'))
        if info.get(b'ICOP'):
            t += b'\n' + info[b'ICOP']
        if info.get(b'ICMT'):
            t += b'\n' + info[b'ICMT'][:SF2_NOTE_MAX]
        parts.append(t)
    return b'\n\n'.join(parts)


class Vgm:
    def __init__(self):
        self.hdr = bytearray(0x100)
        self.data = bytearray()
        self.samples = 0
        self.hdr[0:4] = b'Vgm '
        struct.pack_into('<I', self.hdr, 0x08, 0x171)
        struct.pack_into('<I', self.hdr, 0x34, 0x100 - 0x34)

    def clock(self, off, hz):
        struct.pack_into('<I', self.hdr, off, hz & 0xFFFFFFFF)

    def byte(self, off, val):
        self.hdr[off] = val

    def cmd(self, *b):
        self.data += bytes(b)

    def wait(self, n):
        if n <= 0:
            return
        self.samples += n
        while n > 0:
            k = min(n, 65535)
            self.data += bytes((0x61, k & 0xFF, k >> 8))
            n -= k

    def block(self, typ, payload):
        self.data += bytes((0x67, 0x66, typ)) + struct.pack('<I', len(payload)) + payload

    def save(self, path, title, system, author, notes=b''):
        self.cmd(0x66)
        gd3 = bytearray()
        for s in [title, '', 'smf2vgm conversion', '', system, '', author, '',
                  '2026/11/13', 'scripts/smf2vgm.py']:
            gd3 += (s + '\0').encode('utf-16-le')
        gd3 += utf16_of_bytes(notes) + b'\0\0'          # 注釈: 使ったサウンドフォントの名前・著作権表示・ライセンス文
        gd3blk = b'Gd3 ' + struct.pack('<II', 0x100, len(gd3)) + gd3
        body = bytes(self.hdr) + bytes(self.data)
        struct.pack_into('<I', self.hdr, 0x14, len(body) - 0x14)
        struct.pack_into('<I', self.hdr, 0x18, self.samples)
        whole = bytes(self.hdr) + bytes(self.data) + gd3blk
        whole = bytearray(whole)
        struct.pack_into('<I', whole, 0x04, len(whole) - 4)
        if path.endswith('.vgz'):
            with gzip.open(path, 'wb', compresslevel=9) as f:
                f.write(whole)
        else:
            open(path, 'wb').write(whole)


# ---------------------------------------------------------------- サンプルの置き場
class BankBuilder:
    """64KB のバンクに 8 ビットのサンプル区間を詰める（C352/C140 用）。"""
    BANK = 0x10000

    def __init__(self, max_banks=128, align=1, limit=0x10000):
        self.banks = []
        self.used = []
        self.max_banks = max_banks
        self.align = max(1, align)
        self.limit = min(0x10000, max(2, limit))
        self.truncated = 0
        self.overflow = 0

    def add(self, data, loop=False, loop_start=0, loop_end=None):
        """1 つの区間を置く。loop=True ならこの区間の終わりまでチップがループする。"""
        if len(data) < 2:
            return None
        if loop:
            if loop_end is None or loop_end > len(data):
                loop_end = len(data)
            data = data[:loop_end]
            loop_start = max(0, min(loop_start, len(data) - 2))
            if loop_end <= loop_start + 1:
                loop = False
                loop_start = loop_end = 0
            elif self.align > 1 and loop_start:
                loop_start = (loop_start // self.align) * self.align
        else:
            loop_start = loop_end = 0
        if len(data) > self.BANK:
            data = data[:self.BANK]
            self.truncated += 1
        pad = ((self.used[-1] + self.align - 1) // self.align) * self.align - self.used[-1] if self.banks else 0
        if not self.banks or self.used[-1] + pad + len(data) > self.limit:
            if len(self.banks) >= self.max_banks:
                self.overflow += 1
                return None
            self.banks.append(bytearray(b'\xff' * self.BANK))
            self.used.append(0)
            pad = 0
        start = self.used[-1] + pad
        self.banks[-1][start:start + len(data)] = data
        self.used[-1] = start + len(data)
        return len(self.banks) - 1, start, len(data), loop_start, loop_end

    def blocks(self, group=8):
        """複数バンクをひとつの VGM データブロックにまとめる（64 断片の上限対策）。

        途中のバンクは次のバンクの番地を保つため 64KB 全部を入れ、最後だけ使った分にする。
        """
        i = 0
        n = len(self.banks)
        while i < n:
            j = min(i + group, n)
            parts = []
            for k in range(i, j):
                b = bytes(self.banks[k])
                parts.append(b[:self.used[k]] if k == j - 1 else b)
            yield i * self.BANK, b''.join(parts)
            i = j


class Segment:
    """1 つのチップ声で鳴らすサンプルの区間。next は次の区間（-1 で終わり）。

    play_len は次の区間へ移るまでの元の標本の長さ。SegaPCM は終了番地が 256 バイト
    単位なので length を丸めるが、次の区間は play_len で始める（余りは上書きする）。
    """
    __slots__ = ('bank', 'start', 'length', 'play_len', 'loop', 'loop_start', 'loop_end', 'next')

    def __init__(self, bank, start, length, play_len, loop, loop_start, loop_end):
        self.bank = bank
        self.start = start
        self.length = length
        self.play_len = play_len
        self.loop = loop
        self.loop_start = loop_start
        self.loop_end = loop_end
        self.next = -1


class SampleInfo:
    __slots__ = ('segments', 'loop', 'total_len',
                 'rate', 'root', 'fine', 'coarse', 'atten', 'pan', 'name',
                 'delay', 'attack', 'hold', 'decay', 'sustain', 'release',
                 'key_hold', 'key_decay')

    def __init__(self, segments, loop, total_len, rate, zone):
        self.segments = segments
        self.loop = loop
        self.total_len = total_len
        self.rate = rate
        self.root = zone.root
        self.fine = zone.fine
        self.coarse = zone.coarse
        self.atten = zone.atten
        self.pan = zone.pan
        self.name = zone.sample.name
        self.delay = getattr(zone, 'delay', -12000)
        self.attack = getattr(zone, 'attack', -12000)
        self.hold = getattr(zone, 'hold', -12000)
        self.decay = getattr(zone, 'decay', -12000)
        self.sustain = getattr(zone, 'sustain', 0)
        self.release = getattr(zone, 'release', -12000)
        self.key_hold = getattr(zone, 'key_hold', 0)
        self.key_decay = getattr(zone, 'key_decay', 0)


def build_segments(data, zone, add_segment, max_seg, max_sample=0, resample=False,
                   signed=True, force_factor=0):
    """サンプルを 64KB 以下の区間へ分け、ループの次区間を繋ぐ。

    - ループが 1 区間に収まるなら、その区間をチップのループで回す。
    - ループが長いときは、ループ内を複数の非ループ区間へ分け、最後から先頭へ戻す。
    - ループの手前（プリフィックス）は非ループ区間で順に鳴らす。
    - max_sample を超える標本は、resample=True なら 2 のべき乗で間引く
      （ループ点も同じ比で割る）。resample=False でもループ点が max_sample
      より後ろにあるときは、ループが入る最小の倍率でその標本だけ間引く
      （ループを失って 0.4 秒で切れるのを防ぐ）。実機の PSRAM に収めるための圧縮用。

    返り値は (segments, loop, total_len, factor)。同じ標本を複数の層で使うときは、
    この区間列を共有してバンクを増やさない。
    """
    loop = bool(zone.loop) and zone.loop_end > zone.loop_start + 1
    ls = zone.loop_start - zone.sample.start if loop else 0
    le = zone.loop_end - zone.sample.start if loop else 0
    if loop:
        data = data[:le]
        le = len(data)
        if le <= ls + 1:
            loop = False
    factor = 1
    limited = bool(max_sample) and len(data) > max_sample
    if force_factor:
        # --rom-budget が決めた倍率（rom_budget_factors）。自動の倍率選びはしない。
        factor = force_factor
    elif limited:
        if resample:
            while (len(data) + factor - 1) // factor > max_sample:
                factor *= 2
        elif loop and ls >= max_sample:
            # ループ点が上限より後ろにある。全体を収める必要はないので、
            # ループが上限の手前に来る最小の倍率だけ間引く（ループの後は切る）。
            while ls // factor >= max_sample - 256:
                factor *= 2
    if limited or force_factor:
        if factor > 1:
            n = len(data) // factor
            out = bytearray(n)
            for i in range(n):
                base = i * factor
                total = 0
                for j in range(factor):
                    b = data[base + j]
                    total += (b - 256 if b >= 128 else b) if signed else (b - 128)
                out[i] = (total // factor) & 0xFF if signed else ((total // factor) + 128) & 0xFF
            data = bytes(out)
            ls //= factor
            le = len(data)
            if loop and le <= ls + 1:
                loop = False
                ls = le = 0
        if max_sample and not resample and len(data) > max_sample:
            data = data[:max_sample]
            if loop and ls >= len(data):
                loop = False
                ls = le = 0
            elif loop:
                le = len(data)
    segs = []

    def place(off, n, is_loop=False, lstart=0):
        if n < 2:
            return None
        placed = add_segment(data[off:off + n], is_loop, lstart, n)
        if placed is None:
            return None
        bank, start, length, pls, ple = placed
        segs.append(Segment(bank, start, length, min(n, length), is_loop, pls, ple))
        return len(segs) - 1

    if loop:
        off = 0
        prefix_end = 0
        while off < ls:
            n = min(max_seg, ls - off)
            if place(off, n) is None:
                break
            off += n
        prefix_end = len(segs)
        loop_first = len(segs)
        loop_len = le - ls
        if loop_len <= max_seg:
            if place(ls, loop_len, True, 0) is None:
                return None
        else:
            off = ls
            while off < le:
                n = min(max_seg, le - off)
                if place(off, n) is None:
                    break
                off += n
            for i in range(loop_first, len(segs) - 1):
                segs[i].next = i + 1
            if len(segs) > loop_first:
                segs[-1].next = loop_first
        for i in range(prefix_end - 1):
            segs[i].next = i + 1
        if prefix_end > 0 and loop_first < len(segs):
            segs[prefix_end - 1].next = loop_first
        total_len = le
    else:
        off = 0
        while off < len(data):
            n = min(max_seg, len(data) - off)
            if place(off, n) is None:
                break
            off += n
        for i in range(len(segs) - 1):
            segs[i].next = i + 1
        total_len = len(data)
    if not segs:
        return None
    return segs, loop, total_len, factor


# ---------------------------------------------------------------- 音量包絡線
ENV_TICK = 0.002                    # これ以下の attack/release は即時とみなす
ENV_MIN_TICK = 0.003                # 連続的に変わる区間の最短更新間隔
ENV_MAX_TICK = 0.050                # ゆっくり変わる区間の最長更新間隔
VOLUME_STEP = 1                     # 8 ビット音量の書き換え最小差（1 = 最近の挙動）
ENV_FLOOR_CB = 960.0                # -96dB を無音とする
ENV_CUT_CB = 600.0                  # -60dB まで下がったリリースは声を返す（32 声の余裕を作る）
SF2_ATTENUATION_SCALE = 0.4         # EMU8k/10k 互換（SF2 の initialAttenuation に掛ける）
SF2_PEAK_ATTENUATION = 960.0        # 既定モジュレータの最大減衰（cB）
SEGA_VOICE_LIMIT = 14               # SegaPCM は 16 声。リリースの重なりを見て 14 以下で選ぶ


def concave_att(value):
    """SF2 既定モジュレータの concave カーブ（0..127 -> 0..1 の減衰量）。

    FluidSynth の fluid_concave(127 - value) と同じ。値が小さいほど 1 に近づく。
    """
    value = max(0, min(127, int(value)))
    if value <= 0:
        return 1.0
    if value >= 127:
        return 0.0
    return -(5.0 / 12.0) * math.log10(value / 127.0)


def tc_to_sec(tc):
    """SF2 の timecents を秒に。仕様の範囲（-12000..8000）に収める。"""
    tc = max(-12000.0, min(8000.0, float(tc)))
    return 2.0 ** (tc / 1200.0)


class VolumeEnvelope:
    """SF2 の音量包絡線（delay / attack / hold / decay / sustain / release）。

    減衰はセンチベル（cB）で持つ。attack だけは振幅の線形（0 -> 1）、
    decay と release は dB の線形（SF2 の普通の解釈）。音量は 10^(-cB/200)。
    """

    def __init__(self, info, note, t0):
        self.delay = tc_to_sec(info.delay)
        self.attack = tc_to_sec(info.attack)
        self.hold = tc_to_sec(info.hold + (note - 60) * info.key_hold)
        self.decay = tc_to_sec(info.decay + (note - 60) * info.key_decay)
        self.release_t = tc_to_sec(info.release)
        self.sustain = max(0.0, min(ENV_FLOOR_CB, float(info.sustain)))
        self.cb = ENV_FLOOR_CB
        self.done = False
        self.release_from = ENV_FLOOR_CB
        if self.delay <= 0.0 and self.attack <= ENV_TICK:
            # 打楽器の 1ms の attack で 2ms の無音を作らない。
            self.state = 'hold'
        else:
            self.state = 'delay' if self.delay > 0.0 else 'attack'
        self.phase_t0 = t0
        self._advance(t0)

    def _advance(self, t):
        """時刻 t まで進め、そのときの減衰量（cB）を返す。"""
        if self.done:
            return self.cb
        for _ in range(12):
            st = self.state
            if st == 'delay':
                end = self.phase_t0 + self.delay
                if t < end:
                    self.cb = ENV_FLOOR_CB
                    return self.cb
                self.state = 'attack'
                self.phase_t0 = end
                continue
            if st == 'attack':
                end = self.phase_t0 + self.attack
                if t < end:
                    p = (t - self.phase_t0) / self.attack
                    p = max(p, 1e-4)
                    self.cb = min(ENV_FLOOR_CB, -200.0 * math.log10(p))
                    return self.cb
                self.state = 'hold'
                self.phase_t0 = end
                continue
            if st == 'hold':
                end = self.phase_t0 + self.hold
                if t < end:
                    self.cb = 0.0
                    return self.cb
                self.state = 'decay'
                self.phase_t0 = end
                continue
            if st == 'decay':
                end = self.phase_t0 + self.decay
                if t < end:
                    p = (t - self.phase_t0) / self.decay
                    self.cb = self.sustain * p
                    return self.cb
                self.cb = self.sustain
                self.state = 'sustain'
                self.phase_t0 = end
                if self.sustain >= ENV_FLOOR_CB:
                    self.done = True
                return self.cb
            if st == 'sustain':
                self.cb = self.sustain
                if self.sustain >= ENV_FLOOR_CB:
                    self.done = True
                return self.cb
            if st == 'release':
                end = self.phase_t0 + self.release_t
                if t < end and self.release_t > 0.0:
                    p = (t - self.phase_t0) / self.release_t
                    self.cb = self.release_from + (ENV_FLOOR_CB - self.release_from) * p
                    return self.cb
                self.cb = ENV_FLOOR_CB
                self.done = True
                return self.cb
            self.done = True
            return self.cb
        return self.cb

    def level(self, t):
        return self._advance(t)

    def gain(self, t):
        return 10.0 ** (-self._advance(t) / 200.0)

    def release(self, t):
        if self.done:
            return
        self.cb = self._advance(t)
        self.release_from = self.cb
        self.state = 'release'
        self.phase_t0 = t
        # -60dB より先は聞こえないので、そこで声を返す（リリースの長い音が
        # 32 声を占有して、次の音を切るのを避ける）。
        if self.cb < ENV_CUT_CB and ENV_FLOOR_CB > self.cb:
            cut = self.release_t * (ENV_CUT_CB - self.cb) / (ENV_FLOOR_CB - self.cb)
            if cut < self.release_t:
                self.release_t = cut
        if self.release_t <= ENV_TICK or self.cb >= ENV_CUT_CB:
            self.cb = ENV_FLOOR_CB
            self.done = True

    def next_change(self, t):
        """次の区切り（位相の終わり）の時刻。持続中や終了後は None。"""
        if self.done:
            return None
        if self.state == 'delay':
            return self.phase_t0 + self.delay
        if self.state == 'attack':
            return self.phase_t0 + self.attack
        if self.state == 'hold':
            return self.phase_t0 + self.hold
        if self.state == 'decay':
            return self.phase_t0 + self.decay
        if self.state == 'release':
            return self.phase_t0 + self.release_t
        return None

    def next_interval(self, t):
        """8 ビットの音量が次に 1 段変わるくらいの間隔（秒）。"""
        if self.done:
            return None
        rate = 0.0
        if self.state == 'attack':
            if self.attack <= 0.0:
                return None
            return max(ENV_MIN_TICK, self.attack / 255.0)
        if self.state == 'decay':
            if self.decay <= 0.0:
                return None
            rate = self.sustain / self.decay
        elif self.state == 'release':
            if self.release_t <= 0.0:
                return None
            rate = (ENV_FLOOR_CB - self.release_from) / self.release_t
        else:
            return None
        if rate <= 0.0:
            return None
        amp = 10.0 ** (-self.cb / 200.0)
        slope = rate * math.log(10.0) / 200.0 * amp
        if slope <= 1e-9:
            return ENV_MAX_TICK
        return max(ENV_MIN_TICK, min(ENV_MAX_TICK, (1.0 / 255.0) / slope))


# ---------------------------------------------------------------- C352
class C352Target:
    name = 'c352'
    clock = 24576000
    system = 'Namco C352'

    def __init__(self, max_banks=None, max_sample=0, resample=False):
        self.builder = BankBuilder(max_banks=max_banks or 128)
        self.info = {}
        self.plans = {}
        self.max_sample = max_sample
        self.resample = resample

    def setup(self, vgm):
        vgm.clock(0xDC, self.clock // 72)
        vgm.byte(0xD6, 1)                       # 分周 1 -> 24.576MHz

    def add_zone(self, sf, zone):
        key = id(zone)
        if key in self.info:
            return self.info[key]
        s2 = zone.sample2
        plan_key = (id(sf), zone.sample.index, s2.index if s2 is not None else -1,
                    zone.loop_start, zone.loop_end, bool(zone.loop))
        plan = self.plans.get(plan_key, False)
        if plan is False:
            data = sf.sample_bytes(zone)
            plan = build_segments(data, zone, self.builder.add, 0x7F00,
                                  self.max_sample, self.resample, signed=True,
                                  force_factor=getattr(self, 'force', {}).get(plan_key, 0))
            self.plans[plan_key] = plan
        if plan is None:
            return None
        segments, loop, total_len, factor = plan
        info = SampleInfo(segments, loop, total_len, zone.sample.rate / factor, zone)
        self.info[key] = info
        return info

    def write_rom(self, vgm):
        for start, data in self.builder.blocks():
            vgm.block(0x92, struct.pack('<II', 0x1000000, start) + data)

    def freq(self, info, note, bend):
        rate = info.rate * (2.0 ** ((note - info.root + info.coarse + info.fine / 100.0 + bend) / 12.0))
        native = self.clock / 288.0
        f = int(round(rate / native * 65536.0))
        return max(1, min(65535, f))

    def play_rate(self, freq):
        """周波数レジスタから実際の標本の速さ（バイト/秒）。"""
        return freq * (self.clock / 288.0) / 65536.0

    def wr(self, vgm, addr, val):
        vgm.cmd(0xE1, (addr >> 8) & 0xFF, addr & 0xFF, (val >> 8) & 0xFF, val & 0xFF)

    def qpair(self, gl, gr):
        return (int(round(max(0.0, min(1.0, gl)) * 255.0)),
                int(round(max(0.0, min(1.0, gr)) * 255.0)))

    def note_on(self, vgm, voice, seg, freq, gl, gr):
        lo, ro = self.qpair(gl, gr)
        v = voice * 8
        self.wr(vgm, v + 0, (lo << 8) | ro)             # front L/R
        self.wr(vgm, v + 1, 0)                           # rear は使わない
        self.wr(vgm, v + 2, freq)
        self.wr(vgm, v + 3, 0x4000 | (0x0002 if seg.loop else 0))
        self.wr(vgm, v + 4, seg.bank)
        self.wr(vgm, v + 5, seg.start)
        self.wr(vgm, v + 6, seg.start + seg.length - 1)
        self.wr(vgm, v + 7, seg.start + seg.loop_start if seg.loop else 0)
        self.wr(vgm, 0x202, 1)

    def note_off(self, vgm, voice, seg):
        v = voice * 8
        self.wr(vgm, v + 3, 0x2000 | (0x0002 if seg.loop else 0))
        self.wr(vgm, 0x202, 1)

    def set_volume(self, vgm, voice, info, gl, gr):
        lo, ro = self.qpair(gl, gr)
        self.wr(vgm, voice * 8 + 0, (lo << 8) | ro)

    def set_freq(self, vgm, voice, freq):
        self.wr(vgm, voice * 8 + 2, freq)


# ---------------------------------------------------------------- C140
class C140Target:
    name = 'c140'
    clock = 24576000
    system = 'Namco C140'

    def __init__(self, max_banks=None, max_sample=0, resample=False):
        self.builder = BankBuilder(max_banks=max_banks or 128, limit=0xFFFF)
        self.info = {}
        self.plans = {}
        self.max_sample = max_sample
        self.resample = resample

    def setup(self, vgm):
        vgm.clock(0xA8, self.clock)
        vgm.byte(0x96, 3)                       # linear banking

    def add_zone(self, sf, zone):
        key = id(zone)
        if key in self.info:
            return self.info[key]
        s2 = zone.sample2
        plan_key = (id(sf), zone.sample.index, s2.index if s2 is not None else -1,
                    zone.loop_start, zone.loop_end, bool(zone.loop))
        plan = self.plans.get(plan_key, False)
        if plan is False:
            data = sf.sample_bytes(zone)
            plan = build_segments(data, zone, self.builder.add, 0x7F00,
                                  self.max_sample, self.resample, signed=True,
                                  force_factor=getattr(self, 'force', {}).get(plan_key, 0))
            self.plans[plan_key] = plan
        if plan is None:
            return None
        segments, loop, total_len, factor = plan
        info = SampleInfo(segments, loop, total_len, zone.sample.rate / factor, zone)
        self.info[key] = info
        return info

    def write_rom(self, vgm):
        for start, data in self.builder.blocks():
            vgm.block(0x8D, struct.pack('<II', 0x1000000, start) + data)

    def freq(self, info, note, bend):
        rate = info.rate * (2.0 ** ((note - info.root + info.coarse + info.fine / 100.0 + bend) / 12.0))
        native = self.clock / 288.0
        f = int(round(rate / native * 65536.0))
        return max(1, min(65535, f))

    def play_rate(self, freq):
        return freq * (self.clock / 288.0) / 65536.0

    def wr(self, vgm, addr, val):
        vgm.cmd(0xD4, (addr >> 8) & 0xFF, addr & 0xFF, val)

    def qpair(self, gl, gr):
        return (int(round(max(0.0, min(1.0, gl)) * 255.0)),
                int(round(max(0.0, min(1.0, gr)) * 255.0)))

    def note_on(self, vgm, voice, seg, freq, gl, gr):
        lo, ro = self.qpair(gl, gr)
        v = voice * 16
        self.wr(vgm, v + 0, ro)
        self.wr(vgm, v + 1, lo)
        self.wr(vgm, v + 2, (freq >> 8) & 0xFF)
        self.wr(vgm, v + 3, freq & 0xFF)
        self.wr(vgm, v + 4, seg.bank)
        self.wr(vgm, v + 6, (seg.start >> 8) & 0xFF)
        self.wr(vgm, v + 7, seg.start & 0xFF)
        end = seg.start + seg.length
        self.wr(vgm, v + 8, (end >> 8) & 0xFF)
        self.wr(vgm, v + 9, end & 0xFF)
        loop = seg.start + seg.loop_start if seg.loop else seg.start
        self.wr(vgm, v + 10, (loop >> 8) & 0xFF)
        self.wr(vgm, v + 11, loop & 0xFF)
        self.wr(vgm, v + 5, 0x80 | (0x10 if seg.loop else 0))

    def note_off(self, vgm, voice, seg):
        self.wr(vgm, voice * 16 + 5, 0x00)

    def set_volume(self, vgm, voice, info, gl, gr):
        lo, ro = self.qpair(gl, gr)
        self.wr(vgm, voice * 16 + 0, ro)
        self.wr(vgm, voice * 16 + 1, lo)

    def set_freq(self, vgm, voice, freq):
        self.wr(vgm, voice * 16 + 2, (freq >> 8) & 0xFF)
        self.wr(vgm, voice * 16 + 3, freq & 0xFF)


# ---------------------------------------------------------------- SegaPCM
class SegaBankBuilder:
    """SegaPCM 用。1 区間を 256 バイト単位でバンクへ詰める。

    終了番地は 8 ビットで「バイト番地の上位バイト - 1」。区間の終わりは
    start+length で、0xFF00 以下に収める。以前は 1 区間 1 バンクだったが、
    短いサンプルを多数使う曲で 32 バンクがすぐ埋まるため、同じバンクへ
    複数の区間を置けるようにした。
    """
    BANK = 0x10000
    MAX = 0xFF00
    LIMIT = 0xFF00
    ALIGN = 0x100

    def __init__(self, max_banks=32):
        self.banks = []
        self.used = []
        self.max_banks = max_banks
        self.truncated = 0
        self.overflow = 0

    def add(self, data, loop=False, loop_start=0, loop_end=None):
        if len(data) < 2:
            return None
        if loop:
            if loop_end is None or loop_end > len(data):
                loop_end = len(data)
            data = data[:loop_end]
            le = (len(data) // self.ALIGN) * self.ALIGN
            if le < self.ALIGN:
                loop = False
            else:
                if le > self.MAX:
                    le = self.MAX
                    self.truncated += 1
                data = data[:le]
                length = le
                ls = (loop_start // self.ALIGN) * self.ALIGN
                if ls >= length:
                    ls = 0
        if not loop:
            length = min(self.MAX, ((len(data) + self.ALIGN - 1) // self.ALIGN) * self.ALIGN)
            if len(data) > self.MAX:
                self.truncated += 1
            data = data[:length].ljust(length, b'\x80')
            ls = 0
        if length < 2:
            return None
        if not self.banks:
            self.banks.append(bytearray(b'\x80' * self.BANK))
            self.used.append(0)
        pad = ((self.used[-1] + self.ALIGN - 1) // self.ALIGN) * self.ALIGN - self.used[-1]
        if self.used[-1] + pad + length > self.LIMIT:
            if len(self.banks) >= self.max_banks:
                self.overflow += 1
                return None
            self.banks.append(bytearray(b'\x80' * self.BANK))
            self.used.append(0)
            pad = 0
        bank = len(self.banks) - 1
        start = self.used[-1] + pad
        self.banks[bank][start:start + length] = data[:length]
        self.used[-1] = start + length
        return bank, start, length, ls, 0


class SegaPCMTarget:
    name = 'segapcm'
    clock = 8000000
    system = 'SegaPCM'

    def __init__(self, max_banks=None, max_sample=0, resample=False):
        self.builder = SegaBankBuilder(max_banks=min(max_banks or 32, 32))
        self.info = {}
        self.plans = {}
        self.max_sample = max_sample
        self.resample = resample
    def setup(self, vgm):
        vgm.clock(0x38, self.clock)
        struct.pack_into('<I', vgm.hdr, 0x3C, 0x00F8000D)

    def add_zone(self, sf, zone):
        key = id(zone)
        if key in self.info:
            return self.info[key]
        s2 = zone.sample2
        plan_key = (id(sf), zone.sample.index, s2.index if s2 is not None else -1,
                    zone.loop_start, zone.loop_end, bool(zone.loop))
        plan = self.plans.get(plan_key, False)
        if plan is False:
            data = bytes((b + 128) & 0xFF for b in sf.sample_bytes(zone))  # SegaPCM は 0x80 中心の符号なし
            plan = build_segments(data, zone, self.builder.add, 0xFF00,
                                  self.max_sample, self.resample, signed=False,
                                  force_factor=getattr(self, 'force', {}).get(plan_key, 0))
            self.plans[plan_key] = plan
        if plan is None:
            return None
        segments, loop, total_len, factor = plan
        info = SampleInfo(segments, loop, total_len, zone.sample.rate / factor, zone)
        self.info[key] = info
        return info

    def write_rom(self, vgm):
        raw = b''.join(bytes(b) for b in self.builder.banks)
        size = 0x10000
        while size < len(raw) and size < 0x400000:
            size <<= 1
        if size < len(raw):
            print('warning: SegaPCM ROM is larger than 4MB; truncating', file=sys.stderr)
            raw = raw[:0x400000]
        raw = raw.ljust(size, b'\x80')
        vgm.block(0x80, struct.pack('<II', size, 0) + raw)

    def freq(self, info, note, bend):
        rate = info.rate * (2.0 ** ((note - info.root + info.coarse + info.fine / 100.0 + bend) / 12.0))
        f = int(round(rate * 32768.0 / self.clock))
        return max(1, min(255, f))

    def play_rate(self, freq):
        return freq * self.clock / 32768.0

    def wr(self, vgm, addr, val):
        vgm.cmd(0xC0, addr & 0xFF, (addr >> 8) & 0xFF, val & 0xFF)

    def qpair(self, gl, gr):
        # 実機のエンジン（vgm_pcm.c）は 7 ビットで掛ける。32 で従来の音量に合わせる。
        return (int(round(max(0.0, min(1.0, gl)) * 32.0)),
                int(round(max(0.0, min(1.0, gr)) * 32.0)))

    def _control(self, seg):
        return ((seg.bank & 0x1F) << 3) | (0 if seg.loop else 2)

    def note_on(self, vgm, voice, seg, freq, gl, gr):
        b = voice * 8
        lo, ro = self.qpair(gl, gr)
        loop = seg.start + seg.loop_start if seg.loop else seg.start
        self.wr(vgm, b + 0x86, 1)                       # 止めてから設定
        self.wr(vgm, b + 2, lo)
        self.wr(vgm, b + 3, ro)
        # 番地は 8.8 固定小数点。0x84/0x85 はバイト番地の下位/上位、low が小数。
        self.wr(vgm, b + 4, loop & 0xFF)
        self.wr(vgm, b + 5, (loop >> 8) & 0xFF)
        # 終了番地は 8 ビットの「上位バイト - 1」。エンジンは end = regs[6]+1 で比べる。
        self.wr(vgm, b + 6, max(0, ((seg.start + seg.length) >> 8) - 1) & 0xFF)
        self.wr(vgm, b + 7, freq)
        self.wr(vgm, b + 0x84, seg.start & 0xFF)
        self.wr(vgm, b + 0x85, (seg.start >> 8) & 0xFF)
        self.wr(vgm, b + 0x86, self._control(seg))

    def note_off(self, vgm, voice, seg):
        self.wr(vgm, voice * 8 + 0x86, self._control(seg) | 1)

    def set_volume(self, vgm, voice, info, gl, gr):
        b = voice * 8
        lo, ro = self.qpair(gl, gr)
        self.wr(vgm, b + 2, lo)
        self.wr(vgm, b + 3, ro)

    def set_freq(self, vgm, voice, freq):
        self.wr(vgm, voice * 8 + 7, freq)


# ---------------------------------------------------------------- YM2151（簡易）
OPM_NOTE = [14, 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13]


def opm_kc(note):
    octv = note // 12 - 1
    k = note % 12
    if k == 0:
        octv -= 1
    return (max(0, min(7, octv)) << 4) | OPM_NOTE[k]


class YM2151Target:
    name = 'ym2151'
    clock = 3579545
    system = 'YM2151'

    def __init__(self):
        self.voice_note = [-1] * 8
        self.voice_time = [0] * 8
        self.used = 0
        self.time = 0

    def setup(self, vgm):
        vgm.clock(0x30, self.clock)
        for ch in range(8):
            vgm.cmd(0x54, 0x20 + ch, 0xC0 | (4 << 3) | 7)
            for op in range(4):
                s = ch + 8 * op
                vgm.cmd(0x54, 0x40 + s, 0x01)
                vgm.cmd(0x54, 0x60 + s, 0x7F if op else 0x20)
                vgm.cmd(0x54, 0x80 + s, 0x1F)
                vgm.cmd(0x54, 0xA0 + s, 0x00 if op == 0 else 0x7F)
                vgm.cmd(0x54, 0xC0 + s, 0x00)
                vgm.cmd(0x54, 0xE0 + s, 0x0C if op == 0 else 0x0A)
        vgm.cmd(0x54, 0x08, 0x00)

    def add_zone(self, sf, zone):
        return None

    def write_rom(self, vgm):
        pass

    def freq(self, info, note, bend):
        return 0

    def set_freq(self, vgm, voice, freq):
        pass

    def _alloc(self, note, t):
        free = [i for i in range(8) if self.voice_note[i] < 0]
        if free:
            ch = free[0]
        else:
            ch = min(range(8), key=lambda i: self.voice_time[i])
        self.voice_note[ch] = note
        self.voice_time[ch] = t
        return ch

    def note_on(self, vgm, voice, info, freq, gl, gr, note=0, t=0):
        ch = voice if voice is not None and 0 <= voice < 8 else self._alloc(note, t)
        self.voice_note[ch] = note
        self.voice_time[ch] = t
        lv = max(0.0, min(1.0, gl)) * 127.0
        tl = max(0, min(127, int(round((127.0 - lv) / 2.0)) - 8))
        vgm.cmd(0x54, 0x28 + ch, opm_kc(note))
        vgm.cmd(0x54, 0x30 + ch, 0)
        vgm.cmd(0x54, 0x60 + ch, tl)
        vgm.cmd(0x54, 0x08, 0x08 | ch)
        return ch

    def note_off(self, vgm, voice, info):
        if voice is not None and 0 <= voice < 8:
            vgm.cmd(0x54, 0x08, voice & 7)
            self.voice_note[voice] = -1

    def set_volume(self, vgm, voice, info, gl, gr):
        if voice is not None and 0 <= voice < 8:
            lv = max(0.0, min(1.0, gl)) * 127.0
            tl = max(0, min(127, int(round((127.0 - lv) / 2.0)) - 8))
            vgm.cmd(0x54, 0x60 + voice, tl)

    def set_freq(self, vgm, voice, freq):
        pass


# ---------------------------------------------------------------- シーケンサー
class _DummyZone:
    pan = 0
    atten = 0                           # YM2151 の声で CC7/10/11・ベンドが来たとき make_gain が使う（2026-11-14: 無くて落ちていた）


class Channel:
    __slots__ = ('bank_msb', 'bank_lsb', 'program', 'vol', 'expr', 'pan',
                 'sustain', 'bend', 'bend_range', 'rpn_msb', 'rpn_lsb')

    def __init__(self):
        self.bank_msb = 0
        self.bank_lsb = 0
        self.program = 0
        self.vol = 100
        self.expr = 127
        self.pan = 64
        self.sustain = False
        self.bend = 0.0
        self.bend_range = 2.0
        self.rpn_msb = 127
        self.rpn_lsb = 127


class Voice:
    __slots__ = ('index', 'active', 'channel', 'note', 'info', 'zone',
                 'gl', 'gr', 'freq', 'started', 'held', 'vel',
                 'base', 'panl', 'panr', 'env', 'last_l', 'last_r',
                 'pedal_held', 'segments', 'seg', 'seg_index', 'seg_next',
                 'rate_hz', 'env_next')

    def __init__(self):
        self.index = -1
        self.active = False
        self.channel = -1
        self.note = -1
        self.info = None
        self.zone = None
        self.gl = 0.0
        self.gr = 0.0
        self.freq = 1
        self.started = 0.0
        self.held = False
        self.vel = 100
        self.base = 1.0
        self.panl = 0.7071
        self.panr = 0.7071
        self.env = None
        self.last_l = -1
        self.last_r = -1
        self.pedal_held = False
        self.segments = []
        self.seg = None
        self.seg_index = 0
        self.seg_next = None
        self.rate_hz = 1.0
        self.env_next = None


class Sequencer:
    def __init__(self, target, sfs, voices, max_layers=0):
        self.target = target
        self.sfs = sfs
        self.max_layers = max_layers
        self.channels = [Channel() for _ in range(16)]
        self.voices = [Voice() for _ in range(voices)]
        for i, v in enumerate(self.voices):
            v.index = i
        self.zone_cache = {}
        self.steals = 0

    def find_zones(self, ch, note, vel):
        c = self.channels[ch]
        # MIDI チャンネル 10 に加え、XG/GS の bank MSB 127 もドラム。
        # ドラムのキットはプログラムチェンジで選ぶ（GS / GM2。2026-11-20: 以前は 0 = スタンダードに決め打ちで、キットの指定が効かなかった）。
        # そのキットに音が無ければスタンダードへ戻す（GS の決まり）
        drum = ch == 9 or c.bank_msb == 127
        if drum:
            bank, program = 128, c.program
        else:
            bank = (c.bank_msb << 7) | c.bank_lsb
            program = c.program
        key = (bank, program, note, vel, ch == 9)
        if key in self.zone_cache:
            return self.zone_cache[key]
        sf, zones = self.sfs.find_all(bank, program, note, vel)
        if not zones and drum and program != 0:
            sf, zones = self.sfs.find_all(128, 0, note, vel)
        if not zones and ch != 9:
            sf, zones = self.sfs.find_all(0, program, note, vel)
        if self.max_layers and len(zones) > self.max_layers:
            # 実機向けの間引き: 一番大きい（attenuation が小さい）層を残す。
            allz = zones
            zones = sorted(zones, key=lambda z: z.atten)[:self.max_layers]
            if LAYER_GAIN and all(hasattr(z, 'sample') and hasattr(z, 'atten') for z in allz):   # 試験の偽の層は除く
                zones = [layer_boost(z, allz, zones) for z in zones]
        self.zone_cache[key] = (sf, zones)
        return sf, zones

    @staticmethod
    def make_gain(zone, vel, ch):
        return Sequencer._make_gain(zone, vel, ch) * getattr(zone, 'boost', 1.0)

    @staticmethod
    def _make_gain(zone, vel, ch):
        # SF2 の既定モジュレータ（SF2.01 8.4.1 / 8.4.5 / 8.4.7）:
        # velocity・CC7・CC11 は concave で 960cB の減衰を加える。
        # initialAttenuation は EMU8k/10k 互換で 0.4 倍。
        att = SF2_ATTENUATION_SCALE * zone.atten
        att += SF2_PEAK_ATTENUATION * (
            concave_att(vel) + concave_att(ch.vol) + concave_att(ch.expr))
        att = max(0.0, min(1440.0, att))
        return 10.0 ** (-att / 200.0)

    @staticmethod
    def make_pan(zone, ch):
        # SF2.01 8.4.6: CC10 は bipolar linear、amount 500。
        # 127 だけは 127/128 に写す（64 が中央）。
        cc = max(0, min(127, int(ch.pan)))
        if cc >= 127:
            pan_mod = 500.0 * 127.0 / 128.0
        else:
            pan_mod = -500.0 + 1000.0 * cc / 128.0
        pan = max(-500.0, min(500.0, zone.pan + pan_mod))
        th = (pan + 500.0) / 1000.0 * math.pi / 2.0
        return math.cos(th), math.sin(th)

    def _alloc(self, t, exclude=None):
        exclude = exclude or set()
        free = [v for v in self.voices if not v.active and v.index not in exclude]
        if free:
            return free[0]
        cand = [v for v in self.voices if v.active and v.index not in exclude]
        if not cand:
            return None
        self.steals += 1
        # リリース中／ドラムの一発を先に返し、次に古い声を切る。
        return min(cand, key=lambda v: (0 if not v.held else 1, v.started))

    def _set_gain(self, v, t):
        eg = v.env.gain(t) if v.env is not None else 1.0
        v.gl = v.panl * v.base * eg
        v.gr = v.panr * v.base * eg

    def _write_volume(self, vgm, v, force=False):
        if v.info is None or not hasattr(self.target, 'qpair'):
            self.target.set_volume(vgm, v.index, v.info, v.gl, v.gr)
            return
        q = self.target.qpair(v.gl, v.gr)
        step = max(1, VOLUME_STEP)
        if (force or abs(q[0] - v.last_l) >= step or abs(q[1] - v.last_r) >= step):
            self.target.set_volume(vgm, v.index, v.info, v.gl, v.gr)
            v.last_l, v.last_r = q

    def _schedule(self, v, t):
        nxt = v.env.next_change(t) if v.env is not None else None
        if v.env is not None:
            iv = v.env.next_interval(t)
            if iv is not None:
                cand = t + iv
                nxt = cand if nxt is None else min(nxt, cand)
        if nxt is not None and nxt <= t + 1e-9:
            nxt = t + ENV_MIN_TICK
        v.env_next = nxt

    def _start_segment(self, vgm, v, t, index):
        v.seg_index = index
        v.seg = v.segments[index]
        self.target.note_on(vgm, v.index, v.seg, v.freq, v.gl, v.gr)
        if hasattr(self.target, 'qpair'):
            v.last_l, v.last_r = self.target.qpair(v.gl, v.gr)
        if v.seg.loop:
            v.seg_next = None
        else:
            v.seg_next = t + v.seg.play_len / max(1.0, v.rate_hz)

    def _advance_segment(self, vgm, v, t):
        nxt = v.seg.next
        if nxt < 0:
            # ループしないサンプルの終わり（エンジンもここで止まる）。
            self.target.note_off(vgm, v.index, v.seg)
            v.active = False
            v.env_next = v.seg_next = None
            return False
        self._start_segment(vgm, v, t, nxt)
        return True

    def _release_voice(self, vgm, v, t):
        v.held = False
        v.pedal_held = False
        if v.env is None:
            self.target.note_off(vgm, v.index, v.seg)
            v.active = False
            return
        v.env.release(t)
        if v.env.done:
            v.gl = v.gr = 0.0
            self._write_volume(vgm, v)
            self.target.note_off(vgm, v.index, v.seg)
            v.active = False
            return
        self._schedule(v, t)

    def note_on(self, vgm, t, ch, note, vel, target):
        c = self.channels[ch]
        if target.name == 'ym2151':
            g = (vel / 127.0) * (c.vol / 127.0) * (c.expr / 127.0)
            gl, gr = self.make_pan(_DummyZone(), c)
            gl *= g
            gr *= g
            v = self._alloc(t)
            v.active = True
            v.channel = ch
            v.note = note
            v.info = None
            v.zone = None
            v.gl, v.gr = gl, gr
            v.freq = 0
            v.started = t
            v.held = True
            v.pedal_held = False
            v.vel = vel
            v.env = None
            v.last_l = v.last_r = -1
            v.segments = []
            v.seg = None
            v.seg_next = None
            v.env_next = None
            target.note_on(vgm, v.index, None, 0, gl, gr, note=note, t=t)
            return v
        sf, zones = self.find_zones(ch, note, vel)
        if not zones:
            return None
        used = set()
        first = None
        for zone in zones:
            info = target.add_zone(sf, zone)
            if info is None or not info.segments:
                continue
            v = self._alloc(t, used)
            if v is None:
                break
            used.add(v.index)
            panl, panr = self.make_pan(zone, c)
            base = self.make_gain(zone, vel, c)
            env = VolumeEnvelope(info, note, t)
            freq = target.freq(info, note, c.bend)
            rate_hz = target.play_rate(freq)
            v.active = True
            v.channel = ch
            v.note = note
            v.info = info
            v.zone = zone
            v.base = base
            v.panl, v.panr = panl, panr
            v.env = env
            v.freq = freq
            v.started = t
            v.held = True
            v.pedal_held = False
            v.vel = vel
            v.segments = info.segments
            v.rate_hz = max(1.0, rate_hz)
            v.env_next = None
            self._set_gain(v, t)
            self._start_segment(vgm, v, t, 0)
            self._schedule(v, t)
            if first is None:
                first = v
        return first

    def note_off(self, vgm, t, ch, note):
        c = self.channels[ch]
        for v in self.voices:
            if not (v.active and v.channel == ch and v.note == note and v.held):
                continue
            v.held = False
            if (ch == 9 or c.bank_msb == 127) and v.info is not None and not v.info.loop:
                # ドラムの一発は note-off で切らず、サンプルの終わりまで鳴らす
                # （XG/GS は ch10 以外も bank MSB 127 でドラムになる）。
                continue
            if c.sustain:
                v.pedal_held = True             # ペダルを離すまで保留
            else:
                self._release_voice(vgm, v, t)

    def pedal(self, vgm, t, ch, down):
        c = self.channels[ch]
        c.sustain = down
        if not down:
            for v in self.voices:
                if v.active and v.channel == ch and v.pedal_held:
                    self._release_voice(vgm, v, t)

    def update_channel(self, vgm, t, ch):
        c = self.channels[ch]
        for v in self.voices:
            if not (v.active and v.channel == ch):
                continue
            v.base = self.make_gain(v.zone if v.zone is not None else _DummyZone(), v.vel, c)
            v.panl, v.panr = self.make_pan(v.zone if v.zone is not None else _DummyZone(), c)
            self._set_gain(v, t)
            self._write_volume(vgm, v)
            if v.zone is not None:
                old_rate = v.rate_hz
                v.freq = self.target.freq(v.info, v.note, c.bend)
                new_rate = self.target.play_rate(v.freq)
                if new_rate > 0:
                    if old_rate > 0 and v.seg_next is not None and t < v.seg_next:
                        v.seg_next = t + (v.seg_next - t) * old_rate / new_rate
                    v.rate_hz = new_rate
                self.target.set_freq(vgm, v.index, v.freq)

    def tick(self, vgm, t):
        """包絡線と区間の切り替えを進める。"""
        for v in self.voices:
            if not v.active or v.env is None:
                continue
            due_env = v.env_next is not None and v.env_next <= t + 1e-9
            due_seg = v.seg_next is not None and v.seg_next <= t + 1e-9
            if not due_env and not due_seg:
                continue
            self._set_gain(v, t)
            if v.env.done:
                v.gl = v.gr = 0.0
                self._write_volume(vgm, v)
                self.target.note_off(vgm, v.index, v.seg)
                v.active = False
                v.env_next = v.seg_next = None
                continue
            if due_seg:
                if not self._advance_segment(vgm, v, t):
                    continue
            self._write_volume(vgm, v)
            self._schedule(v, t)

    def next_env_time(self):
        best = None
        for v in self.voices:
            if not v.active:
                continue
            for x in (v.env_next, v.seg_next):
                if x is not None and (best is None or x < best):
                    best = x
        return best

    def any_active(self):
        return any(v.active for v in self.voices)

    def stop_all(self, vgm, t):
        for v in self.voices:
            if v.active:
                self._release_voice(vgm, v, t)

    def hard_stop(self, vgm):
        for v in self.voices:
            if v.active:
                self.target.note_off(vgm, v.index, v.seg)
                v.active = False


# ---------------------------------------------------------------- ROM の予算（--rom-budget、2026-11-14）
ROM_MAX_FACTOR = 64                 # 間引きの上限
ROM_FLOOR_CENTS = -3600             # 最低音での帯域が 22.05kHz の 1/8（約 2.7kHz）を切るまでは縮めない
ROM_MIN_LOOP = 16                   # 間引いた後のループの最短（標本）
ROM_MIN_LEN = 64                    # ループしない標本の最短


def icents(x):
    """floor(1200 * log2(x))（x は 1 以上の整数）。整数だけで計算する（C 版と同じ結果にするため）。"""
    n = x.bit_length() - 1
    m = x << (31 - n) if n <= 31 else x >> (n - 31)        # Q31、[2^31, 2^32)
    frac = 0
    for _ in range(24):
        m = (m * m) >> 31
        frac <<= 1
        if m >= (1 << 32):
            m >>= 1
            frac |= 1
    return n * 1200 + ((frac * 1200) >> 24)


def rom_budget_factors(events, seq, budget, max_sample=0, resample=False):
    """曲が使う標本（plan）ごとの間引きの倍率を決める。返り値は {plan_key: 倍率}（1 は入れない）。

    合計が budget を超えていたら、「縮めても損が小さい」標本から半分ずつ間引く。損の小ささは
    余裕 M = 1200*log2(その標本を鳴らすいちばん低い音での再生の速さ / (44100 * 倍率))（セント）:
    0 以上なら出力（44.1kHz）の帯域を全部保てる。高い音程で鳴らす標本ほど余裕が大きく、先に縮む。
    標本は切らない（余韻が残る）。ループは ROM_MIN_LOOP 標本以上を保つ。
    """
    plans = {}
    order = []
    for _t, typ, ch, data in events:
        if typ == 0x90:
            note = data[0] & 0x7F
            sf, zones = seq.find_zones(ch, note, data[1] & 0x7F)
            for zone in zones:
                s2 = zone.sample2
                key = (id(sf), zone.sample.index, s2.index if s2 is not None else -1,
                       zone.loop_start, zone.loop_end, bool(zone.loop))
                u = (note - zone.root + zone.coarse) * 100 + zone.fine
                p = plans.get(key)
                if p is None:
                    n = zone.sample.end - zone.sample.start
                    if s2 is not None:
                        n = min(n, s2.end - s2.start)
                    loop = bool(zone.loop) and zone.loop_end > zone.loop_start + 1
                    ls = zone.loop_start - zone.sample.start if loop else 0
                    if loop:
                        n = min(n, zone.loop_end - zone.sample.start)
                        if n <= ls + 1:
                            loop = False
                    p = {'key': key, 'len': n, 'ls': ls, 'loop': loop,
                         'rate': zone.sample.rate, 'u': u, 'f': 1}
                    plans[key] = p
                    order.append(p)
                elif u < p['u']:
                    p['u'] = u
        elif typ == 0xC0:
            seq.channels[ch].program = data[0] & 0x7F
        elif typ == 0xB0:
            cc, val = data[0], data[1]
            if cc == 0:
                seq.channels[ch].bank_msb = val
            elif cc == 32:
                seq.channels[ch].bank_lsb = val
    seq.channels = [Channel() for _ in range(16)]
    c441 = icents(44100)

    def size(p, f):
        n = p['len'] // f
        if max_sample and not resample and n > max_sample:
            n = max_sample
        return n

    def margin(p, f):
        return icents(max(1, p['rate'])) + p['u'] - c441 - 1200 * (f.bit_length() - 1)

    def allowed(p, f, floor):
        if f > ROM_MAX_FACTOR:
            return False
        n = p['len'] // f
        if p['loop']:
            if n - p['ls'] // f < ROM_MIN_LOOP:
                return False
        elif n < ROM_MIN_LEN:
            return False
        return floor is None or margin(p, f) >= floor

    total = sum(size(p, 1) for p in order)
    before = total
    # 1 段目: 品質の下限（ROM_FLOOR_CENTS）まで。2 段目: それでも足りなければ下限を越えて縮める（こもるが、切れるよりよい）
    below = False
    for floor in (ROM_FLOOR_CENTS, None):
        while total > budget:
            best = None
            bk = None
            for i, p in enumerate(order):
                f2 = p['f'] * 2
                if not allowed(p, f2, floor):
                    continue
                k = (margin(p, f2), size(p, p['f']), -i)
                if bk is None or k > bk:
                    best, bk = p, k
            if best is None:
                break
            total -= size(best, best['f']) - size(best, best['f'] * 2)
            best['f'] *= 2
            if floor is None:
                below = True
    shrunk = sum(1 for p in order if p['f'] > 1)
    return {p['key']: p['f'] for p in order if p['f'] > 1}, before, total, len(order), shrunk, below


# ---------------------------------------------------------------- 捨てた層の音量（2026-11-14）
LAYER_GAIN = True                   # --layers で層を捨てたとき、その分の音量を残した層に足す（--no-layer-gain で切る）


def _same_layer(a, b):
    """同じ音として重なる層か（足し合わさる = 振幅で足す）: 標本・音程・定位が同じ。"""
    return (a.sample is b.sample and a.sample2 is b.sample2 and a.root == b.root and
            a.fine == b.fine and a.coarse == b.coarse and a.pan == b.pan)


def layer_boost(z, allz, kept):
    """残した層 z に、捨てた層の音量を足す倍率を付けた写しを返す。

    捨てた層のうち z と同じ音（_same_layer）は振幅で、違う音はエネルギーで足す。捨てた層は、残した層のうち
    同じ音のものへ割り振り、無ければいちばん大きい残した層（z が先頭なら z）が受け持つ。
    SF2 の initialAttenuation（0.4 倍、EMU 互換）だけで比べる（ベロシティ・CC は層の間で同じなので打ち消し合う）。
    MuseScore_General のディストーション・ギターは同じ標本の 2 層で、1 層にすると 6dB 小さくなっていた。
    """
    def g(x):
        return 10.0 ** (-SF2_ATTENUATION_SCALE * x.atten / 200.0)
    amp = g(z)
    power = 0.0
    for d in allz:
        if any(d is k for k in kept):
            continue
        owner = next((k for k in kept if _same_layer(k, d)), kept[0])
        if owner is not z:
            continue
        if _same_layer(z, d):
            amp += g(d)
        else:
            power += g(d) * g(d)
    boost = math.sqrt(amp * amp + power) / g(z)
    if boost == 1.0:
        return z
    zz = copy.copy(z)
    zz.boost = boost
    return zz


def voice_demand(events, sfs, max_layers=0):
    """曲全体で同時に鳴る声（レイヤーを含む）の最大数をざっくり数える。

    SegaPCM（16 声）へ切り替えてよいかの判断に使う。ペダルで保留した声も数える。
    """
    seq = Sequencer(None, sfs, 0, max_layers=max_layers)
    active = {}
    pedal_held = [[] for _ in range(16)]
    pedal = [False] * 16
    cur = 0
    peak = 0
    for _t, typ, ch, data in events:
        if typ == 0xC0:
            seq.channels[ch].program = data[0] & 0x7F
        elif typ == 0xB0:
            cc, val = data[0], data[1]
            c = seq.channels[ch]
            if cc == 0:
                c.bank_msb = val
            elif cc == 32:
                c.bank_lsb = val
            elif cc == 64:
                if val < 64 and pedal[ch]:
                    pedal[ch] = False
                    for n in pedal_held[ch]:
                        cur -= n
                    pedal_held[ch] = []
                elif val >= 64:
                    pedal[ch] = True
        elif typ == 0x90:
            note = data[0] & 0x7F
            sf, zones = seq.find_zones(ch, note, data[1] & 0x7F)
            n = len(zones)
            if n:
                active.setdefault((ch, note), []).append(n)
                cur += n
                if cur > peak:
                    peak = cur
        elif typ == 0x80:
            key = (ch, data[0] & 0x7F)
            arr = active.get(key)
            if arr:
                n = arr.pop()
                if pedal[ch]:
                    pedal_held[ch].append(n)
                else:
                    cur -= n
    return peak


def run(target_name, midi_path, out_path, sf2_paths, title, author, loop, tail,
        layers=0, max_sample=0, resample=False, max_banks=0,
        env_ms=3.0, env_max_ms=50.0, volume_step=1, rom_budget=0, layer_gain=True):
    global ENV_MIN_TICK, ENV_MAX_TICK, VOLUME_STEP, LAYER_GAIN
    LAYER_GAIN = layer_gain
    ENV_MIN_TICK = max(0.001, env_ms / 1000.0)
    ENV_MAX_TICK = max(ENV_MIN_TICK, env_max_ms / 1000.0)
    VOLUME_STEP = max(1, int(volume_step))
    fmt, div, tracks = parse_smf(midi_path)
    tempo = TempoMap(tracks, div)
    events = midi_events(tracks, tempo)
    sfs = SoundFontSet(sf2_paths)
    auto = target_name == 'auto'
    if auto:
        demand = voice_demand(events, sfs, layers)
        target_name = 'segapcm' if demand <= SEGA_VOICE_LIMIT else 'c352'
        print('auto: max %d voices -> %s' % (demand, target_name), flush=True)

    def make_target(name):
        cls = {'c352': C352Target, 'c140': C140Target, 'segapcm': SegaPCMTarget, 'ym2151': YM2151Target}[name]
        if name == 'ym2151':
            return cls()
        return cls(max_banks=max_banks or None, max_sample=max_sample, resample=resample)

    def target_voices(name):
        return 32 if name == 'c352' else 24 if name == 'c140' else 16 if name == 'segapcm' else 8

    def scan(target, seq):
        if target.name == 'ym2151':
            return
        # 本番と同じ順で bank/program/CC を進めながら、使う sample をバンクへ置く
        for t, typ, ch, data in events:
            if typ == 0x90:
                sf, zones = seq.find_zones(ch, data[0] & 0x7F, data[1] & 0x7F)
                for zone in zones:
                    target.add_zone(sf, zone)
            elif typ == 0xC0:
                seq.channels[ch].program = data[0] & 0x7F
            elif typ == 0xB0:
                cc, val = data[0], data[1]
                c = seq.channels[ch]
                if cc == 0:
                    c.bank_msb = val
                elif cc == 32:
                    c.bank_lsb = val
        seq.channels = [Channel() for _ in range(16)]

    force = {}
    if rom_budget and target_name != 'ym2151':
        force, before, after, nplan, nshrunk, below = rom_budget_factors(
            events, Sequencer(None, sfs, 0, max_layers=layers), rom_budget, max_sample, resample)
        print('rom budget: %d -> %d bytes (budget %d), %d of %d samples reduced' %
              (before, after, rom_budget, nshrunk, nplan), flush=True)
        if below:
            print('warning: some samples were reduced below the quality floor to fit the ROM budget', file=sys.stderr)
        if after > rom_budget:
            print('warning: the samples do not fit in the ROM budget', file=sys.stderr)
    target = make_target(target_name)
    target.force = force
    seq = Sequencer(target, sfs, target_voices(target_name), max_layers=layers)
    scan(target, seq)
    if auto and target_name == 'segapcm' and target.builder.overflow:
        print('auto: SegaPCM ROM (2MB) overflow -> c352', flush=True)
        target_name = 'c352'
        target = make_target(target_name)
        target.force = force
        seq = Sequencer(target, sfs, target_voices(target_name), max_layers=layers)
        scan(target, seq)

    vgm = Vgm()
    target.setup(vgm)
    target.write_rom(vgm)
    if hasattr(target, 'builder'):
        if target.builder.truncated:
            print('warning: %d sample segment(s) were truncated' % target.builder.truncated, file=sys.stderr)
        if target.builder.overflow:
            print('warning: %d sample layer(s) did not fit in the ROM banks' % target.builder.overflow, file=sys.stderr)

    cur_smp = 0
    cur_t = 0.0

    def wait_to(t):
        nonlocal cur_smp, cur_t
        smp = int(round(t * RATE))
        if smp > cur_smp:
            vgm.wait(smp - cur_smp)
            cur_smp = smp
        cur_t = t

    def handle(t, typ, ch, data):
        c = seq.channels[ch]
        if typ == 0x90:
            seq.note_on(vgm, t, ch, data[0] & 0x7F, data[1] & 0x7F, target)
        elif typ == 0x80:
            seq.note_off(vgm, t, ch, data[0] & 0x7F)
        elif typ == 0xC0:
            c.program = data[0] & 0x7F
        elif typ == 0xB0:
            cc, val = data[0], data[1]
            if cc == 0:
                c.bank_msb = val
            elif cc == 32:
                c.bank_lsb = val
            elif cc == 7:
                c.vol = val
                seq.update_channel(vgm, t, ch)
            elif cc == 11:
                c.expr = val
                seq.update_channel(vgm, t, ch)
            elif cc == 10:
                c.pan = val
                seq.update_channel(vgm, t, ch)
            elif cc == 64:
                seq.pedal(vgm, t, ch, val >= 64)
            elif cc in (120, 123):
                seq.stop_all(vgm, t)
            elif cc == 121:
                c.bend = 0.0
                c.vol = 100
                c.expr = 127
                c.pan = 64
                c.sustain = False
                c.rpn_msb = c.rpn_lsb = 127
                seq.update_channel(vgm, t, ch)
            elif cc == 101:
                c.rpn_msb = val
            elif cc == 100:
                c.rpn_lsb = val
            elif cc == 6 and c.rpn_msb == 0 and c.rpn_lsb == 0:
                c.bend_range = val
            elif cc == 38 and c.rpn_msb == 0 and c.rpn_lsb == 0:
                c.bend_range = max(0.0, c.bend_range + val / 100.0)
        elif typ == 0xE0:
            c.bend = (((data[1] & 0x7F) << 7) | (data[0] & 0x7F)) - 8192
            c.bend = c.bend / 8192.0 * c.bend_range
            seq.update_channel(vgm, t, ch)

    # MIDI のイベントと、声ごとに予約した包絡線の更新を同じ時間軸で進める。
    pos = 0
    while pos < len(events):
        te = events[pos][0]
        env_t = seq.next_env_time()
        if env_t is not None and env_t + 1e-9 < te:
            wait_to(env_t)
            seq.tick(vgm, env_t)
            continue
        wait_to(te)
        while pos < len(events) and events[pos][0] <= te + 1e-9:
            _, typ, ch, data = events[pos]
            handle(te, typ, ch, data)
            pos += 1
        while True:
            env_t = seq.next_env_time()
            if env_t is None or env_t > te + 1e-9:
                break
            seq.tick(vgm, te)

    # 最後のイベントの後は、残っている声をリリースして tail 秒まで包絡線を進める。
    seq.stop_all(vgm, cur_t)
    end_t = cur_t + max(0.0, tail)
    while True:
        env_t = seq.next_env_time()
        if env_t is None or env_t > end_t + 1e-9:
            break
        wait_to(env_t)
        seq.tick(vgm, env_t)
    seq.hard_stop(vgm)
    # VGM のループ位置は 0x1C からの相対。データの先頭（0x100）へ戻す。
    loop_ofs = (0x100 - 0x1C) if loop else 0
    struct.pack_into('<I', vgm.hdr, 0x1C, loop_ofs)
    struct.pack_into('<I', vgm.hdr, 0x20, vgm.samples if loop else 0)
    vgm.save(out_path, title, target.system, author,
             sf2_notes(sfs) if target_name != 'ym2151' else b'')
    print('%s: %s, %d samples, %.2f s, %d voices, %d steals, %d bytes' %
          (out_path, target_name, vgm.samples, vgm.samples / RATE,
           len(seq.voices), seq.steals, os.path.getsize(out_path)))


def default_sf2():
    """--sf2 を省いたときの GM 音源。"""
    env = os.environ.get('SGNANO_SF2')
    if env and os.path.exists(env):
        return [env]
    for p in ('/usr/share/sounds/sf2/MuseScore_General_Full.sf2',
              '/mnt/c/Temp/MS_Basic.sf2'):       # どちらも MuseScore_General（MIT）。ライセンスの混ざった SF2（TimGM6mb など）は既定にしない（2026-11-14 ユーザー指示）
        if os.path.exists(p):
            return [p]
    return []


def main():
    ap = argparse.ArgumentParser(description='SMF -> VGM converter (host)')
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--chip', choices=['c352', 'c140', 'segapcm', 'auto', 'ym2151'], default='c352',
                    help='auto = 14 声以下なら segapcm、それ以上は c352')
    ap.add_argument('--sf2', action='append', default=[], help='SoundFont 2 (repeatable; default: MuseScore_General lossless)')
    ap.add_argument('--title', default=None)
    ap.add_argument('--author', default='')
    ap.add_argument('--loop', action='store_true')
    ap.add_argument('--tail', type=float, default=2.0,
                    help='last-event 後のリリースを最大この秒数まで残す (default 2.0)')
    ap.add_argument('--compact', action='store_true',
                    help='実機向け: 1 レイヤー・サンプル間引き・4MB ROM')
    ap.add_argument('--layers', type=int, default=0, help='最大レイヤー数 (0=全部)')
    ap.add_argument('--max-sample', type=int, default=0, help='1 サンプルの最大バイト数 (0=無制限)')
    ap.add_argument('--resample', action='store_true', help='--max-sample を超える標本を間引く')
    ap.add_argument('--max-banks', type=int, default=0, help='ROM バンク上限 (0=既定)')
    ap.add_argument('--no-layer-gain', action='store_true',
                    help='--layers で捨てた層の音量を残した層に足さない（2026-11-14 より前の出力と同じ）')
    ap.add_argument('--rom-budget', type=int, default=0,
                    help='標本の合計の上限（バイト、0=無し）。超えたら、鳴らす音程から見て損の小さい標本から間引く（切らない）')
    ap.add_argument('--env-ms', type=float, default=3.0, help='包絡線の最短更新間隔 (ms)')
    ap.add_argument('--env-max-ms', type=float, default=50.0, help='包絡線の最長更新間隔 (ms)')
    ap.add_argument('--volume-step', type=int, default=1, help='音量を書き換える最小差 (LSB)')
    args = ap.parse_args()
    if args.compact:
        if args.layers == 0:
            args.layers = 1
        if args.max_sample == 0:
            args.max_sample = 65536
        if args.max_banks == 0:
            args.max_banks = 64
        args.resample = True
    if args.chip != 'ym2151' and not args.sf2:
        args.sf2 = default_sf2()
    if args.chip != 'ym2151' and not args.sf2:
        ap.error('--sf2 is required for c352/c140/segapcm')
    for p in args.sf2:
        if not os.path.exists(p):
            ap.error('no such SoundFont: %s' % p)
    title = args.title or os.path.splitext(os.path.basename(args.input))[0]
    run(args.chip, args.input, args.output, args.sf2, title, args.author, args.loop, args.tail,
        args.layers, args.max_sample, args.resample, args.max_banks,
        args.env_ms, args.env_max_ms, args.volume_step, args.rom_budget, not args.no_layer_gain)


if __name__ == '__main__':
    main()
