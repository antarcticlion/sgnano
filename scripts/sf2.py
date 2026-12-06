#!/usr/bin/env python3
"""SoundFont 2 の読み手（2026-11-13、SMF -> VGM の変換用）。

sf2 の pdta（preset / instrument / sample）を読み、MIDI の bank・program・note・velocity から
サンプルと音程・ループ・音量・パン・音量包絡線を取り出す。SF2 の全部は実装しない:
  - pmod / imod（独自モジュレータ）は読まない。既定モジュレータは smf2vgm.py 側で使う。
  - LFO とフィルターは使わない。
  - ステレオの sample_link は L/R を平均して 1 つのモノ zone にする。
"""
import copy
import mmap
import struct


def _le16(d, o):
    return d[o] | (d[o + 1] << 8)


def _le32(d, o):
    return d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | (d[o + 3] << 24)


def _s16(d, o):
    v = _le16(d, o)
    return v - 0x10000 if v & 0x8000 else v


def _chunks(d, start, end):
    p = start
    while p + 8 <= end:
        cid = d[p:p + 4]
        size = _le32(d, p + 4)
        body = p + 8
        if body + size > end:
            break
        yield cid, body, size
        p = body + size + (size & 1)


def _list(d, start, end, kind):
    for cid, body, size in _chunks(d, start, end):
        if cid == b'LIST' and d[body:body + 4] == kind:
            return d, body + 4, body + size
    return None


def _chunk_map(d, start, end):
    out = {}
    for cid, body, size in _chunks(d, start, end):
        out[cid] = (body, size)
    return out


class Sample:
    __slots__ = ('index', 'name', 'start', 'end', 'loop_start', 'loop_end', 'rate',
                 'root', 'correction', 'link', 'type')

    def __init__(self, index, name, start, end, loop_start, loop_end, rate, root,
                 correction, link, typ):
        self.index = index
        self.name = name
        self.start = start
        self.end = end
        self.loop_start = loop_start
        self.loop_end = loop_end
        self.rate = rate
        self.root = root
        self.correction = correction
        self.link = link
        self.type = typ


class Zone:
    __slots__ = ('bank', 'program', 'key_lo', 'key_hi', 'vel_lo', 'vel_hi',
                 'sample', 'sample2', 'root', 'fine', 'coarse', 'loop', 'atten', 'pan',
                 'delay', 'attack', 'hold', 'decay', 'sustain', 'release',
                 'key_hold', 'key_decay', 'boost')

    def __init__(self, **kw):
        self.sample2 = None
        self.boost = 1.0                    # 捨てた層の音量を足す倍率（smf2vgm.py の layer_boost）
        for k, v in kw.items():
            setattr(self, k, v)

    @property
    def loop_start(self):
        return self.sample.loop_start

    @property
    def loop_end(self):
        return self.sample.loop_end

    def __repr__(self):
        return ('Zone(bank=%d program=%d key=%d..%d vel=%d..%d sample=%s root=%d '
                'loop=%d atten=%.1fcB pan=%d)' %
                (self.bank, self.program, self.key_lo, self.key_hi, self.vel_lo, self.vel_hi,
                 self.sample.name, self.root, self.loop, self.atten, self.pan))


class SoundFont:
    def __init__(self, path):
        self.path = path
        self.name = path.rsplit('/', 1)[-1]
        self.samples = []
        self.zones = []
        self.by_preset = {}
        self._merged_cache = {}
        self._parse()

    # ---- RIFF / pdta ----
    def _parse(self):
        # 大きい SF2（MuseScore_General HQ など）でも丸ごと Python の bytes に写さない。
        self._file = open(self.path, 'rb')
        self._mm = mmap.mmap(self._file.fileno(), 0, access=mmap.ACCESS_READ)
        d = self._mm
        if d[:4] != b'RIFF' or d[8:12] != b'sfbk':
            raise ValueError('%s: not a SoundFont 2 file' % self.path)
        riff_end = min(len(d), 8 + _le32(d, 4))
        # INFO（名前・著作権表示・注釈 = ライセンス文）。VGM の GD3 の注釈に入れる（2026-11-14）
        self.info = {}
        info = _list(d, 12, riff_end, b'INFO')
        if info:
            for cid, body, size in _chunks(d, info[1], info[2]):
                if cid in (b'INAM', b'ICOP', b'ICMT'):
                    self.info[bytes(cid)] = bytes(d[body:body + size]).split(b'\0', 1)[0]
        pdta = _list(d, 12, riff_end, b'pdta')
        sdta = _list(d, 12, riff_end, b'sdta')
        if not pdta or not sdta:
            raise ValueError('%s: no pdta/sdta' % self.path)
        p = _chunk_map(d, pdta[1], pdta[2])
        s = _chunk_map(d, sdta[1], sdta[2])
        if b'smpl' not in s or b'shdr' not in p:
            raise ValueError('%s: no smpl/shdr' % self.path)
        self._smpl_body, smpl_size = s[b'smpl']
        self._smpl_frames = (smpl_size & ~1) // 2
        self._parse_samples(d, *p[b'shdr'])
        self._parse_presets(d, p)

    def _parse_samples(self, d, body, size):
        for o in range(body, body + size, 46):
            if o + 46 > body + size:
                break
            name = d[o:o + 20].split(b'\0', 1)[0].decode('latin1', 'replace')
            if name == 'EOS':
                break
            start, end, ls, le = (_le32(d, o + 20), _le32(d, o + 24),
                                  _le32(d, o + 28), _le32(d, o + 32))
            rate = _le32(d, o + 36)
            root = d[o + 40]
            corr = d[o + 41]
            if corr >= 128:
                corr -= 256
            link = _le16(d, o + 42)
            typ = _le16(d, o + 44)
            if end > self._smpl_frames:
                end = self._smpl_frames
            if start > end:
                start = end
            ls = min(max(ls, start), end)
            le = min(max(le, ls), end)
            self.samples.append(Sample(len(self.samples), name, start, end, ls, le,
                                       rate, root, corr, link, typ))

    @staticmethod
    def _gens(d, body, size, i0, i1):
        g = {}
        for i in range(i0, i1):
            o = body + i * 4
            if o + 4 > body + size:
                break
            op, amt = _le16(d, o), _le16(d, o + 2)
            g[op] = amt
        return g

    @staticmethod
    def _sgn(g, op, default=0):
        v = g.get(op)
        if v is None:
            return default
        return v - 0x10000 if v & 0x8000 else v

    def _parse_presets(self, d, p):
        phdr_body, phdr_size = p[b'phdr']
        pbag_body, pbag_size = p[b'pbag']
        pgen_body, pgen_size = p[b'pgen']
        inst_body, inst_size = p[b'inst']
        ibag_body, ibag_size = p[b'ibag']
        igen_body, igen_size = p[b'igen']

        # preset headers
        ph = []
        for o in range(phdr_body, phdr_body + phdr_size, 38):
            if o + 38 > phdr_body + phdr_size:
                break
            name = d[o:o + 20].split(b'\0', 1)[0].decode('latin1', 'replace')
            preset, bank, bag = _le16(d, o + 20), _le16(d, o + 22), _le16(d, o + 24)
            if name == 'EOP':
                break
            ph.append((name, preset, bank, bag))
        # instrument headers
        ih = []
        for o in range(inst_body, inst_body + inst_size, 22):
            if o + 22 > inst_body + inst_size:
                break
            name = d[o:o + 20].split(b'\0', 1)[0].decode('latin1', 'replace')
            bag = _le16(d, o + 20)
            if name == 'EOI':
                break
            ih.append((name, bag))
        # bags
        pbags = [( _le16(d, o), _le16(d, o + 2)) for o in range(pbag_body, pbag_body + pbag_size, 4)
                 if o + 4 <= pbag_body + pbag_size]
        ibags = [( _le16(d, o), _le16(d, o + 2)) for o in range(ibag_body, ibag_body + ibag_size, 4)
                 if o + 4 <= ibag_body + ibag_size]

        def inst_zones(inst_index):
            """instrument の zone を (gens, sample_id) で返す。global は先頭。"""
            i0 = ih[inst_index][1]
            i1 = ih[inst_index + 1][1] if inst_index + 1 < len(ih) else len(ibags) - 1
            zones = []
            global_g = {}
            for z in range(i0, i1):
                if z + 1 >= len(ibags):
                    break
                g0, g1 = ibags[z][0], ibags[z + 1][0]
                g = self._gens(d, igen_body, igen_size, g0, g1)
                if 53 in g:                     # sampleID
                    merged = dict(global_g)
                    merged.update(g)
                    zones.append((merged, g[53]))
                else:
                    global_g.update(g)
            return zones

        # preset zone: global と、instrument を持つ zone
        for pi, (name, preset, bank, bag) in enumerate(ph):
            z0 = bag
            z1 = ph[pi + 1][3] if pi + 1 < len(ph) else len(pbags) - 1
            pglobal = {}
            for z in range(z0, z1):
                if z + 1 >= len(pbags):
                    break
                g0, g1 = pbags[z][0], pbags[z + 1][0]
                g = self._gens(d, pgen_body, pgen_size, g0, g1)
                if 41 not in g:                 # instrument が無い = global zone
                    pglobal.update(g)
                    continue
                merged_p = dict(pglobal)
                merged_p.update(g)
                inst_index = merged_p[41]
                if inst_index >= len(ih):
                    continue
                for ig, sample_id in inst_zones(inst_index):
                    if sample_id >= len(self.samples):
                        continue
                    pkey = self._range(merged_p, 43, 0, 127)
                    pvel = self._range(merged_p, 44, 0, 127)
                    ikey = self._range(ig, 43, 0, 127)
                    ivel = self._range(ig, 44, 0, 127)
                    key = (max(pkey[0], ikey[0]), min(pkey[1], ikey[1]))
                    vel = (max(pvel[0], ivel[0]), min(pvel[1], ivel[1]))
                    if key[0] > key[1] or vel[0] > vel[1]:
                        continue
                    s = self.samples[sample_id]

                    # SF2 の規則（2.04 §9.4）: instrument zone が絶対値、preset zone は
                    # その上への加算。キー／ベロシティ範囲だけは交差、sampleID・
                    # sampleModes・overridingRootKey は instrument 側だけを使う。
                    def add_s(op, default):
                        return self._sgn(ig, op, default) + self._sgn(merged_p, op, 0)

                    root = self._sgn(ig, 58, -1)
                    if root < 0:
                        root = s.root
                    root &= 0x7F
                    fine = add_s(52, 0) + s.correction
                    coarse = add_s(51, 0)
                    loop = ig.get(54, 0) & 1
                    # attenuation と sustain はプリセット側が負の補正を持つことがある。
                    atten = max(0, add_s(48, 0))
                    sustain = max(0, min(1000, add_s(37, 0)))
                    pan = add_s(17, 0)
                    z = Zone(bank=bank, program=preset, key_lo=key[0], key_hi=key[1],
                             vel_lo=vel[0], vel_hi=vel[1], sample=s, root=root,
                             fine=fine, coarse=coarse, loop=loop, atten=atten, pan=pan,
                             delay=add_s(33, -12000),
                             attack=add_s(34, -12000), hold=add_s(35, -12000),
                             decay=add_s(36, -12000), sustain=sustain,
                             release=add_s(38, -12000),
                             key_hold=add_s(39, 0), key_decay=add_s(40, 0))
                    self.zones.append(z)
                    self.by_preset.setdefault((bank, preset), []).append(z)

    @staticmethod
    def _range(g, op, lo0, hi0):
        v = g.get(op)
        if v is None:
            return (lo0, hi0)
        return (v & 0x7F, (v >> 8) & 0x7F)

    # ---- 引き当て ----
    def find_all(self, bank, program, note, velocity):
        """この音に鳴らす zone を全部返す（preset のレイヤーとステレオの L/R）。

        SF2 の preset zone は重なると全部が鳴る（弦のアタック層など）。instrument zone も
        ステレオの L/R で 2 つ鳴る。find() は互換のために先頭だけを返す。
        """
        for b, p in ((bank, program), (0, program), (bank, 0), (0, 0)):
            cand = self.by_preset.get((b, p))
            if not cand:
                continue
            out = [z for z in cand
                   if z.key_lo <= note <= z.key_hi and z.vel_lo <= velocity <= z.vel_hi]
            if out:
                key = tuple(id(z) for z in out)
                merged = self._merged_cache.get(key)
                if merged is None:
                    merged = self._merge_stereo(out)
                    self._merged_cache[key] = merged
                return merged
        return []

    def find(self, bank, program, note, velocity):
        out = self.find_all(bank, program, note, velocity)
        return out[0] if out else None

    @staticmethod
    def _merge_stereo(zones):
        """sample_link で対になった L/R を 1 つのモノ zone にする。"""
        by_index = {}
        for z in zones:
            by_index.setdefault(z.sample.index, []).append(z)
        used = set()
        out = []
        for z in zones:
            if id(z) in used:
                continue
            s = z.sample
            if s.type in (2, 4) and s.link:
                cand = [o for o in by_index.get(s.link, ()) if id(o) not in used]
                if cand:
                    # 同じ層の相手を選ぶ（attenuation・包絡線・範囲が近いもの）。
                    other = min(cand, key=lambda o: (
                        abs(o.atten - z.atten) +
                        abs(o.attack - z.attack) +
                        abs(o.release - z.release) +
                        abs(o.key_lo - z.key_lo) + abs(o.key_hi - z.key_hi) +
                        abs(o.vel_lo - z.vel_lo) + abs(o.vel_hi - z.vel_hi)))
                else:
                    other = None
                if other is not None and other.sample.link == s.index:
                    zz = copy.copy(z)
                    zz.sample2 = other.sample
                    zz.pan = (z.pan + other.pan) // 2
                    zz.atten = (z.atten + other.atten) // 2
                    out.append(zz)
                    used.add(id(z))
                    used.add(id(other))
                    continue
            out.append(z)
            used.add(id(z))
        return out

    def sample_bytes(self, zone):
        """8 ビット符号付き（C352 / C140 用）の bytes。

        16 ビット little-endian の上位バイトが、そのまま符号付き 8 ビットになる。
        sample2 があれば L/R を平均してモノにする（符号なしのまま平均してよい）。
        """
        def high_bytes(sample):
            b0 = self._smpl_body + sample.start * 2
            b1 = self._smpl_body + sample.end * 2
            return self._mm[b0:b1][1::2]

        a = high_bytes(zone.sample)
        if zone.sample2 is None:
            return a
        b = high_bytes(zone.sample2)
        n = min(len(a), len(b))

        def avg(x, y):
            sx = x - 256 if x >= 128 else x
            sy = y - 256 if y >= 128 else y
            return ((sx + sy) // 2) & 0xFF

        return bytes(avg(a[i], b[i]) for i in range(n))


class SoundFontSet:
    def __init__(self, paths):
        self.fonts = [SoundFont(p) for p in paths]

    def find_all(self, bank, program, note, velocity):
        for sf in self.fonts:
            zones = sf.find_all(bank, program, note, velocity)
            if zones:
                return sf, zones
        return None, []

    def find(self, bank, program, note, velocity):
        sf, zones = self.find_all(bank, program, note, velocity)
        return (sf, zones[0]) if zones else (None, None)


if __name__ == '__main__':
    import sys
    for path in sys.argv[1:] or ['/usr/share/sounds/sf2/MuseScore_General_Full.sf2']:
        sf = SoundFont(path)
        print('%s: %d samples, %d zones, %d presets' %
              (path, len(sf.samples), len(sf.zones), len(sf.by_preset)))
        for z in sf.zones[:8]:
            print(' ', z)
