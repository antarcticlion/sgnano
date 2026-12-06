#!/usr/bin/env python3
"""常駐コードの動的ロード（SPEC_dynload.md、2026-11-28）: リンクのあとの後処理。

  dyn_pack.py <firmware.elf> <名前>=<区画の .o>[,<区画の .o>...] ...

区画ごとに:
  1. 区画の .o の公開の関数（STT_FUNC・GLOBAL・定義あり）が、みな ELF に __wrap_<関数>（跳び台）を持つか。
     抜けていれば、外からの呼び出しが跳び台を通らず SRAM の写しへ向け替えられないので、組み立てを止める。
  2. 区画の範囲（__dyn_<名前>_start__ .. __dyn_<名前>_end__）の中の再配置を集め、
     - R_ARM_ABS32 で、書かれている番地が区画の中を指すもの -> 写したとき番地を直す置き場（区画の頭からのずれ）
     - PC からの相対の再配置（R_ARM_THM_CALL など）で、飛び先が区画の外のもの -> 写すと壊れるので組み立てを止める
       （-mlong-calls を付け忘れたなど）
  3. 区画の外にあって、区画の中を直に指す ABS32 の語（外の置き場）を集める。--wrap が効かない参照
     （例: TinyUSB の hid_host.c が自分の弱い定義を呼ぶ形のまま区画の tuh_hid_*_cb を指す、usbufi.c の .data の完了の受け口の表）で、
     載せたらローダーが写した先へ向け替え、下ろすとき戻す。置き場が SRAM の外（フラッシュ）・ほかの区画の中なら書き替えられないので止める。
     dynload.c の区画の表（__dyn_<名前>_start__ / _end__ の記号を指すもの）と跳び台の飛び先の語は除く。
  4. 表を ELF のフラッシュの表 dyn_<名前>_rel へ書き込む（ELF をその場で書き替える。UF2・bin・hex はこのあと pico_add_extra_outputs が作る）。
     形: [0] 印 'NREL' [1] 中の置き場の数 n [2 .. 2+n) 区画の頭からのずれ [2+n] 外の置き場の数 m [3+n .. 3+n+m) 外の置き場の番地
"""
import struct, sys

R_ARM_ABS32 = 2
PC_REL = {10, 11, 25, 30, 51, 52, 102, 103, 106, 107}   # THM_CALL / THM_PC22 / ... / THM_JUMP24（相対）
# 【2026-12-05、監査 M2-23】知っている種類だけを通す（ホワイトリスト）。
# MOVW / MOVT の絶対（43/44/47/48）は区画の中を指していても写した先へ直せないので、いつも誤りにする
# （以前は PC_REL に入れて「区画の外へ出るか」しか見ず、中を指すものは黙って古い番地のままだった）。
MOVW_ABS = {43, 44, 47, 48}
PC_REL_OK = {45, 46, 49, 50}          # MOVW/MOVT の PC 相対: 区画の中なら写しても正しい
IGNORE = {0, 40}                      # R_ARM_NONE・V4BX
R_ARM_TARGET1 = 38
MAGIC = 0x4C45524E
MAX_REL = 4096
SRAM_LO, SRAM_HI = 0x20000000, 0x20082000


class Elf:
    def __init__(self, path, writable=False):
        self.path = path
        self.data = bytearray(open(path, 'rb').read())
        d = self.data
        if d[:4] != b'\x7fELF' or d[4] != 1 or d[5] != 1:
            raise SystemExit('%s: not a 32-bit little-endian ELF' % path)
        (self.e_shoff,) = struct.unpack_from('<I', d, 0x20)
        self.e_shentsize, self.e_shnum, self.e_shstrndx = struct.unpack_from('<HHH', d, 0x2E)
        self.sh = []
        for i in range(self.e_shnum):
            o = self.e_shoff + i * self.e_shentsize
            name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from('<IIIIIIIIII', d, o)
            self.sh.append(dict(name=name, type=typ, flags=flags, addr=addr, off=off, size=size, link=link, info=info, entsize=entsize))
        stro = self.sh[self.e_shstrndx]['off']
        for s in self.sh:
            s['sname'] = self.cstr(stro + s['name'])
        self.syms = []
        self.symtab = None
        for i, s in enumerate(self.sh):
            if s['type'] == 2:   # SHT_SYMTAB
                self.symtab = i
                strtab = self.sh[s['link']]['off']
                for k in range(s['size'] // 16):
                    nm, val, sz, info, other, shndx = struct.unpack_from('<IIIBBH', d, s['off'] + k * 16)
                    self.syms.append(dict(name=self.cstr(strtab + nm), value=val, size=sz, bind=info >> 4, type=info & 15, shndx=shndx))

    def cstr(self, o):
        e = self.data.index(b'\0', o)
        return self.data[o:e].decode('utf-8', 'replace')

    def sym(self, name):
        for s in self.syms:
            if s['name'] == name:
                return s['value']
        return None

    def file_off(self, va, n=4):
        for s in self.sh:
            if s['type'] == 1 and s['flags'] & 2 and s['addr'] <= va and va + n <= s['addr'] + s['size']:   # PROGBITS・ALLOC
                return s['off'] + (va - s['addr'])
        return None

    def word(self, va):
        o = self.file_off(va)
        return None if o is None else struct.unpack_from('<I', self.data, o)[0]


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    fw = Elf(sys.argv[1])
    names = {s['name'] for s in fw.syms}
    bad = False
    allr = {}
    for arg in sys.argv[2:]:
        m = arg.split('=', 1)[0]
        allr[m] = (fw.sym('__dyn_%s_start__' % m), fw.sym('__dyn_%s_end__' % m),
                   fw.sym('dyn_%s_tramp_start' % m), fw.sym('dyn_%s_tramp_end' % m))
    for arg in sys.argv[2:]:
        m, obj_paths = arg.split('=', 1)
        funcs = []
        for obj_path in obj_paths.split(','):     # 区画に入れるファイルの .o（カンマで区切って幾つでも）
            obj = Elf(obj_path)
            funcs += [s['name'] for s in obj.syms if s['type'] == 2 and s['bind'] == 1 and s['shndx'] != 0]
        funcs = sorted(set(funcs))
        missing = [f for f in funcs if '__wrap_' + f not in names]
        if missing:
            print('[dyn] %s: ERROR: public functions without a trampoline (add them to SGNANO_DYN_%s_SYMS in ld/dynmod.cmake): %s'
                  % (m, m, ' '.join(missing)))
            bad = True
        start, end, rel = fw.sym('__dyn_%s_start__' % m), fw.sym('__dyn_%s_end__' % m), fw.sym('dyn_%s_rel' % m)
        if start is None or end is None or rel is None:
            print('[dyn] %s: ERROR: the module range or the relocation table is missing in the ELF' % m)
            bad = True
            continue
        offs, pcrel_out, ext, ext_bad, unknown = [], [], [], [], []
        ts, te = allr[m][2], allr[m][3]
        for s in fw.sh:
            if s['type'] != 9:   # SHT_REL
                continue
            tgt = fw.sh[s['info']]
            if not (tgt['flags'] & 2):   # ALLOC でない（デバッグ）
                continue
            symsec = fw.sh[s['link']]
            stro = fw.sh[symsec['link']]['off']
            for k in range(s['size'] // 8):
                r_off, r_info = struct.unpack_from('<II', fw.data, s['off'] + k * 8)
                typ, si = r_info & 0xFF, r_info >> 8
                if not (start <= r_off < end):
                    if typ != R_ARM_ABS32 or (ts is not None and ts <= r_off < te):
                        continue
                    w = fw.word(r_off)
                    if w is None or not (start <= (w & ~1) < end):
                        continue
                    nm, _ = struct.unpack_from('<II', fw.data, symsec['off'] + si * 16)
                    if fw.cstr(stro + nm).startswith('__dyn_'):
                        continue
                    other = [o for o, r in allr.items() if o != m and r[0] is not None and r[0] <= r_off < r[1]]
                    if other or not (SRAM_LO <= r_off < SRAM_HI):
                        ext_bad.append('%08x (%s) -> %08x' % (r_off, other[0] if other else tgt['sname'], w))
                    else:
                        ext.append(r_off)
                    continue
                if typ in (R_ARM_ABS32, R_ARM_TARGET1):
                    w = fw.word(r_off)
                    if w is not None and start <= (w & ~1) < end:
                        offs.append(r_off - start)
                elif typ in MOVW_ABS:
                    nm, _ = struct.unpack_from('<II', fw.data, symsec['off'] + si * 16)
                    unknown.append('%08x MOVW/MOVT_ABS -> %s' % (r_off, fw.cstr(stro + nm)))
                elif typ in IGNORE:
                    pass
                elif typ in PC_REL or typ in PC_REL_OK:
                    nm, val = struct.unpack_from('<II', fw.data, symsec['off'] + si * 16)
                    if not (start <= (val & ~1) < end):
                        pcrel_out.append('%08x -> %s' % (r_off, fw.cstr(stro + nm)))
                else:
                    unknown.append('%08x type %d' % (r_off, typ))
        if unknown:
            print('[dyn] %s: ERROR: %d relocations that cannot be moved (build with -mword-relocations): %s'
                  % (m, len(unknown), ', '.join(unknown[:8])))
            bad = True
        if pcrel_out:
            print('[dyn] %s: ERROR: %d PC-relative references leave the module (build it with -mlong-calls -mword-relocations): %s'
                  % (m, len(pcrel_out), ', '.join(pcrel_out[:8])))
            bad = True
        if ext_bad:
            print('[dyn] %s: ERROR: %d words outside SRAM (or in another module) point into the module and cannot be retargeted: %s'
                  % (m, len(ext_bad), ', '.join(ext_bad[:8])))
            bad = True
        offs = sorted(set(offs))
        ext = sorted(set(ext))
        if len(offs) + 1 + len(ext) > MAX_REL:
            print('[dyn] %s: ERROR: %d + %d relocations, the table holds %d' % (m, len(offs), len(ext), MAX_REL))
            bad = True
            continue
        if fw.word(rel) != MAGIC:
            print('[dyn] %s: ERROR: dyn_%s_rel does not start with the magic word' % (m, m))
            bad = True
            continue
        o = fw.file_off(rel, 8 + 4 * MAX_REL)
        struct.pack_into('<II', fw.data, o, MAGIC, len(offs))
        for i, v in enumerate(offs):
            struct.pack_into('<I', fw.data, o + 8 + 4 * i, v)
        struct.pack_into('<I', fw.data, o + 8 + 4 * len(offs), len(ext))
        for i, v in enumerate(ext):
            struct.pack_into('<I', fw.data, o + 12 + 4 * (len(offs) + i), v)
        print('[dyn] %s: %u B of code at 0x%08x, %u relocations inside, %u outside pointers, %u trampolines'
              % (m, end - start, start, len(offs), len(ext), len(funcs)))
    if bad:
        raise SystemExit(1)
    open(fw.path, 'wb').write(fw.data)


if __name__ == '__main__':
    main()
