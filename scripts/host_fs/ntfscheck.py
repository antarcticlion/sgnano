#!/usr/bin/env python3
"""NTFS のイメージを確かめる、独立した読み手（2026-10-09、src/fs/ の NTFS の書き込みの試験。test_fs.py から使う）。
   src/fs/ntfs.c とは別に、仕様どおりに読んで次を確かめる:
   - MFT のレコード: 修正配列、レコード番号、属性の並び（種類の順）、使用中の印と $MFT の $BITMAP の一致
   - クラスタ: 使用中のレコードの全ての非常駐属性のクラスタと $Bitmap が一致（重なりも見る）
   - 索引（$I30）: INDEX_ROOT と INDX（$BITMAP で使用中のもの）の B 木。並び（大文字表で比べる）、子の指す先、
     項目が使用中のレコードを指し、順番号（sequence）とその名前の $FILE_NAME（親も）が合うこと。
     使用中のファイル・フォルダの $FILE_NAME（DOS 以外も DOS も）がそれぞれ親の索引にちょうど 1 回あること
   - 索引の項目の大きさ（$FILE_NAME の大きさ）と、ファイルの $DATA の大きさが合うこと（check_sizes で名前を選ぶ）
   使い方: check(path) -> (files, problems)。files は {パス: (フォルダか, 大きさ, 中身 or None)}"""
import struct

def u16(b, o): return struct.unpack_from('<H', b, o)[0]
def u32(b, o): return struct.unpack_from('<I', b, o)[0]
def u64(b, o): return struct.unpack_from('<Q', b, o)[0]

class Vol:
    def __init__(self, path, lba=0):
        self.f = open(path, 'rb'); self.base = lba * 512
        b = self.raw(0, 512)
        assert b[3:11] == b'NTFS    ', 'not NTFS'
        self.bps = u16(b, 0x0B); spc = b[0x0D]
        self.spc = spc if spc <= 0x80 else 1 << (256 - spc)
        self.cb = self.bps * self.spc
        self.clusters = u64(b, 0x28) // self.spc
        self.mft_lcn = u64(b, 0x30)
        mr = struct.unpack_from('<b', b, 0x40)[0]; ir = struct.unpack_from('<b', b, 0x44)[0]
        self.rec = mr * self.cb if mr > 0 else 1 << -mr
        self.irec = ir * self.cb if ir > 0 else 1 << -ir
        r0 = self.fixup(self.raw(self.mft_lcn * self.cb, self.rec), 'FILE')
        d = self.attr(r0, 0x80)
        self.mft_runs = self.runs(d)
        self.mft_size = u64(d, 0x30)
        self.nrec = self.mft_size // self.rec
        self.mft_data = self.read_runs(self.mft_runs, self.mft_size)
        up = self.record(10); ud = self.attr(up, 0x80)
        raw = self.read_runs(self.runs(ud), u64(ud, 0x30))
        self.upcase = list(struct.unpack('<%dH' % (len(raw) // 2), raw))

    def raw(self, off, n): self.f.seek(self.base + off); return self.f.read(n)
    def fixup(self, b, magic):
        b = bytearray(b)
        if b[0:4] != magic.encode(): return None
        uo, uc = u16(b, 4), u16(b, 6); usn = b[uo:uo + 2]
        for i in range(1, uc):
            p = i * 512 - 2
            if b[p:p + 2] != usn: raise ValueError('fixup mismatch')
            b[p:p + 2] = b[uo + 2 * i:uo + 2 * i + 2]
        return bytes(b)
    def runs(self, a):
        p = u16(a, 0x20); end = u32(a, 4); lcn = 0; out = []
        while p < end and a[p]:
            h = a[p]; lb, ob = h & 15, h >> 4; p += 1
            ln = int.from_bytes(a[p:p + lb], 'little'); p += lb
            if ob:
                d = int.from_bytes(a[p:p + ob], 'little', signed=True); p += ob; lcn += d; out.append((lcn, ln))
            else: out.append((None, ln))
        return out
    def read_runs(self, runs, size):
        out = bytearray()
        for lcn, ln in runs:
            out += bytes(ln * self.cb) if lcn is None else self.raw(lcn * self.cb, ln * self.cb)
        return bytes(out[:size])
    def record(self, no):
        b = self.mft_data[no * self.rec:(no + 1) * self.rec]
        return self.fixup(b, 'FILE')
    def attrs(self, r):
        o = u16(r, 0x14); out = []
        while o + 16 <= len(r):
            t = u32(r, o)
            if t == 0xFFFFFFFF: break
            ln = u32(r, o + 4)
            if ln < 16: raise ValueError('bad attribute length')
            out.append(r[o:o + ln]); o += ln
        return out
    def attr(self, r, t, name=''):
        for a in self.attrs(r):
            if u32(a, 0) == t and self.aname(a) == name: return a
        return None
    @staticmethod
    def aname(a):
        n = a[9]; o = u16(a, 10)
        return a[o:o + 2 * n].decode('utf-16-le')
    @staticmethod
    def value(a): return a[u16(a, 0x14):u16(a, 0x14) + u32(a, 0x10)]
    def attr_data(self, a):
        if not a[8]: return self.value(a)
        return self.read_runs(self.runs(a), u64(a, 0x30))
    def up(self, s): return [self.upcase[c] for c in s]

def fn_parse(v):
    parent = u64(v, 0)
    nl, ns = v[0x40], v[0x41]
    return {'parent': parent & 0xFFFFFFFFFFFF, 'pseq': parent >> 48, 'alloc': u64(v, 0x28), 'size': u64(v, 0x30),
            'flags': u32(v, 0x38), 'ns': ns, 'name': v[0x42:0x42 + 2 * nl].decode('utf-16-le'), 'u16': list(struct.unpack('<%dH' % nl, v[0x42:0x42 + 2 * nl]))}

def check(path, lba=0, check_sizes=lambda name: False):
    vol = Vol(path, lba); probs = []
    recs = {}
    for no in range(vol.nrec):
        try: r = vol.record(no)
        except ValueError as e: probs.append('record %d: %s' % (no, e)); continue
        if r is None: continue
        recs[no] = r
    # $MFT の $BITMAP
    mb = vol.attr_data(vol.attr(recs[0], 0xB0))
    for no in range(vol.nrec):
        inuse = no in recs and bool(u16(recs[no], 0x16) & 1)
        bit = bool((mb[no // 8] >> (no % 8)) & 1) if no // 8 < len(mb) else False
        if inuse != bit and no >= 16: probs.append('record %d: in use %s but the MFT bitmap says %s' % (no, inuse, bit))
    live = {no: r for no, r in recs.items() if u16(r, 0x16) & 1}
    # 属性リストを持つレコードは、拡張レコード（base がそのレコード）の属性も合わせて見る
    ext = {}
    for no, r in live.items():
        b = u64(r, 0x20) & 0xFFFFFFFFFFFF
        if b: ext.setdefault(b, []).append(no)
    def all_attrs(no):
        out = list(vol.attrs(live[no]))
        for e in ext.get(no, []): out += vol.attrs(live[e])
        return out
    def find(no, t, name=''):
        for a in all_attrs(no):
            if u32(a, 0) == t and Vol.aname(a) == name: return a
        return None
    # 属性の並び・レコード番号
    for no, r in live.items():
        if u32(r, 0x2C) != no and u16(r, 0x28) >= 0: pass
        if u32(r, 0x2C) != no: probs.append('record %d: record number field %d' % (no, u32(r, 0x2C)))
        ts = [(u32(a, 0), Vol.aname(a)) for a in vol.attrs(r)]
        if ts != sorted(ts, key=lambda x: (x[0], x[1] != '', x[1])): probs.append('record %d: attributes out of order %s' % (no, [hex(t) for t, _ in ts]))
        ids = [u16(a, 0x0E) for a in vol.attrs(r)]
        if len(set(ids)) != len(ids): probs.append('record %d: duplicate attribute ids' % no)
        if any(i >= u16(r, 0x28) for i in ids): probs.append('record %d: attribute id >= next id' % no)
        if u32(r, 0x18) > u32(r, 0x1C) or u32(r, 0x18) < 0x38: probs.append('record %d: bytes in use %d' % (no, u32(r, 0x18)))
    # クラスタ
    bmp = vol.attr_data(vol.attr(live[6], 0x80))
    used = {}
    for no, r in live.items():
        for a in vol.attrs(r):
            if not a[8]: continue
            for lcn, ln in vol.runs(a):
                if lcn is None: continue
                for c in range(lcn, lcn + ln):
                    if c in used: probs.append('cluster %d is used by records %d and %d' % (c, used[c], no))
                    used[c] = no
    marked = {c for c in range(vol.clusters) if (bmp[c // 8] >> (c % 8)) & 1}
    um = set(used)
    if marked - um: probs.append('%d clusters marked but not used (first %s)' % (len(marked - um), sorted(marked - um)[:5]))
    if um - marked: probs.append('%d clusters used but not marked (first %s)' % (len(um - marked), sorted(um - marked)[:5]))
    # 名前（$FILE_NAME）
    names = {}   # (parent, ns, name) -> record
    for no, r in live.items():
        if u64(r, 0x20): continue                           # 拡張レコード
        for a in all_attrs(no):
            if u32(a, 0) == 0x30: names.setdefault(no, []).append(fn_parse(vol.value(a)))
    seqs = {no: u16(r, 0x10) for no, r in live.items()}
    # 索引
    def cmp_key(a, b):
        ua, ub = vol.up(a), vol.up(b)
        if ua != ub: return -1 if ua < ub else 1
        return (a > b) - (a < b)
    seen = {}
    files = {}
    walked = set()
    def walk_dir(no, path):
        walked.add(no)
        root = find(no, 0x90, '$I30')
        if root is None: probs.append('%s: no index root' % path); return
        rv = Vol.value(root)
        ia = find(no, 0xA0, '$I30'); ibm = find(no, 0xB0, '$I30')
        blocks = {}
        if ia is not None:
            data = vol.attr_data(ia); bm = vol.attr_data(ibm) if ibm is not None else b''
            for k in range(len(data) // vol.irec):
                if k // 8 < len(bm) and (bm[k // 8] >> (k % 8)) & 1:
                    try: b = vol.fixup(data[k * vol.irec:(k + 1) * vol.irec], 'INDX')
                    except ValueError as e: probs.append('%s: INDX %d %s' % (path, k, e)); continue
                    if b is None: probs.append('%s: INDX %d is marked in use but has no INDX magic' % (path, k)); continue
                    if u64(b, 0x10) * (vol.cb if vol.irec >= vol.cb else 512) // vol.irec != k and u64(b, 0x10) != k * (vol.irec // (vol.cb if vol.irec >= vol.cb else 512)):
                        probs.append('%s: INDX %d has VCN %d' % (path, k, u64(b, 0x10)))
                    blocks[k] = b
        vcn_unit = vol.cb if vol.irec >= vol.cb else 512
        visited = set()
        out = []
        def node(hdr_buf, hdr_off, where, lo, hi):
            eo = hdr_off + u32(hdr_buf, hdr_off); end = hdr_off + u32(hdr_buf, hdr_off + 4)
            has_sub = bool(u32(hdr_buf, hdr_off + 12) & 1)
            prev = lo; count = 0
            while eo + 16 <= end:
                ln = u16(hdr_buf, eo + 8); kl = u16(hdr_buf, eo + 10); fl = u16(hdr_buf, eo + 12)
                if ln < 16: probs.append('%s: %s bad entry length' % (path, where)); return
                if bool(fl & 1) != has_sub: probs.append('%s: %s entry subnode flag %d does not match the node flag %d' % (path, where, fl & 1, has_sub))
                if fl & 1:
                    vcn = u64(hdr_buf, eo + ln - 8); k = vcn * vcn_unit // vol.irec
                    if k not in blocks: probs.append('%s: %s points to a missing INDX %d' % (path, where, k))
                    elif k in visited: probs.append('%s: INDX %d is reached twice' % (path, k))
                    else:
                        visited.add(k)
                        key_hi = None if fl & 2 else fn_parse(hdr_buf[eo + 16:eo + 16 + kl])['u16']
                        node(blocks[k], 0x18, 'INDX %d' % k, prev, key_hi if key_hi is not None else hi)
                if fl & 2: break
                fn = fn_parse(hdr_buf[eo + 16:eo + 16 + kl])
                if prev is not None and cmp_key(prev, fn['u16']) >= 0: probs.append('%s: %s out of order: %r' % (path, where, fn['name']))
                if hi is not None and cmp_key(fn['u16'], hi) >= 0: probs.append('%s: %s %r is not below the parent key' % (path, where, fn['name']))
                prev = fn['u16']; count += 1
                ref = u64(hdr_buf, eo); tno, tseq = ref & 0xFFFFFFFFFFFF, ref >> 48
                out.append((fn, tno, tseq))
                eo += ln
            else:
                probs.append('%s: %s has no end entry' % (path, where))
        node(rv, 0x10, 'root', None, None)
        for k in blocks:
            if k not in visited: probs.append('%s: INDX %d is in use but not reached' % (path, k))
        for fn, tno, tseq in out:
            key = (no, fn['ns'], fn['name'])
            if tno not in live: probs.append('%s/%s: points to free record %d' % (path, fn['name'], tno)); continue
            if seqs[tno] != tseq: probs.append('%s/%s: sequence %d but the record has %d' % (path, fn['name'], tseq, seqs[tno]))
            if not any(n['parent'] == no and n['name'] == fn['name'] and n['ns'] == fn['ns'] for n in names.get(tno, [])):
                probs.append('%s/%s: record %d has no such $FILE_NAME' % (path, fn['name'], tno))
            seen[(tno, no, fn['ns'], fn['name'])] = seen.get((tno, no, fn['ns'], fn['name']), 0) + 1
            if fn['ns'] == 2: continue                       # DOS の名前
            p = path + '/' + fn['name']
            if no == 5 and tno < 16: continue                 # システムのファイル
            isdir = bool(fn['flags'] & 0x10000000)
            if isdir:
                files[p] = (True, 0, None)
                walk_dir(tno, p)
            else:
                d = find(tno, 0x80)
                if d is None: probs.append('%s: no $DATA' % p); continue
                size = u32(d, 0x10) if not d[8] else u64(d, 0x30)
                data = vol.attr_data(d)
                if d[8] and u64(d, 0x38) != size: probs.append('%s: initialized size %d != size %d' % (p, u64(d, 0x38), size))
                files[p] = (False, size, data)
                if check_sizes(fn['name']) and fn['size'] != size: probs.append('%s: the index says %d bytes, the file has %d' % (p, fn['size'], size))
    walk_dir(5, '')
    for tno, lst in names.items():
        for n in lst:
            if n['parent'] in walked and (tno, n['parent'], n['ns'], n['name']) not in seen and tno >= 16:
                probs.append('record %d: $FILE_NAME %r is not in the index of %d' % (tno, n['name'], n['parent']))
    for k, c in seen.items():
        if c != 1: probs.append('record %d: name %r is in the index %d times' % (k[0], k[3], c))
    return files, probs

if __name__ == '__main__':
    import sys
    files, probs = check(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0)
    for p, (d, n, _) in sorted(files.items()): print('%s %10d %s' % ('D' if d else 'F', n, p))
    for p in probs: print('PROBLEM', p)
    print('%d files, %d problems' % (len(files), len(probs)))
