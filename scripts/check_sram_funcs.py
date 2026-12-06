#!/usr/bin/env python3
"""`__not_in_flash_func` で宣言した関数が、本当に SRAM にあり、
フラッシュ上の関数を呼んでいないことを確かめる。

  python3 scripts/check_sram_funcs.py [build/sgnano.elf]

【なぜ要るか】割り込みハンドラと描画関数がフラッシュを踏むと、PSRAM の表示コピーと
QMI を奪い合って表示が乱れる。これまで objdump を目で見て確認していたものを、
毎回機械的に確かめられるようにした（申し送り T2）。
`@sram` タグの台帳（Doxygen）と同じ集合を見ている。
"""
import re, sys, subprocess, os, argparse

RAM_LO, RAM_HI = 0x20000000, 0x20082000
# XIP の窓（フラッシュとその別名・PSRAM の窓まで）。SRAM の関数がここを指す定数を持っていたら、
# フラッシュの定数データ（.rodata）を読むか、フラッシュ上の関数を間接的に呼ぶ可能性がある
XIP_LO, XIP_HI = 0x10000000, 0x14000000

def objdump(*a):
    return subprocess.run(['arm-none-eabi-objdump', *a], capture_output=True, text=True).stdout

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf', nargs='?', default='build/sgnano.elf')
    ap.add_argument('--src', default='src')
    ap.add_argument('-v', '--verbose', action='store_true', help='インライン化された関数も並べる')
    a = ap.parse_args()

    # 1. ソースから対象の関数名を集める
    want = set()
    for root, _d, files in os.walk(a.src):
        for f in files:
            if f.endswith(('.c', '.h')):
                t = open(os.path.join(root, f), encoding='utf-8', errors='replace').read()
                want |= set(re.findall(r'__not_in_flash_func\((\w+)\)', t))
    if not want:
        print('対象の関数が見つからない'); return 1

    # 2. シンボル表（アドレスと名前）
    syms, addr_of = {}, {}
    for line in objdump('-t', a.elf).splitlines():
        m = re.match(r'^([0-9a-f]{8})\s+\S*\s+F\s+(\S+)\s+([0-9a-f]+)\s+(\S+)$', line)
        if m:
            ad, sz, name = int(m.group(1), 16), int(m.group(3), 16), m.group(4)
            syms[name] = (ad, sz)
            addr_of[ad & ~1] = name

    # 【2026-11-28】常駐コードの区画（SPEC_dynload.md）の跳び台の範囲。跳び台は SRAM にあるが、飛び先はふだんフラッシュの区画なので、
    # 熱い関数から跳び台を呼ぶのはフラッシュの関数を呼ぶのと同じ（番地だけ見ると SRAM に見えて見落とす）
    tramp = {}
    for line in objdump('-t', a.elf).splitlines():
        m = re.match(r'^([0-9a-f]{8})\s.*\s(dyn_(\w+)_tramp_(start|end))$', line)
        if m:
            tramp.setdefault(m.group(3), {})[m.group(4)] = int(m.group(1), 16)
    tramp_ranges = [(v['start'], v['end'], k) for k, v in tramp.items() if 'start' in v and 'end' in v]
    def in_tramp(ad):
        return next((k for lo, hi, k in tramp_ranges if lo <= ad < hi), None)

    bad_place, missing = [], []
    for n in sorted(want):
        if n not in syms:
            missing.append(n); continue
        ad, _sz = syms[n]
        if not (RAM_LO <= ad < RAM_HI):
            bad_place.append((n, ad))

    # 3. 逆アセンブルして bl / b の飛び先を見る
    text = objdump('-d', a.elf)
    cur, bad_calls, flash_refs, indirect = None, [], [], []
    word_re = re.compile(r'^\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+\.word\s+0x([0-9a-f]{8})')
    blx_re  = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\s+blx\s+(r\d+|ip|lr)\b')
    fn_re   = re.compile(r'^([0-9a-f]{8}) <([^>]+)>:')
    # bl / blx だけでなく、末尾呼び出しの b / b.w（条件付きの bxx.w も）も見る。
    # 【2026-10-02】bl だけでは「SRAM の関数が末尾でフラッシュ上の関数へ飛ぶ」のを見落とす
    call_re = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\s+(?:bl|blx|b|b\.w|b\.n|b[a-z]{2}(?:\.[wn])?)\s+([0-9a-f]+)\s+<([^>+]+)')
    for line in text.splitlines():
        m = fn_re.match(line)
        if m:
            cur = m.group(2); continue
        if cur not in want:
            continue
        m = call_re.match(line)
        if m:
            tgt, tname = int(m.group(1), 16), m.group(2)
            if not (RAM_LO <= tgt < RAM_HI):
                bad_calls.append((cur, tname, tgt))
            elif in_tramp(tgt):
                bad_calls.append((cur, tname + ' (a trampoline of the dynamic module %s: its code is usually in flash)' % in_tramp(tgt), tgt))
            elif tname.startswith(('vmem_', 'pmem_', 'app_alloc', 'app_free')):
                # 【2026-10-03】表示用メモリの確保・解放は冷たい経路だけ（SPEC_vram_alloc.md §5）。
                # copy_to_ram ビルドでは vmem_* も SRAM にあるので、飛び先の番地では見分けられない
                bad_calls.append((cur, tname + ' (vmem must not be called from a hot path)', tgt))
            continue
        m = word_re.match(line)
        if m:
            v = int(m.group(2), 16)
            if XIP_LO <= v < XIP_HI:
                flash_refs.append((cur, v, addr_of.get(v & ~1)))
            continue
        if blx_re.match(line):
            indirect.append(cur)

    print(f'[sramfn] 対象 {len(want)} 関数')
    ok = True
    if missing:
        # インライン化されると独立したシンボルが残らない。呼び出し元が SRAM にいれば問題ない
        print(f'[sramfn] うち {len(missing)} 件はインライン化されてシンボルが残っていない'
              f'（-v で一覧）')
        if a.verbose:
            for n in missing:
                print(f'           {n}')
    if bad_place:
        ok = False
        print(f'[sramfn] ERROR: SRAM にいない関数 {len(bad_place)} 件')
        for n, ad in bad_place:
            print(f'           {n} @ 0x{ad:08x}')
    if bad_calls:
        ok = False
        print(f'[sramfn] ERROR: フラッシュ上の関数を呼んでいる {len(bad_calls)} 件')
        for c, t, ad in bad_calls[:20]:
            print(f'           {c} -> {t} @ 0x{ad:08x}')
    if flash_refs:
        # フラッシュ上の定数を読む（または関数ポインタとして持つ）。XIP ビルドでは表示中にフラッシュを踏む
        ok = False
        print(f'[sramfn] ERROR: フラッシュ（XIP の窓）を指す定数を持っている {len(flash_refs)} 件')
        for c, v, fn in flash_refs[:30]:
            print(f'           {c} -> 0x{v:08x}' + (f' <{fn}>' if fn else ''))
    if indirect:
        # 関数ポインタ経由の呼び出し。飛び先は静的に分からないので一覧だけ出す（目で確かめる）
        from collections import Counter
        print('[sramfn] note: 関数ポインタ経由の呼び出し（飛び先を目で確かめること）: '
              + ', '.join(f'{k} x{n}' for k, n in sorted(Counter(indirect).items())))
    if ok:
        print('[sramfn] OK: すべて SRAM にあり、飛び先も SRAM、フラッシュを指す定数も無い')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
