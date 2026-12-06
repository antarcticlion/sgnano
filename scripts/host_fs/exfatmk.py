#!/usr/bin/env python3
"""試験用の exFAT のイメージに、フォルダとファイルを書く（2026-10-09、test_fs.py）。mkfs.exfat で作ったイメージに足す。
   書き方は exFAT の仕様どおり（項目の組・チェックサム・名前のハッシュ・ビットマップ・FAT）。fsck.exfat で確かめる。
   exfatmk.image(path) で開き、mkdir(path, contiguous=True) / put(path, data, contiguous=True / False)。"""
import struct

class Image:
    def __init__(self, path):
        self.f = open(path, 'r+b')
        b = self.read(0, 512)
        assert b[3:11] == b'EXFAT   '
        self.fat_off, self.fat_len, self.heap_off, self.clus_count, self.root = struct.unpack_from('<IIIII', b, 0x50)
        self.sec = 1 << b[0x6C]
        self.spc = 1 << b[0x6D]
        self.cb = self.sec * self.spc
        # ビットマップ（ルートの 81h）と大文字表（82h）
        self.bm_clus = self.bm_len = None
        self.upcase = None
        for off, e in self.dir_entries(self.root, None, nofat=False):
            if e[0] == 0x81: self.bm_clus, self.bm_len = struct.unpack_from('<IQ', e, 20)
            if e[0] == 0x82:
                uc, ul = struct.unpack_from('<IQ', e, 20)
                self.upcase = self.load_upcase(self.read_clusters([uc], ul))
        assert self.bm_clus

    def read(self, off, n): self.f.seek(off); return self.f.read(n)
    def write(self, off, d): self.f.seek(off); self.f.write(d)
    def clus_off(self, c): return (self.heap_off * self.sec) + (c - 2) * self.cb
    def fat_get(self, c): return struct.unpack('<I', self.read(self.fat_off * self.sec + c * 4, 4))[0]
    def fat_set(self, c, v): self.write(self.fat_off * self.sec + c * 4, struct.pack('<I', v))
    def chain(self, c, nofat, n=None):
        out = []
        while 2 <= c < 0xFFFFFFF8 and (n is None or len(out) < n):
            out.append(c)
            c = c + 1 if nofat else self.fat_get(c)
        return out
    def read_clusters(self, first, size):
        cl = self.chain(first[0], False, (size + self.cb - 1) // self.cb)
        return b''.join(self.read(self.clus_off(c), self.cb) for c in cl)[:size]

    def load_upcase(self, d):
        t = list(range(65536)); i = 0; ch = 0
        while i + 1 < len(d) and ch < 65536:
            v = struct.unpack_from('<H', d, i)[0]; i += 2
            if v == 0xFFFF and i + 1 < len(d): ch += struct.unpack_from('<H', d, i)[0]; i += 2
            else: t[ch] = v; ch += 1
        return t

    def dir_entries(self, first, size, nofat):
        cl = self.chain(first, nofat, None if size is None else (size + self.cb - 1) // self.cb)
        for c in cl:
            base = self.clus_off(c)
            for k in range(0, self.cb, 32):
                yield base + k, self.read(base + k, 32)

    # ---- 割り当て ----
    def bitmap(self):
        return bytearray(self.read(self.clus_off(self.bm_clus), (self.clus_count + 7) // 8))
    def alloc(self, n, contiguous, spread=False):
        bm = self.bitmap()
        free = [i + 2 for i in range(self.clus_count) if not (bm[i // 8] >> (i % 8)) & 1]
        if contiguous:
            for j in range(len(free) - n + 1):
                if free[j + n - 1] - free[j] == n - 1: sel = free[j:j + n]; break
            else: raise RuntimeError('no contiguous space')
        else:
            sel = free[0:2 * n:2] if spread else free[:n]      # 1 つおきに取って飛び飛びにする
            assert len(sel) == n
        for c in sel:
            i = c - 2; bm[i // 8] |= 1 << (i % 8)
        self.write(self.clus_off(self.bm_clus), bytes(bm))
        return sel
    def mark_chain(self, cl, contiguous):
        for a, b in zip(cl, cl[1:] + [None]):
            self.fat_set(a, 0xFFFFFFFF if b is None else b) if not contiguous else None

    # ---- 項目の組 ----
    def name_hash(self, name):
        h = 0
        u16 = name.encode('utf-16-le')
        for (ch,) in struct.iter_unpack('<H', u16):          # UTF-16 の単位ごと（大文字表で大文字にしてから）
            u = self.upcase[ch]
            for byte in (u & 0xFF, u >> 8):
                h = ((((h << 15) | (h >> 1)) & 0xFFFF) + byte) & 0xFFFF
        return h
    @staticmethod
    def set_checksum(ents):
        c = 0; raw = b''.join(ents)
        for i, byte in enumerate(raw):
            if i in (2, 3): continue
            c = ((((c << 15) | (c >> 1)) & 0xFFFF) + byte) & 0xFFFF
        return c
    def entry_set(self, name, attr, first, size, contiguous):
        u = name.encode('utf-16-le'); nch = len(u) // 2
        n_name = (nch + 14) // 15
        f = bytearray(32); f[0] = 0x85; f[1] = 1 + n_name; struct.pack_into('<H', f, 4, attr)
        s = bytearray(32); s[0] = 0xC0; s[1] = 0x01 | (0x02 if contiguous else 0); s[3] = nch
        struct.pack_into('<H', s, 4, self.name_hash(name)); struct.pack_into('<Q', s, 8, size)
        struct.pack_into('<I', s, 20, first); struct.pack_into('<Q', s, 24, size)
        names = []
        for k in range(n_name):
            e = bytearray(32); e[0] = 0xC1
            part = u[k * 30:(k + 1) * 30]; e[2:2 + len(part)] = part
            names.append(e)
        ents = [f, s] + names
        struct.pack_into('<H', f, 2, self.set_checksum(ents))
        return [bytes(e) for e in ents]

    # ディレクトリ（first, size, nofat）の空きへ組を書く（足りなければクラスタを足す）
    def add_to_dir(self, d, ents):
        first, size, nofat = d
        slots = []
        for off, e in self.dir_entries(first, size, nofat):
            if e[0] == 0x00 or e[0] < 0x80: slots.append(off)
            else: slots = []
            if len(slots) == len(ents): break
        if len(slots) < len(ents):
            raise RuntimeError('directory full (the test keeps directories small)')
        for off, e in zip(slots, ents): self.write(off, e)

    def lookup(self, path):
        d = (self.root, None, False)
        for part in [p for p in path.split('/') if p]:
            for off, e in self.dir_entries(*d):
                if e[0] == 0x85:
                    s = self.read(off + 32, 32); n = self.read(off + 64, 32 * (e[1] - 1))
                    nch = s[3]; nm = b''.join(n[k * 32 + 2:k * 32 + 32] for k in range(e[1] - 1))[:nch * 2].decode('utf-16-le')
                    if nm == part:
                        first, size = struct.unpack_from('<IQ', s, 20)
                        d = (first, size, bool(s[1] & 2)); break
            else: raise FileNotFoundError(path)
        return d

    def mkdir(self, path):
        parent, name = path.rsplit('/', 1)
        cl = self.alloc(1, True)
        self.write(self.clus_off(cl[0]), bytes(self.cb))
        self.add_to_dir(self.lookup(parent), self.entry_set(name, 0x10, cl[0], self.cb, True))

    def put(self, path, data, contiguous=True):
        parent, name = path.rsplit('/', 1)
        n = (len(data) + self.cb - 1) // self.cb
        cl = self.alloc(n, contiguous, spread=not contiguous) if n else []
        for i, c in enumerate(cl): self.write(self.clus_off(c), data[i * self.cb:(i + 1) * self.cb].ljust(self.cb, b'\0'))
        if not contiguous: self.mark_chain(cl, False)
        self.add_to_dir(self.lookup(parent), self.entry_set(name, 0x20, cl[0] if cl else 0, len(data), contiguous and n > 0))

    def close(self): self.f.close()
