#!/usr/bin/env python3
"""常駐コードの動的ロード（SPEC_dynload.md、2026-11-28）のホストの試し: 組み上がった build/sgnano.elf で確かめる。

  python3 scripts/test_dynload.py [build/sgnano.elf]

区画ごとに:
  1. dyn_<名前>_rel の表（dyn_pack.py が書いたもの）が、再配置の記録から作り直したものと同じ
  2. 区画の .text を別の番地へ写して表の置き場をずらすと、ずらした語はみな写した先の中を指し、
     ずらさなかった語のうち区画の中を指すものは無い（= 写したあとに古い番地（フラッシュの区画）を指す絶対番地が残らない）
  3. 跳び台（dyn_<名前>_tramp_start .. _end、8 バイトずつ）の飛び先が、みなフラッシュの区画の中の関数を指し、数が
     dyn_<名前>_tramp_count と同じ。各跳び台の命令が ldr.w pc, [pc, #0]（0xF000F8DF）
  4. 区画の中に、区画の外を PC からの相対で指す再配置が無い
  5. 外の置き場（区画の外の SRAM にあって区画の中を直に指す語）の表が ELF から作り直したものと同じで、置き場がみな SRAM にある
"""
import os, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dyn_pack as dp

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')


def modules(fw):
    return sorted({s['name'][len('__dyn_'):-len('_start__')] for s in fw.syms
                   if s['name'].startswith('__dyn_') and s['name'].endswith('_start__')})


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'sgnano.elf')
    fw = dp.Elf(path)
    fails = 0
    mods = modules(fw)
    if not mods:
        print('  NG  no dynamic module in %s' % path); return 1
    for m in mods:
        start, end, rel = fw.sym('__dyn_%s_start__' % m), fw.sym('__dyn_%s_end__' % m), fw.sym('dyn_%s_rel' % m)
        n = end - start
        # 1. 表を作り直して比べる
        want, pcrel_out, want_ext = set(), 0, set()
        ts0, te0 = fw.sym('dyn_%s_tramp_start' % m), fw.sym('dyn_%s_tramp_end' % m)
        for s in fw.sh:
            if s['type'] != 9 or not (fw.sh[s['info']]['flags'] & 2):
                continue
            symsec = fw.sh[s['link']]
            for k in range(s['size'] // 8):
                r_off, r_info = struct.unpack_from('<II', fw.data, s['off'] + k * 8)
                typ, si = r_info & 0xFF, r_info >> 8
                if not (start <= r_off < end):
                    if typ == dp.R_ARM_ABS32 and not (ts0 <= r_off < te0):
                        w = fw.word(r_off)
                        nm, _ = struct.unpack_from('<II', fw.data, symsec['off'] + si * 16)
                        if w is not None and start <= (w & ~1) < end and not fw.cstr(fw.sh[symsec['link']]['off'] + nm).startswith('__dyn_'):
                            want_ext.add(r_off)
                    continue
                if typ == dp.R_ARM_ABS32:
                    w = fw.word(r_off)
                    if start <= (w & ~1) < end:
                        want.add(r_off - start)
                elif typ in dp.PC_REL:
                    _, val = struct.unpack_from('<II', fw.data, symsec['off'] + si * 16)
                    if not (start <= (val & ~1) < end):
                        pcrel_out += 1
        magic, cnt = fw.word(rel), fw.word(rel + 4)
        table = [fw.word(rel + 8 + 4 * i) for i in range(cnt)]
        ok = magic == dp.MAGIC and sorted(want) == table
        print(('  OK  ' if ok else '  NG  ') + '%s: relocation table matches the ELF (%d entries)' % (m, cnt))
        fails += not ok
        ext = [fw.word(rel + 12 + 4 * (cnt + i)) for i in range(fw.word(rel + 8 + 4 * cnt))]
        ok = sorted(want_ext) == ext and all(dp.SRAM_LO <= a < dp.SRAM_HI for a in ext)
        print(('  OK  ' if ok else '  NG  ') + '%s: outside pointers match the ELF and are all in SRAM (%d)' % (m, len(ext)))
        fails += not ok
        # 2. 写してずらす
        o = fw.file_off(start, n)
        code = bytearray(fw.data[o:o + n])
        base = 0x20040000
        delta = base - start
        tset = set(table)
        for off in table:
            v = struct.unpack_from('<I', code, off)[0]
            struct.pack_into('<I', code, off, (v + delta) & 0xFFFFFFFF)
        bad_in = [off for off in table if not (base <= (struct.unpack_from('<I', code, off)[0] & ~1) < base + n)]
        # 区画の中を指す語が、表の外に残っていないか。見るのはデータの所（リンカの印 $d の後ろ、次の $t まで = リテラルの置き場）の語だけ
        # （命令の並びの 2 語がたまたま区画の番地に見えることがある: 2026-11-28、ufi の done_read_toc の ldrb.w 2 つが 0x1002f898 に見えた）
        maps = sorted((s['value'] - start, s['name'][1]) for s in fw.syms
                      if s['name'] in ('$d', '$t') and start <= s['value'] < end)
        def is_data(off):
            kind = 't'
            for a, k in maps:
                if a > off: break
                kind = k
            return kind == 'd'
        left = [off for off in range(0, n - 3, 2) if off not in tset and is_data(off)
                and start <= (struct.unpack_from('<I', code, off)[0] & ~1) < end]
        ok = not bad_in and not left
        print(('  OK  ' if ok else '  NG  ') + '%s: copied to 0x%08x, %d words moved inside the copy, no word left pointing at the flash module %s %s'
              % (m, base, len(table), ['%x' % x for x in bad_in[:4]], ['%x@%x' % (struct.unpack_from('<I', code, x)[0], x) for x in left[:4]]))
        fails += not ok
        # 3. 跳び台
        ts, te, tc = fw.sym('dyn_%s_tramp_start' % m), fw.sym('dyn_%s_tramp_end' % m), fw.word(fw.sym('dyn_%s_tramp_count' % m))
        tr = [(fw.word(a), fw.word(a + 4)) for a in range(ts, te - 4, 8)]
        bad_t = [hex(t) for ins, t in tr if ins != 0xF000F8DF or not (start <= (t & ~1) < end) or not (t & 1)]
        ok = len(tr) == tc and not bad_t and 0x20000000 <= ts < 0x20082000
        print(('  OK  ' if ok else '  NG  ') + '%s: %d trampolines in SRAM at 0x%08x, all ldr.w pc and pointing into the flash module (Thumb) %s'
              % (m, len(tr), ts, bad_t[:4]))
        fails += not ok
        # 4. 外を相対で指す再配置
        ok = pcrel_out == 0
        print(('  OK  ' if ok else '  NG  ') + '%s: no PC-relative reference leaves the module (%d)' % (m, pcrel_out))
        fails += not ok
    print('dynload: %s' % ('OK' if not fails else 'NG (%d)' % fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
