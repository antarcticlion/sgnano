#!/usr/bin/env python3
"""16MB フラッシュの後半 8MB（S: 4MB + フォント ROM 4MB）を UF2 にする。

使い方:
  python3 scripts/make_flash_second_half_uf2.py <flash_second_half_8m.bin> <out.uf2>

- 書き込み先は 0x10800000（16MB フラッシュの後半 8MB）。
- 先頭に RP2350 の family ID ブロックを 1 つ置く（既存の build/sgnano.uf2 と同じ形）。
- データブロックは 256 バイト、family 0xe48bff59、flags 0x2000。
- BOOTSEL の RPI-RP2 ドライブへコピーすると、S: とフォント ROM が入る。
"""
import struct
import sys

BASE = 0x10800000
PAYLOAD = 256
FAMILY_ID_BLOCK = 0xE48BFF57       # 既存 sgnano.uf2 の先頭ブロックと同じ
FAMILY_DATA = 0xE48BFF59           # RP2350 のデータブロック


def block(flags, addr, payload, block_no, num_blocks, family):
    assert len(payload) <= 476
    data = payload + b"\x00" * (476 - len(payload))
    return struct.pack(
        "<IIIIIIII",
        0x0A324655, 0x9E5D5157, flags, addr,
        len(payload), block_no, num_blocks, family,
    ) + data + struct.pack("<I", 0x0AB16F30)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    image = open(src, "rb").read()
    if len(image) != 8 * 1024 * 1024:
        print(f"expected 8 MiB, got {len(image)} bytes")
        return 2

    nblocks = (len(image) + PAYLOAD - 1) // PAYLOAD
    with open(dst, "wb") as f:
        # 既存の sgnano.uf2 と同じ family ID ブロック（ブート ROM 向け）
        f.write(block(0xA000, 0x10FFFF00, b"\xEF" * PAYLOAD, 0, 2, FAMILY_ID_BLOCK))
        for i in range(nblocks):
            chunk = image[i * PAYLOAD:(i + 1) * PAYLOAD]
            f.write(block(0x2000, BASE + i * PAYLOAD, chunk, i, nblocks, FAMILY_DATA))
    print(f"{dst}: {nblocks} blocks, {len(image)} bytes at 0x{BASE:08x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
