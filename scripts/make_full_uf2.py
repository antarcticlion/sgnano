#!/usr/bin/env python3
"""前半（ファーム）と後半（S: + フォント）の UF2 を 1 つの 16MB UF2 にまとめる（2026-11-18）。

    python3 scripts/make_full_uf2.py 前半.uf2 後半.uf2 出力.uf2

ファミリー ID のブロックを 1 つ残し、データのブロック番号を振り直す。
両方に入っている 0x10FFFF00 の終端ブロックは 1 つに落とす。
"""

import struct, sys

def blocks(path):
    data = open(path, 'rb').read()
    if len(data) % 512: raise SystemExit('%s: size not a multiple of 512' % path)
    for off in range(0, len(data), 512):
        b = data[off:off+512]
        m0, m1, flags, addr, plen, bno, nblk, fam = struct.unpack_from('<IIIIIIII', b, 0)
        if m0 != 0x0A324655 or m1 != 0x9E5D5157 or struct.unpack_from('<I', b, 508)[0] != 0x0AB16F30:
            raise SystemExit('%s: bad UF2 block at %d' % (path, off))
        yield b, flags, addr, plen, bno, nblk, fam

def main():
    if len(sys.argv) != 4:
        print(__doc__); return 2
    front, rear, out = sys.argv[1:]
    fam_block = None
    data = []
    for path in (front, rear):
        for b, flags, addr, plen, bno, nblk, fam in blocks(path):
            if flags & 0xA000 == 0xA000:
                # 家族 ID のブロックは 1 つだけ。0xA000 は 0x2000 のビットも持つので、
                # ここで continue しないと 2 つ目がデータとして混ざる（2026-11-18）。
                if fam_block is None:
                    fam_block = (b, flags, addr, plen, fam)
            elif flags & 0x2000:
                data.append((addr, plen, b))
            else:
                pass
    if fam_block is None: raise SystemExit('no family ID block')
    # drop duplicate addresses (the firmware and the rear both carry the
    # 0x10FFFF00 tail block; one is enough)
    seen = set(); uniq = []
    for e in data:
        if e[0] in seen: continue
        seen.add(e[0]); uniq.append(e)
    data = uniq
    data.sort(key=lambda x: x[0])
    for i in range(1, len(data)):
        if data[i-1][0] + data[i-1][1] > data[i][0]:
            raise SystemExit('overlapping blocks at 0x%08x' % data[i][0])
    n = len(data)
    with open(out, 'wb') as f:
        b, flags, addr, plen, fam = fam_block
        blk = bytearray(b)
        struct.pack_into('<II', blk, 20, 0, n + 1)      # blockNo=0, numBlocks（28 は familyID。触らない）
        f.write(blk)
        for i, (addr, plen, b) in enumerate(data, 1):
            blk = bytearray(b)
            struct.pack_into('<II', blk, 20, i, n + 1)  # blockNo=i, numBlocks（ここも 28 は familyID）
            f.write(blk)
    print('%s: %d data blocks + family ID, 0x%08x..0x%08x' % (out, n, data[0][0], data[-1][0] + data[-1][1]))

    # 読み直して、番号と家族 ID が正しいことを確かめる（2026-11-18: 28 に書いていたため、
    # 11.1 までの full UF2 は各ブロックの先頭 4 バイトと家族 ID が壊れていた）
    data_fam = None
    for k, (b, flags, addr2, plen2, bno, nblk, fam2) in enumerate(blocks(out)):
        if k == 0:
            if bno != 0 or nblk != n + 1: raise SystemExit('bad family block numbering')
        else:
            if bno != k or nblk != n + 1: raise SystemExit('bad block numbering at %d' % k)
            if data_fam is None: data_fam = fam2
            elif fam2 != data_fam: raise SystemExit('mixed family IDs at block %d' % k)
    return 0

if __name__ == '__main__':
    sys.exit(main())
