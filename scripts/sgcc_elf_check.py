#!/usr/bin/env python3
"""sgcc の -c が出力する ELF32 オブジェクトを試験用に読む小さな道具。

sgcc のテスト（test_sgcc_*.py）から使う。リトル/ビッグエンディアンの RELA だけを扱う。
"""
import struct


def load(path):
    raw = open(path, "rb").read()
    if len(raw) < 52 or raw[:4] != b"\x7fELF" or raw[4] != 1:
        raise ValueError("not ELF32")
    data_enc = raw[5]
    if data_enc == 1:
        e = "<"
    elif data_enc == 2:
        e = ">"
    else:
        raise ValueError("bad ELF data encoding")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from(e + "HHIIIIIHHHHHH", raw, 16)
    if e_shentsize < 40 or e_shnum == 0 or e_shstrndx >= e_shnum:
        raise ValueError("bad section header table")
    if e_shoff + e_shnum * e_shentsize > len(raw):
        raise ValueError("section header table out of range")
    secs = []
    for i in range(e_shnum):
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link,
         sh_info, sh_align, sh_entsize) = struct.unpack_from(
            e + "IIIIIIIIII", raw, e_shoff + i * e_shentsize)
        if sh_type != 8 and sh_offset + sh_size > len(raw):
            raise ValueError("section data out of range")
        secs.append({
            "name": "", "type": sh_type, "flags": sh_flags, "addr": sh_addr,
            "off": sh_offset, "size": sh_size, "link": sh_link,
            "info": sh_info, "align": sh_align, "entsize": sh_entsize,
        })
    shstr = secs[e_shstrndx]
    def _str(sec, off):
        if off >= sec["size"]:
            return ""
        start = sec["off"] + off
        end = raw.find(b"\0", start, sec["off"] + sec["size"])
        if end < 0:
            end = sec["off"] + sec["size"]
        return raw[start:end].decode("utf-8", "replace")
    for i, s in enumerate(secs):
        raw_name, = struct.unpack_from(e + "I", raw, e_shoff + i * e_shentsize)
        s["name"] = _str(shstr, raw_name)
    by_name = {}
    for s in secs:
        by_name.setdefault(s["name"], s)
    syms = []
    sym_sec = None
    for s in secs:
        if s["type"] == 2:
            sym_sec = s
            break
    if sym_sec is not None:
        strtab = secs[sym_sec["link"]]
        esz = sym_sec["entsize"] or 16
        for i in range(sym_sec["size"] // esz):
            p = sym_sec["off"] + i * esz
            st_name, st_value, st_size, st_info, st_other, st_shndx = \
                struct.unpack_from(e + "IIIBBH", raw, p)
            sec_idx = st_shndx
            if sec_idx == 0:
                sec_name = "UND"
            elif sec_idx == 0xFFF1:
                sec_name = "ABS"
            elif sec_idx < len(secs):
                sec_name = secs[sec_idx]["name"]
            else:
                sec_name = "0x%x" % sec_idx
            syms.append({
                "index": i, "name": _str(strtab, st_name), "value": st_value,
                "size": st_size, "bind": st_info >> 4, "type": st_info & 0xF,
                "other": st_other, "shndx": st_shndx, "sec": sec_name,
            })
    relas = {}
    for s in secs:
        if s["type"] != 4:
            continue
        target = secs[s["info"]]["name"] if s["info"] < len(secs) else "?"
        esz = s["entsize"] or 12
        items = []
        for i in range(s["size"] // esz):
            p = s["off"] + i * esz
            r_offset, r_info, r_addend = struct.unpack_from(e + "IIi", raw, p)
            symidx = r_info >> 8
            items.append({
                "offset": r_offset, "type": r_info & 0xFF, "sym": symidx,
                "sym_name": syms[symidx]["name"] if symidx < len(syms) else "?",
                "addend": r_addend,
            })
        relas[target] = items
    return {
        "raw": raw, "endian": "little" if e == "<" else "big",
        "header": {"type": e_type, "machine": e_machine, "flags": e_flags,
                   "entry": e_entry},
        "sections": secs, "section": by_name, "symbols": syms,
        "relas": relas,
    }


def symbols_by_name(elf):
    return {s["name"]: s for s in elf["symbols"] if s["name"]}
