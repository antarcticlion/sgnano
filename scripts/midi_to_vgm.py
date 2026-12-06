#!/usr/bin/env python3
"""Standard MIDI File -> YM2151 VGM/VGZ (trial, 2026-11-11).

One MIDI channel -> one YM2151 FM channel, monophonic. Only operator M1 is
audible (CON=7, the other three operators are set to TL=127), with feedback
for a brighter tone. This is deliberately simple: it is a way to hear the
same tune through the VGM player, not a faithful GM synth.

  python3 midi_to_vgm.py WTF4CH.mid WTF4CH.vgz
"""
import gzip
import struct
import sys

RATE = 44100
YM2151_CLOCK = 3579545

# MIDI channel -> (feedback, D1R, RR, extra TL)
PATCH = {
    0: (6, 0x00, 0x0C, 0),      # melody (trumpet)
    1: (4, 0x02, 0x0C, 2),      # harmony (horn)
    2: (2, 0x0C, 0x0C, 4),      # afterbeat (viola)
    3: (1, 0x00, 0x0A, 0),      # bass (tuba)
}

OPM_NOTE = [14, 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13]   # C, C#, D ... (C is one octave down)


def opm_kc(note):
    octv = note // 12 - 1
    k = note % 12
    if k == 0:
        octv -= 1
    return (max(0, min(7, octv)) << 4) | OPM_NOTE[k]


def read_vlq(d, i):
    v = 0
    while True:
        b = d[i]
        i += 1
        v = (v << 7) | (b & 0x7F)
        if not b & 0x80:
            return v, i


def parse_smf(path):
    d = open(path, 'rb').read()
    if d[:4] != b'MThd':
        raise ValueError('not a Standard MIDI File')
    hlen = struct.unpack_from('>I', d, 4)[0]
    fmt, ntrk, div = struct.unpack_from('>HHH', d, 8)
    pos = 8 + hlen
    tracks = []
    for _ in range(ntrk):
        if d[pos:pos + 4] != b'MTrk':
            raise ValueError('bad MTrk')
        ln = struct.unpack_from('>I', d, pos + 4)[0]
        body = d[pos + 8:pos + 8 + ln]
        pos += 8 + ln
        ev = []
        i = 0
        tick = 0
        running = 0
        while i < len(body):
            dt, i = read_vlq(body, i)
            tick += dt
            if i >= len(body):
                break
            b = body[i]
            if b == 0xFF:
                i += 1
                typ = body[i]
                i += 1
                l, i = read_vlq(body, i)
                data = body[i:i + l]
                i += l
                ev.append((tick, 'meta', typ, data))
                continue
            if b in (0xF0, 0xF7):
                i += 1
                l, i = read_vlq(body, i)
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


class Vgm:
    def __init__(self):
        self.hdr = bytearray(0x100)
        self.data = bytearray()
        self.samples = 0
        self.hdr[0:4] = b'Vgm '
        struct.pack_into('<I', self.hdr, 0x08, 0x171)
        struct.pack_into('<I', self.hdr, 0x30, YM2151_CLOCK)
        struct.pack_into('<I', self.hdr, 0x34, 0x100 - 0x34)

    def cmd(self, *b):
        self.data += bytes(b)

    def wait(self, n):
        self.samples += n
        while n > 0:
            k = min(n, 65535)
            self.data += bytes((0x61, k & 0xFF, k >> 8))
            n -= k

    def save(self, path, title):
        self.data += b'\x66'
        gd3 = bytearray()
        for s in [title, '', 'jumps BGM (MIDI -> YM2151 trial)', '', 'YM2151', '', 'sgnano', '', '2026-11-11', 'midi_to_vgm.py', '']:
            gd3 += (s + '\0').encode('utf-16-le')
        gd3blk = b'Gd3 ' + struct.pack('<II', 0x100, len(gd3)) + gd3
        body = bytes(self.hdr) + bytes(self.data)
        struct.pack_into('<I', self.hdr, 0x14, len(body) - 0x14)   # GD3 offset
        struct.pack_into('<I', self.hdr, 0x18, self.samples)      # total samples
        struct.pack_into('<I', self.hdr, 0x1C, 0x100)             # loop offset
        struct.pack_into('<I', self.hdr, 0x20, self.samples)      # loop samples
        whole = bytes(self.hdr) + bytes(self.data) + gd3blk
        whole = bytearray(whole)
        struct.pack_into('<I', whole, 0x04, len(whole) - 4)       # EOF offset
        if path.endswith('.vgz'):
            with gzip.open(path, 'wb', compresslevel=9) as f:
                f.write(whole)
        else:
            open(path, 'wb').write(whole)


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: midi_to_vgm.py <in.mid> <out.vgz>')
    fmt, div, tracks = parse_smf(sys.argv[1])

    # tempo map (format 0/1: tempo is in the first track that has one)
    tempos = []
    for tr in tracks:
        for tick, typ, a, b in tr:
            if typ == 'meta' and a == 0x51:
                tempos.append((tick, int.from_bytes(b, 'big')))
    if not tempos:
        tempos = [(0, 500000)]
    tempos.sort()
    # drop duplicate ticks, keep the last
    tm = []
    for tick, t in tempos:
        if tm and tm[-1][0] == tick:
            tm[-1] = (tick, t)
        else:
            tm.append((tick, t))

    def sample_at(tick):
        us = 0.0
        last_tick, tempo = 0, tm[0][1]
        for i in range(1, len(tm)):
            nt, ntempo = tm[i]
            if nt >= tick:
                break
            us += (nt - last_tick) * tempo
            last_tick, tempo = nt, ntempo
        us += (tick - last_tick) * tempo
        return int(round(us * RATE / (div * 1_000_000.0)))

    # merge: at the same tick, program/CC before note-off before note-on
    def prio(typ):
        if typ == 0xC0:
            return 0
        if typ == 0xB0:
            return 1
        if typ == 0x80 or typ == 0x90:
            return 2
        return 3
    ev = []
    for ti, tr in enumerate(tracks):
        for oi, (tick, typ, a, b) in enumerate(tr):
            if typ == 'meta' or typ not in (0x80, 0x90, 0xB0, 0xC0):
                continue
            p = prio(typ)
            if typ == 0x90 and len(b) > 1 and b[1] == 0:
                p = 2      # note-on with velocity 0 is a note-off
            ev.append((tick, p, ti, oi, typ, a, b))
    ev.sort(key=lambda x: (x[0], x[1], x[2], x[3]))

    vol = [100] * 16
    expr = [127] * 16
    prog = [0] * 16
    on = [False] * 16
    last_vel = [0] * 16
    vgm = Vgm()

    # ---- patch ----
    for ch in range(4):
        fb, d1r, rr, _ = PATCH[ch]
        vgm.cmd(0x54, 0x20 + ch, 0xC0 | (fb << 3) | 7)      # RL=both, FB, CON=7
        for op in range(4):
            s = ch + 8 * op
            vgm.cmd(0x54, 0x40 + s, 0x01)                    # DT1=0, MUL=1
            vgm.cmd(0x54, 0x60 + s, 0x7F if op else 0x20)    # only M1 audible
            vgm.cmd(0x54, 0x80 + s, 0x1F)                    # AR=max
            vgm.cmd(0x54, 0xA0 + s, d1r if op == 0 else 0x00)  # AME=0, D1R
            vgm.cmd(0x54, 0xC0 + s, 0x00)                    # DT2=0, D2R=0
            vgm.cmd(0x54, 0xE0 + s, rr if op == 0 else 0x0A)   # D1L=0, RR
    vgm.cmd(0x54, 0x08, 0x00)                                # all key off

    def tl_of(ch, vel):
        lv = (vel * vol[ch] * expr[ch]) // (127 * 127)
        _, _, _, extra = PATCH.get(ch, (0, 0, 0, 0))
        return max(0, min(127, (127 - lv) // 2 + extra - 8))

    def key_off(ch):
        vgm.cmd(0x54, 0x08, ch & 7)
        on[ch] = False

    def key_on(ch, note, vel):
        if on[ch]:
            key_off(ch)
        vgm.cmd(0x54, 0x28 + ch, opm_kc(note))
        vgm.cmd(0x54, 0x30 + ch, 0x00)
        vgm.cmd(0x54, 0x60 + ch, tl_of(ch, vel))
        vgm.cmd(0x54, 0x08, 0x08 | (ch & 7))
        on[ch] = True
        last_vel[ch] = vel

    last_sample = 0
    for tick, p, ti, oi, typ, ch, b in ev:
        smp = sample_at(tick)
        if smp > last_sample:
            vgm.wait(smp - last_sample)
            last_sample = smp
        if typ == 0x90:
            if ch in PATCH:
                key_on(ch, b[0] & 0x7F, b[1] & 0x7F)
        elif typ == 0x80:
            if ch in PATCH:
                key_off(ch)
        elif typ == 0xC0:
            if ch in PATCH:
                prog[ch] = b[0]
        elif typ == 0xB0:
            cc, val = b[0], b[1]
            if ch in PATCH:
                if cc == 7:
                    vol[ch] = val
                elif cc == 11:
                    expr[ch] = val
                elif cc == 121:
                    vol[ch] = 100
                    expr[ch] = 127
                else:
                    continue
                if on[ch]:
                    vgm.cmd(0x54, 0x60 + ch, tl_of(ch, last_vel[ch]))
    for ch in range(4):
        key_off(ch)
    vgm.wait(RATE // 2)                                     # release tail
    vgm.save(sys.argv[2], 'William Tell Overture - Finale (jumps BGM)')
    print(f'{sys.argv[2]}: {len(vgm.data)} B data, {vgm.samples / RATE:.3f} s, {len(ev)} events')


if __name__ == '__main__':
    main()
