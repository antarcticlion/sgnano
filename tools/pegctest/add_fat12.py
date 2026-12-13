#!/usr/bin/env python3
"""FAT12 のフロッピーイメージに 1 ファイルを足す（PEGCTEST.COM 用、2026-12-08）。

  python3 add_fat12.py <元の.img> <出力.img> <ローカルのファイル> <8.3 の名前>

元のイメージは変更しない。FAT12 の 2 つの FAT とルートディレクトリを更新する。
PC-98 の 2HD（1024B/セクタ）を想定するが、BPB から読む。
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path


class Fat12Image:
    def __init__(self, data: bytearray) -> None:
        self.data = data
        b = data
        self.bps = struct.unpack_from('<H', b, 11)[0]
        self.spc = b[13]
        self.rsvd = struct.unpack_from('<H', b, 14)[0]
        self.nfats = b[16]
        self.root_ent = struct.unpack_from('<H', b, 17)[0]
        self.total = struct.unpack_from('<H', b, 19)[0]
        self.spf = struct.unpack_from('<H', b, 22)[0]
        if self.spf == 0:
            raise ValueError('FAT32 には対応していません')
        self.root_start = self.rsvd + self.nfats * self.spf
        self.root_secs = (self.root_ent * 32 + self.bps - 1) // self.bps
        self.data_start = self.root_start + self.root_secs
        self.clusters = (self.total - self.data_start) // self.spc
        if self.clusters >= 4085:
            raise ValueError('FAT12 ではありません')
        self.cluster_bytes = self.bps * self.spc
        self.fat_off = self.rsvd * self.bps
        self.root_off = self.root_start * self.bps
        self.data_off = self.data_start * self.bps

    def fat_get(self, fat: bytes, c: int) -> int:
        off = c + (c // 2)
        v = fat[off] | (fat[off + 1] << 8)
        return (v >> 4) if (c & 1) else (v & 0xFFF)

    def fat_set(self, fat: bytearray, c: int, val: int) -> None:
        off = c + (c // 2)
        v = fat[off] | (fat[off + 1] << 8)
        if c & 1:
            v = (v & 0x000F) | ((val & 0xFFF) << 4)
        else:
            v = (v & 0xF000) | (val & 0xFFF)
        fat[off] = v & 0xFF
        fat[off + 1] = (v >> 8) & 0xFF

    def find_free_clusters(self, n: int) -> list[int]:
        fat = self.data[self.fat_off:self.fat_off + self.spf * self.bps]
        out: list[int] = []
        for c in range(2, self.clusters + 2):
            if self.fat_get(fat, c) == 0:
                out.append(c)
                if len(out) == n:
                    return out
        raise RuntimeError(f'空きクラスタが足りません（{n} 個必要）')

    def find_root_slot(self) -> int:
        off = self.root_off
        for i in range(self.root_ent):
            e = self.data[off + i * 32: off + i * 32 + 32]
            if e[0] in (0x00, 0xE5):
                return i
        raise RuntimeError('ルートディレクトリに空きがありません')

    @staticmethod
    def split_name(dos_name: str) -> tuple[str, str]:
        name = dos_name.upper()
        if '.' in name:
            base, ext = name.split('.', 1)
        else:
            base, ext = name, ''
        return (base + ' ' * 8)[:8], (ext + ' ' * 3)[:3]

    def find_root_entry(self, dos_name: str) -> int:
        base, ext = self.split_name(dos_name)
        off = self.root_off
        for i in range(self.root_ent):
            e = self.data[off + i * 32: off + i * 32 + 32]
            if e[0] == 0x00:
                break
            if e[0] == 0xE5:
                continue
            if e[0:8] == base.encode('ascii') and e[8:11] == ext.encode('ascii'):
                return i
        raise RuntimeError(f'{dos_name} がルートディレクトリにありません')

    def replace_file(self, local: Path, dos_name: str) -> None:
        slot = self.find_root_entry(dos_name)
        off = self.root_off + slot * 32
        e = bytearray(self.data[off:off + 32])
        first = struct.unpack_from('<H', e, 26)[0]
        payload = local.read_bytes()
        fat = bytearray(self.data[self.fat_off:self.fat_off + self.spf * self.bps])
        chain: list[int] = []
        c = first
        while 2 <= c < 0xFF8:
            chain.append(c)
            c = self.fat_get(fat, c)
        if not chain:
            raise RuntimeError(f'{dos_name} のクラスタがありません')
        if len(payload) > len(chain) * self.cluster_bytes:
            raise RuntimeError(
                f'{dos_name} に収まりません（{len(payload)} B > '
                f'{len(chain) * self.cluster_bytes} B）')
        nclusters = max(1, (len(payload) + self.cluster_bytes - 1) // self.cluster_bytes)
        for i, c in enumerate(chain):
            if i < nclusters:
                src = payload[i * self.cluster_bytes:(i + 1) * self.cluster_bytes]
                dst = self.data_off + (c - 2) * self.cluster_bytes
                self.data[dst:dst + len(src)] = src
                if len(src) < self.cluster_bytes:
                    self.data[dst + len(src):dst + self.cluster_bytes] = b'\x00' * (
                        self.cluster_bytes - len(src))
                self.fat_set(fat, c, chain[i + 1] if (i + 1 < nclusters) else 0xFFF)
            else:
                self.fat_set(fat, c, 0)
        for k in range(self.nfats):
            off_fat = (self.rsvd + k * self.spf) * self.bps
            self.data[off_fat:off_fat + len(fat)] = fat
        struct.pack_into('<I', e, 28, len(payload))
        self.data[off:off + 32] = e

    def read_file(self, dos_name: str) -> bytes:
        slot = self.find_root_entry(dos_name)
        off = self.root_off + slot * 32
        e = self.data[off:off + 32]
        first = struct.unpack_from('<H', e, 26)[0]
        size = struct.unpack_from('<I', e, 28)[0]
        fat = self.data[self.fat_off:self.fat_off + self.spf * self.bps]
        out = bytearray()
        c = first
        while 2 <= c < 0xFF8 and len(out) < size:
            o = self.data_off + (c - 2) * self.cluster_bytes
            out += self.data[o:o + self.cluster_bytes]
            c = self.fat_get(fat, c)
        return bytes(out[:size])

    def add_file(self, local: Path, dos_name: str) -> None:
        base, ext = self.split_name(dos_name)
        payload = local.read_bytes()
        nclusters = max(1, (len(payload) + self.cluster_bytes - 1) // self.cluster_bytes)
        clusters = self.find_free_clusters(nclusters)

        # データ
        for i, c in enumerate(clusters):
            src = payload[i * self.cluster_bytes:(i + 1) * self.cluster_bytes]
            dst = self.data_off + (c - 2) * self.cluster_bytes
            self.data[dst:dst + len(src)] = src
            if len(src) < self.cluster_bytes:
                self.data[dst + len(src):dst + self.cluster_bytes] = b'\x00' * (
                    self.cluster_bytes - len(src))

        # FAT（2 つとも）
        fat = bytearray(self.data[self.fat_off:self.fat_off + self.spf * self.bps])
        for i, c in enumerate(clusters):
            self.fat_set(fat, c, clusters[i + 1] if (i + 1 < len(clusters)) else 0xFFF)
        for k in range(self.nfats):
            off = (self.rsvd + k * self.spf) * self.bps
            self.data[off:off + len(fat)] = fat

        # ルートディレクトリ
        slot = self.find_root_slot()
        e = bytearray(32)
        e[0:8] = base.encode('ascii')
        e[8:11] = ext.encode('ascii')
        e[11] = 0x20  # archive
        struct.pack_into('<H', e, 26, clusters[0])
        struct.pack_into('<I', e, 28, len(payload))
        off = self.root_off + slot * 32
        self.data[off:off + 32] = e


def main() -> int:
    if len(sys.argv) == 5:
        src, dst, local, name = sys.argv[1], sys.argv[2], Path(sys.argv[3]), sys.argv[4]
        replace = False
    elif len(sys.argv) == 6 and sys.argv[1] == '--replace':
        src, dst, local, name = sys.argv[2], sys.argv[3], Path(sys.argv[4]), sys.argv[5]
        replace = True
    else:
        print('usage: add_fat12.py [--replace] <src.img> <dst.img> <local_file> <DOSNAME>', file=sys.stderr)
        return 2
    data = bytearray(Path(src).read_bytes())
    img = Fat12Image(data)
    if replace:
        img.replace_file(local, name)
    else:
        img.add_file(local, name)
    Path(dst).write_bytes(data)
    verb = 'replaced' if replace else 'added'
    print(f'{verb} {name} ({local.stat().st_size} B) in {dst}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
