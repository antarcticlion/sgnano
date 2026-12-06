#!/usr/bin/env python3
"""辞書のヘッダにリビジョン文字列を入れる（再生成せずに付ける）。

使い方:
    python3 tools/set_revision.py data/sgnanoime.dic R01.001

72 バイトの古いヘッダなら 96 バイトに広げ、本文をそのまま後ろへずらす。
すでに 96 バイトならリビジョンだけ書き換える。
"""

from __future__ import annotations

import struct
import sys

OLD_HEADER = 72
NEW_HEADER = 96


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    path, revision = sys.argv[1], sys.argv[2]
    data = bytearray(open(path, "rb").read())
    if len(data) < OLD_HEADER or data[:7] != b"SGNIME1":
        print(f"{path}: not a sgnanoime dictionary", file=sys.stderr)
        return 1
    (magic, version, hsize, n_entries, n_classes, n_readings, n_surfaces,
     off_entries, off_reading_idx, off_bucket, off_reading_pool,
     off_surface_pool, off_matrix, off_class_meta, off_class_names,
     off_class_name_offsets, total, unknown_class) = struct.unpack_from(
        "<8sHH" + "I" * 15, data, 0)
    if hsize == OLD_HEADER:
        body = data[OLD_HEADER:total]
        new_offsets = [off_entries, off_reading_idx, off_bucket, off_reading_pool,
                       off_surface_pool, off_matrix, off_class_meta, off_class_names,
                       off_class_name_offsets]
        new_offsets = [o + (NEW_HEADER - OLD_HEADER) for o in new_offsets]
        new_total = total + (NEW_HEADER - OLD_HEADER)
        header = struct.pack(
            "<8sHH" + "I" * 15,
            magic, version, NEW_HEADER, n_entries, n_classes,
            n_readings, n_surfaces, *new_offsets, new_total, unknown_class)
        rev = revision.encode("utf-8")[:15].ljust(16, b"\0")
        header += rev + b"\0" * 8
        assert len(header) == NEW_HEADER
        out = header + body
    elif hsize >= NEW_HEADER:
        out = bytearray(data)
        rev = revision.encode("utf-8")[:15].ljust(16, b"\0")
        out[OLD_HEADER:OLD_HEADER + 16] = rev
        struct.pack_into("<H", out, 10, NEW_HEADER)
    else:
        print(f"{path}: unsupported header size {hsize}", file=sys.stderr)
        return 1
    with open(path, "wb") as f:
        f.write(out)
    print(f"{path}: revision={revision}, header={NEW_HEADER}, bytes={len(out)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
