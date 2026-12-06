#!/usr/bin/env python3
"""Read a MeCab binary dictionary (UniDic sys.dic) without libmecab.

The binary layout used by UniDic 2025.12 is:

    struct header {          // 40 bytes
        uint32 magic;        // file_size XOR 0xef718f77
        uint32 version;      // 102
        uint32 type;         // 0 = binary
        uint32 lexsize;      // number of tokens
        uint32 lsize;
        uint32 rsize;
        uint32 dsize;        // byte size of the double array
        uint32 tsize;        // byte size of the token array
        uint32 fsize;        // byte size of the feature strings
        uint32 reserved;
    };
    char charset[32];        // "UTF-8"
    // dsize bytes: Darts double array, 8-byte units (int32 base, uint32 check)
    // tsize bytes: Token[lexsize], 16 bytes each
    // fsize bytes: NUL-terminated feature CSV strings

The double array maps a surface (UTF-8) to a packed value:
    token_index = value >> 8
    token_count = value & 0xff
"""

from __future__ import annotations

import array
import csv
import io
import mmap
import os
import struct
from dataclasses import dataclass
from typing import Iterator


DICT_MAGIC_XOR = 0xEF718F77
HEADER_SIZE = 72  # 40-byte header + 32-byte charset


@dataclass(frozen=True)
class UnidicEntry:
    surface: str
    reading: str          # katakana as stored in the dictionary
    lemma: str
    pos1: str
    pos2: str
    pos3: str
    pos4: str
    ctype: str
    cform: str
    cost: int
    lc: int
    rc: int


class UnidicDictionary:
    def __init__(self, path: str) -> None:
        self.path = path
        self._fp = open(path, "rb")
        self._mm = mmap.mmap(self._fp.fileno(), 0, access=mmap.ACCESS_READ)
        data = self._mm
        if len(data) < HEADER_SIZE:
            raise ValueError(f"{path}: file is too short")
        (magic, version, dtype, lexsize, lsize, rsize,
         dsize, tsize, fsize, _reserved) = struct.unpack_from("<10I", data, 0)
        if magic ^ DICT_MAGIC_XOR != len(data):
            raise ValueError(f"{path}: bad magic / file size")
        if version != 102:
            raise ValueError(f"{path}: unsupported dictionary version {version}")
        if dtype != 0:
            raise ValueError(f"{path}: only binary dictionaries are supported")
        if dsize % 8:
            raise ValueError(f"{path}: double array is not made of 8-byte units")
        self.version = version
        self.lexsize = lexsize
        self.lsize = lsize
        self.rsize = rsize
        self.dsize = dsize
        self.tsize = tsize
        self.fsize = fsize
        self.charset = bytes(data[40:72]).split(b"\0", 1)[0].decode("ascii", "replace")
        self._da_off = HEADER_SIZE
        self._tok_off = HEADER_SIZE + dsize
        self._feat_off = self._tok_off + tsize
        if self._feat_off + fsize != len(data):
            raise ValueError(f"{path}: section sizes do not add up")
        # Quick sanity check: token array must be 16 bytes * lexsize.
        if tsize != lexsize * 16:
            raise ValueError(f"{path}: token array size mismatch")

        self._base = array.array("i")
        self._check = array.array("I")
        for b, c in struct.iter_unpack("<iI", data[self._da_off:self._tok_off]):
            self._base.append(b)
            self._check.append(c)
        self._build_children()

    @property
    def units(self) -> int:
        return len(self._base)

    def _build_children(self) -> None:
        """Build a compact child linked list for every Darts node.

        Every unit whose check value is non-zero is a child of the node whose
        base equals that check value.  The byte for the edge is
        ``unit_index - check - 1``.
        """
        n = len(self._base)
        head = array.array("i", [-1]) * n
        nxt = array.array("i", [-1]) * n
        edge = array.array("i", [-1]) * n
        base = self._base
        check = self._check
        for i in range(1, n):
            c = check[i]
            if c:
                nxt[i] = head[c]
                head[c] = i
                edge[i] = i - c - 1
        self._head = head
        self._next = nxt
        self._edge = edge

    def iter_surfaces(self) -> Iterator[tuple[bytes, int]]:
        """Yield (surface bytes, packed token value) for every dictionary key."""
        base = self._base
        check = self._check
        head = self._head
        nxt = self._next
        edge = self._edge
        n = len(base)
        stack: list[tuple[int, bytearray]] = [(0, bytearray())]
        while stack:
            p, prefix = stack.pop()
            b = base[p]
            if b < 0:
                continue
            if b < n and check[b] == b and base[b] < 0:
                yield bytes(prefix), -base[b] - 1
            q = head[b] if b < n else -1
            while q != -1:
                c = edge[q]
                if c >= 0:
                    prefix.append(c)
                    stack.append((q, prefix[:]))
                    prefix.pop()
                q = nxt[q]

    def feature(self, offset: int) -> str:
        start = self._feat_off + offset
        end = self._mm.find(b"\0", start)
        if end < 0:
            raise ValueError(f"{self.path}: unterminated feature at {offset}")
        return self._mm[start:end].decode("utf-8", "replace")

    def token(self, index: int) -> tuple[int, int, int, int, int, int]:
        off = self._tok_off + index * 16
        return struct.unpack_from("<HHHhII", self._mm, off)

    def iter_entries(self) -> Iterator[UnidicEntry]:
        """Yield every token with its surface and parsed feature fields."""
        for surface_bytes, value in self.iter_surfaces():
            surface = surface_bytes.decode("utf-8", "replace")
            start = value >> 8
            count = value & 0xFF
            for j in range(count):
                lc, rc, _posid, cost, feat_off, _compound = self.token(start + j)
                fields = self._parse_fields(self.feature(feat_off))
                if fields is None:
                    continue
                yield UnidicEntry(
                    surface=surface,
                    reading=fields[6],
                    lemma=fields[7],
                    pos1=fields[0], pos2=fields[1],
                    pos3=fields[2], pos4=fields[3],
                    ctype=fields[4], cform=fields[5],
                    cost=cost, lc=lc, rc=rc,
                )

    @staticmethod
    def _parse_fields(text: str) -> list[str] | None:
        fields = text.split(",")
        if len(fields) == 29:
            return fields
        # A few dictionaries quote commas inside a field.  Fall back to the
        # CSV parser only for those rare records.
        try:
            fields = next(csv.reader(io.StringIO(text)))
        except (csv.Error, StopIteration):
            return None
        return fields if len(fields) >= 29 else None

    def class_of(self, entry: UnidicEntry) -> tuple[str, ...]:
        """Return the connection class key used by the compact dictionary."""
        if entry.pos1 in ("動詞", "形容詞", "助動詞"):
            return (entry.pos1, entry.ctype)
        return (entry.pos1, entry.pos2, entry.ctype)

    def read_matrix(self) -> "MatrixReader":
        return MatrixReader(os.path.join(os.path.dirname(self.path), "matrix.bin"),
                            self.lsize, self.rsize)

    def close(self) -> None:
        self._mm.close()
        self._fp.close()

    def __enter__(self) -> "UnidicDictionary":
        return self

    def __exit__(self, *exc) -> None:
        self.close()


class MatrixReader:
    """Lazy reader for MeCab's matrix.bin (int16 row-major)."""

    def __init__(self, path: str, lsize: int, rsize: int) -> None:
        self.path = path
        self.lsize = lsize
        self.rsize = rsize
        self._fp = open(path, "rb")
        head = self._fp.read(4)
        if len(head) != 4:
            raise ValueError(f"{path}: file is too short")
        ml, mr = struct.unpack("<HH", head)
        if (ml, mr) != (lsize, rsize):
            raise ValueError(
                f"{path}: matrix is {ml}x{mr}, dictionary says {lsize}x{rsize}")
        expected = 4 + lsize * rsize * 2
        actual = os.path.getsize(path)
        if actual != expected:
            raise ValueError(f"{path}: size {actual} != {expected}")
        self._data_off = 4
        self._mm = mmap.mmap(self._fp.fileno(), 0, access=mmap.ACCESS_READ)

    def rows(self, start: int, count: int):
        import numpy as np
        return np.frombuffer(
            self._mm,
            dtype="<i2",
            count=count * self.rsize,
            offset=self._data_off + start * self.rsize * 2,
        ).reshape(count, self.rsize)

    def close(self) -> None:
        self._mm.close()
        self._fp.close()

    def __enter__(self) -> "MatrixReader":
        return self

    def __exit__(self, *exc) -> None:
        self.close()


if __name__ == "__main__":
    import sys
    path = sys.argv[1]
    with UnidicDictionary(path) as d:
        print(f"{path}: {d.lexsize} tokens, {d.lsize}x{d.rsize}, "
              f"{d.units} darts units, charset={d.charset}")
        for i, e in enumerate(d.iter_entries()):
            print(e)
            if i >= 9:
                break
