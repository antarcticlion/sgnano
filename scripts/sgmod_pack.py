#!/usr/bin/env python3
"""動的 SRAM ローダブルモジュールのパックツール（2026-11-27）。

  使い方:
    sgmod_pack.py <in.elf> <out.c> <c_symbol_name>

  - <in.elf> は src/mod/sgmod.ld で番地 0 にリンクし、-Wl,-q で再配置情報を残したもの。
  - 先頭 64 バイトの sgmod_hdr_t へ image_size / bss_size / reloc_count / entry_off / crc32 を自動充填し、
    後ろに R_ARM_ABS32 再配置オフセット列を連結して C 配列（フラッシュ埋め込み用）を出力する。
"""
import struct, sys, zlib

R_ARM_ABS32, R_ARM_TARGET1 = 2, 38
BAD = {43: "R_ARM_MOVW_ABS_NC", 44: "R_ARM_MOVT_ABS", 47: "R_ARM_THM_MOVW_ABS_NC", 48: "R_ARM_THM_MOVT_ABS"}
# 【2026-12-05、監査 M2-23】知っている種類だけを通す。相対（区画の中で閉じれば写しても正しい）と無視してよいもの
OK_REL = {3, 10, 11, 25, 27, 28, 29, 30, 45, 46, 49, 50, 51, 52, 102, 103, 106, 107}
IGNORE = {0, 40}
SHN_UNDEF, SHN_ABS = 0, 0xFFF1
SGMOD_MAGIC = 0x444F4D53
SGMOD_VERSION = 1
HDR_FMT = "<IHHI24sIIII2II"
HDR_SIZE = struct.calcsize(HDR_FMT)
assert HDR_SIZE == 64


def pack_elf(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 1:
        sys.exit(f"sgmod_pack: {path}: not a 32-bit little-endian ELF")
    e_shoff, = struct.unpack_from("<I", d, 32)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 46)
    secs = []
    for i in range(e_shnum):
        vals = struct.unpack_from("<IIIIIIIIII", d, e_shoff + i * e_shentsize)
        secs.append(dict(zip(("name", "type", "flags", "addr", "off", "size", "link", "info", "align", "entsize"), vals)))
    shstr = secs[e_shstrndx]

    def sname(s):
        o = shstr["off"] + s["name"]
        return d[o:d.index(b"\0", o)].decode()

    alloc = [s for s in secs if (s["flags"] & 2) and s["type"] != 8 and s["size"]]
    if not alloc:
        sys.exit(f"sgmod_pack: {path}: no allocatable sections")
    end = max(s["addr"] + s["size"] for s in alloc)
    img = bytearray(end)
    for s in alloc:
        img[s["addr"]:s["addr"] + s["size"]] = d[s["off"]:s["off"] + s["size"]]
    while len(img) % 4:
        img.append(0)
    image_size = len(img)

    bss_secs = [s for s in secs if (s["flags"] & 2) and s["type"] == 8 and sname(s).startswith(".bss")]
    bss_size = 0
    if bss_secs:
        bss_end = max(s["addr"] + s["size"] for s in bss_secs)
        bss_size = max(0, bss_end - image_size)
        bss_size = (bss_size + 7) & ~7

    symtab = next((s for s in secs if s["type"] == 2), None)
    if not symtab:
        sys.exit(f"sgmod_pack: {path}: no symbol table")
    strtab = secs[symtab["link"]]
    syms = []
    for i in range(symtab["size"] // 16):
        st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from("<IIIBBH", d, symtab["off"] + i * 16)
        o = strtab["off"] + st_name
        syms.append((st_value, st_info, st_shndx, d[o:d.index(b"\0", o)].decode()))

    relocs = set()
    for s in secs:
        if s["type"] != 9:
            continue
        target = secs[s["info"]]
        if not (target["flags"] & 2) or target["type"] == 8:
            continue
        for k in range(s["size"] // 8):
            r_offset, r_info = struct.unpack_from("<II", d, s["off"] + k * 8)
            typ, sym = r_info & 0xFF, r_info >> 8
            if typ in BAD:
                sys.exit(f"sgmod_pack: {path}: {BAD[typ]} at 0x{r_offset:x} in {sname(target)} (use -mword-relocations)")
            if typ in IGNORE or typ in OK_REL:
                continue
            if typ not in (R_ARM_ABS32, R_ARM_TARGET1):
                sys.exit(f"sgmod_pack: {path}: unknown relocation type {typ} at 0x{r_offset:x} in {sname(target)}")
            value, info, shndx, nm = syms[sym]
            if shndx == SHN_ABS:
                continue
            if shndx == SHN_UNDEF:
                if (info >> 4) == 2:
                    continue
                sys.exit(f"sgmod_pack: {path}: undefined external symbol '{nm}' (pass via host_api)")
            if r_offset + 4 > image_size:
                sys.exit(f"sgmod_pack: {path}: relocation at 0x{r_offset:x} outside image")
            # ヘッダ内の entry_off はロード時ベース加算せずオフセットとして扱うため除外
            if r_offset == 48:
                continue
            relocs.add(r_offset)

    magic, ver, kind, flags, name_b, _, _, _, entry_off, r0, r1, _ = struct.unpack_from(HDR_FMT, img, 0)
    if magic != SGMOD_MAGIC or ver != SGMOD_VERSION:
        sys.exit(f"sgmod_pack: {path}: invalid header magic/version")
    rel_list = sorted(relocs)
    # まず crc32=0 でヘッダを書き戻し、reloc 表を結合してから CRC32 計算
    struct.pack_into(HDR_FMT, img, 0, magic, ver, kind, flags, name_b, image_size, bss_size, len(rel_list), entry_off, 0, 0, 0)
    blob = bytearray(img) + struct.pack(f"<{len(rel_list)}I", *rel_list)
    crc = zlib.crc32(blob) & 0xFFFFFFFF
    struct.pack_into("<I", blob, 60, crc)
    name = name_b.split(b"\0", 1)[0].decode("ascii", "replace")
    return name, bytes(blob), image_size, bss_size, len(rel_list), crc


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    in_elf, out_c, sym = sys.argv[1], sys.argv[2], sys.argv[3]
    name, blob, img_sz, bss_sz, rel_n, crc = pack_elf(in_elf)
    with open(out_c, "w") as f:
        f.write(f"// Auto-generated by scripts/sgmod_pack.py from {in_elf}\n")
        f.write(f"// module \"{name}\": image {img_sz} B, bss {bss_sz} B, relocs {rel_n}, crc32 0x{crc:08x}\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"const uint32_t {sym}_size = {len(blob)}u;\n")
        f.write(f"const uint8_t {sym}[{len(blob)}] __attribute__((aligned(4))) = {{\n")
        for i in range(0, len(blob), 16):
            chunk = ", ".join(f"0x{b:02x}" for b in blob[i:i + 16])
            f.write(f"    {chunk},\n")
        f.write("};\n")
    print(f"sgmod_pack: {name}: image {img_sz} B + bss {bss_sz} B, {rel_n} relocs, total {len(blob)} B (crc 0x{crc:08x})")


if __name__ == "__main__":
    main()
