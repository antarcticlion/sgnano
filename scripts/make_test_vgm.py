#!/usr/bin/env python3
"""VGMPLAY.SGX の試しの VGM を作る（2026-11-07）。

チップごとに数秒の短い曲を作る:
  t_ym2151.vgm  YM2151 の音階（サイン波に近い音色）
  t_ym2203.vgm  YM2203 の FM の音階と SSG の音
  t_ym2149.vgm  YM2149 の 3 声の分散和音
  t_oki.vgm     OKIM6258: 正弦のメロディを ADPCM にしてデータブロック（型 0x04）に入れ、DAC ストリーム（0x90〜0x95）で送る
  t_segapcm.vgm SegaPCM: ROM（データブロック 0x80）の正弦を、速さを変えて鳴らす
  t_ym2610.vgm YM2610 の FM の音階
  t_ym2610b.vgm YM2610B の FM の音階
  t_ym2610_adpcm.vgm YM2610 の ADPCM-A（データブロック 0x82）
  t_ym2608.vgm YM2608（OPNA）の FM の音階
  t_ym2608_rhythm.vgm YM2608 の ADPCM-A リズム（同梱の Tetorica ROM）
  t_ym3526.vgm YM3526（OPL）の音階
  t_ym3812.vgm YM3812（OPL2）の音階
  t_ymf262.vgm YMF262（OPL3）の音階
  t_nes.vgm    NES APU
  t_msm5205.vgm MSM5205
  t_c140.vgm   C140（Namco の PCM。データブロック 0x8D）
  t_fds.vgm    FDS（ファミコンの波形 1 声）
  t_huc6280.vgm HuC6280（PC エンジンの波形 6 声）
  t_k051649.vgm K051649（コナミ SCC の波形 5 声）
  t_okim6295.vgm OKIM6295（ADPCM 4 声。データブロック 0x8B）
  t_k054539.vgm K054539（コナミの PCM 8 声。データブロック 0x8C）
  t_c352.vgm   C352（Namco の PCM 32 声。データブロック 0x92）
  t_x68k.vgz    YM2151 + OKIM6258（X68000 の形）、gzip
使い方: make_test_vgm.py <出力のフォルダ>
"""
import gzip
import math
import os
import struct
import sys

RATE = 44100


class Vgm:
    def __init__(self):
        self.hdr = bytearray(0x100)
        self.data = bytearray()
        self.samples = 0
        self.hdr[0:4] = b'Vgm '
        struct.pack_into('<I', self.hdr, 0x08, 0x171)
        struct.pack_into('<I', self.hdr, 0x34, 0x100 - 0x34)

    def clock(self, off, hz):
        struct.pack_into('<I', self.hdr, off, hz)

    def cmd(self, *b):
        self.data += bytes(b)

    def wait(self, n):
        self.samples += n
        while n > 0:
            k = min(n, 65535)
            self.cmd(0x61, k & 0xFF, k >> 8)
            n -= k

    def wait_s(self, s):
        self.wait(int(s * RATE))

    def block(self, typ, payload):
        self.data += bytes([0x67, 0x66, typ]) + struct.pack('<I', len(payload)) + payload

    def save(self, path, title, chips):
        self.cmd(0x66)
        gd3 = bytearray()
        for s in [title, '', 'sgnano VGMPLAY test', '', chips, '', 'sgnano', '', '2026/11/07', 'make_test_vgm.py', '']:
            gd3 += (s + '\0').encode('utf-16-le')
        gd3blk = b'Gd3 ' + struct.pack('<II', 0x100, len(gd3)) + gd3
        body = bytes(self.hdr) + bytes(self.data)
        struct.pack_into('<I', self.hdr, 0x14, len(body) - 0x14)
        struct.pack_into('<I', self.hdr, 0x18, self.samples)
        whole = bytes(self.hdr) + bytes(self.data) + gd3blk
        whole = bytearray(whole)
        struct.pack_into('<I', whole, 0x04, len(whole) - 4)
        if path.endswith('.vgz'):
            with gzip.open(path, 'wb') as f:
                f.write(whole)
        else:
            open(path, 'wb').write(whole)


SCALE = [60, 62, 64, 65, 67, 69, 71, 72]


def hz(n):
    return 440.0 * 2 ** ((n - 69) / 12)


# ---- YM2151 ----
OPM_NOTE = [14, 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13]   # C, C#, D ... の KC の音名（C は 1 つ下のオクターブの 14）


def opm_kc(note):
    octv = note // 12 - 1
    k = note % 12
    if k == 0:
        octv -= 1
    return (max(0, min(7, octv)) << 4) | OPM_NOTE[k]


def opm_init(v, ch):
    w = lambda r, d: v.cmd(0x54, r, d)
    w(0x20 + ch, 0xC7)                    # L R、FB 0、CON 7（4 つとも出力）
    for op in range(4):
        s = ch + 8 * op
        w(0x40 + s, 0x01)                 # MUL 1
        w(0x60 + s, 0x00 if op == 0 else 0x7F)   # M1 だけ鳴らす
        w(0x80 + s, 0x1F)                 # AR 最大
        w(0xA0 + s, 0x00)
        w(0xC0 + s, 0x00)
        w(0xE0 + s, 0x0A)                 # RR


def opm_note(v, ch, note, on):
    if on:
        v.cmd(0x54, 0x28 + ch, opm_kc(note))
        v.cmd(0x54, 0x30 + ch, 0)
        v.cmd(0x54, 0x08, (1 << 3) | ch)
    else:
        v.cmd(0x54, 0x08, ch)


def t_ym2151(out):
    v = Vgm()
    v.clock(0x30, 3579545)
    for ch in range(3):
        opm_init(v, ch)
    for n in SCALE:
        opm_note(v, 0, n, True)
        v.wait_s(0.3)
        opm_note(v, 0, n, False)
        v.wait_s(0.05)
    for ch, n in enumerate([60, 64, 67]):
        opm_note(v, ch, n, True)
    v.wait_s(1.0)
    for ch in range(3):
        opm_note(v, ch, 0, False)
    v.wait_s(0.5)
    v.save(os.path.join(out, 't_ym2151.vgm'), 'YM2151 scale', 'YM2151')


# ---- YM2203 ----
def t_ym2203(out):
    v = Vgm()
    clk = 3993600
    v.clock(0x44, clk)
    w = lambda r, d: v.cmd(0x55, r, d)
    ch = 0
    w(0xB0 + ch, 0x07)                    # CON 7
    for op, off in enumerate([0, 8, 4, 12]):
        w(0x30 + ch + off, 0x01)
        w(0x40 + ch + off, 0x00 if op == 0 else 0x7F)
        w(0x50 + ch + off, 0x1F)
        w(0x60 + ch + off, 0x00)
        w(0x70 + ch + off, 0x00)
        w(0x80 + ch + off, 0x0A)
    for n in SCALE:
        f = hz(n)
        blk = 4
        fn = int(f * 144 * (1 << (21 - blk)) / clk)
        while fn > 2047 and blk < 7:
            blk += 1
            fn = int(f * 144 * (1 << (21 - blk)) / clk)
        w(0xA4 + ch, (blk << 3) | (fn >> 8))
        w(0xA0 + ch, fn & 0xFF)
        w(0x28, 0x10 | ch)
        v.wait_s(0.3)
        w(0x28, ch)
        v.wait_s(0.05)
    # SSG: A に 440Hz（周期 = クロック / (64 x 周波数)）
    tp = int(clk / (64 * 440))
    w(0x00, tp & 0xFF); w(0x01, tp >> 8)
    w(0x07, 0x3E); w(0x08, 0x0C)
    v.wait_s(1.0)
    w(0x08, 0x00)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2203.vgm'), 'YM2203 FM scale and SSG', 'YM2203')


# ---- YM2149 ----
def t_ym2149(out):
    v = Vgm()
    clk = 1789773
    v.clock(0x74, clk)
    v.hdr[0x78] = 0x10                    # YM2149
    w = lambda r, d: v.cmd(0xA0, r, d)
    w(0x07, 0x38)
    for i in range(3):
        w(0x08 + i, 0x0C)
    chords = [[60, 64, 67], [62, 65, 69], [64, 67, 71], [65, 69, 72]]
    for c in chords:
        for i, n in enumerate(c):
            tp = int(clk / (16 * hz(n)))
            w(i * 2, tp & 0xFF); w(i * 2 + 1, tp >> 8)
            v.wait_s(0.12)
        v.wait_s(0.4)
    for i in range(3):
        w(0x08 + i, 0)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2149.vgm'), 'YM2149 arpeggio', 'YM2149')


# ---- OKIM6258（ADPCM のエンコード）----
def oki_tables():
    steps = [int(math.floor(16.0 * (1.1 ** s))) for s in range(49)]
    diff = []
    for st in steps:
        row = []
        for n in range(16):
            d = st // 8
            if n & 1: d += st // 4
            if n & 2: d += st // 2
            if n & 4: d += st
            row.append(-d if n & 8 else d)
        diff.append(row)
    return diff


def oki_encode(pcm12):
    diff = oki_tables()
    shift = [-1, -1, -1, -1, 2, 4, 6, 8]
    sig, st = -2, 0
    nibs = []
    for x in pcm12:
        best = min(range(16), key=lambda n: abs(max(-2048, min(2047, sig + diff[st][n])) - x))
        nibs.append(best)
        sig = max(-2048, min(2047, sig + diff[st][best]))
        st = max(0, min(48, st + shift[best & 7]))
    if len(nibs) & 1:
        nibs.append(0)
    return bytes((nibs[i] & 0xF) | ((nibs[i + 1] & 0xF) << 4) for i in range(0, len(nibs), 2))


def oki_melody(rate, seconds):
    notes = [72, 76, 79, 84, 79, 76]
    out = []
    per = int(rate * seconds / len(notes))
    for k, n in enumerate(notes):
        f = hz(n)
        for i in range(per):
            env = min(1.0, i / 200) * (1 - i / per)
            out.append(int(1500 * env * math.sin(2 * math.pi * f * i / rate)))
    return out


def oki_part(v, clock, start_delay=0.0):
    rate = clock / 512
    adpcm = oki_encode(oki_melody(rate, 2.4))
    v.block(0x04, adpcm)
    v.cmd(0x90, 0x00, 0x17, 0x00, 0x01)           # ストリーム 0 -> OKIM6258 のデータのレジスタ
    v.cmd(0x91, 0x00, 0x04, 0x01, 0x00)           # 型 0x04 のバンク、1 バイトずつ
    v.cmd(0x92, 0x00, *struct.pack('<I', int(rate / 2)))   # 1 バイト = 2 標本
    if start_delay:
        v.wait_s(start_delay)
    v.cmd(0xB7, 0x02, 0x00)                       # パン: 両方
    v.cmd(0xB7, 0x00, 0x02)                       # 鳴らす
    v.cmd(0x95, 0x00, 0x00, 0x00, 0x00)           # ブロック 0 を始める
    return len(adpcm) * 2 / rate


def t_oki(out):
    v = Vgm()
    clk = 4000000
    v.clock(0x90, clk)
    v.hdr[0x94] = 0x02                            # 分周 512
    dur = oki_part(v, clk)
    v.wait_s(dur + 0.3)
    v.cmd(0xB7, 0x00, 0x01)
    v.wait_s(0.2)
    v.save(os.path.join(out, 't_oki.vgm'), 'OKIM6258 ADPCM via DAC stream', 'OKIM6258')


# ---- SegaPCM ----
def t_segapcm(out):
    v = Vgm()
    v.clock(0x38, 4000000)
    struct.pack_into('<I', v.hdr, 0x3C, 0x00F8000D)
    rom = bytes(int(128 + 100 * math.sin(2 * math.pi * i / 64)) for i in range(0x10000))
    v.block(0x80, struct.pack('<II', 0x10000, 0) + rom)
    w = lambda a, d: v.cmd(0xC0, a & 0xFF, a >> 8, d)
    ch = 0
    w(ch * 8 + 0x86, 0x01)                        # 止めてから設定
    w(ch * 8 + 0x02, 0x60); w(ch * 8 + 0x03, 0x60)
    w(ch * 8 + 0x04, 0x00); w(ch * 8 + 0x05, 0x00)
    w(ch * 8 + 0x06, 0x00)                        # 終わり = 0x01xxxx -> ループ
    w(ch * 8 + 0x84, 0x00); w(ch * 8 + 0x85, 0x00)
    for n in SCALE:
        # 速さ: 31250Hz で delta/256 バイトずつ進む、周期 64 バイト -> f = 31250 x delta / 256 / 64
        d = int(round(hz(n - 12) * 64 * 256 / 31250))
        w(ch * 8 + 0x07, max(1, min(255, d)))
        w(ch * 8 + 0x86, 0x00)
        v.wait_s(0.3)
    w(ch * 8 + 0x86, 0x01)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_segapcm.vgm'), 'SegaPCM scale', 'SegaPCM')


def t_x68k(out):
    v = Vgm()
    v.clock(0x30, 4000000)
    clk = 8000000
    v.clock(0x90, clk)
    v.hdr[0x94] = 0x02
    for ch in range(2):
        opm_init(v, ch)
    dur = oki_part(v, clk // 2)
    struct.pack_into('<I', v.hdr, 0x90, clk // 2)
    for n in [48, 55, 52, 57]:
        opm_note(v, 0, n, True)
        v.wait_s(0.6)
        opm_note(v, 0, n, False)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_x68k.vgz'), 'X68000 style: YM2151 + OKIM6258', 'YM2151, OKIM6258')


# ---- SN76489 ----
def t_sn76489(out):
    v = Vgm()
    clk = 3579545
    v.clock(0x0C, clk)
    w = lambda b: v.cmd(0x50, b)
    for ch in range(3):
        w(0x80 | (ch << 5) | 0x00 | 0x0F)          # 音程の下位 4 ビット
        w(0x00 | 0x0F)                              # 上位 6 ビット
        w(0x90 | (ch << 5) | 0x0F)                  # 音量 0xF（消す。使うチャンネルだけ 0 にする）
    for n in SCALE:
        p = int(clk / (32 * hz(n)))
        w(0x80 | 0x00 | (p & 0x0F)); w(0x00 | ((p >> 4) & 0x3F))
        w(0x90 | 0x00)
        v.wait_s(0.3)
        w(0x90 | 0x0F)                              # 消す
        v.wait_s(0.05)
    v.save(os.path.join(out, 't_sn76489.vgm'), 'SN76489 scale', 'SN76489')


# ---- YM2612 ----
def ym2612_init(v, ch):
    w = lambda r, d: v.cmd(0x52, r, d)
    w(0xB0 + ch, 0x07)                              # CON 7
    for op, off in enumerate([0, 8, 4, 12]):
        w(0x30 + ch + off, 0x01)
        w(0x40 + ch + off, 0x00 if op == 0 else 0x7F)
        w(0x50 + ch + off, 0x1F)
        w(0x60 + ch + off, 0x00)
        w(0x70 + ch + off, 0x00)
        w(0x80 + ch + off, 0x0F)


def ym2612_note(v, ch, note, on):
    w = lambda r, d: v.cmd(0x52, r, d)
    if on:
        f = hz(note); blk = 4
        fn = int(f * 144 * (1 << (21 - blk)) / 7670454)
        while fn > 2047 and blk < 7:
            blk += 1; fn = int(f * 144 * (1 << (21 - blk)) / 7670454)
        w(0xA4 + ch, (blk << 3) | (fn >> 8))
        w(0xA0 + ch, fn & 0xFF)
        w(0x28, 0xF0 | ch)
    else:
        w(0x28, ch)


def t_ym2612(out):
    v = Vgm()
    v.clock(0x2C, 7670454)
    for ch in range(3):
        ym2612_init(v, ch)
    for n in SCALE:
        ym2612_note(v, 0, n, True)
        v.wait_s(0.3)
        ym2612_note(v, 0, n, False)
        v.wait_s(0.05)
    for ch, n in enumerate([60, 64, 67]):
        ym2612_note(v, ch, n, True)
    v.wait_s(1.0)
    for ch in range(3):
        ym2612_note(v, ch, 0, False)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2612.vgm'), 'YM2612 scale', 'YM2612')


def t_ym2612_dac(out):
    v = Vgm()
    v.clock(0x2C, 7670454)
    v.cmd(0x52, 0x2B, 0x80)                         # DAC を有効に
    rate = 44100
    pcm = bytes(int(128 + 100 * math.sin(2 * math.pi * 1000 * i / rate)) for i in range(4410))
    v.block(0x00, pcm)
    for _ in pcm:
        v.cmd(0x81)                                 # バンクから 1 バイトを DAC へ、1 標本待つ
    v.samples += len(pcm)                           # 0x8n の 1 標本（wait に数えない）
    v.wait_s(0.2)
    v.save(os.path.join(out, 't_ym2612_dac.vgm'), 'YM2612 DAC 1 kHz', 'YM2612')


# ---- AY-3-8910 ----
def t_ay8910(out):
    v = Vgm()
    clk = 1789773
    v.clock(0x74, clk)
    v.hdr[0x78] = 0x00                              # AY-3-8910
    w = lambda r, d: v.cmd(0xA0, r, d)
    w(0x07, 0x38)
    for i in range(3):
        w(0x08 + i, 0x0C)
    for n in [60, 64, 67, 72]:
        for i in range(3):
            tp = int(clk / (16 * hz(n + i * 4)))
            w(i * 2, tp & 0xFF); w(i * 2 + 1, tp >> 8)
        v.wait_s(0.5)
    for i in range(3):
        w(0x08 + i, 0)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ay8910.vgm'), 'AY-3-8910 arpeggio', 'AY-3-8910')


# ---- YM2610 / YM2610B ----
def t_ym2610(out, is_b):
    v = Vgm()
    clk = 8000000
    v.clock(0x4C, clk | (0x80000000 if is_b else 0))
    ch = 0 if is_b else 1                          # YM2610 の既定のマスク（0x36）でも鳴るチャンネル
    w = lambda r, d: v.cmd(0x58, r, d)
    w(0xB0 + ch, 0x07)
    for op, off in enumerate([0, 8, 4, 12]):
        w(0x30 + ch + off, 0x01)
        w(0x40 + ch + off, 0x00 if op == 0 else 0x7F)
        w(0x50 + ch + off, 0x1F)
        w(0x60 + ch + off, 0x00)
        w(0x70 + ch + off, 0x00)
        w(0x80 + ch + off, 0x0F)
    for n in SCALE:
        f = hz(n); blk = 4
        fn = int(f * 144 * (1 << (21 - blk)) / clk)
        while fn > 2047 and blk < 7:
            blk += 1; fn = int(f * 144 * (1 << (21 - blk)) / clk)
        w(0xA4 + ch, (blk << 3) | (fn >> 8))
        w(0xA0 + ch, fn & 0xFF)
        w(0x28, 0xF0 | ch)
        v.wait_s(0.3)
        w(0x28, ch)
        v.wait_s(0.05)
    v.save(os.path.join(out, 't_ym2610b.vgm' if is_b else 't_ym2610.vgm'),
           'YM2610B scale' if is_b else 'YM2610 scale', 'YM2610B' if is_b else 'YM2610')


def t_ym2610_adpcm(out):
    v = Vgm()
    clk = 8000000
    v.clock(0x4C, clk)
    rate = 8000
    pcm = [int(1200 * math.sin(2 * math.pi * 440 * i / rate)) for i in range(rate // 2)]
    adpcm = oki_encode(pcm)
    adpcm += bytes((-len(adpcm)) & 0xFF)                 # 256 バイトの倍数に
    v.block(0x82, struct.pack('<II', len(adpcm), 0) + adpcm)
    w = lambda r, d: v.cmd(0x59, r, d)                 # ADPCM-A はポート 1（0x100-0x12F）
    w(0x01, 0x3F)                                       # ADPCM-A の全体の大きさ
    w(0x10, 0x00); w(0x18, 0x00)                        # 始まり（256 バイト単位）
    w(0x20, (len(adpcm) // 256 - 1) & 0xFF)
    w(0x28, (len(adpcm) // 256 - 1) >> 8)
    w(0x08, 0xDF)                                       # 左右 + 大きさ
    w(0x00, 0x01)                                       # チャンネル 0 を鳴らす
    v.wait_s(0.8)
    w(0x00, 0x00)
    v.wait_s(0.2)
    v.save(os.path.join(out, 't_ym2610_adpcm.vgm'), 'YM2610 ADPCM-A', 'YM2610')


# ---- YM2608（OPNA）----
def ym2608_init(v, ch):
    w = lambda r, d: v.cmd(0x56, r, d)              # 0x56 = YM2608 port 0
    w(0xB0 + ch, 0x07)                              # CON 7
    for op, off in enumerate([0, 8, 4, 12]):
        w(0x30 + ch + off, 0x01)
        w(0x40 + ch + off, 0x00 if op == 0 else 0x7F)
        w(0x50 + ch + off, 0x1F)
        w(0x60 + ch + off, 0x00)
        w(0x70 + ch + off, 0x00)
        w(0x80 + ch + off, 0x0F)


def ym2608_note(v, ch, note, on):
    w = lambda r, d: v.cmd(0x56, r, d)
    if on:
        clk = 8000000
        f = hz(note); blk = 4
        fn = int(f * 144 * (1 << (21 - blk)) / clk)
        while fn > 2047 and blk < 7:
            blk += 1; fn = int(f * 144 * (1 << (21 - blk)) / clk)
        w(0xA4 + ch, (blk << 3) | (fn >> 8))
        w(0xA0 + ch, fn & 0xFF)
        w(0x28, 0xF0 | ch)
    else:
        w(0x28, ch)


def t_ym2608(out):
    v = Vgm()
    v.clock(0x48, 8000000)
    for ch in range(3):
        ym2608_init(v, ch)
    for n in SCALE:
        ym2608_note(v, 0, n, True)
        v.wait_s(0.3)
        ym2608_note(v, 0, n, False)
        v.wait_s(0.05)
    for ch, n in enumerate([60, 64, 67]):
        ym2608_note(v, ch, n, True)
    v.wait_s(1.0)
    for ch in range(3):
        ym2608_note(v, ch, 0, False)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2608.vgm'), 'YM2608 FM scale', 'YM2608')


def t_ym2608_rhythm(out):
    v = Vgm()
    v.clock(0x48, 8000000)
    w = lambda r, d: v.cmd(0x56, r, d)              # ADPCM-A は 0x10-0x1F
    w(0x01, 0x3F)                                   # 全体の大きさ（0x3F = 最大）
    for i in range(6):
        w(0x08 + i, 0xDF)                           # 左右 + 楽器の大きさ（0x1F = 最大）
    for step in range(12):                          # バス・スネア・ハイハット
        ch = [0, 1, 3, 1][step % 4]
        w(0x10, 1 << ch)                            # bit7 = 0 でキーオン
        v.wait_s(0.2)
    w(0x10, 0x80 | 0x3F)                            # 全部キーオフ
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2608_rhythm.vgm'), 'YM2608 ADPCM-A rhythm', 'YM2608')


# ---- YM3526 / YM3812 / YMF262（OPL）----
def opl_fnum(f, clock, block=4, div=72):
    # OPL/OPL2 は 72、OPL3 は 288（ymfm の標本の速さ clock/72・clock/288 と同じ）
    fn = int(round(f * div * (1 << (20 - block)) / clock))
    while fn > 1023 and block < 7:
        block += 1
        fn = int(round(f * div * (1 << (20 - block)) / clock))
    return block, fn & 0x3FF


def opl_init(v, cmd0, cmd1, clk, opl3=False):
    def w(r, d):
        if r < 0x100 or cmd1 is None:
            v.cmd(cmd0, r & 0xFF, d)
        else:
            v.cmd(cmd1, r & 0xFF, d)
    if opl3:
        w(0x105, 0x01)                              # OPL3 モード（NEW ビット）
    for ch in range(3):
        mod, car = ch, ch + 3
        w(0x20 + mod, 0x21); w(0x20 + car, 0x21)    # EG type 1（持続）、MUL 1
        w(0x40 + mod, 0x3F); w(0x40 + car, 0x00)    # 変調は消し、搬送だけ鳴らす
        w(0x60 + mod, 0xF0); w(0x60 + car, 0xF0)    # AR 15、DR 0
        w(0x80 + mod, 0x0F); w(0x80 + car, 0x0F)    # SL 0、RR 15
        w(0xC0 + ch, 0x30 if opl3 else 0x00)        # OPL3 は左右の出力 0/1 を開く
    return w


def opl_scale(v, w, clk, div=72):
    for n in SCALE:
        blk, fn = opl_fnum(hz(n), clk, div=div)
        w(0xA0, fn & 0xFF); w(0xB0, 0x20 | (blk << 2) | (fn >> 8))
        v.wait_s(0.3)
        w(0xB0, (blk << 2) | (fn >> 8))
        v.wait_s(0.05)
    for ch, n in enumerate([60, 64, 67]):
        blk, fn = opl_fnum(hz(n), clk, div=div)
        w(0xA0 + ch, fn & 0xFF); w(0xB0 + ch, 0x20 | (blk << 2) | (fn >> 8))
    v.wait_s(1.0)
    for ch in range(3):
        w(0xB0 + ch, 0)
    v.wait_s(0.3)


def t_ym3526(out):
    v = Vgm()
    clk = 3579545
    v.clock(0x54, clk)
    w = opl_init(v, 0x5B, None, clk)
    opl_scale(v, w, clk)
    v.save(os.path.join(out, 't_ym3526.vgm'), 'YM3526 scale', 'YM3526')


def t_ym3812(out):
    v = Vgm()
    clk = 3579545
    v.clock(0x50, clk)
    w = opl_init(v, 0x5A, None, clk)
    opl_scale(v, w, clk)
    v.save(os.path.join(out, 't_ym3812.vgm'), 'YM3812 scale', 'YM3812')


def t_ymf262(out):
    v = Vgm()
    clk = 14318180
    v.clock(0x5C, clk)
    w = opl_init(v, 0x5E, 0x5F, clk, opl3=True)
    opl_scale(v, w, clk, div=288)
    v.save(os.path.join(out, 't_ymf262.vgm'), 'YMF262 scale', 'YMF262')


# ---- NES APU ----
def t_nes(out):
    v = Vgm()
    clk = 1789772
    v.clock(0x84, clk)
    w = lambda r, d: v.cmd(0xB4, r, d)
    w(0x15, 0x01)                                   # パルス 1 だけ
    w(0x00, 0x9F)                                   # duty 2、定音量 15
    for n in SCALE:
        timer = int(clk / (16 * hz(n))) - 1
        w(0x02, timer & 0xFF); w(0x03, 0x08 | ((timer >> 8) & 7))
        v.wait_s(0.3)
        w(0x00, 0x90)                               # 音量 0
        v.wait_s(0.05)
        w(0x00, 0x9F)
    w(0x15, 0x0D)                                   # パルス 1・三角・ノイズ
    w(0x08, 0xFF); w(0x0A, 0xFD); w(0x0B, 0x08)     # 三角
    w(0x0C, 0x1F); w(0x0E, 0x04); w(0x0F, 0x08)     # ノイズ
    v.wait_s(0.6)
    w(0x15, 0x00)
    v.wait_s(0.2)
    v.save(os.path.join(out, 't_nes.vgm'), 'NES APU pulse scale + triangle/noise', 'NES APU')


# ---- MSM5205 ----
def t_msm5205(out):
    v = Vgm()
    clk = 384000
    v.clock(0xF0, clk)
    v.hdr[0xD7] = 0x04                              # 4 ビット、分周 96（4000Hz）
    rate = clk / 96
    adpcm = oki_encode([int(1500 * math.sin(2 * math.pi * 440 * i / rate)) for i in range(int(rate * 1.0))])
    v.block(0x00, adpcm)
    v.cmd(0x90, 0x00, 0x2C, 0x00, 0x01)             # ストリーム 0 -> MSM5205 のデータ（レジスタ 1）
    v.cmd(0x91, 0x00, 0x00, 0x01, 0x00)             # 型 0x00 のバンク
    v.cmd(0x92, 0x00, *struct.pack('<I', int(rate / 2)))   # 1 バイト = 2 標本
    v.cmd(0x93, 0x00, 0, 0, 0, 0, 0x03, 0, 0, 0, 0)       # 終わりまで
    v.wait_s(1.2)
    v.save(os.path.join(out, 't_msm5205.vgm'), 'MSM5205 ADPCM via DAC stream', 'MSM5205')


# ---- C140 ----
def t_c140(out):
    v = Vgm()
    clk = 12288000
    v.clock(0xA8, clk)
    v.hdr[0x96] = 0x00                              # C140（System 2 のバンク）
    n = 64
    rom = bytes((int(round(100 * math.sin(2 * math.pi * i / n))) & 0xFF) for i in range(n))
    v.block(0x8D, struct.pack('<II', len(rom), 0) + rom)
    def wr(off, data):
        v.cmd(0xD4, (off >> 8) & 0xFF, off & 0xFF, data)
    # 1 周期 n バイト、周波数 hz(60)。delta = freq * clock / 288 / 44100（16.16）
    freq = int(round(hz(60) * n * 65536 * 288 / clk))
    for off, data in ((0x00, 0x7F), (0x01, 0x7F), (0x02, (freq >> 8) & 0xFF), (0x03, freq & 0xFF),
                      (0x04, 0x00), (0x06, 0x00), (0x07, 0x00), (0x08, 0x00), (0x09, n),
                      (0x0A, 0x00), (0x0B, 0x00)):
        wr(off, data)
    wr(0x05, 0x90)                                  # key on + loop
    v.wait_s(1.2)
    v.save(os.path.join(out, 't_c140.vgm'), 'C140 tone', 'C140')


# ---- FDS ----
def t_fds(out):
    v = Vgm()
    clk = 1789772
    v.clock(0x84, clk | 0x80000000)                  # bit31 = FDS
    w = lambda reg, data: v.cmd(0xB4, reg, data)
    w(0x3F, 0x83)                                   # $4023 I/O enable
    w(0x20, 0x9F)                                   # $4080 volume envelope: disable, 31
    w(0x24, 0x80)                                   # $4084 mod envelope: disable
    w(0x27, 0x80)                                   # $4087 mod frequency: halt
    w(0x29, 0x80)                                   # $4089 wave write enable
    for i in range(64):
        # FDS の波形は 0..63 の符号なしで、32 が真ん中
        w(0x40 + i, int(round(32 + 31 * math.sin(2 * math.pi * i / 64))) & 0x3F)
    freq = int(round(hz(60) * 64 * 65536 / clk))    # f = clock * freq / (64 * 65536)
    w(0x22, freq & 0xFF)
    w(0x23, (freq >> 8) & 0x0F)                     # wave enable、envelope halt なし
    w(0x29, 0x03)                                   # wave write off、master volume 3
    v.wait_s(1.2)
    v.save(os.path.join(out, 't_fds.vgm'), 'FDS tone', 'FDS')


# ---- HuC6280 ----
def t_huc6280(out):
    v = Vgm()
    clk = 3579545
    v.clock(0xA4, clk)
    w = lambda reg, data: v.cmd(0xB9, reg, data)
    w(0x00, 0x00)                                   # channel 0
    w(0x01, 0xFF)                                   # global balance
    for i in range(32):
        w(0x06, int(round(15.5 + 15.5 * math.sin(2 * math.pi * i / 32))) & 0x1F)
    freq = int(round(clk / (32 * hz(60)))) - 1      # f = clock / (32 * (freq + 1))
    w(0x02, freq & 0xFF)
    w(0x03, (freq >> 8) & 0x0F)
    w(0x05, 0xFF)                                   # channel balance
    w(0x04, 0x9F)                                   # enable + volume 31
    v.wait_s(1.2)
    v.save(os.path.join(out, 't_huc6280.vgm'), 'HuC6280 tone', 'HuC6280')


# ---- K051649 ----
def t_k051649(out):
    v = Vgm()
    clk = 3579545
    v.clock(0x9C, clk)
    w = lambda port, reg, data: v.cmd(0xD2, port, reg, data)
    for i in range(32):
        w(0x00, i, int(round(100 * math.sin(2 * math.pi * i / 32))) & 0xFF)
    freq = int(round(clk / (16 * hz(60)))) - 1      # f = clock / (16 * (freq + 1))
    w(0x01, 0x00, freq & 0xFF)
    w(0x01, 0x01, (freq >> 8) & 0x0F)
    w(0x02, 0x00, 15)                               # volume
    w(0x03, 0x00, 0x01)                             # key on channel 0
    v.wait_s(1.2)
    v.save(os.path.join(out, 't_k051649.vgm'), 'K051649 tone', 'K051649')


# ---- OKIM6295 ----
def t_okim6295(out):
    v = Vgm()
    clk = 1000000
    v.clock(0x98, clk | 0x80000000)                  # bit31 = pin7（クロック / 132）
    rate = clk / 132
    pcm = [int(1500 * math.sin(2 * math.pi * hz(60) * i / rate)) for i in range(int(rate))]
    data = oki_encode(pcm)
    start, stop = 0x10, 0x10 + len(data) - 1
    rom = bytearray(b'\x00' * 0x40000)
    rom[0:3] = bytes(((start >> 16) & 0xFF, (start >> 8) & 0xFF, start & 0xFF))
    rom[3:6] = bytes(((stop >> 16) & 0xFF, (stop >> 8) & 0xFF, stop & 0xFF))
    rom[start:start + len(data)] = data
    v.block(0x8B, struct.pack('<II', len(rom), 0) + bytes(rom))
    v.cmd(0xB8, 0x00, 0x80)                          # サンプル 0
    v.cmd(0xB8, 0x00, 0x10)                          # 声 0、音量 0
    v.wait_s(1.0)
    v.save(os.path.join(out, 't_okim6295.vgm'), 'OKIM6295 tone', 'OKIM6295')


# ---- K054539 ----
def t_k054539(out):
    v = Vgm()
    clk = 48000                                      # VGM の欄は標本の速さ（開くときに x384）
    v.clock(0xA0, clk)
    v.hdr[0x95] = 0x04                               # UPDATE_AT_KEYON
    wave = []
    for i in range(64):                              # 0x81..0xFF..0x81（0x80 は終わりの印なので避ける）
        k = i if i < 32 else 63 - i
        wave.append(0x81 + k * 0x7E // 31)
    rom = bytes(wave * 64)
    v.block(0x8C, struct.pack('<II', len(rom), 0) + rom)
    def wr(off, data):
        v.cmd(0xD3, (off >> 8) & 0xFF, off & 0xFF, data)
    wr(0x215, 0x00)                                  # 全部止める
    wr(0x22F, 0x01)                                  # PCM を有効に
    delta = int(round(64 * hz(60) / clk * 65536))
    for off, data in ((0x80, delta & 0xFF), (0x81, (delta >> 8) & 0xFF), (0x82, (delta >> 16) & 0xFF),
                      (0x83, 0x00), (0x84, 0x40), (0x85, 0x18),
                      (0x88, 0), (0x89, 0), (0x8A, 0),
                      (0x8C, 0), (0x8D, 0), (0x8E, 0),
                      (0x208, 0x00), (0x209, 0x00), (0x214, 0x10)):
        wr(off, data)
    v.wait_s(1.0)
    v.save(os.path.join(out, 't_k054539.vgm'), 'K054539 tone', 'K054539')


# ---- C352 ----
def t_c352(out):
    v = Vgm()
    real = 16384000
    v.clock(0xDC, real // 72)
    v.hdr[0xD6] = 0x01
    wave = bytes((int(round(100 * math.sin(2 * math.pi * i / 64))) & 0xFF) for i in range(64))
    rom = wave * 64
    v.block(0x92, struct.pack('<II', len(rom), 0) + rom)
    def wr(off, data):
        v.cmd(0xE1, (off >> 8) & 0xFF, off & 0xFF, (data >> 8) & 0xFF, data & 0xFF)
    freq = int(round(64 * hz(60) / (real / 288.0) * 65536))
    for off, data in ((0, 0x7F7F), (1, 0x7F7F), (2, freq), (3, 0x4002),
                      (4, 0), (5, 0), (6, 63), (7, 0)):
        wr(off, data)
    wr(0x202, 1)                                     # key on
    v.wait_s(1.0)
    v.save(os.path.join(out, 't_c352.vgm'), 'C352 tone', 'C352')


def t_ym2612x2(out):
    """YM2612 を 2 台（クロックの bit30）: 1 台目は和音を保ち、2 台目（0xA2）は音階"""
    v = Vgm()
    v.clock(0x2C, 7670454 | 0x40000000)
    for ch in range(3):
        ym2612_init(v, ch)
    second = Vgm(); 
    for ch in range(1):
        ym2612_init(second, ch)
    v.data += bytes(b if i % 3 else 0xA2 for i, b in enumerate(second.data))   # 0x52 -> 0xA2
    def note2(n, on):
        tmp = Vgm(); ym2612_note(tmp, 0, n, on)
        v.data += bytes(b if i % 3 else 0xA2 for i, b in enumerate(tmp.data))
    for ch, n in enumerate([48, 52, 55]):
        ym2612_note(v, ch, n, True)
    for n in SCALE:
        note2(n, True); v.wait_s(0.3); note2(n, False); v.wait_s(0.05)
    v.wait_s(0.3)
    v.save(os.path.join(out, 't_ym2612x2.vgm'), 'YM2612 x2', 'YM2612 x2')


def t_rf5c68(out):
    """RF5C68: 波形をデータブロック 0x01 に置き、0x68 で RAM の 0x0000 へ写す（Moonwalker の形）。1 声で C4"""
    v = Vgm()
    clk = 12500000
    v.clock(0x40, clk)
    rate = clk / 384
    wave = bytearray()
    for i in range(64):
        x = int(round(100 * math.sin(2 * math.pi * i / 64)))
        wave.append(0x80 | x if x >= 0 else -x)     # 符号と大きさ（bit7 = 正）
    pcm = bytes(wave) * 16 + b'\xff'
    v.block(0x01, pcm)
    v.cmd(0x68, 0x66, 0x01, 0, 0, 0, 0, 0, 0, len(pcm) & 0xFF, len(pcm) >> 8, 0)
    step = int(round(hz(60) * 64 * 2048 / rate))
    w = lambda r, d: v.cmd(0xB0, r, d)
    w(0x07, 0xC0)                                   # 鳴らす・声 0
    w(0x00, 0xFF); w(0x01, 0xFF)                    # エンベロープ・パン
    w(0x02, step & 0xFF); w(0x03, step >> 8)
    w(0x04, 0); w(0x05, 0); w(0x06, 0)              # ループ 0・始まり 0
    w(0x08, 0xFE)                                   # 声 0 を鳴らす
    v.wait_s(1.0)
    v.save(os.path.join(out, 't_rf5c68.vgm'), 'RF5C68 tone', 'RF5C68')


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else '.'
    os.makedirs(out, exist_ok=True)
    for f in (t_ym2151, t_ym2203, t_ym2149, t_oki, t_segapcm, t_x68k,
              t_sn76489, t_ym2612, t_ym2612_dac, t_ay8910, t_ym2610, t_ym2610_adpcm,
              t_ym2608, t_ym2608_rhythm, t_ym3526, t_ym3812, t_ymf262, t_nes, t_msm5205,
              t_c140, t_fds, t_huc6280, t_k051649, t_okim6295, t_k054539, t_c352, t_ym2612x2, t_rf5c68):
        if f is t_ym2610:
            f(out, False); f(out, True)
        else:
            f(out)
    print('\n'.join(sorted(os.listdir(out))))
