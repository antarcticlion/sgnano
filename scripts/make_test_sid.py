#!/usr/bin/env python3
"""決まった音を鳴らす小さな PSID を作る（SPEC_sidplay.md §10 の試し）。

    python3 scripts/make_test_sid.py [出力.sid]

init で声 1 を三角波で鳴らし、play は RTS だけ。周波数は 0x1000（240.6Hz @ PAL）。
"""
import struct
import sys

LOAD = 0x1000
INIT = 0x1000
PLAY = 0x1020


def build() -> bytes:
    # 6502
    init = bytes([
        0xA9, 0x0F,        # LDA #$0F
        0x8D, 0x18, 0xD4,  # STA $D418   volume 15
        0xA9, 0x00,        # LDA #$00
        0x8D, 0x00, 0xD4,  # STA $D400   freq lo
        0xA9, 0x10,        # LDA #$10
        0x8D, 0x01, 0xD4,  # STA $D401   freq hi
        0xA9, 0x00,        # LDA #$00
        0x8D, 0x05, 0xD4,  # STA $D405   attack 0, decay 0
        0xA9, 0xF0,        # LDA #$F0
        0x8D, 0x06, 0xD4,  # STA $D406   sustain 15, release 0
        0xA9, 0x11,        # LDA #$11
        0x8D, 0x04, 0xD4,  # STA $D404   triangle + gate
        0x60,              # RTS
    ])
    data = bytearray(init)
    data.extend(b"\xEA" * (PLAY - (LOAD + len(data))))
    data.append(0x60)      # play: RTS

    title = b"Test Tone" + b"\0" * (32 - 9)
    author = b"sgnano" + b"\0" * (32 - 6)
    released = b"2026 sgnano" + b"\0" * (32 - 11)
    hdr = bytearray(0x7C)
    hdr[0:4] = b"PSID"
    struct.pack_into(">H", hdr, 4, 2)          # version
    struct.pack_into(">H", hdr, 6, 0x7C)       # data offset
    struct.pack_into(">H", hdr, 8, LOAD)       # load
    struct.pack_into(">H", hdr, 0x0A, INIT)    # init
    struct.pack_into(">H", hdr, 0x0C, PLAY)    # play
    struct.pack_into(">H", hdr, 0x0E, 1)       # songs
    struct.pack_into(">H", hdr, 0x10, 1)       # start song
    struct.pack_into(">I", hdr, 0x12, 0)       # speed (VBI)
    hdr[0x16:0x36] = title
    hdr[0x36:0x56] = author
    hdr[0x56:0x76] = released
    struct.pack_into(">H", hdr, 0x76, (1 << 2) | (1 << 4))   # PAL, 6581
    hdr[0x78] = LOAD >> 8
    hdr[0x79] = (len(data) + 255) // 256
    return bytes(hdr) + bytes(data)


def _header(magic: bytes, version: int, load: int, init: int, play: int, speed: int,
            flags: int, sid2: int = 0, sid3: int = 0, pages: int = 1) -> bytearray:
    title = b"Test Tone" + b"\0" * (32 - 9)
    author = b"sgnano" + b"\0" * (32 - 6)
    released = b"2026 sgnano" + b"\0" * (32 - 11)
    hdr = bytearray(0x7C)
    hdr[0:4] = magic
    struct.pack_into(">H", hdr, 4, version)
    struct.pack_into(">H", hdr, 6, 0x7C)
    struct.pack_into(">H", hdr, 8, load)
    struct.pack_into(">H", hdr, 0x0A, init)
    struct.pack_into(">H", hdr, 0x0C, play)
    struct.pack_into(">H", hdr, 0x0E, 1)
    struct.pack_into(">H", hdr, 0x10, 1)
    struct.pack_into(">I", hdr, 0x12, speed)
    hdr[0x16:0x36] = title
    hdr[0x36:0x56] = author
    hdr[0x56:0x76] = released
    struct.pack_into(">H", hdr, 0x76, flags)
    hdr[0x78] = (load >> 8) & 0xFF
    hdr[0x79] = pages
    hdr[0x7A] = sid2
    hdr[0x7B] = sid3
    return hdr


def _sid_voice(base: int, freq: int, control: int = 0x11) -> bytes:
    return bytes([
        0xA9, 0x0F, 0x8D, (base + 0x18) & 0xFF, (base + 0x18) >> 8,   # volume 15
        0xA9, freq & 0xFF, 0x8D, base & 0xFF, base >> 8,               # freq lo
        0xA9, (freq >> 8) & 0xFF, 0x8D, (base + 1) & 0xFF, (base + 1) >> 8,
        0xA9, 0x00, 0x8D, (base + 5) & 0xFF, (base + 5) >> 8,          # attack/decay
        0xA9, 0xF0, 0x8D, (base + 6) & 0xFF, (base + 6) >> 8,          # sustain/release
        0xA9, control, 0x8D, (base + 4) & 0xFF, (base + 4) >> 8,       # triangle + gate
    ])


def build_2sid() -> bytes:
    """PSID v3、1 台目 0xD400（240.6Hz）、2 台目 0xD420（481.2Hz）。左右に分かれる。"""
    code = _sid_voice(0xD400, 0x1000) + _sid_voice(0xD420, 0x2000) + b"\x60"
    hdr = _header(b"PSID", 3, 0x1000, 0x1000, 0x1100,
                  0, (1 << 2) | (1 << 4) | (1 << 6), sid2=0x42)
    data = bytearray(code) + b"\xEA" * (0x1100 - 0x1000 - len(code)) + b"\x60"
    return bytes(hdr) + bytes(data)


def build_3sid() -> bytes:
    """PSID v4、0xD400 / 0xD420 / 0xD440（240.6 / 481.2 / 721.5Hz）。3 台目は中央。"""
    code = (_sid_voice(0xD400, 0x1000) + _sid_voice(0xD420, 0x2000)
            + _sid_voice(0xD440, 0x3000) + b"\x60")
    hdr = _header(b"PSID", 4, 0x1000, 0x1000, 0x1100,
                  0, (1 << 2) | (1 << 4) | (1 << 6) | (1 << 8), sid2=0x42, sid3=0x44)
    data = bytearray(code) + b"\xEA" * (0x1100 - 0x1000 - len(code)) + b"\x60"
    return bytes(hdr) + bytes(data)


def build_rsid() -> bytes:
    """RSID v2、CIA1 のタイマー A（4097 サイクル = 約 240Hz）で IRQ。play は 0。
    init が $0314 に IRQ の行き先を入れ、$DC0E でタイマーを始める。IRQ は $C200 を数える。"""
    init = bytes([
        0xA9, 0x0F, 0x8D, 0x18, 0xD4,        # volume 15
        0xA9, 0x00, 0x8D, 0x00, 0xD4,        # freq lo
        0xA9, 0x10, 0x8D, 0x01, 0xD4,        # freq hi
        0xA9, 0x00, 0x8D, 0x05, 0xD4,        # attack/decay
        0xA9, 0xF0, 0x8D, 0x06, 0xD4,        # sustain/release
        0xA9, 0x11, 0x8D, 0x04, 0xD4,        # triangle + gate
        0xA9, 0x00, 0x8D, 0x14, 0x03,        # $0314 = $C100
        0xA9, 0xC1, 0x8D, 0x15, 0x03,
        0xA9, 0x00, 0x8D, 0x0E, 0xDC,        # stop timer A
        0xA9, 0x00, 0x8D, 0x04, 0xDC,        # latch = $1000
        0xA9, 0x10, 0x8D, 0x05, 0xDC,
        0xA9, 0x81, 0x8D, 0x0D, 0xDC,        # enable timer A IRQ
        0xA9, 0x11, 0x8D, 0x0E, 0xDC,        # start + force load
        0x60,
    ])
    irq = bytes([
        0xEE, 0x00, 0xC2,                     # INC $C200
        0xAD, 0x0D, 0xDC,                     # LDA $DC0D (ack)
        0x4C, 0x31, 0xEA,                     # JMP $EA31 (KERNAL の出口)
    ])
    data = bytearray()
    data += bytes([0x00, 0xC0])               # 読み込む番地（RSID は load = 0）
    data += init
    data += b"\xEA" * (0x100 - len(init)) + irq
    hdr = _header(b"RSID", 2, 0, 0xC000, 0, 0, (1 << 2) | (1 << 4), pages=(len(data) + 255) // 256)
    return bytes(hdr) + bytes(data)


def build_rsid_vic() -> bytes:
    """RSID v2、VIC のラスタ割り込み（ライン 100）で IRQ。$C201 を数える。"""
    init = bytes([
        0xA9, 0x0F, 0x8D, 0x18, 0xD4,
        0xA9, 0x00, 0x8D, 0x00, 0xD4,
        0xA9, 0x10, 0x8D, 0x01, 0xD4,
        0xA9, 0x00, 0x8D, 0x05, 0xD4,
        0xA9, 0xF0, 0x8D, 0x06, 0xD4,
        0xA9, 0x11, 0x8D, 0x04, 0xD4,
        0xA9, 0x00, 0x8D, 0x14, 0x03,        # $0314 = $C100
        0xA9, 0xC1, 0x8D, 0x15, 0x03,
        0xA9, 100, 0x8D, 0x12, 0xD0,         # $D012 = 100
        0xA9, 0x01, 0x8D, 0x1A, 0xD0,        # $D01A = raster IRQ
        0x60,
    ])
    irq = bytes([
        0xEE, 0x01, 0xC2,                     # INC $C201
        0xA9, 0x01, 0x8D, 0x19, 0xD0,         # ack raster IRQ
        0x4C, 0x31, 0xEA,
    ])
    data = bytearray()
    data += bytes([0x00, 0xC0])
    data += init
    data += b"\xEA" * (0x100 - len(init)) + irq
    hdr = _header(b"RSID", 2, 0, 0xC000, 0, 0, (1 << 2) | (1 << 4), pages=(len(data) + 255) // 256)
    return bytes(hdr) + bytes(data)


def _psid(code: bytes, play_code: bytes = b"\x60", flags: int = (1 << 2) | (1 << 4)) -> bytes:
    """init のコードと play のコードから PSID を作る（play は PLAY の番地）"""
    play_at = 0x1100                                       # init が長くても重ならないよう、play は 256 バイト後ろ
    assert LOAD + len(code) <= play_at
    data = bytearray(code)
    data.extend(b"\xEA" * (play_at - (LOAD + len(data))))
    data.extend(play_code)
    hdr = _header(b"PSID", 2, LOAD, INIT, play_at, 0, flags, pages=(len(data) + 255) // 256)
    return bytes(hdr) + bytes(data)


def _w(addr: int, val: int) -> bytes:                       # LDA #val / STA addr
    return bytes([0xA9, val & 0xFF, 0x8D, addr & 0xFF, addr >> 8])


def build_adsr() -> bytes:
    """声 1: 三角波 1kHz、アタック 8（100ms）・減衰 8・サステイン 0（2026-11-22、エンベロープの時間の試し）"""
    f = round(1000 * 16777216 / 985248)
    code = (_w(0xD418, 0x0F) + _w(0xD400, f) + _w(0xD401, f >> 8) + _w(0xD405, 0x88) + _w(0xD406, 0x00)
            + _w(0xD404, 0x11) + b"\x60")
    return _psid(code)


def build_digi() -> bytes:
    """play（50Hz）で全体の音量を 15 と 0 で交互に書く。声は鳴らさない（6581 の $D418 のデジタルの標本の試し）"""
    code = _w(0xD418, 0x00) + bytes([0xA9, 0x00, 0x85, 0xFB]) + b"\x60"          # $FB = 0
    play = bytes([0xA5, 0xFB, 0x49, 0x0F, 0x85, 0xFB, 0x8D, 0x18, 0xD4, 0x60])   # LDA $FB / EOR #$0F / STA $FB / STA $D418 / RTS
    return _psid(code, play)


def build_sync() -> bytes:
    """声 1: のこぎり 1kHz を声 3（240.6Hz、ゲートは切ったまま）に同期（相手は声 3 の輪。2026-11-22）"""
    f1 = round(1000 * 16777216 / 985248)
    code = (_w(0xD418, 0x0F) + _w(0xD400, f1) + _w(0xD401, f1 >> 8) + _w(0xD405, 0x00) + _w(0xD406, 0xF0)
            + _w(0xD40E, 0x00) + _w(0xD40F, 0x10) + _w(0xD412, 0x20)                # 声 3: のこぎり、ゲートなし（鳴らない）
            + _w(0xD404, 0x23) + b"\x60")                                          # 声 1: のこぎり + 同期 + ゲート
    return _psid(code)


def build_filter(fc: int) -> bytes:
    """声 1: 2kHz のこぎり波を LP フィルター (11bit fc) 経由で鳴らす（6581/8580 カーブ差の検証用）"""
    f = round(2000 * 16777216 / 985248)
    code = (_w(0xD415, fc & 7) + _w(0xD416, (fc >> 3) & 0xFF)
            + _w(0xD417, 0x01) + _w(0xD418, 0x1F)                                  # voice 1 -> LP, vol 15
            + _w(0xD400, f) + _w(0xD401, f >> 8) + _w(0xD405, 0x00) + _w(0xD406, 0xF0)
            + _w(0xD404, 0x21) + b"\x60")
    return _psid(code)


def build_noise_lock() -> bytes:
    """ノイズ+のこぎり同時選択 (0xA1) で LFSR ロックアップさせ、30 フレーム目でテストビット (0x08) → 単独ノイズ (0x81) で復帰"""
    code = (_w(0xD418, 0x0F) + _w(0xD400, 0x00) + _w(0xD401, 0x80)
            + _w(0xD405, 0x00) + _w(0xD406, 0xF0) + _w(0xD404, 0xA1)               # noise + saw (lockup)
            + bytes([0xA9, 0x00, 0x85, 0xFB, 0x60]))                               # $FB = frame count
    # play: INC $FB; frame 30 -> 0x08 (test), frame 31 -> 0x81 (noise only)
    play = bytes([
        0xE6, 0xFB,                    # INC $FB
        0xA5, 0xFB, 0xC9, 30, 0xD0, 6, # CMP #30; BNE +6
        0xA9, 0x09, 0x8D, 0x04, 0xD4, 0x60,
        0xA5, 0xFB, 0xC9, 31, 0xD0, 6, # CMP #31; BNE +6
        0xA9, 0x81, 0x8D, 0x04, 0xD4, 0x60,
        0x60,
    ])
    return _psid(code, play)


def build_adsr_delay() -> bytes:
    """長い Release (R=15, period=31251) で 10 フレーム (200ms, DC 収束後) 経過後に Attack 0 + ゲート ON して ADSR 巻き戻り遅延を観測"""
    f = round(1000 * 16777216 / 985248)
    code = (_w(0xD418, 0x0F) + _w(0xD400, f) + _w(0xD401, f >> 8)
            + _w(0xD405, 0x00) + _w(0xD406, 0xFF) + _w(0xD404, 0x10)               # gate off, R=15 (period 31251)
            + bytes([0xA9, 0x00, 0x85, 0xFB, 0x60]))
    play = bytes([
        0xE6, 0xFB,                     # INC $FB
        0xA5, 0xFB, 0xC9, 11, 0xD0, 6,  # 11 回目 (t=200ms, env_cnt ~9000 > 9): gate ON with A=0
        0xA9, 0x11, 0x8D, 0x04, 0xD4, 0x60,
        0x60,
    ])
    return _psid(code, play)


def build_rsid_basic() -> bytes:
    """RSID v2 (init=0, play=0, $0801 BASIC '10 SYS 2064') + $EA81 出口の IRQ"""
    # $0801: next=$080E, line=10, token 0x9E (SYS), "2064", 0x00, next=0x0000
    basic = bytes([0x0E, 0x08, 0x0A, 0x00, 0x9E]) + b"2064" + bytes([0x00, 0x00, 0x00])
    pad = b"\x00" * (0x0810 - (0x0801 + len(basic)))
    # $0810: 声 1 240.6Hz + CIA1 IRQ -> $0880 (JMP $EA81)
    init = (_sid_voice(0xD400, 0x1000) + bytes([
        0xA9, 0x80, 0x8D, 0x14, 0x03,        # $0314 = $0880
        0xA9, 0x08, 0x8D, 0x15, 0x03,
        0xA9, 0x00, 0x8D, 0x0E, 0xDC,
        0xA9, 0x00, 0x8D, 0x04, 0xDC,
        0xA9, 0x10, 0x8D, 0x05, 0xDC,
        0xA9, 0x81, 0x8D, 0x0D, 0xDC,
        0xA9, 0x11, 0x8D, 0x0E, 0xDC,
        0x60,
    ]))
    assert 0x0810 + len(init) <= 0x0880
    pad2 = b"\xEA" * (0x0880 - (0x0810 + len(init)))
    irq = bytes([
        0xEE, 0x02, 0xC2,                    # INC $C202
        0xAD, 0x0D, 0xDC,                    # LDA $DC0D
        0x4C, 0x81, 0xEA,                    # JMP $EA81 (RTI only)
    ])
    data = bytes([0x01, 0x08]) + basic + pad + init + pad2 + irq
    hdr = _header(b"RSID", 2, 0, 0, 0, 0, (1 << 2) | (1 << 4), pages=(len(data) + 255) // 256)
    return bytes(hdr) + data


_BUILDERS = {"tone": build, "2sid": build_2sid, "3sid": build_3sid, "rsid": build_rsid,
             "rsidvic": build_rsid_vic, "adsr": build_adsr, "digi": build_digi, "sync": build_sync}


if __name__ == "__main__":
    import os
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    kind = "tone"
    for a in sys.argv[1:]:
        if a.startswith("--") and a[2:] in _BUILDERS:
            kind = a[2:]
    out = args[0] if args else {"tone": "resources/sid/tone.sid", "2sid": "resources/sid/tone2.sid",
                                "3sid": "resources/sid/tone3.sid", "rsid": "resources/sid/rsid.sid",
                                "rsidvic": "resources/sid/rsidvic.sid"}[kind]
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    blob = _BUILDERS[kind]()
    with open(out, "wb") as f:
        f.write(blob)
    print(f"wrote {out} ({len(blob)} bytes, {kind})")
